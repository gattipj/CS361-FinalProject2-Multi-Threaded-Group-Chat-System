#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <arpa/inet.h>
#include "port_utils.h"
#include <pthread.h>
#include <errno.h>
#include <time.h>
#include "hash.h"

// stu.cs.jmu.edu IP address
#define SERVER_IP "134.126.141.221"
#define BUFFER_SIZE 4096
#define HEARTBEAT_INTERVAL 59  // Under 60 second limit
#define LEAVE_TIMEOUT 3 // seconds to wait for the server to answer LEAVE and close

// nc -lvC 12345
/*------- STRUCTURES / ENUMS / and LOCKS ---------*/

pthread_mutex_t sendmsg_lock = PTHREAD_MUTEX_INITIALIZER;
pthread_mutex_t heartbeat_lock = PTHREAD_MUTEX_INITIALIZER;
pthread_cond_t heartbeat_cond = PTHREAD_COND_INITIALIZER;
int keep_running = 1; // flag that will stop the heartbeat thread if it is set to 0


/*------------ HELPER FUNCS ------------*/

void
usage (void)
{
    printf ("Usage: Type in a message at any time and press enter to send it to everyone.\n");
    printf (" Commands: Type '/' and then the command, all caps, no spaces.\n");
    printf (" If the command has some parameters, separate them with spaces and type them all lowercase.\n");
    printf (" Options are:\n");
    printf ("  LEAVE - Leaves the chat room and closes the socket.\n");
    printf ("  WHO - Server gives you the names of the people in the chat.\n");
    printf(" WHISPER <usrname> <msgtxt> - The server sends this message privately to a specific user designated by 'usrname'.\n");
    printf("  HEARTBEAT - for debug purposes only. Manually send the heartbeat command to the server.\n");
    printf(" ART <filename> - Server verifies the art specified and sends it to the other chatters.\n");
}

// Send message to the server byte by byte
int send_msg(int fd, const char *msg, const char *command)
{
    size_t cmdLen = strlen (command);
    size_t msgLen = strlen (msg);
    size_t totalLen = cmdLen + msgLen + 2;
    size_t totalSent = 0;

    char *fullmsg = malloc(totalLen);
    if (fullmsg == NULL) {
        return -1;
    }

    memcpy(fullmsg, command, cmdLen);
    memcpy(fullmsg + cmdLen, msg, msgLen);
    fullmsg[cmdLen + msgLen] = '\r';
    fullmsg[cmdLen + msgLen + 1] = '\n';

    pthread_mutex_lock(&sendmsg_lock);
    while (totalSent < totalLen)
    {
        ssize_t n = send (fd, fullmsg + totalSent, totalLen - totalSent, MSG_NOSIGNAL);
        if (n <= 0) {
            pthread_mutex_unlock(&sendmsg_lock);
            free(fullmsg);
            return -1;
        }
        totalSent += (size_t)n;
    }
    pthread_mutex_unlock(&sendmsg_lock);
    free(fullmsg);
    return 0;
}

// Read message byte by byte from the server
int receive_message(int fd, char *buf, size_t len) {
    size_t total = 0;
    int truncated = 0;
    char prev = 0;
    char c;

    if (len < 2) {
        return -1;
    }

    while (1) {
        ssize_t n = read(fd, &c, 1);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) {
            buf[0] = '\0';
            return 0;
        }
       if (prev == '\r' && c == '\n') {
            if (!truncated) {
                total--;
            }
            buf[total] = '\0';
            return (int)total + 2;
        }
 
        if (total < len - 1) {
            buf[total++] = c;
        } else {
            truncated = 1;
        }
        prev = c;
    }
}

// Register a new client (username and password) to the server
int register_client(int fd) {
    char username[64];
    char secret[64];
    char payload[BUFFER_SIZE];
    char buffer[BUFFER_SIZE];

    printf("Enter a username to register to the server (no spaces, under 20 characters): ");
    fflush(stdout);
    if (fgets(username, sizeof(username), stdin) == NULL) {
        return -1;
    }
    if (strchr(username, '\n') == NULL) {
        int ch;
        while ((ch = getchar()) != '\n' && ch != EOF);
    }
    username[strcspn(username, "\r\n")] = '\0';

    if (strlen(username) == 0 || strchr(username, ' ') != NULL) {
        printf("[-] Username cannot be empty or contain spaces.\n");
        return 1;
    }

    printf("Enter a SECRET password (no spaces): ");
    fflush(stdout);
    if (fgets(secret, sizeof(secret), stdin) == NULL) {
        return -1;
    }
    if (strchr(secret, '\n') == NULL) {
        int ch;
        while ((ch = getchar()) != '\n' && ch != EOF);
    }
    secret[strcspn(secret, "\r\n")] = '\0';

    if (strlen(secret) == 0 || strchr(secret, ' ') != NULL) {
        printf("[-] Secret cannot be empty or contain spaces.\n");
        return 1;
    }

    snprintf(payload, sizeof(payload), "%s %s", username, secret);

    printf("[<-] Sending: REGISTER %s <secret>\n", username);
    if (send_msg(fd, payload, "REGISTER ") < 0) {
        perror("[-] Failed to send message to the server.");
        return -1;
    }

    int n = receive_message(fd, buffer, sizeof(buffer));
    if (n <= 0) {
        if (n < 0) {
            perror("[-] Failed to receive the message.");
        } else {
            printf("[*] Server closed the connection.\n");
        }
        return -1;
    }

    printf("[->] Received from server: %s\n", buffer);

    if (strcmp(buffer, "OK") == 0) {
        printf("[+] Registered '%s' successfully! You can now join the chat.\n", username);
        return 0;
    } else if (strcmp(buffer, "BADNAME") == 0) {
        printf("[-] Username '%s' is already registered or invalid. Try again.\n", username);
        return 1;
    } else {
        printf("[-] Unexpected response from server: %s\n", buffer);
        return 1;
    }
}

// Inactivity (HEARTBEAT) helper function to keep client in the server
void *heartbeat_monitor(void *arg) {
    int client_fd = *(int *) arg;
    struct timespec deadline;

    pthread_mutex_lock(&heartbeat_lock);
    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_sec += HEARTBEAT_INTERVAL;
    while(keep_running) {
        int restart_condition = pthread_cond_timedwait(&heartbeat_cond, &heartbeat_lock, &deadline);
        if (!keep_running) {
            break;
        }
        if (restart_condition == ETIMEDOUT) {
            if (send_msg(client_fd, "", "HEARTBEAT") < 0) {
                return NULL;
            }
            clock_gettime(CLOCK_REALTIME, &deadline);
            deadline.tv_sec += HEARTBEAT_INTERVAL;
            printf("[+] Sent heartbeat to server.\n");
        }
    }
    pthread_mutex_unlock(&heartbeat_lock);
    pthread_exit(NULL);
}

void stop_heartbeat(void) {
    pthread_mutex_lock(&heartbeat_lock);
    keep_running = 0;
    pthread_cond_signal(&heartbeat_cond);
    pthread_mutex_unlock(&heartbeat_lock);
}

// Listens for messages from the server
void *listener(void *arg) {
    int client_fd = *(int *)arg;
    char listbuf[BUFFER_SIZE];

    // Main loop to constantly listen for message from the server
    while (1) {
        int msgLen = receive_message(client_fd, listbuf, sizeof(listbuf));
        if (msgLen <= 0) {
            if (msgLen < 0) {
                perror("[-] Failed to receive the message from the server.");
            } else {
                printf("[*] Server closed the connection.\n");
            }
            fflush(stdout);
            pthread_mutex_lock(&heartbeat_lock);
            int unexpected = keep_running;
            pthread_mutex_unlock(&heartbeat_lock);
            if (unexpected) {
                exit(1);
            }
            break;
        }
        if (strncmp(listbuf, "GROUP ", 6) == 0) {
            printf("[*] Users in chat: %s\n", listbuf + 6);
        } else if (strcmp(listbuf, "GROUP") == 0) {
            printf("[*] Users in chat: (none)\n");
        } else if (strncmp(listbuf, "PRIVATE ", 8) == 0) {
            char *sender = listbuf + 8;
            char *space = strchr(sender, ' ');
            if (space != NULL) {
                *space = '\0';
                printf("[%s whispered to you]: %s\n", sender, space + 1);
            } else {
                printf("[->] Received from server: %s\n", listbuf);
            }
        } else if (strncmp (listbuf, "ART ", 4) == 0) {
            char *p = listbuf + 4;
            char *space1 = strchr(p, ' ');
            if (space1 != NULL) {
                *space1 = '\0';
                char *sender = p;

                char *after_rows = NULL;
                char *after_cols = NULL;
                long rows = strtol(space1 + 1, &after_rows, 10);
                long cols = 0;
                
                if (after_rows != NULL && *after_rows == ' ') {
                    cols = strtol(after_rows + 1, &after_cols, 10);
                }

                if (rows > 0 && cols > 0 && after_cols && *after_cols == ' ') {
                    char *art_bytes = after_cols + 1;
                    printf("[%s sent ASCII art]\n", sender);
                    for (long r = 0; r < rows; r++) {
                        printf("%.*s\n", (int)cols, art_bytes + (r * cols));
                    }
                } else {
                    printf("[->] Received from server: %s\n", listbuf);
                }
            }
        } else {
            printf("[->] Received from server: %s\n", listbuf);
        }
        fflush(stdout);
    }
    pthread_exit(NULL);
}

// Reads ASCII-art file to send
void send_art(int fd, const char *filename) {
    if (filename == NULL || strlen (filename) == 0 || 
        strchr (filename, '/') != NULL || strstr (filename,"..") != NULL)
        {
            printf("[-] Invalid filename.\n");
            return;
        }
    
    char filepath[256];
    snprintf (filepath, sizeof (filepath), "ASCII-art/%s", filename);

    FILE *fp = fopen (filepath, "r");
    if (fp == NULL) 
    {
        printf ("[-] Could not open %s\n", filepath);
        return;
    }

    // read file and count rows and col
    char max_rc[40][102];
    char linebuf[256];
    int row_count = 0;
    int col_count = 0;

    while (fgets (linebuf, sizeof (linebuf), fp) != NULL)
    {
        // ignore trailing \r and each line
        linebuf[strcspn(linebuf, "\r\n")] = '\0';
        size_t len = strlen (linebuf);
        
        // reject if past row/col limit
        if (row_count >= 40 || len > 100)
        {
            printf ("[-] Art exceeds the row/column limit.\n");
            fclose (fp);
            return;
        }

        // reject if byte outside of 0x20-0x7E
        for (size_t i = 0; i < len; i++)
        {
            unsigned char c = (unsigned char) linebuf[i];
            if (c < 0x20 || c > 0x7E)
            {
                printf ("[-] Art contains characters outside 0x20-0x7E limit.\n");
                fclose (fp);
                return;
            }
        }

        //copy into [][]
        strcpy (max_rc[row_count], linebuf);
        if ((int) len > col_count)
            col_count = (int) len;
        row_count++;
    }

    fclose (fp);
    
    if (row_count == 0 || col_count == 0)
    {
        printf ("[-] File is empty.\n");
        return;
    }

    // pad every line on the right with cols chars
    // send protocol msg: ART rows cols - rows x cols raw art bytes- repeated
    char payload[BUFFER_SIZE];
    int header_len = snprintf (payload, sizeof (payload), "%d %d ", row_count, col_count);
    char *p = payload + header_len;

    for (int i = 0; i < row_count; i++)
    {
        size_t len = strlen (max_rc[i]);
        memcpy (p, max_rc[i], len);

        if ((int) len < col_count)
            memset (p + len, ' ', col_count - len);

        p += col_count;
    }
    *p = '\0';
    
    if (send_msg (fd, payload, "ART ") < 0)
        perror ("[-] Write failed. Could not send ART to server.\n");
}

// Helper for handling commands
int command_handler(int fd, char* token) {
    if (strcmp(token, "LEAVE") == 0) {
        stop_heartbeat();
        if (send_msg(fd, "", "LEAVE") < 0) {
            perror("[-] Write failed, could not send LEAVE to server");
            return 1;
        }
        printf("[*] Leaving chat...\n");
        return 1;
    }
    else if (strcmp(token, "WHISPER") == 0) {
        char *target = strtok(NULL, " ");
        char *msg = strtok(NULL, "");
        // Skip any extra spaces between username and message
        if (msg != NULL) {
            while (*msg == ' ') {
                msg++;
            }
        }
        if (target == NULL || msg == NULL || *msg == '\0') {
            usage();
            return 0;
        }
        char payload[BUFFER_SIZE];
        snprintf(payload, sizeof(payload), "%s %s", target, msg);
        if (send_msg(fd, payload, "WHISPER ") < 0) {
            perror("[-] Write failed, could not send WHISPER to server");
        }
    }
    else if (strcmp(token, "ART") == 0) {
        char *filename = strtok (NULL, " ");
        if (filename == NULL) {
            usage();
            return 0;
        }
        send_art (fd, filename);
    }
    else if (strcmp(token, "WHO") == 0) {
        if (send_msg(fd, "", "WHO") < 0) {
            perror("[-] Could not send WHO to the server.\n");
        }
    }
    else if (strcmp(token, "HEARTBEAT") == 0) {
        if (send_msg(fd, "", "HEARTBEAT") < 0) {
            perror("[-] Could not send HEARTBEAT to the server");
        }
    }
    else {
        printf("[-] Unknown command: /%s\n", token);
        usage();
    }
    return 0;
}

/*------------ MAIN FUNC ------------*/

int main(int argc, char *argv[]) {
    int client_fd;
    struct sockaddr_in server_addr;
    char buffer[BUFFER_SIZE];
    memset(buffer, 0, BUFFER_SIZE);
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
    client_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (client_fd < 0) {
        perror("[-] Socket creation failed");
        exit(1);
    }
    // Fill out the sockaddr struct
    memset(&server_addr, 0, sizeof(server_addr));
    server_addr.sin_family = AF_INET;
    server_addr.sin_port = htons(port);

    // Fill the IP address field in the sockaddr struct
    if (inet_pton(AF_INET, SERVER_IP, &server_addr.sin_addr) <= 0) {
        perror("[-] Invalid address");
        close(client_fd);
        exit(1);
    }
    // Connect to the server
    printf("[*] Connecting to %s:%d...\n", SERVER_IP, port);
    if (connect(client_fd, (struct sockaddr*)&server_addr, sizeof(server_addr)) < 0) {
        perror("[-] Connection failed");
        close(client_fd);
        exit(1);
    }
    printf("[+] Connected successfully.\n");

    // Pre-chat menu: allow user to register before joining
    char choice[16];
    while (1) {
        printf("Choose an option: [1]Register OR [2]Join chat: ");
        fflush(stdout);

        if (fgets(choice, sizeof(choice), stdin) == NULL) {
            close(client_fd);
            return 0;
        }
        if (strchr(choice, '\n') == NULL) {
            int ch;
            while ((ch = getchar()) != '\n' && ch != EOF);
        }
        choice[strcspn(choice, "\r\n")] = '\0';

        if (strcmp(choice, "1") == 0) {
            int res = register_client(client_fd);
            if (res < 0) {
                close(client_fd);
                exit(1);
            }
            // If registration succeeded (res == 0), continue straight to JOIN;
            // if BADNAME (res == 1), loop back to the menu so they can retry.
            if (res == 0) {
                break;
            }
        } else if (strcmp(choice, "2") == 0) {
            break;
        } else {
            printf("[-] Invalid option. Enter 1 or 2 and nothing else.\n");
        }
    }

    // Loop until User enters Valid USERNAME (JOIN username)
    char username[64];
    while(1) {
        printf("Enter a username (no spaces, under 20 characters): ");
        fflush(stdout);

        if (fgets(username, sizeof(username), stdin) == NULL) {
            close(client_fd);
            return 1;
        }

        // Flush leftover stdin if user typed more than 63 characters
        if (strchr(username, '\n') == NULL) {
            int ch;
            while ((ch = getchar()) != '\n' && ch != EOF);
        }

        username[strcspn(username, "\r\n")] = '\0';

        // Re-prompt immediately if they just pressed Enter
        if (strlen(username) == 0) {
            printf("[-] Username cannot be empty. Try again.\n");
            continue;
        }

        // Send JOIN and the username to the socket
        printf("[<-] Sending: JOIN %s\n", username);
        if (send_msg(client_fd, username, "JOIN ") < 0) {
            perror("[-] Failed to send message to the server.");
            close(client_fd);
            exit(1);
        }
        fflush(stdout);

        // Read the response from the socket
        int n = receive_message(client_fd, buffer, sizeof(buffer));
        if (n <= 0) {
            if (n < 0) {
                perror("[-] Couldn't receive message from server.\n");
                close(client_fd);
                exit(1);
            } else {
                printf("[-] Server closed the connection.\n");
            }
            close(client_fd);
            exit(1);
        }
        printf("[->] Received from server: %s\n", buffer);

        if (strcmp(buffer, "OK") == 0) {
            printf("[+] Joined chat as '%s'.\n", username);
            break;
        } else if (strcmp(buffer, "BADNAME") == 0) {
            printf("[-] Username already taken, is invalid, or unregistered. Please try again.\n");
            continue;
        } else if (strncmp(buffer, "CHALLENGE ", 10) == 0) {
            char *challenge = buffer + 10;
            char secret[64];

            printf("Enter your SECRET password: ");
            fflush(stdout);
            if (fgets(secret, sizeof(secret), stdin) == NULL) {
                close(client_fd);
                return 1;
            }
            if (strchr(secret, '\n') == NULL) {
                int ch;
                while ((ch = getchar()) != '\n' && ch != EOF);
            }
            secret[strcspn(secret, "\r\n")] = '\0';

            // combine challenge + secret and hash
            char combined[BUFFER_SIZE];
            snprintf(combined, sizeof(combined), "%s%s", challenge, secret);

            char hash_hex[65];
            hash_string(combined, hash_hex);

            printf("[<-] Sending: RESPONSE %s\n", hash_hex);
            if (send_msg(client_fd, hash_hex, "RESPONSE ") < 0) {
                perror("[-] Failed to send message to the server.");
                close(client_fd);
                exit(1);
            }

            n = receive_message(client_fd, buffer, sizeof(buffer));
            if (n <= 0) {
                printf("[-] Authentication failed, server closed the connection.\n");
                close(client_fd);
                exit(1);
            }
            printf("[->] Received from server: %s\n", buffer);

            if (strcmp(buffer, "OK") == 0) {
                printf("[+] Authenticated and joined chat as '%s'.\n", username);
                break;
            } else {
                printf("[-] Authentication failed: %s\n", buffer);
                close(client_fd);
                exit(1);
            }
        } else {
            printf("[-] Unexpected response from server: %s\n", buffer);
        }
    }

    // Thread that sends a "heartbeat" to the server so the connection doesn't time out
    pthread_t child_heartbeat;
    int err = pthread_create(&child_heartbeat, NULL, heartbeat_monitor, &client_fd);
    if (err != 0) {
        fprintf(stderr, "[-] pthread_create for the heartbeat_monitor failed.");
        close(client_fd);
        exit(1);
    }

    // Thread used to receive messages from the server
    pthread_t child_receiver;
    err = pthread_create(&child_receiver, NULL, listener, &client_fd);
    if (err != 0) {
        fprintf(stderr, "[-] pthread_create for the message_receiver failed.");
        stop_heartbeat();
        pthread_join(child_heartbeat, NULL);
        close(client_fd);
        exit(1);
    }
    printf("[*] Listening for messages from server.\n");

    char msgtext[BUFFER_SIZE];
    memset(msgtext, 0, BUFFER_SIZE);
    // Main loop. read commands from stdin and send them with CRLF
    while (1) {
        if (fgets(msgtext, sizeof(msgtext), stdin) == NULL)
        {
            stop_heartbeat();
            send_msg(client_fd, "", "LEAVE");
            break;
        }
        // Strip trailing \n (or \r\n) from stdin
        msgtext[strcspn(msgtext, "\r\n")] = '\0';

        if (strlen(msgtext) == 0) {
            continue;
        }

        // If input starts with '/' then it is a command
        if (msgtext[0] == '/') {
            char *token = strtok(msgtext + 1, " ");
            if (token == NULL) {
                continue;
            }
            if (command_handler(client_fd, token) == 1) {
                break;
            }
            continue;
        }

        // Send a regular chat message
        if (send_msg(client_fd, msgtext, "MSG ") < 0) {
            perror("[-] Couldn't send message to the server.");
            break;
        }
    }

    // Wait for the receiver thread to print the server's final OK
    // and clean up
    stop_heartbeat();
    pthread_join(child_heartbeat, NULL);

    struct timespec limit;
    clock_gettime(CLOCK_REALTIME, &limit);
    limit.tv_sec += LEAVE_TIMEOUT;
    if (pthread_timedjoin_np(child_receiver, NULL, &limit) != 0) {
        shutdown(client_fd, SHUT_RDWR);
        pthread_join(child_receiver, NULL);
    }

    close(client_fd);
    printf("[*] Disconnected from the server successfully.\n");
    return 0;
}
