/* POSIX networking & system headers */
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <sys/time.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <stdio.h>    
#include <stdlib.h> 
#include <string.h>  
#include <unistd.h>   
#include <stdbool.h>  
#include <stdint.h>
#include <signal.h>
#include <limits.h>
#include "LineReader.h"
#include "mailbox.h"
#include "outqueue.h"
#include <errno.h>
#include <pthread.h>
#define MAX_ATTACH (16 * 1024 * 1024)
#define PORT 5000
#define BUFFER_SIZE 1024
#define CHUNK_SIZE 1024
#define ACCEPT 220
#define ACCEPT_RESPONSE 250
#define SENDER_RECEIVER 256
#define SYNTAX_ERROR 501
#define BAD_SEQUENCE 503
#define RELAYING_NOT_SUPPORTED 550
#define NO_SUCH_USER 550
#define MESSAGE_ACCEPTED 250
#define BYE 221
#define START_MAIL 354
#define TRANSACTION_FAILED 554
#define UNKNOWN_COMMAND 500
#define MAX_LIST 100
#define MAX_CLIENTS 32
#define TOO_MANY_CLIENTS 421
#define MAX_ATTEMPTS 5
#define RETRY_DELAY 5
#define ATTACHMENT_TOO_BIG 552
//argv[1] - SERVER IP, argv[2] - SERVER PORT, argv[3] - SERVER DIRECTORY
//port is 2525

/* ---- one session per connection ---------------------------------------- */

/* What the connection is reading now. */
typedef enum {
    MODE_COMMAND,    /* the next line is a command                      */
    MODE_BODY,       /* after "354": body lines, until a line "."       */
    MODE_ATTACH      /* after "ATTACH name size": exactly size raw bytes */
} Mode;

typedef struct {
char *data; /* the bytes: malloc'd, NULL while empty */
size_t len; /* bytes in use */
size_t cap; /* bytes allocated */
} Buffer;

typedef struct {
    LineReader in;                        /* in.fd == -1: a free slot       */
    Mode   mode;
    /* the conversation: the local variables of week 9's handle_client() */
    char   sender[MAILBOX_MAX_NAME];
    char   rcpt[MAILBOX_MAX_NAME];        /* local part only                */
    char   user[MAILBOX_MAX_NAME];        /* selected by USER               */
    char   last_rcpt[MAILBOX_MAX_NAME];   /* the message ATTACH blocks go to */
    int    last_id;                       /* -1: no message to attach to    */
    /* MODE_BODY */
    Buffer body;
    /* MODE_ATTACH */
    char   att_name[MAILBOX_MAX_NAME];
    size_t att_size;                      /* bytes announced                */
    size_t att_got;                       /* bytes received so far          */
    char  *att_data;                      /* NULL: too big, drop the bytes  */
    bool is_relay;
    char target_ip[SENDER_RECEIVER + 64];
    MailAttachment relay_atts[16];
    int num_relay_atts;
    bool relay_pending;
    int att_reject_code;
} ClientSession;




static ClientSession sessions[MAX_CLIENTS];

int append2(Buffer *b, const char *bytes, size_t n) {
if (b->len + n > b->cap) { /* not enough room */
size_t cap = (b->cap == 0) ? 1024 : b->cap;
while (b->len + n > cap) cap *= 2; /* double until it fits */
char *bigger = realloc(b->data, cap);
if (bigger == NULL) return -1; /* b->data is still valid */
b->data = bigger;
b->cap = cap;
}
memcpy(b->data + b->len, bytes, n);
b->len += n;
return 0;
}

void session_open(int listen_fd, char* server_ip, ClientSession sessions[]) {
int fd = accept(listen_fd, NULL, NULL); /* does not wait */
if (fd < 0){
  return;
} 
ClientSession *s = NULL;
char replyBuffer[SENDER_RECEIVER];
for (int i = 0; i < MAX_CLIENTS && s == NULL; i++){
   if (sessions[i].in.fd == -1){
    s = &sessions[i];  /* a free slot */
   } 
}

   if (s == NULL) { /* none: the server is full */
   snprintf(replyBuffer, sizeof(replyBuffer), "%d Too many clients\n", TOO_MANY_CLIENTS);
   write_all(fd, replyBuffer, strlen(replyBuffer));
   close(fd);
   return;
}

memset(s, 0, sizeof(*s));
s->in.fd = fd; s->mode = MODE_COMMAND; s->last_id = -1;
snprintf(replyBuffer, sizeof(replyBuffer), "%d %s MiniMail ready\n", ACCEPT,server_ip);
write_all(fd, replyBuffer, strlen(replyBuffer));
}

void flush_relay(ClientSession *s){
    OutgoingJob *job = new_job(s->target_ip, s->sender, s->rcpt, 
    s->body.data, s->body.len, s->relay_atts, s->num_relay_atts);
    if (job != NULL){
        enqueue(job);
    }
    free(s->body.data);
    s->body = (Buffer){NULL, 0, 0};
    for (int i = 0; i < s->num_relay_atts; i++){
        free(s->relay_atts[i].data);
    }
    s->num_relay_atts = 0;
    s->relay_pending = 0;
    s->is_relay = 0;
    s->sender[0] = '\0';
    s->rcpt[0] = '\0';
    s->target_ip[0] = '\0';
}

void session_close(ClientSession *s) {
if (s->relay_pending){
        flush_relay(s);
}
close(s->in.fd);
free(s->body.data); 
free(s->att_data); /* free(NULL): nothing */
memset(s, 0, sizeof(*s));
s->in.fd = -1; /* the slot is free */
}

/* Returns 0 if the job was delivered cleanly, or -1 on any connection/protocol error. */
static int relay_attempt(OutgoingJob *job, const char *server_ip) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        return -1;
    }

    /* Set a receive timeout so a stalled remote server won't block forever */
    struct timeval tv;
    tv.tv_sec = 5;
    tv.tv_usec = 0;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    struct sockaddr_in dest;
    memset(&dest, 0, sizeof(dest));
    dest.sin_family = AF_INET;
    dest.sin_port = htons(2525);
    if (inet_pton(AF_INET, job->target_ip, &dest.sin_addr) <= 0) {
        close(fd);
        return -1;
    }

    if (connect(fd, (struct sockaddr *)&dest, sizeof(dest)) < 0) {
        close(fd);
        return -1;
    }

    LineReader reader;
    memset(&reader, 0, sizeof(reader));
    reader.fd = fd;

    char resp[BUF_SIZE];
    char line[BUF_SIZE];
    int code = 0;

    /* 1. Read 220 greeting */
    if (read_line(&reader, resp, sizeof(resp)) <= 0 ||
        sscanf(resp, "%d", &code) != 1 || code != 220) {
        close(fd);
        return -1;
    }

    /* 2. Send HELO <target_ip> and expect 250 */
    snprintf(line, sizeof(line), "HELO %s\n", server_ip);
    if (write_all(fd, line, strlen(line)) < 0 ||
        read_line(&reader, resp, sizeof(resp)) <= 0 ||
        sscanf(resp, "%d", &code) != 1 || code != 250) {
        close(fd);
        return -1;
    }

    /* 3. Send MAIL FROM: <sender> and expect 250 */
    snprintf(line, sizeof(line), "MAIL FROM:<%s>\n", job->sender);
    if (write_all(fd, line, strlen(line)) < 0 ||
        read_line(&reader, resp, sizeof(resp)) <= 0 ||
        sscanf(resp, "%d", &code) != 1 || code != 250) {
        close(fd);
        return -1;
    }

    /* 4. Send RCPT TO: <recipient> and expect 250 */
    snprintf(line, sizeof(line), "RCPT TO:<%s>\n", job->recipient);
    if (write_all(fd, line, strlen(line)) < 0 ||
        read_line(&reader, resp, sizeof(resp)) <= 0 ||
        sscanf(resp, "%d", &code) != 1 || code != 250) {
        close(fd);
        return -1;
    }

    /* 5. Send DATA and expect 354 */
    if (write_all(fd, "DATA\n", 5) < 0 ||
        read_line(&reader, resp, sizeof(resp)) <= 0 ||
        sscanf(resp, "%d", &code) != 1 || code != 354) {
        close(fd);
        return -1;
    }

    /* 6. Send body line by line (with dot-stuffing), then "." and expect 250 */
    size_t start = 0;
    for (size_t i = 0; i <= job->body_len; i++) {
        if (i == job->body_len || job->body[i] == '\n') {
            size_t line_len = i - start;
            if (line_len > 0 || i < job->body_len) {
                if (line_len > 0 && job->body[start] == '.') {
                    if (write_all(fd, ".", 1) < 0) { close(fd); return -1; }
                }
                if (line_len > 0) {
                    if (write_all(fd, job->body + start, line_len) < 0) { close(fd); return -1; }
                }
                if (write_all(fd, "\n", 1) < 0) { close(fd); return -1; }
            }
            start = i + 1;
        }
    }
    if (write_all(fd, ".\n", 2) < 0 ||
        read_line(&reader, resp, sizeof(resp)) <= 0 ||
        sscanf(resp, "%d", &code) != 1 || code != 250) {
        close(fd);
        return -1;
    }

    /* 7. Send each attachment (ATTACH <name> <size>\n + raw bytes) and expect 250 */
    for (int i = 0; i < job->num_attachments; i++) {
        snprintf(line, sizeof(line), "ATTACH %s %zu\n",
                 job->attachments[i].name, job->attachments[i].size);
        if (write_all(fd, line, strlen(line)) < 0 ||
            (job->attachments[i].size > 0 &&
             write_all(fd, job->attachments[i].data, job->attachments[i].size) < 0) ||
            read_line(&reader, resp, sizeof(resp)) <= 0 ||
            sscanf(resp, "%d", &code) != 1 || code != 250) {
            close(fd);
            return -1;
        }
    }

    /* 8. Send QUIT, read 221, and close */
    write_all(fd, "QUIT\n", 5);
    read_line(&reader, resp, sizeof(resp));
    close(fd);

    fprintf(stderr, "[relay] job %d delivered to %s\n", job->id, job->recipient);
    return 0;
}

void *relay_thread(void *arg){
    const char *server_ip = (const char *)arg;
    OutgoingJob *job = dequeue();
    while (job != NULL){
    if (relay_attempt(job,server_ip) == 0){
        free_job(job);
    } else {
        job->attempts++;
        if (job->attempts >= MAX_ATTEMPTS){
           fprintf(stderr, "[relay] job gives up in  delivery of %d to %s\n", job->id, job->recipient);
           free_job(job);
        } else {
            fprintf(stderr, "[relay] job retries in delivery of %d to %s (attempt: %d)\n", job->id, job->recipient,job->attempts);
            job->not_before = time(NULL) + RETRY_DELAY;
            enqueue(job);
        }
    }
    job = dequeue(); 
    }
    return NULL;
}



void handle_hello(char* line, ClientSession *s){
        char domain[BUF_SIZE];
        char extra[BUF_SIZE];
        char greeting[BUF_SIZE];

        int args = sscanf(line, "HELO %s %s",domain,extra);

        if (args == 1){
        //sending the response.
        snprintf(greeting,sizeof(greeting),"%d Hello %.900s\n",ACCEPT_RESPONSE,domain);
        write_all(s->in.fd,greeting,strlen(greeting));
        } else {
        snprintf(greeting,sizeof(greeting),"%d Hello\n",SYNTAX_ERROR);
        write_all(s->in.fd,greeting,strlen(greeting));
        }
        printf("%s\n",line);
}

void start_attach(const char *line, ClientSession *s) {
    char reply[BUF_SIZE];
    char name[MAILBOX_MAX_NAME];
    size_t size = 0;

    if (sscanf(line, "ATTACH %255s %zu", name, &size) != 2) {
        snprintf(reply, sizeof(reply), "%d Syntax error\n", SYNTAX_ERROR);
        write_all(s->in.fd, reply, strlen(reply));
        return;
    }

    free(s->att_data);
    s->att_data = NULL;
    s->att_reject_code = 0;

    if ((s->last_id < 0 && !s->is_relay) || (!s->relay_pending && s->is_relay)) {
        /* Still enter MODE_ATTACH with att_data == NULL to drain `size` bytes */
        s->att_reject_code = BAD_SEQUENCE;
    } else if (size > MAX_ATTACH) {
        /* Still enter MODE_ATTACH with att_data == NULL to drain `size` bytes */
        s->att_reject_code = ATTACHMENT_TOO_BIG; /* 552 */
    } else {
        s->att_data = malloc(size > 0 ? size : 1);
        if (s->att_data == NULL) {
            s->att_reject_code = TRANSACTION_FAILED; /* 554 */
        }
    }

    snprintf(s->att_name, sizeof(s->att_name), "%s", name);
    s->att_size = size;
    s->att_got = 0;
    s->mode = MODE_ATTACH;
}

void analyzeMAILFROM(int connfd, const char *sender, ClientSession *s, char *serverIP){
        char senderIP[SENDER_RECEIVER];
        char senderBuffer[SENDER_RECEIVER];
        char from[MAILBOX_MAX_NAME]; 
       
        char trailingFrom;
        if (sscanf(sender, "MAIL FROM:<%255[^@>]@%255[^>@]>%c", from, senderIP, &trailingFrom) != 2){
            snprintf(senderBuffer, sizeof(senderBuffer), "%d Syntax error\n", SYNTAX_ERROR);
            write_all(connfd, senderBuffer, strlen(senderBuffer));
            return;
        }
        if (strcmp(senderIP,serverIP) == 0){
            if (mailbox_user_exists(from) == 0){
            snprintf(senderBuffer,sizeof(senderBuffer),"%d No such user\n",NO_SUCH_USER);
            write_all(connfd,senderBuffer,strlen(senderBuffer));
            return;
        }
        }
            snprintf(senderBuffer,sizeof(senderBuffer),"%d OK\n",ACCEPT_RESPONSE);
            snprintf(s->sender, sizeof(s->sender), "%.127s@%.127s", from, senderIP);
            write_all(connfd,senderBuffer,strlen(senderBuffer));
}
void analyzeRCPTTO(int connfd, const char *line, ClientSession *s, char *server_ip){
        char to[MAILBOX_MAX_NAME];
        char receiverIP[SENDER_RECEIVER];
        char receiverBuffer[SENDER_RECEIVER];
        char trailingTo;
        if (strlen(line) <= 0) {
            snprintf(receiverBuffer, sizeof(receiverBuffer), "%d Transaction failed\n", TRANSACTION_FAILED);
            write_all(connfd, receiverBuffer, strlen(receiverBuffer));
            return;
        }
        if (sscanf(line, "RCPT TO:<%255[^@>]@%255[^>@]>%c", to ,receiverIP,&trailingTo) != 2){
            snprintf(receiverBuffer, sizeof(receiverBuffer), "%d Syntax error\n", SYNTAX_ERROR);
            write_all(connfd, receiverBuffer, strlen(receiverBuffer));
            return;
        }
        if (strcmp(server_ip,receiverIP) != 0){
            s->is_relay = true;
            snprintf(s->target_ip, sizeof(s->target_ip), "%.255s", receiverIP);
            snprintf(s->rcpt, sizeof(s->rcpt), "%.127s@%.127s", to,receiverIP);

            snprintf(receiverBuffer,sizeof(receiverBuffer),"%d OK, will relay\n",ACCEPT_RESPONSE);
            write_all(connfd,receiverBuffer,strlen(receiverBuffer));
            return;
        } else {

        if (mailbox_user_exists(to) == 0){
          snprintf(receiverBuffer,sizeof(receiverBuffer),"%d No such user\n",NO_SUCH_USER);
          write_all(connfd,receiverBuffer,strlen(receiverBuffer));
          return;
        } else {
          s->is_relay = false;
          snprintf(receiverBuffer,sizeof(receiverBuffer),"%d OK\n",ACCEPT_RESPONSE);
          write_all(connfd,receiverBuffer,strlen(receiverBuffer));
          snprintf(s->rcpt, sizeof(s->rcpt), "%.255s", to);
        }
        }

}

void analyzeData(int connfd, ClientSession *s, char *line, int n){
     /* Expect "DATA" before sending 354 */

        /* after "354 ...": every line up to the one with only "." */
        int id = -1;
        char bodyBuffer[BUF_SIZE];
        if (strcmp(line, ".") != 0) {
            const char *src = (line[0] == '.') ? line + 1 : line;
            size_t src_len = (line[0] == '.') ? (size_t)n - 1 : (size_t)n;
            append2(&s->body, src, src_len);
            append2(&s->body, "\n", 1); 
        } else { /* the "." arrived: store the message */
        if (s->is_relay == true){
            s->relay_pending = true;
        } else {
            id = mailbox_store(s->rcpt,s->sender, s->body.data, s->body.len);
            if (id < 0){
                snprintf(bodyBuffer,sizeof(bodyBuffer),"%d Transaction failed\n",TRANSACTION_FAILED);
                write_all(connfd, bodyBuffer, strlen(bodyBuffer));
                free(s->body.data);
                s->body = (Buffer){NULL, 0, 0};
                s->mode = MODE_COMMAND;
                return;
            }
            snprintf(bodyBuffer,sizeof(bodyBuffer),"%d Message Accepted\n",ACCEPT_RESPONSE);
            write_all(connfd,bodyBuffer,strlen(bodyBuffer));   
            s->last_id = id;
            snprintf(s->last_rcpt, sizeof(s->last_rcpt), "%s", s->rcpt);
            s->mode = MODE_COMMAND;
            free(s->body.data);
            s->body = (Buffer){NULL, 0, 0};
            s->sender[0] = '\0'; s->rcpt[0] = '\0';
            return;

        }
            snprintf(bodyBuffer,sizeof(bodyBuffer),"%d Message Accepted\n",ACCEPT_RESPONSE);
            write_all(connfd,bodyBuffer,strlen(bodyBuffer));
            s->last_id = id;
            snprintf(s->last_rcpt, sizeof(s->last_rcpt), "%s", s->rcpt);
            s->mode = MODE_COMMAND;
        } 
      //  free(body.data); /* always, once (free(NULL) is fine) */ 
        return;
         
}
/* Returns 1 when the full attachment has been received (ready for next command),
 * or 0 if more bytes are still needed from select(). */
int handle_attach(ClientSession *s) {
    size_t need = s->att_size - s->att_got;
    size_t took = 0;

    if (s->att_data != NULL) {
        took = take_bytes(&s->in, s->att_data + s->att_got, need);
    } else {
        /* Drain into a temporary stack buffer so we never pass NULL to take_bytes */
        char discard[BUF_SIZE];
        size_t chunk = need < sizeof(discard) ? need : sizeof(discard);
        took = take_bytes(&s->in, discard, chunk);
    }
    s->att_got += took;

    /* Still missing bytes: wait for the next select() wakeup */
    if (s->att_got < s->att_size) {
        return 0;
    }

    char reply[BUF_SIZE];

    /* All bytes drained: check if this attachment was flagged for rejection */
    if (s->att_data == NULL) {
        if (s->att_reject_code == BAD_SEQUENCE) {
            snprintf(reply, sizeof(reply), "%d Bad sequence of commands\n", BAD_SEQUENCE);
        } else if (s->att_reject_code == ATTACHMENT_TOO_BIG) {
            snprintf(reply, sizeof(reply), "%d Attachment too big\n", ATTACHMENT_TOO_BIG);
        } else {
            snprintf(reply, sizeof(reply), "%d Transaction failed\n", TRANSACTION_FAILED);
        }
    } else if (s->is_relay == false) {
        if (mailbox_add_attachment(s->last_rcpt, s->last_id, s->att_name,
                                   s->att_data, s->att_size) < 0) {
            snprintf(reply, sizeof(reply), "%d Transaction failed\n", TRANSACTION_FAILED);
        } else {
            snprintf(reply, sizeof(reply), "%d Attachment stored\n", ACCEPT_RESPONSE);
        }
        free(s->att_data);
        s->att_data = NULL;
    } else {
        if (s->num_relay_atts >= 16) {
            free(s->att_data);
            snprintf(reply, sizeof(reply), "%d Transaction failed\n", TRANSACTION_FAILED);
        } else {
            MailAttachment *slot = &s->relay_atts[s->num_relay_atts];
            snprintf(slot->name, sizeof(slot->name), "%s", s->att_name);
            slot->data = s->att_data;
            slot->size = s->att_size;
            s->num_relay_atts++;
            snprintf(reply, sizeof(reply), "%d Attachment stored\n", ACCEPT_RESPONSE);
        }
        s->att_data = NULL;
    }

    write_all(s->in.fd, reply, strlen(reply));
    s->att_size = 0;
    s->att_got = 0;
    s->att_reject_code = 0;
    s->mode = MODE_COMMAND;
    return 1;
}

void handleFetch(ClientSession *s, int connfd, char *userName, char *line){
        int message_id; 
        char replyBuffer[BUF_SIZE];
        if(sscanf(line, "FETCH %d", &message_id) != 1){
        memset(replyBuffer,0,sizeof(replyBuffer));
        snprintf(replyBuffer, sizeof(replyBuffer), "%d Syntax error\n", SYNTAX_ERROR);
        write_all(connfd, replyBuffer, strlen(replyBuffer));
        s->last_id = -1;
        return;
        }

        if (s->user[0] == '\0'){
        memset(replyBuffer,0,sizeof(replyBuffer));
        snprintf(replyBuffer, sizeof(replyBuffer), "%d Bad sequence of commands\n", BAD_SEQUENCE);
        write_all(connfd, replyBuffer, strlen(replyBuffer));
        s->last_id = -1;
        return;

        }

        MailMessage message;
        if (mailbox_fetch(userName, message_id, &message) < 0) {
        snprintf(replyBuffer, sizeof(replyBuffer), "%d No such message\n",RELAYING_NOT_SUPPORTED);
        write_all(connfd, replyBuffer, strlen(replyBuffer));
        s->last_id = -1;
        return;
        }

       snprintf(replyBuffer, sizeof(replyBuffer), "%d Sending message\n", START_MAIL);
       write_all(connfd, replyBuffer, strlen(replyBuffer));

       size_t start = 0;
       for (size_t i = 0; i <= message.body_len; i++) {
           if (i == message.body_len || message.body[i] == '\n') {
               size_t line_len = i - start;
               if (line_len > 0 || i < message.body_len) {
                   if (line_len > 0 && message.body[start] == '.') {
                       write_all(connfd, ".", 1);
                   }
                   if (line_len > 0) {
                       write_all(connfd, message.body + start, line_len);
                   }
                   write_all(connfd, "\n", 1);
               }
               start = i + 1;
           }
       }
       write_all(connfd, ".\n", 2);

      if (message.num_attachments > 0) {
        for (int i = 0; i < message.num_attachments; i++) {
        snprintf(replyBuffer, sizeof(replyBuffer), "ATTACH %s %zu\n",
                 message.attachments[i].name, message.attachments[i].size);
        write_all(connfd, replyBuffer, strlen(replyBuffer));
        write_all(connfd, message.attachments[i].data, message.attachments[i].size);
        }
       }
       mailbox_free_message(&message);

       snprintf(replyBuffer, sizeof(replyBuffer), "%d End of message\n", ACCEPT_RESPONSE);
       write_all(connfd, replyBuffer, strlen(replyBuffer));
       s->last_id = -1;
        return;
}

void handleUser(int connfd, ClientSession *s, char *line) {
    char userName[MAILBOX_MAX_NAME];
    char replyBuffer[BUF_SIZE];

    if (sscanf(line, "USER %255s", userName) != 1) {
        snprintf(replyBuffer, sizeof(replyBuffer), "%d Syntax error\n", SYNTAX_ERROR);
        write_all(connfd, replyBuffer, strlen(replyBuffer));
        s->last_id = -1;
        return;
    }
    if (mailbox_user_exists(userName) == 0) {
        snprintf(replyBuffer, sizeof(replyBuffer), "%d No such user\n", NO_SUCH_USER);
        write_all(connfd, replyBuffer, strlen(replyBuffer));
        s->last_id = -1;
        return;
    }
    snprintf(s->user, sizeof(s->user), "%s", userName);
    s->last_id = -1;
    snprintf(replyBuffer, sizeof(replyBuffer), "%d User %s selected\n", ACCEPT_RESPONSE, userName);
    write_all(connfd, replyBuffer, strlen(replyBuffer));
}

void handleList(int connfd, ClientSession *s) {
    char replyBuffer[BUF_SIZE];
    s->last_id = -1;
    if (s->user[0] == '\0') {
        snprintf(replyBuffer, sizeof(replyBuffer), "%d Bad sequence of commands\n", BAD_SEQUENCE);
        write_all(connfd, replyBuffer, strlen(replyBuffer));
        return;
    }
    MailSummary summaries[MAX_LIST];
    int n = mailbox_list(s->user, summaries, MAX_LIST);
    if (n < 0) {
        snprintf(replyBuffer, sizeof(replyBuffer), "%d No such user\n", NO_SUCH_USER);
        write_all(connfd, replyBuffer, strlen(replyBuffer));
        return;
    }
    if (n == 1) {
        snprintf(replyBuffer, sizeof(replyBuffer), "%d 1 message\n", ACCEPT_RESPONSE);
    } else {
        snprintf(replyBuffer, sizeof(replyBuffer), "%d %d messages\n", ACCEPT_RESPONSE, n);
    }
    write_all(connfd, replyBuffer, strlen(replyBuffer));
    for (int i = 0; i < n; i++) {
        snprintf(replyBuffer, sizeof(replyBuffer), "%d %s %zu %s\n",
                 summaries[i].id, summaries[i].sender, summaries[i].size, summaries[i].subject);
        write_all(connfd, replyBuffer, strlen(replyBuffer));
    }
    write_all(connfd, ".\n", 2);
}




static int process(ClientSession *s,char *server_ip) { /* -1: close this session */
char line[BUF_SIZE];
for (;;) {
if (s->mode == MODE_ATTACH) {
    
    if (handle_attach(s) == 0){
        return 0;
    }
    continue;
/* take_bytes() up to att_size - att_got into att_data; */
/* still missing some? return 0: the rest comes later */
/* all in: mailbox_add_attachment(), 250 (or 503/552), */
/* free att_data, mode = MODE_COMMAND; continue */
}
int n = next_line(&s->in, line, sizeof(line));
if (n < 0) return 0; /* no complete line yet */
if (s->mode == MODE_BODY) {
    analyzeData(s->in.fd,s,line,n);
/* "." ? mailbox_store(), 250, mode = MODE_COMMAND */
/* else append() the line and "\n" to s->body */
continue;
}
if (s->mode == MODE_COMMAND){
    if(strncmp(line,"HELO",4) == 0){
        if (s->relay_pending){
            flush_relay(s);
        }
        handle_hello(line,s);
        s->last_id = -1;
        continue;
    }
   else if (strcmp(line,"QUIT") == 0){
        if (s->relay_pending){
            flush_relay(s);
        }
        memset(&line,0,sizeof(line));
        snprintf(line,sizeof(line),"%d Bye\n",BYE);
        write_all(s->in.fd,line,strlen(line));
        break;
    }
   else if(strcmp(line,"LIST") == 0){
        if (s->relay_pending){
            flush_relay(s);
        }
        handleList(s->in.fd, s);
        continue;
    }
   else if (strncmp(line,"MAIL FROM:",10) == 0){
        if (s->relay_pending){
            flush_relay(s);
        }
        analyzeMAILFROM(s->in.fd,line,s,server_ip);
        s->last_id = -1;
        continue;
    }
   else if (strncmp(line,"RCPT TO:",8) == 0){
        if (s->relay_pending){
            flush_relay(s);
        }
        analyzeRCPTTO(s->in.fd,line,s,server_ip);
        s->last_id = -1;
        continue;
    }
   else if (strcmp(line,"DATA") == 0){
        if (s->relay_pending){
            flush_relay(s);
        }
        char errorBuffer[BUF_SIZE];
        if (s->sender[0] == '\0' || s->rcpt[0] == '\0'){
        snprintf(errorBuffer,sizeof(errorBuffer),"%d Bad Sequence Of Commands\n",BAD_SEQUENCE);
        write_all(s->in.fd,errorBuffer,strlen(errorBuffer));
        continue;
        }

        char dataCmd[BUF_SIZE];
        memset(dataCmd, 0, sizeof(dataCmd));
        snprintf(dataCmd, sizeof(dataCmd), "%d Start mail input; end with . on a line by itself\n", START_MAIL);
        write_all(s->in.fd, dataCmd, strlen(dataCmd));

        free(s->body.data);
        Buffer body = {NULL, 0, 0}; /* empty: nothing allocated yet */
        s->body = body;
        s->mode = MODE_BODY;
        s->last_id = -1;
        
        continue;
    }
    else if (strncmp(line,"ATTACH ",7) == 0){
        s->user[0] = '\0';
        start_attach(line,s);
        continue;
    }
    else if (strncmp(line,"USER ",5) == 0){
        if (s->relay_pending){
            flush_relay(s);
        }
        handleUser(s->in.fd,s,line);
        continue;
    }
    else if(strncmp(line,"FETCH ",6) == 0){
        if (s->relay_pending){
            flush_relay(s);
        }
        handleFetch(s,s->in.fd,s->user,line);
        continue;
    }
    
    else {
        memset(&line,0,sizeof(line));
        snprintf(line,sizeof(line),"%d Unknown Command\n",UNKNOWN_COMMAND);
        write_all(s->in.fd,line,strlen(line));
    }
}
}
return -1;
}






static void sessions_init(void) {
    for (int i = 0; i < MAX_CLIENTS; i++) {
        sessions[i].in.fd = -1;
    } 
}
int main(int argc, char *argv[]){ 
    setbuf(stdout, NULL);
    sessions_init();
    
    if (argc != 4) {
        printf("Error Code in arguments.\n");
        return 1;
    }
    int sockfd; 
    struct sockaddr_in servaddr; 

    //when a client is already closed, this stops the server from writing to that client.
    signal(SIGPIPE,SIG_IGN);
  
    // socket create and verification 
    sockfd = socket(AF_INET, SOCK_STREAM, 0); 
    if (sockfd == -1) { 
        printf("socket creation failed...\n"); 
        exit(0); 
    } 
    else{
        printf("Socket successfully created..\n"); 
    }
        
    memset(&servaddr,0, sizeof(servaddr)); 
  
    // assign IP, PORT 
    servaddr.sin_family = AF_INET; 
    servaddr.sin_port = htons(atoi(argv[2])); 

    if (inet_pton(AF_INET,argv[1],&servaddr.sin_addr) <= 0){
        perror("Invalid IP address");
        exit(0);
    }
    

    
    int yes = 1;
    //without this, we would be forced to wait up to 2 minutes to reuse the port after the server ends.
    int setSock = setsockopt(sockfd,SOL_SOCKET,SO_REUSEADDR,&yes,sizeof(yes));
    if (setSock != 0){
        printf("socket setsockopt failed...\n"); 
        exit(0); 
    }
    
  
    // Binding newly created socket to given IP and verification 
    if ((bind(sockfd, (struct sockaddr*)&servaddr, sizeof(servaddr))) != 0) { 
        printf("socket bind failed...\n"); 
        exit(0); 
    } 
    else {
        printf("Socket successfully binded..\n"); 
    }
        
  
    // Now server is ready to listen and verification, 5 is the max number of clients in the backlog waiting for an accept in order to be assigned a specific socket for its operation. 
    if ((listen(sockfd, 5)) != 0) { 
        printf("Listen failed...\n"); 
        exit(0); 
    } 
    else {
        printf("Server listening..\n");
    }
    mailbox_init(argv[3]);

    pthread_t tid;
    //helps us run relay_thread function in the background.
    if (pthread_create(&tid,NULL,relay_thread,argv[1]) != 0){
        perror("pthread_create");
        exit(1);
    }
    //helps us clean up the thread's resources instead of waiting for pthread_join
    pthread_detach(tid);



    while (true){
    fd_set readfds;
    FD_ZERO(&readfds);
    FD_SET(sockfd,&readfds);
    int maxfd = sockfd;

    for (int i = 0; i < MAX_CLIENTS; i++) {
    if (sessions[i].in.fd == -1){
         continue; /* free slot */
    }
    //sets the bits of the active file descriptor to 1 and checks if its the max fd.
    FD_SET(sessions[i].in.fd, &readfds);
    if (sessions[i].in.fd > maxfd){
         maxfd = sessions[i].in.fd;
    }
    }
    //select monitors file descriptors up until maxfd, and if any change occurs, the server takes action.
    if (select(maxfd + 1, &readfds, NULL, NULL, NULL) < 0) {
       if(errno == EINTR){
        continue;
       }  /* 2. */
       perror("select"); 
       return 1;
    }
    // if the listening socket is 1, accept the particular client.
    if (FD_ISSET(sockfd, &readfds)) {
        session_open(sockfd,argv[1],sessions); /* 3. */
    } 
    for (int i = 0; i < MAX_CLIENTS; i++) { /* 4. */
    ClientSession *s = &sessions[i];
    if (s->in.fd == -1 || !FD_ISSET(s->in.fd, &readfds)) {
        continue;
    } 
    if (fill(&s->in) <= 0 || process(s,argv[1]) < 0){
        session_close(s);
    } 
    }
    }
}
