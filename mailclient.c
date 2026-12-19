#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <stdint.h>
#include <stdbool.h>

/* POSIX networking & system headers */
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <sys/time.h>
#include <sys/select.h>
#include <sys/stat.h>
#include "mailbox.h"
#include "LineReader.h"
#include "cli.h"
#define ACCEPT 220
#define ACCEPT_RESPONSE 250
#define SYNTAX_ERROR 501
#define RELAYING_NOT_SUPPORTED 550
#define NO_SUCH_USER 550
#define MESSAGE_ACCEPTED 250
#define BYE 221
#define MAX_ATTACH (16 * 1024 * 1024)
#define TOO_MANY_CLIENTS 421

// argv[1] - SERVER IP, argv[2] - SERVER PORT
//port is 2525



int main(int argc, char *argv[]){ 
    setbuf(stdout, NULL);
        if (argc != 3) {
        printf("Error Code in arguments.\n");
        return 1;
    }

    int sockfd;
    struct sockaddr_in servaddr;

    // socket create and verification
    sockfd = socket(AF_INET, SOCK_STREAM, 0);
    if (sockfd == -1) {
        printf("socket creation failed...\n");
        exit(0);
    }
    else
    printf("Socket successfully created..\n");
    memset(&servaddr,0, sizeof(servaddr));

    // assign IP, PORT
    servaddr.sin_family = AF_INET;
    servaddr.sin_addr.s_addr = inet_addr(argv[1]);
    servaddr.sin_port = htons(atoi(argv[2]));

    if (inet_pton(AF_INET, argv[1], &servaddr.sin_addr) <= 0) {
        perror("Invalid address");
    }

    // connect the client socket to server socket
    if (connect(sockfd, (struct sockaddr*)&servaddr, sizeof(servaddr))!= 0) {
        printf("connection with the server failed...\n");
        exit(0);
    }
    else{
        printf("connected to the server..\n");
    }
    char serverGreeting[BUF_SIZE];
    LineReader reader;
    reader.fd = sockfd;
    reader.len = 0;

    //receiving the greeting from the server.
    read_line(&reader,serverGreeting,sizeof(serverGreeting));
    int accept_code;
    char serverIP[BUF_SIZE];

    
    int n = sscanf(serverGreeting,"%d %s MiniMail ready",&accept_code,serverIP);

    //checking if the received messaged from the server has the proper accept message.

    if(accept_code == TOO_MANY_CLIENTS){
        printf("S: %s\n",serverGreeting);
        close(sockfd);
        exit(1);
    }
    if (n != 2 || accept_code != ACCEPT){
        write_all(sockfd, "ERR in greeting\n", 16);
        close(sockfd);
        exit(1);
    }
    printf("S: %s\n",serverGreeting);

    //sending a client "HELO greeting to the server."
    char clientGreeting[sizeof(serverIP) + 16];
    snprintf(clientGreeting,sizeof(clientGreeting),"HELO %s\n",argv[1]);
    write_all(sockfd,clientGreeting,strlen(clientGreeting));


    memset(&serverGreeting,0,sizeof(serverGreeting));
    //reading the server's response
    read_line(&reader,serverGreeting,sizeof(serverGreeting));
    int accept_response;
    int k = sscanf(serverGreeting,"%d",&accept_response);
    if (k != 1 || accept_response != ACCEPT_RESPONSE){
        write_all(sockfd, "ERR in greeting\n", 16);
        close(sockfd);
        exit(1);
    } else {
        printf("S: %s\n",serverGreeting);

        while (1){
            CliCommand c = cli_next_command();
             if (c == CLI_SEND){
                CliMessage climessage;
             if (cli_read_message(&climessage) < 0){
            char quitBuffer[CLI_LINE_MAX]; 
            write_all(sockfd,"QUIT\n",strlen("QUIT\n"));
            read_line(&reader,quitBuffer,sizeof(quitBuffer));
            printf("S: %s\n",quitBuffer);
            close(sockfd);
            exit(0);   
             }
                 

                char line[CLI_LINE_MAX + 32];
                char fromBuffer[CLI_LINE_MAX];
                int from_response = 0;
                snprintf(line, sizeof(line), "MAIL FROM:<%s>\n", climessage.from);
                write_all(sockfd, line, strlen(line));
                read_line(&reader,fromBuffer,sizeof(fromBuffer));
                sscanf(fromBuffer,"%d %s",&from_response,clientGreeting);
                printf("S: %s\n",fromBuffer);
                if (from_response != 250){
                    cli_free_message(&climessage);
                    continue;
                }
                
                char toBuffer[CLI_LINE_MAX];
                int to_response = 0;
                snprintf(line, sizeof(line), "RCPT TO:<%s>\n", climessage.to);
                write_all(sockfd, line, strlen(line));
                read_line(&reader,toBuffer,sizeof(toBuffer));
                sscanf(toBuffer,"%d %s",&to_response,clientGreeting);
                printf("S: %s\n",toBuffer);
                if (to_response != 250){
                    cli_free_message(&climessage);
                    continue;
                }

                /* Send DATA and wait for 354 */
                char dataBuffer[CLI_LINE_MAX];
                int data_response = 0;
                write_all(sockfd, "DATA\n", 5);
                read_line(&reader, dataBuffer, sizeof(dataBuffer));
                sscanf(dataBuffer, "%d", &data_response);
                printf("S: %s\n", dataBuffer);
                if (data_response != 354){
                    cli_free_message(&climessage);
                    continue;
                }

                /* Send Subject header + blank line + body + "." */
                int body_response = 0;
                char bodyBuffer[CLI_LINE_MAX];
snprintf(line, sizeof(line), "Subject: %.900s\n\n", climessage.subject);
                write_all(sockfd, line, strlen(line));

                size_t start = 0;
                for (size_t i = 0; i <= climessage.body_len; i++) {
                    if (i == climessage.body_len || climessage.body[i] == '\n') {
                        size_t line_len = i - start;
                        if (line_len > 0 || i < climessage.body_len) {
                            if (line_len > 0 && climessage.body[start] == '.') {
                                write_all(sockfd, ".", 1);
                            }
                            if (line_len > 0) {
                                write_all(sockfd, climessage.body + start, line_len);
                            }
                            write_all(sockfd, "\n", 1);
                        }
                        start = i + 1;
                    }
                }
                write_all(sockfd, ".\n", 2);

                read_line(&reader, bodyBuffer, sizeof(bodyBuffer));
                printf("S: %s\n", bodyBuffer);
                sscanf(bodyBuffer, "%d %s", &body_response, clientGreeting);
                if (body_response != 250){
                    cli_free_message(&climessage);
                    continue;
                }
                cli_free_message(&climessage);
                memset(&climessage, 0, sizeof(climessage));


                cli_read_attachments(&climessage);
                for (int i = 0; i < climessage.num_files; i++) {
                    int att_response = 0;
                    memset(line,0,sizeof(line));
                    snprintf(line, sizeof(line), "ATTACH %.900s %zu\n", climessage.files[i].name,climessage.files[i].size);
                    write_all(sockfd, line, strlen(line));
                    write_all(sockfd, climessage.files[i].data, climessage.files[i].size);
                    memset(line,0,sizeof(line));
                    read_line(&reader,line,sizeof(line));
                    printf("S: %s\n",line);
                    if (sscanf(line, "%d", &att_response) != 1 || att_response != 250) {
                    break;
                    }
                }
                cli_free_message(&climessage);
                continue;
            }
            else if (c == CLI_QUIT){
            char quitBuffer[CLI_LINE_MAX]; 
            write_all(sockfd,"QUIT\n",strlen("QUIT\n"));
            read_line(&reader,quitBuffer,sizeof(quitBuffer));
            printf("S: %s\n",quitBuffer);
            close(sockfd);
            exit(0);   
            }
else if (c == CLI_FETCH) {
    char userName[CLI_LINE_MAX];
    char idStr[CLI_LINE_MAX];
    char responseBuffer[CLI_LINE_MAX];
    char cmd[CLI_LINE_MAX + 16];
    int response = 0;

    if (cli_ask("User", userName, sizeof(userName)) < 0 ||
        cli_ask("Id", idStr, sizeof(idStr)) < 0) {
        continue;
    }

    /* 1. Select user first */
    snprintf(cmd, sizeof(cmd), "USER %.900s\n", userName);
    write_all(sockfd, cmd, strlen(cmd));

    if (read_line(&reader, responseBuffer, sizeof(responseBuffer)) <= 0) {
        close(sockfd);
        exit(1);
    }
    printf("S: %s\n", responseBuffer);
    if (sscanf(responseBuffer, "%d", &response) != 1 || response != 250) {
        continue;
    }

    /* 2. Send FETCH <id> */
    snprintf(cmd, sizeof(cmd), "FETCH %.900s\n", idStr);
    write_all(sockfd, cmd, strlen(cmd));

    if (read_line(&reader, responseBuffer, sizeof(responseBuffer)) <= 0) {
        close(sockfd);
        exit(1);
    }
    printf("S: %s\n", responseBuffer);
    if (sscanf(responseBuffer, "%d", &response) != 1 || response != 354) {
        continue;
    }

    /* 3. Read message body lines until "." */
    while (read_line(&reader, responseBuffer, sizeof(responseBuffer)) >= 0) {
        if (strcmp(responseBuffer, ".") == 0) {
            break;
        }
        const char *out = (responseBuffer[0] == '.') ? responseBuffer + 1 : responseBuffer;
        printf("S: %s\n", out);
    }

    /* 4. Read zero or more ATTACH blocks, followed by "250 End of message" */
    size_t bytes_r = 0;
    char attachName[CLI_LINE_MAX];
    while (read_line(&reader, responseBuffer, sizeof(responseBuffer)) >= 0) {
        if (sscanf(responseBuffer, "ATTACH %1023s %zu", attachName, &bytes_r) == 2) {
            printf("S: %s\n", responseBuffer);
            if (bytes_r > MAX_ATTACH){
            char discard[4096];
           size_t rem = bytes_r;
          while (rem > 0) {
           size_t chunk = rem < sizeof(discard) ? rem : sizeof(discard);
           read_exact(&reader, discard, chunk);
           rem -= chunk;
           }
         continue;
        }
            
            char *fileData = malloc(bytes_r > 0 ? bytes_r : 1);
            if (fileData != NULL) {
                if (read_exact(&reader, fileData, bytes_r) == 0) {
                    cli_save_attachment(attachName, fileData, bytes_r);
                }
                free(fileData);
            }
        } else {
            printf("S: %s\n", responseBuffer);
            break;
        }
    }
    continue;
}

else if (c == CLI_LIST) {
    char userName[CLI_LINE_MAX];
    char responseBuffer[CLI_LINE_MAX];
    char cmd[CLI_LINE_MAX + 16];
    int response = 0;

    if (cli_ask("User", userName, sizeof(userName)) < 0) continue;
    snprintf(cmd, sizeof(cmd), "USER %.900s\n", userName);
    write_all(sockfd, cmd, strlen(cmd));

    read_line(&reader, responseBuffer, sizeof(responseBuffer));
    printf("S: %s\n", responseBuffer);
    if (sscanf(responseBuffer, "%d", &response) != 1 || response != 250) {
        continue;
    }

    write_all(sockfd, "LIST\n", 5);
    read_line(&reader, responseBuffer, sizeof(responseBuffer));
    printf("S: %s\n", responseBuffer);
    if (sscanf(responseBuffer, "%d", &response) != 1 || response != 250) {
        continue;
    }

    while (read_line(&reader, responseBuffer, sizeof(responseBuffer)) >= 0) {
        if (strcmp(responseBuffer, ".") == 0) break;
        printf("S: %s\n", responseBuffer);
    }
}

            else {
            write_all(sockfd,"UNKNOWN\n",strlen("UNKNOWN\n"));
            close(sockfd);
            exit(0);  
            }
        }
}
}
