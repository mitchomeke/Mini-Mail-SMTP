#include "LineReader.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <arpa/inet.h>

int read_line(LineReader *r, char *line, size_t max) {
    char *nl = NULL;

    while (1) {
        /* 1. Check if a full line ('\n') exists in the current buffer */
        nl = memchr(r->buf, '\n', r->len);
        if (nl != NULL) {
            break; /* Found a complete line! */
        }

        /* Buffer is full and no '\n' was found -> Line is too large */
        if (r->len >= sizeof(r->buf)) {
            return -2;
        }

        /* 2. Read more data into the buffer AFTER existing unconsumed bytes */
        ssize_t got = read(r->fd, r->buf + r->len, sizeof(r->buf) - r->len);

        if (got > 0) {
            r->len += got;
        } else if (got == 0) {
            /* Connection closed by client (EOF) */
            if (r->len == 0) {
                return 0; /* Nothing left to read */
            }
            /* Client disconnected mid-line without '\n'; process remaining bytes */
            break;
        } else {
            /* Read error (EINTR can be handled, otherwise report -1) */
            if (errno == EINTR) continue;
            return -1;
        }
    }

    /* 3. Extract the line */
    size_t n;
    if (nl != NULL) {
        n = nl - r->buf; /* Number of bytes before '\n' */
    } else {
        n = r->len;      /* Remaining bytes if EOF hit without trailing '\n' */
    }

    /* Prevent buffer overflow on the output buffer */
    if (n >= max) {
        n = max - 1;
    }

    /* Copy line into destination buffer and null-terminate */
    memcpy(line, r->buf, n);
    line[n] = '\0';

    /* 4. Shift leftover unconsumed bytes to the front of r->buf */
    size_t consumed = (nl != NULL) ? ((size_t)(nl - r->buf) + 1) : r->len;
    memmove(r->buf, r->buf + consumed, r->len - consumed);
    r->len -= consumed;

    return (int)n;
}

ssize_t read_some(LineReader *r, void *out, size_t max) {
if (r->len > 0) { /* the leftover first */
size_t n = (r->len < max) ? r->len : max;
memcpy(out, r->buf, n);
memmove(r->buf, r->buf + n, r->len - n);
r->len -= n;
return (ssize_t)n;
}
return read(r->fd, out, max); /* 0: closed; -1: error */
}
int write_all(int fd, const char *data, size_t len){
    size_t sent = 0;
    while (sent < len){
        ssize_t w = write(fd, data + sent, len - sent);
        if (w < 0){
            return -1;
        }
        sent += (size_t)w;
    }
    return 0;
}
/* Reads exactly size bytes into out, whatever they are: first those
   the line reader already holds, then read() until done.
   0, or -1 if the connection ended first. (Lab 9) */
int read_exact(LineReader *r, char *out, size_t size) {
    size_t got = r->len < size ? r->len : size;   /* already here */
    memcpy(out, r->buf, got);
    memmove(r->buf, r->buf + got, r->len - got);  /* keep the rest */
    r->len -= got;
    while (got < size) {
        ssize_t n = read(r->fd, out + got, size - got);
        if (n <= 0) return -1;                    /* closed, or error */
        got += (size_t)n;
    }
    return 0;
}

/* ONE read() into the free part of the buffer: never more, so that it
 * returns at once (select() said there are bytes). Returns how many bytes
 * arrived, 0 if the client closed the connection, -1 on error or if the
 * buffer is already full. */
int fill(LineReader *r) {
    if (r->len == sizeof(r->buf)) return -1;
    ssize_t got = read(r->fd, r->buf + r->len, sizeof(r->buf) - r->len);
    if (got < 0) return -1;
    r->len += (size_t)got;
    return (int)got;
}

/* The next COMPLETE line already in the buffer (without its "\n"; a "\r"
 * before it is dropped too), NUL-terminated in line; returns its length.
 * Returns -1 if there is no complete line yet: it never calls read().
 * Lines longer than max-1 are cut to max-1 bytes. */
int next_line(LineReader *r, char *line, size_t max) {
    char *nl = memchr(r->buf, '\n', r->len);
    if (nl == NULL) return -1;                         /* not yet */
    size_t used = (size_t)(nl - r->buf) + 1;           /* with the \n */
    size_t n = used - 1;
    if (n > 0 && r->buf[n - 1] == '\r') n--;
    if (n > max - 1) n = max - 1;
    memcpy(line, r->buf, n);
    line[n] = '\0';
    memmove(r->buf, r->buf + used, r->len - used);     /* keep the rest */
    r->len -= used;
    return (int)n;
}

/* Takes up to max bytes already in the buffer, whatever they are (binary-
 * safe), into out; out may be NULL to throw them away. Returns how many it
 * took (0 if the buffer is empty): it never calls read(). */
size_t take_bytes(LineReader *r, char *out, size_t max) {
    size_t n = r->len < max ? r->len : max;
    if (out != NULL) memcpy(out, r->buf, n);
    memmove(r->buf, r->buf + n, r->len - n);
    r->len -= n;
    return n;
}



