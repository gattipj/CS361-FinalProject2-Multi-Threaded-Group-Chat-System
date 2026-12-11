#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <pthread.h>
#include <sys/time.h>
#include <time.h>
#include "port_utils.h"
#include "hash.h"

#define BUFFER_SIZE 4096
#define MAX_CLIENT_NUM 20
#define AUTHENTICATION_FILE "users.txt"

/*--------- MIN REQUIREMENTS -----------*/

// Struct for clients connecting to server
typedef struct {
    char username[20];
    int status; // track if active or not
    int fd; // to send private msg 
} Client;

Client clientList[MAX_CLIENT_NUM];

pthread_mutex_t clientList_lock;
pthread_mutex_t auth_database_lock;
pthread_mutex_t write_locck;

// send message to destination
void sendMsg (int fd_dest, const char *message)
{
    int msgLen = strlen (message);
    int totalSent = 0;

    pthread_mutex_lock (&write_locck);
    while (totalSent < msgLen)
    {
        int n = write (fd_dest, message + totalSent, msgLen - totalSent);
        
        if (n <= 0)
            break;

        totalSent += n;
    }
    pthread_mutex_unlock (&write_locck);
}


// support broadcasting notifications by checking who is active
void broadcast (const char *message, int self_fd)
{
    for (int i = 0; i < MAX_CLIENT_NUM; i++)
    {
        if (clientList[i].status == 1 && clientList[i].fd != self_fd)
            sendMsg (clientList[i].fd, message);
    }
}
/*------------ MIN REQ END -------------*/

/*------------ HELPER FUNCS ------------*/

// check if the username is non-empty, has no spaces, and less than max size
int is_valid_username (const char *name)
{
    if (strlen (name) == 0 || strlen (name) >= MAX_CLIENT_NUM)
    {
        return 0;
    }
    if (strchr (name, ' ') != NULL)
    {
        return 0;
    }
    return 1;
}

// find an empty slot in clientList
int find_empty_slot (void)
{
    for (int i = 0; i < MAX_CLIENT_NUM; i++)
    {
        if (!clientList[i].status)
        {
            return i;
        }
    }
    return -1;
}

// search for requested user
int find_username (const char *name)
{
    for (int i = 0; i < MAX_CLIENT_NUM; i++)
    {
        if (clientList[i].status && strcmp (clientList[i].username, name) == 0)
            return i;
    }
    return -1;
}

// whisper helper
void whisper_help (int client_fd, int client_index, char *args)
{
    char to_client_buf[BUFFER_SIZE + 64];

    // Split "<target> <msgtxt>" at the first space
    char *space = strchr (args, ' ');
    if (space == NULL)
    {
        sendMsg (client_fd, "BADNAME\r\n");
        return;
    }

    *space = '\0';                // Ends the target username string
    char *target_name = args;     // Recipient's username
    char *msg_text = space + 1;   // Message text

    /**** INTER A REQ lock safety ****/
    pthread_mutex_lock (&clientList_lock);

    int target_idx = find_username (target_name);

    if (target_idx == -1)
    {
        /**** INTER A REQ lock safety ****/
        // unlock on failure
        pthread_mutex_unlock (&clientList_lock);
        
        sendMsg (client_fd, "BADNAME\r\n");
        return;
    }

    // Grab recipient's fd and format the PRIVATE packet while holding the lock
    int rcving_fd = clientList[target_idx].fd;
    snprintf (to_client_buf, sizeof(to_client_buf), "PRIVATE %s %s\r\n",
             clientList[client_index].username, msg_text);
    
    /**** INTER A REQ lock safety ****/
    pthread_mutex_unlock (&clientList_lock);

    sendMsg (client_fd, "OK\r\n");
    sendMsg (rcving_fd, to_client_buf);
}

/*\/\/\/\ ADVANCED A helper /\/\/\/\*/
int get_client_secret (const char *username, char *key, size_t max_len)
{
    FILE *file = fopen (AUTHENTICATION_FILE, "r");
    if (file == NULL)
        return 0;

    char rd_username[64];
    char rd_secret[128];
    int found_secret = 0;

    while (fscanf (file, "%63s %127s", rd_username, rd_secret) == 2)
    {
        if (strcmp (rd_username, username) == 0)
        {
            strncpy (key, rd_secret, max_len - 1);
            key[max_len - 1] = '\0';
            found_secret = 1;
            break;
        }
    }

    fclose (file);
    return found_secret;
}

/*\/\/\/\ ADVANCED A helper /\/\/\/\*/
// add mew client to database
int register_client (const char *username, const char *key)
{
    FILE *file = fopen (AUTHENTICATION_FILE, "a");
    if (file == NULL)
        return 0;

    fprintf (file, "%s %s\n", username, key);
    fclose (file);
    return 1;
}

/*\/\/\/\ ADVANCED A helper /\/\/\/\*/
// must generate a challenge and verify
int authentication (int client_fd, FILE *fp, const char *secret)
{
    char challenge[32];
    char challenge_msg[HASH_HEX_LEN];
    char response[BUFFER_SIZE];

    // generate and send a challenge to client
    snprintf (challenge, sizeof (challenge), "%08x%08x", rand(), rand());
    snprintf (challenge_msg, sizeof (challenge_msg), "CHALLENGE %s\r\n", challenge);
    sendMsg (client_fd, challenge_msg);

    // receive client's response to the challenge
    if (fgets (response, sizeof (response), fp) == NULL)
        return 0;
    response[strcspn (response, "\r\n")] = '\0';

    // compute expected
    char challenge_sec[256];
    char expected_hash[HASH_BUF_SIZE];
    snprintf (challenge_sec, sizeof (challenge_sec), "%s%s", challenge, secret);
    hash_string (challenge_sec, expected_hash);

    // compare and validate the hash
    if (strncmp (response, "RESPONSE ", 9) != 0 || strcmp (response + 9, expected_hash) != 0)
        return 0;

    return 1;
}


//\\//\\ ADVANCED B helper \\//\\//
// ART <rows> <cols> <payload>
void art_help (int client_fd, int client_index, char *args)
{
    char *after_rows = NULL;
    char *after_cols = NULL;

    // parse rows
    long rows = strtol (args, &after_rows, 10);
    if (after_rows == args || *after_rows != ' ')
    {
        sendMsg (client_fd, "BADART\r\n");
        return;
    }

    // parse cols 
    char *cols_start = after_rows + 1;
    long cols = strtol(cols_start, &after_cols, 10);
    if (after_cols == cols_start || *after_cols != ' ')
    {
        sendMsg(client_fd, "BADART\r\n");
        return;
    }

    // check that rows and cols are within the limit
    if (rows < 1 || rows > 40 || cols < 1 || cols > 100)
    {
        sendMsg (client_fd, "BADART\r\n");
        return;
    }

    char *art_bytes = after_cols + 1;
    size_t expected_len = (size_t) (rows * cols);

    // count art byte length before CRLF
    if (strlen (art_bytes) != expected_len)
    {
        sendMsg (client_fd, "BADART\r\n");
        return;
    }

    // every byte must be within 0x20 - 0x7E
    for (size_t i = 0; i < expected_len; i++)
    {
        unsigned char c = (unsigned char) art_bytes[i];
        if (c < 0x20 || c > 0x7E)
        {
            sendMsg (client_fd, "BADART\r\n");
            return;
        }
    }

    // if valid reply OK to sender and broadcast ART usrname rows cols to all chatters
    sendMsg (client_fd, "OK\r\n");

    char to_client_buf[BUFFER_SIZE + 64];
    pthread_mutex_lock (&clientList_lock);

    snprintf (to_client_buf, sizeof(to_client_buf), "ART %s %ld %ld %s\r\n",
             clientList[client_index].username, rows, cols, art_bytes);
    broadcast (to_client_buf, client_fd);

    pthread_mutex_unlock (&clientList_lock);
}
// Reads one CRLF-terminated line from client_fd into buf.
// Returns line length (without \r\n), or <= 0 on disconnect/error.
/*int read_line(int fd, char *buf, int max_len) {
    int i = 0;
    char c;

    while (i < max_len - 1) {
        int n = read(fd, &c, 1);
        if (n <= 0)
            return n;
        if (c == '\n')
            break;
        buf[i++] = c;
    }

    if (i > 0 && buf[i - 1] == '\r')
        i--; // Strip trailing \r

    buf[i] = '\0';
    return i;
}*/
/*---------- END HELPER FUNCS -----------------*/


void *handle_client(void *arg) {
    char buffer[BUFFER_SIZE]; // received from client
    //int n;
    // Get client_fd from arg
    int client_fd = (int) arg;
    char to_client_buf[BUFFER_SIZE + 64]; // send to client
    int client_index = -1; // client's index w/in clientList[]

    /**** INTER A heartbeat ****/
    struct timeval heartbeat;
    heartbeat.tv_sec = 60;
    heartbeat.tv_usec = 0;

    if (setsockopt (client_fd, SOL_SOCKET, SO_RCVTIMEO, &heartbeat, sizeof(heartbeat)) < 0) 
    {
        perror ("setsockopt failed");
    }


    FILE *fp = fdopen (client_fd, "r");
    if (fp == NULL) {
        perror ("fdopen failed");
        close (client_fd);
        pthread_exit (NULL);
    }

    // Read one line at a time until the client disconnects
    while (fgets (buffer, sizeof (buffer), fp) != NULL)
    {
        
        // Strip trailing \r and \n
        buffer[strcspn (buffer, "\r\n")] = '\0';

        // --- JOIN usrname ---
        // Server replies OK or BADNAME
        // if OK broadcast that usrname has joined
        if (strncmp (buffer, "JOIN ", 5) == 0)
        {
            char *name = buffer + 5;
            char secret_key[128];

            //\\ ADVANCED A \\//
            pthread_mutex_lock(&auth_database_lock);
            int in_database = get_client_secret (name, secret_key, sizeof(secret_key));
            pthread_mutex_unlock(&auth_database_lock);

            /**** INTER A REQ lock safety ****/
            pthread_mutex_lock (&clientList_lock);
            int invalid = (client_index != -1 || !is_valid_username (name) || find_username (name) != -1 || find_empty_slot (slot) == -1 || !in_database);
            pthread_mutex_unlock (&clientList_lock);

            if (invalid)
            {
                sendMsg (client_fd, "BADNAME\r\n");
            }
            else
            {
                // run authentication challege 
                if (!authentication (client_fd, fp, secret_key))
                    break;

                pthread_mutex_lock (&clientList_lock);
                int slot = find_empty_slot ();

                if (slot == -1 || find_username (name) != -1) 
                {
                    pthread_mutex_unlock (&clientList_lock);
                    sendMsg (client_fd, "BADNAME\r\n");
                }
                else
                {
                    // on success add user to clientList
                    clientList[slot].fd = client_fd;
                    strncpy(clientList[slot].username, name, 19);
                    clientList[slot].username[19] = '\0';
                    clientList[slot].status = 1;
                    client_index = slot;

                    sendMsg (client_fd, "OK\r\n");
                    snprintf (to_client_buf, sizeof (to_client_buf), "JOIN %s\r\n", clientList[client_index].username);
                    broadcast (to_client_buf, -1);

                    /**** INTER A REQ lock safety ****/
                    // release lock when successful
                    pthread_mutex_unlock (&clientList_lock);
                }
            }
        }

        // -------- MSG msgtxt --------
        // Sever sends ok, then forwards msg to other chatters w/ sender's name
        else if (strncmp (buffer, "MSG ", 4) == 0)
        {
            if (client_index != -1)
            {
                sendMsg (client_fd, "OK\r\n");
                
                /**** INTER A REQ lock safety ****/
                // lock before broadcasting
                pthread_mutex_lock (&clientList_lock);

                snprintf (to_client_buf, sizeof (to_client_buf), "MSG %s %s\r\n",
                         clientList[client_index].username, buffer + 4);
                broadcast (to_client_buf, client_fd);

                /**** INTER A REQ lock safety ****/
                // unlock after broadcast
                pthread_mutex_unlock (&clientList_lock);
            }
        }

        // -------- WHO -------
        // GROUP list of usrnames of ppl already in group
        else if (strcmp (buffer, "WHO") == 0)
        {
            /**** INTER A REQ lock safety ****/
            // ensure only 1 is accessing group list at a time
            pthread_mutex_lock (&clientList_lock);

            strcpy (to_client_buf, "GROUP");
            for (int i = 0; i < MAX_CLIENT_NUM; i++)
            {
                if (clientList[i].status)
                {
                    strcat (to_client_buf, " ");
                    strcat (to_client_buf, clientList[i].username);
                }
            }

            /**** INTER A REQ lock safety ****/
            pthread_mutex_unlock (&clientList_lock);

            strcat (to_client_buf, "\r\n");
            sendMsg (client_fd, to_client_buf);
        }

        // ------ LEAVE -------
        // server sends ok and broadcast to others that this usr left
        else if (strcmp (buffer, "LEAVE") == 0)
        {
            sendMsg (client_fd, "OK\r\n");
            break; // Exit loop to run cleanup below
        }

        // ----- HEARTBEAT -----
        else if (strcmp (buffer, "HEARTBEAT") == 0)
        {
            sendMsg (client_fd, "OK\r\n");
        }

        // ---- WHISPER -----
        else if (strncmp (buffer, "WHISPER ", 8) == 0)
        {
            if (client_index != -1)
            {
                whisper_help(client_fd, client_index, buffer + 8);
            }
        }

        // ---- REGISTER ----
        else if (strncmp (buffer, "REGISTER ", 9) == 0)
        {
            char *args = buffer + 9;
            char *space = strchr (args, ' ');

            if (space == NULL)
                sendMsg (client_fd, "BADNAME\r\n");

            else
            {
                *space = '\0';
                char *reg_user = args;
                char *reg_secret = space + 1;
                char existing_secret[128];

                pthread_mutex_lock(&auth_database_lock);
                if (!is_valid_username(reg_user) || strlen(reg_secret) == 0 || 
                    get_client_secret (reg_user, existing_secret, sizeof(existing_secret)))
                {
                    pthread_mutex_unlock(&auth_database_lock);
                    sendMsg (client_fd, "BADNAME\r\n");
                }
                else 
                {
                    register_client (reg_user, reg_secret);
                    pthread_mutex_unlock(&auth_database_lock);
                    sendMsg (client_fd, "OK\r\n");
                }
            }
        }

        // ---- ART ----
        else if (strncmp(buffer, "ART ", 4) == 0)
        {
            if (client_index != -1)
            {
                art_help(client_fd, client_index, buffer + 4);
            }
        }
    }

    // Cleanup on LEAVE and heartbeat disconnects
    if (client_index != -1)
    {
        /**** INTER A REQ lock safety ****/
        pthread_mutex_lock (&clientList_lock);

        clientList[client_index].status = 0;
        snprintf (to_client_buf, sizeof (to_client_buf), "LEAVE %s\r\n", clientList[client_index].username);
        broadcast (to_client_buf, client_fd);

        /**** INTER A REQ lock safety ****/
        pthread_mutex_unlock (&clientList_lock);
    }

    // OG GIVEN CODE BY TJADEN
    // Chat loop: Handle the currently connected client
    /* while (1) {
        memset(buffer, 0, BUFFER_SIZE);
        // Read client request
        n = read(client_fd, buffer, BUFFER_SIZE - 1);
        if (n <= 0) {
            break;
        }

        printf("[->] Received from client: %s", buffer);

        // Write back answer
        if (write(client_fd, buffer, n) < 0) {
            perror("[-] Write failed");
            break;
        }
    } */

    // Close the current client connection
    printf("[*] Client disconnected. Cleaning up socket.\n");
    //close(client_fd);
    fclose (fp);
    pthread_exit(NULL);
}


int main(int argc, char *argv[]) {
    int server_fd, client_fd;
    struct sockaddr_in server_addr, client_addr;
    socklen_t addr_size;
    char buffer[BUFFER_SIZE];
    int n;
    int port;
    srand(time(NULL));

    /************* INTER A REQ **************/

    pthread_mutex_init (&clientList_lock, NULL);
    pthread_mutex_init (&auth_database_lock, NULL);
    pthread_mutex_init (&write_locck, NULL);

    /************* INTER A END **************/

    // Check command line arguments
    if (argc > 2) {
        fprintf(stderr, "Usage: %s [optional_port]\n", argv[0]);
        exit(1);
    } else if (argc == 2) {
        // Override with user provided port
        port = atoi(argv[1]);
    } else {
        // Fetch default port from utility function
        char *port_str = get_port();
        port = atoi(port_str);
    }

    // Create the socket
    server_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (server_fd < 0) {
        perror("[-] Socket creation failed");
        exit(1);
    }

    // Allow socket reuse if server is killed
    int opt = 1;
    setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    // Fill in the sockaddr struct
    memset(&server_addr, 0, sizeof(server_addr));
    server_addr.sin_family = AF_INET;
    server_addr.sin_port = htons(port);
    server_addr.sin_addr.s_addr = INADDR_ANY;

    // Bind the socket
    if (bind(server_fd, (struct sockaddr*)&server_addr, sizeof(server_addr)) < 0) {
        perror("[-] Bind failed");
        close(server_fd);
        exit(1);
    }

    // Listen
    if (listen(server_fd, 5) < 0) {
        perror("[-] Listen failed");
        close(server_fd);
        exit(1);
    }
    printf("[*] Server listening on port %d...\n", port);

    // Infinite loop: accept new clients forever
    while (1) {
        printf("[*] Waiting for an incoming client connection...\n");

        addr_size = sizeof(client_addr);
        client_fd = accept(server_fd, (struct sockaddr*)&client_addr, &addr_size);
        if (client_fd < 0) {
            perror("[-] Accept failed");
            continue; // Keep server alive even if a single accept fails
        }

        printf("[+] Connected established with %s:%d\n",
               inet_ntoa(client_addr.sin_addr), ntohs(client_addr.sin_port));
               
        // Give this connection to a child thread
        pthread_t tid;
        pthread_create (&tid, NULL, handle_client, (void *) client_fd);
    }

    // Unreachable code, but good practice
    close(server_fd);
    return 0;
}
