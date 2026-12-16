#ifndef LINEREADER_H
#define LINEREADER_H
#define BUF_SIZE 1024
#define MAILBOX_MAX_NAME    256

#include <stddef.h> 
#include <stdint.h>  
#include <unistd.h>    

typedef struct {
int fd; /* the connected socket */
char buf[BUF_SIZE]; /* bytes read, not yet returned */
size_t len; /* how many bytes are in buf */
} LineReader;





/* Next line, without its "\n"; -1 on EOF or error. */
int read_line(LineReader *r, char *line, size_t max);
ssize_t read_some(LineReader *r, void *out, size_t max);
int write_all(int fd, const char *data, size_t len);
int read_exact(LineReader *r, char *out, size_t size);
int fill(LineReader *r);
int next_line(LineReader *r, char *line, size_t max);
size_t take_bytes(LineReader *r, char *out, size_t max);

#endif /* LINEREADER_H */