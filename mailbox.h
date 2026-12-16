/*
 * mailbox — file-backed local mailbox storage (Week 9 version).
 *
 * Week 8's three functions (mailbox_init, mailbox_user_exists, mailbox_store)
 * are unchanged; Week 9 adds mailbox_add_attachment, mailbox_list,
 * mailbox_fetch and mailbox_free_message, to read the mail back.
 *
 * Pure storage/bookkeeping, no networking: your server code parses the
 * protocol (MAIL FROM, RCPT TO, DATA, and later LIST, FETCH, ATTACH) and
 * calls these functions. The point of
 * providing this library is to keep every week's effort on sockets and
 * protocol parsing, not on reinventing a file format.
 *
 * A "user" or "recipient" here is always the LOCAL part of an address —
 * e.g. for "bob@10.0.5.12", pass just "bob". Your server strips the
 * "@<ip>" part after checking it matches its own <own-ip>.
 *
 * Known users correspond to pre-existing subdirectories of <maildir>
 * (e.g. <maildir>/bob/, <maildir>/alice/). The library never creates them:
 * create them yourself before starting the server, e.g.
 * `mkdir -p maildir/alice maildir/bob`. Adding a
 * user is just creating one more directory. mailbox_user_exists() lets your
 * server implement the "550 No such user" check on RCPT TO before any DATA
 * is received. A user name is a single path component: names that are
 * empty, contain '/' or start with '.' are never known users.
 *
 * Messages are stored as <maildir>/<user>/<id>.msg, ids 1, 2, 3, ... per
 * user. Sender and attachment names longer than MAILBOX_MAX_NAME - 1 bytes
 * are cut to that length when stored.
 *
 * Attachments (Week 9): mailbox_store() only ever takes a text body, exactly
 * as used from Week 8 onward. Call mailbox_add_attachment() once per ATTACH
 * block, after the message has already been stored — this keeps the Week 8
 * call site unchanged when you add attachment support in Week 9.
 */
#ifndef MAILBOX_H
#define MAILBOX_H

#include <stddef.h>

#define MAILBOX_MAX_NAME    256
#define MAILBOX_MAX_SUBJECT 128

typedef struct {
    char   name[MAILBOX_MAX_NAME];
    char  *data;   /* malloc'd: the attachment's bytes, any values */
    size_t size;
} MailAttachment;

typedef struct {
    int    id;
    char   sender[MAILBOX_MAX_NAME];
    char   subject[MAILBOX_MAX_SUBJECT];  /* from a "Subject: ..." line at the
                                            * top of the body (before the first
                                            * empty line), or "(no subject)" */
    size_t size;                          /* body + all attachments, bytes */
} MailSummary;

typedef struct {
    char            sender[MAILBOX_MAX_NAME];
    char           *body;               /* malloc'd, NUL-terminated */
    size_t          body_len;           /* not counting the NUL */
    MailAttachment *attachments;        /* malloc'd array, NULL if none */
    int             num_attachments;
} MailMessage;

/* Sets the root maildir (e.g. "./maildir", from argv) and creates that
 * directory if it does not exist yet (but no user directories). Must be
 * called once before any other mailbox_* function. */
void mailbox_init(const char *maildir_path);

/* True if <maildir>/<user>/ exists, i.e. `user` is a known local user. */
int mailbox_user_exists(const char *user);

/* Stores a new text message for `recipient`: `body_len` bytes from `body`
 * (it does not need to be NUL-terminated; it is stored exactly as given).
 * Returns the new message id (>=1) on success, or -1 if `recipient` is not a
 * known user or the file could not be written. */
int mailbox_store(const char *recipient, const char *sender,
                   const char *body, size_t body_len);

/* Attaches a binary blob to a previously stored message belonging to
 * `recipient`. Returns 0 on success, -1 if that message id doesn't exist. */
int mailbox_add_attachment(const char *recipient, int message_id,
                            const char *name,
                            const void *data, size_t size);

/* Lists up to `max` messages for `user`, oldest first, into caller-allocated
 * `out`. Returns the number of messages written (0..max), or -1 if `user`
 * is not known. */
int mailbox_list(const char *user, MailSummary *out, int max);

/* Fetches full message `id` for `user` into `*out` (body and attachments'
 * data are malloc'd). Returns 0 on success, -1 if not found (then `*out` is
 * left zeroed). Free the result with mailbox_free_message() when done. */
int mailbox_fetch(const char *user, int id, MailMessage *out);

/* Frees the malloc'd fields inside *msg (not msg itself). Safe to call on a
 * zeroed MailMessage. */
void mailbox_free_message(MailMessage *msg);

#endif /* MAILBOX_H */
