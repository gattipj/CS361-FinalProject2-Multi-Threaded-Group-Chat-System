#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <arpa/inet.h>
#include "port_utils.h"
#include <pthread.h>
#include <errno.h>
#include <time.h>

// stu.cs.jmu.edu IP address
#define SERVER_IP "134.126.141.221"
#define BUFFER_SIZE 1024
#define HEARTBEAT_INTERVAL 10  // Under 60 second limit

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
    printf(" ART <rows> <cols> <bytes> - Server verifies the art specefied and sends it to the other chatters.\n");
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

    memcpy(fullmsg, command, strlen(command));
    memcpy(fullmsg + cmdLen, msg, msgLen);
    fullmsg[cmdLen + msgLen] = '\r';
    fullmsg[cmdLen + msgLen + 1] = '\n';

    pthread_mutex_lock(&sendmsg_lock);
    while (totalSent < totalLen)
    {
        ssize_t n = write (fd, fullmsg + totalSent, totalLen - totalSent);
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

// Read lines from the server
int receive_message(int fd, char *buf, size_t len) {
    size_t total = 0;
    char c;
    while (total < len - 1) {
        ssize_t n = read(fd, &c, 1);
        if (n < 0) {
            return -1;
        }
        if (n == 0) {
            break;
        }
        buf[total++] = c;

        // Check for CRLF terminator
        if (total >= 2 && buf[total - 2] == '\r' && buf[total - 1] == '\n') {
            buf[total - 2] = '\0';
            return (int)total;
        }
    }
    buf[total] = '\0';
    return (int)total;
}

// Inactivity (HEARTBEAT) helper function to keep client in the server
void *heartbeat_monitor(void *arg) {
    int client_fd = *(int *) arg;

    pthread_mutex_lock(&heartbeat_lock);
    while(keep_running) {
        struct timespec ts;
        ts.tv_sec = time(NULL) + HEARTBEAT_INTERVAL;
        ts.tv_nsec = 0;

        int rc = pthread_cond_timedwait(&heartbeat_cond, &heartbeat_lock, &ts);
        if (!keep_running) {
            break;
        }
        if (rc == ETIMEDOUT) {
            pthread_mutex_unlock(&heartbeat_lock);
            if (send_msg(client_fd, "", "HEARTBEAT") < 0) {
                return NULL;
            }
            pthread_mutex_lock(&heartbeat_lock);
        }
    }
    pthread_mutex_unlock(&heartbeat_lock);
    return NULL;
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
                perror("[-] Failed to read the message.");
            } else {
                printf("[*] Server closed the connection.\n");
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
                printf("[Private from %s]: %s\n", sender, space + 1);
            } else {
                printf("[->] Received from server: %s\n", listbuf);
            }
        } else {
            printf("[->] Received from server: %s\n", listbuf);
        }
        fflush(stdout);
    }
    pthread_exit(NULL);
}

// Helper for handling commands
int command_handler(int fd, char* token) {
    if (strcmp(token, "LEAVE") == 0) {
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
        
    }
    else if (strcmp(token, "WHO") == 0) {
        if (send_msg(fd, "", "WHO") < 0) {
            perror("[-] Could not send WHO command to the server.\n");
        }
    }
    else if (strcmp(token, "HEARTBEAT") == 0) {
        if (send_msg(fd, "", "HEARTBEAT") < 0) {
            perror("[-] Could not send HEARTBEAT command to the server");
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

    // Loop until User enters Valid USERNAME (JOIN username)
    char username[64];
    while(1) {
        printf("Enter a username (no spaces, under 20 characters): ");
        fflush(stdout);

        if (fgets(username, sizeof(username), stdin) == NULL) {
            // this is if user hid CTRL + D (EOF)
            close(client_fd);
            return -1;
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

        // Write message to the socket
        printf("[<-] Sending: JOIN %s\n", username);
        if (send_msg(client_fd, username, "JOIN ") < 0) {
            perror("[-] Write failed");
            close(client_fd);
            exit(1);
        }
        fflush(stdout);

        // Read the response from the socket
        int n = receive_message(client_fd, buffer, sizeof(buffer));
        if (n <= 0) {
            if (n < 0) {
                perror("[-] Couldn't receive message from server. Try again.\n");
                continue;
            } else {
                perror("[-] Server closed the connection.\n");
                close(client_fd);
                exit(1);
            }
        }
        printf("[->] Received from server: %s\n", buffer);

        buffer[strcspn(buffer, "\r\n")] = '\0';

        if (strcmp(buffer, "OK") == 0) {
            printf("[+] Joined chat as '%s'.\n", username);
            break;
        } else if (strcmp(buffer, "BADNAME") == 0) {
            printf("[-] Username already taken or invalid. Please try again.\n");
        } else {
            printf("[-] Unexpected response from server: %s\n", buffer);
        }
    }

    // Thread that sends a "heartbeat" to the server so the connection doesn't time out
    pthread_t child_heartbeat;
    if (pthread_create(&child_heartbeat, NULL, heartbeat_monitor, &client_fd) != 0) {
        perror("[-] pthread_create for the heartbeat_monitor failed.");
        close(client_fd);
        exit(1);
    }

    // Thread used to receive messages from the server
    pthread_t child_receiver;
    if (pthread_create(&child_receiver, NULL, listener, &client_fd) != 0) {
        perror("[-] pthread_create for the message_receiver failed.");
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
            perror("[-] Couldn't send message to the server");
            break;
        }
    }

    // Wait for the receiver thread to print the server's final OK
    // and clean up
    pthread_mutex_lock(&heartbeat_lock);
    keep_running = 0;
    pthread_cond_signal(&heartbeat_cond);
    pthread_mutex_unlock(&heartbeat_lock);

    pthread_join(child_heartbeat, NULL);
    pthread_join(child_receiver, NULL);
    close(client_fd);
    printf("[*] Disconnected from ther server successfully.\n");
    return 0;

    // Write message to the socket
    // printf("[<-] Sending: %s", message);
    // if (write(client_fd, message, strlen(message)) < 0) {
    //     perror("[-] Write failed");
    //     close(client_fd);
    //     exit(1);
    // }

    // // Read the response from the socket
    // memset(buffer, 0, BUFFER_SIZE);
    // int n = read(client_fd, buffer, BUFFER_SIZE - 1);
    // if (n > 0) {
    //     printf("[->] Received from server: %s", buffer);
    // }

    // close(client_fd);
    // return 0;
}
