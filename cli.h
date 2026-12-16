/*
 * cli — the mail client's command line (Week 9 version).
 *
 * Everything mailclient reads from the user: the "mail>" prompt, the
 * fields of a message, the files to attach, and the files it saves. Week 8's
 * calls are unchanged; Week 9 adds list and fetch to cli_next_command(),
 * cli_read_attachments(), cli_ask() and cli_save_attachment(). It only ever reads stdin and files, never the socket: talking to
 * the server (the commands, the replies, the framing) is your part of
 * mailclient.c. The point of providing it is to keep your effort on sockets
 * and the protocol — and to give every group's client the same prompts, so
 * that one test script works for all of them.
 *
 * Every prompt reads one plain line from stdin, so the client can also be
 * scripted:
 *   printf 'send\nalice@127.0.0.1\nbob@127.0.0.1\nhello\nHi Bob!\n.\nquit\n' \
 *       | ./mailclient 127.0.0.1 2525
 * At end of input, cli_next_command() returns CLI_QUIT.
 */
#ifndef CLI_H
#define CLI_H

#include <stddef.h>

#define CLI_LINE_MAX  1024   /* longest command, address, subject or file name */
#define CLI_MAX_FILES 16     /* most attachments in one message */

typedef enum { CLI_SEND, CLI_LIST, CLI_FETCH, CLI_QUIT } CliCommand;

typedef struct {
    char   name[CLI_LINE_MAX];  /* the file name to send in ATTACH: without its
                                 * directories, spaces replaced by '_' */
    char  *data;                /* malloc'd: the file's bytes, any values */
    size_t size;                /* how many bytes */
} CliFile;

typedef struct {
    char    from[CLI_LINE_MAX];     /* e.g. "alice@10.0.5.12" */
    char    to[CLI_LINE_MAX];       /* e.g. "bob@10.0.5.12" */
    char    subject[CLI_LINE_MAX];
    char   *body;                   /* malloc'd: the lines typed, each one ending
                                     * in "\n", without the final "." line;
                                     * also NUL-terminated */
    size_t  body_len;               /* bytes in body, not counting the NUL */
    int     num_files;              /* the files to attach, 0 if none */
    CliFile files[CLI_MAX_FILES];
} CliMessage;







/* Prints "mail> " and reads the next command: send, list, fetch or quit.
 * Empty lines are skipped; for anything else it prints the valid commands
 * and asks again. Returns CLI_QUIT on "quit" and at end of input. */
CliCommand cli_next_command(void);

/* Prints "<label>: " and reads one line into `out` (at most max-1 bytes,
 * NUL-terminated, without the newline). For list and fetch:
 * cli_ask("User", user, sizeof(user)). Returns 0, or -1 at end of input. */
int cli_ask(const char *label, char *out, size_t max);

/* For send: asks "From:", "To:", "Subject:", then the body, line by line,
 * until a line with only "." (or end of input). Returns 0, or -1 at end of
 * input before the body (then nothing is allocated). Release the message
 * with cli_free_message(). */
int cli_read_message(CliMessage *m);

/* For send, after cli_read_message(): asks "Attach:" for file names, one per
 * line, until an empty line (or end of input), and reads each file into
 * m->files[0 .. m->num_files-1] (a file that cannot be read is reported and
 * skipped). cli_free_message() releases them too. */
void cli_read_attachments(CliMessage *m);

/* Frees the malloc'd fields inside *m (body and files; not m itself). */
void cli_free_message(CliMessage *m);

/* For fetch: saves `size` bytes from `data` in the current directory
 * as "attachment-<name>" (directories dropped from `name`), and prints where.
 * Returns 0, or -1 if the file could not be written. */
int cli_save_attachment(const char *name, const void *data, size_t size);

#endif /* CLI_H */
