#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <pthread.h>
#include "port_utils.h"

#define BUFFER_SIZE 4096
#define MAX_CLIENT_NUM 20

/*--------- MIN REQUIREMENTS -----------*/

// Struct for clients connecting to server
typedef struct {
    char username[20];
    int status; // track if active or not
    int fd; // to send private msg 
} Client;

Client clientList[MAX_CLIENT_NUM];


// send message to destination
void sendMsg (int fd_dest, const char *message)
{
    int msgLen = strlen (message);
    int totalSent = 0;

    while (totalSent < msgLen)
    {
        int n = write (fd_dest, message + totalSent, msgLen - totalSent);
        
        if (n <= 0)
            break;

        totalSent += n;
    }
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
            int slot = find_empty_slot ();

            if (client_index != -1 || !is_valid_username (name) || find_username (name) != -1 || slot == -1)
            {
                sendMsg (client_fd, "BADNAME\r\n");
            }
            else
            {
                clientList[slot].fd = client_fd;
                strncpy(clientList[slot].username, name, 19);
                clientList[slot].username[19] = '\0';
                clientList[slot].status = 1;
                client_index = slot;

                sendMsg (client_fd, "OK\r\n");
                snprintf (to_client_buf, sizeof (to_client_buf), "JOIN %s\r\n", clientList[client_index].username);
                broadcast (to_client_buf, -1);
            }
        }

        // -------- MSG msgtxt --------
        // Sever sends ok, then forwards msg to other chatters w/ sender's name
        else if (strncmp (buffer, "MSG ", 4) == 0)
        {
            if (client_index != -1)
            {
                sendMsg (client_fd, "OK\r\n");
                snprintf (to_client_buf, sizeof (to_client_buf), "MSG %s %s\r\n",
                         clientList[client_index].username, buffer + 4);
                broadcast (to_client_buf, client_fd);
            }
        }

        // -------- WHO -------
        // GROUP list of usrnames of ppl already in group
        else if (strcmp (buffer, "WHO") == 0)
        {
            strcpy (to_client_buf, "GROUP");
            for (int i = 0; i < MAX_CLIENT_NUM; i++)
            {
                if (clientList[i].status)
                {
                    strcat (to_client_buf, " ");
                    strcat (to_client_buf, clientList[i].username);
                }
            }
            strcat (to_client_buf, "\r\n");
            sendMsg (client_fd, to_client_buf);
        }

        // ------ LEAVE -------
        // server sends ok and broadcast to others that this usr left
        else if ( strcmp (buffer, "LEAVE") == 0)
        {
            sendMsg (client_fd, "OK\r\n");
            break; // Exit loop to run cleanup below
        }
    }

    // Cleanup, run on LEAVE and unexpected disconnects
    if (client_index != -1)
    {
        clientList[client_index].status = 0;
        snprintf (to_client_buf, sizeof (to_client_buf), "LEAVE %s\r\n", clientList[client_index].username);
        broadcast (to_client_buf, client_fd);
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
