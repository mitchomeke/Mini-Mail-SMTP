/*
 * mailbox.c — reference implementation. See mailbox.h for the API contract.
 *
 * On-disk layout: <maildir>/<user>/<id>.msg, one file per message. Message
 * ids are assigned by scanning the user's directory for the current highest
 * id and adding 1 — fine at lab scale, no separate counter file needed.
 *
 * File format (native byte order — files are only ever read back by the same
 * machine that wrote them, so no network byte order conversion is needed
 * here, unlike the wire protocols in Projects 1 and 2):
 *
 *   unsigned int sender_len;   char sender[sender_len];
 *   unsigned int body_len;     char body[body_len];
 *   unsigned int num_attachments;
 *   repeated num_attachments times:
 *     unsigned int name_len;   char name[name_len];
 *     unsigned int data_len;   char data[data_len];
 *
 * (unsigned int is 4 bytes on every machine this course uses.)
 *
 * Every message file is first written to "<id>.msg.tmp" and then renamed to
 * "<id>.msg", so a message is either complete on disk or not there at all.
 */
#include "mailbox.h"

#include <dirent.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>

#define MAILBOX_PATH_MAX 1024

static char g_maildir[MAILBOX_PATH_MAX];

void mailbox_init(const char *maildir_path) {
    snprintf(g_maildir, sizeof(g_maildir), "%s", maildir_path);
    mkdir(g_maildir, 0755); /* ignore error: may already exist */
}

/* A user name is one path component: not empty, no '/', and not starting
 * with '.' (which rules out ".", ".." and hidden files). Anything else could
 * point outside <maildir>. */
static int valid_user_name(const char *user) {
    return user != NULL && user[0] != '\0' && user[0] != '.' &&
           strchr(user, '/') == NULL;
}

static int initialised(void) {
    static int warned = 0;
    if (g_maildir[0] != '\0') return 1;
    if (!warned) {
        fprintf(stderr, "mailbox: mailbox_init() was not called\n");
        warned = 1;
    }
    return 0;
}

/* Builds <maildir>/<user>. Returns 0, or -1 if the user name is invalid or
 * the path does not fit. */
static int user_dir_path(const char *user, char *out, size_t out_size) {
    if (!initialised() || !valid_user_name(user)) return -1;
    int n = snprintf(out, out_size, "%s/%s", g_maildir, user);
    return (n < 0 || (size_t)n >= out_size) ? -1 : 0;
}

/* Builds <maildir>/<user>/<id>.msg<suffix>. Returns 0 or -1, as above. */
static int msg_file_path(const char *user, int id, const char *suffix,
                         char *out, size_t out_size) {
    char dir[MAILBOX_PATH_MAX];
    if (user_dir_path(user, dir, sizeof(dir)) != 0) return -1;
    int n = snprintf(out, out_size, "%s/%d.msg%s", dir, id, suffix);
    return (n < 0 || (size_t)n >= out_size) ? -1 : 0;
}

int mailbox_user_exists(const char *user) {
    char dir[MAILBOX_PATH_MAX];
    if (user_dir_path(user, dir, sizeof(dir)) != 0) return 0;
    struct stat st;
    return stat(dir, &st) == 0 && S_ISDIR(st.st_mode);
}

/* Returns the id if `name` is exactly "<positive number>.msg", else 0.
 * Other files in the directory (editor backups, "*.msg.tmp", ...) are
 * ignored. */
static int parse_msg_file_name(const char *name) {
    int id = 0, consumed = 0;
    if (name[0] < '1' || name[0] > '9') return 0;
    if (sscanf(name, "%d.msg%n", &id, &consumed) != 1) return 0;
    if (consumed == 0 || name[consumed] != '\0') return 0;
    return id > 0 ? id : 0;
}

static int next_message_id(const char *user) {
    char dir[MAILBOX_PATH_MAX];
    if (user_dir_path(user, dir, sizeof(dir)) != 0) return -1;

    DIR *d = opendir(dir);
    if (!d) return -1;

    int max_id = 0;
    struct dirent *entry;
    while ((entry = readdir(d)) != NULL) {
        int id = parse_msg_file_name(entry->d_name);
        if (id > max_id) max_id = id;
    }
    closedir(d);
    return max_id + 1;
}

static int write_uint(FILE *f, unsigned int v) {
    return fwrite(&v, sizeof(v), 1, f) == 1 ? 0 : -1;
}

static int read_uint(FILE *f, unsigned int *v) {
    return fread(v, sizeof(*v), 1, f) == 1 ? 0 : -1;
}

/* Writes one length-prefixed field. */
static int write_field(FILE *f, const void *data, size_t len) {
    if (len > UINT_MAX) return -1;
    if (write_uint(f, (unsigned int)len) != 0) return -1;
    if (len > 0 && fwrite(data, 1, len, f) != len) return -1;
    return 0;
}

/* Names longer than the MAILBOX_MAX_NAME buffers used when reading back are
 * cut here, so that every file this library writes can also be read. */
static size_t name_length(const char *s) {
    size_t len = strlen(s);
    return len < MAILBOX_MAX_NAME ? len : MAILBOX_MAX_NAME - 1;
}

/* Writes a whole message file for `user`/`id`: to "<id>.msg.tmp" first,
 * then renamed over "<id>.msg". `extra` is one more attachment to append
 * after `atts` (or NULL). Returns 0 on success, -1 on any error. */
static int write_message_file(const char *user, int id, const char *sender,
                              const char *body, size_t body_len,
                              const MailAttachment *atts, int num_atts,
                              const MailAttachment *extra) {
    char path[MAILBOX_PATH_MAX], tmp[MAILBOX_PATH_MAX];
    if (msg_file_path(user, id, "", path, sizeof(path)) != 0) return -1;
    if (msg_file_path(user, id, ".tmp", tmp, sizeof(tmp)) != 0) return -1;

    FILE *f = fopen(tmp, "wb");
    if (!f) return -1;

    int total = num_atts + (extra ? 1 : 0);
    int err = 0;
    err |= write_field(f, sender, name_length(sender));
    err |= write_field(f, body, body_len);
    err |= write_uint(f, (unsigned int)total);
    for (int i = 0; i < total && !err; i++) {
        const MailAttachment *a = (i < num_atts) ? &atts[i] : extra;
        err |= write_field(f, a->name, name_length(a->name));
        err |= write_field(f, a->data, a->size);
    }
    if (fclose(f) != 0) err = -1;

    if (err || rename(tmp, path) != 0) {
        remove(tmp);
        return -1;
    }
    return 0;
}

int mailbox_store(const char *recipient, const char *sender,
                   const char *body, size_t body_len) {
    if (!mailbox_user_exists(recipient)) return -1;
    if (body == NULL && body_len > 0) return -1;
    if (sender == NULL) sender = "";

    int id = next_message_id(recipient);
    if (id < 0) return -1;
    if (write_message_file(recipient, id, sender, body, body_len,
                           NULL, 0, NULL) != 0) {
        return -1;
    }
    return id;
}

int mailbox_add_attachment(const char *recipient, int message_id,
                            const char *name,
                            const void *data, size_t size) {
    if (name == NULL || (data == NULL && size > 0)) return -1;

    /* Read the existing message, append one attachment, rewrite the file.
     * Simple and adequate at lab message/attachment counts. */
    MailMessage msg;
    if (mailbox_fetch(recipient, message_id, &msg) != 0) return -1;

    MailAttachment extra;
    memset(&extra, 0, sizeof(extra));
    snprintf(extra.name, sizeof(extra.name), "%s", name);
    extra.data = (char *)data; /* only read, never freed here */
    extra.size = size;

    int rc = write_message_file(recipient, message_id, msg.sender,
                                msg.body, msg.body_len,
                                msg.attachments, msg.num_attachments, &extra);
    mailbox_free_message(&msg);
    return rc;
}

static int read_message_file(const char *path, MailMessage *out) {
    memset(out, 0, sizeof(*out));

    FILE *f = fopen(path, "rb");
    if (!f) return -1;

    unsigned int sender_len;
    if (read_uint(f, &sender_len) != 0) goto fail;
    if (sender_len >= sizeof(out->sender)) goto fail;
    if (fread(out->sender, 1, sender_len, f) != sender_len) goto fail;
    out->sender[sender_len] = '\0';

    unsigned int body_len;
    if (read_uint(f, &body_len) != 0) goto fail;
    out->body = malloc((size_t)body_len + 1);
    if (!out->body) goto fail;
    if (fread(out->body, 1, body_len, f) != body_len) goto fail;
    out->body[body_len] = '\0';
    out->body_len = body_len;

    unsigned int num_att;
    if (read_uint(f, &num_att) != 0) goto fail;
    if (num_att > 100000) goto fail; /* corrupt file */
    if (num_att > 0) {
        out->attachments = calloc(num_att, sizeof(MailAttachment));
        if (!out->attachments) goto fail;
    }
    for (unsigned int i = 0; i < num_att; i++) {
        MailAttachment *a = &out->attachments[i];
        /* Counted before it is filled, so that the fail path frees it. */
        out->num_attachments++;

        unsigned int name_len;
        if (read_uint(f, &name_len) != 0) goto fail;
        if (name_len >= sizeof(a->name)) goto fail;
        if (fread(a->name, 1, name_len, f) != name_len) goto fail;
        a->name[name_len] = '\0';

        unsigned int data_len;
        if (read_uint(f, &data_len) != 0) goto fail;
        a->data = malloc(data_len > 0 ? data_len : 1);
        if (!a->data) goto fail;
        if (fread(a->data, 1, data_len, f) != data_len) goto fail;
        a->size = data_len;
    }

    fclose(f);
    return 0;

fail:
    fclose(f);
    mailbox_free_message(out);
    return -1;
}

int mailbox_fetch(const char *user, int id, MailMessage *out) {
    if (out == NULL) return -1;
    memset(out, 0, sizeof(*out));
    if (!mailbox_user_exists(user) || id < 1) return -1;
    char path[MAILBOX_PATH_MAX];
    if (msg_file_path(user, id, "", path, sizeof(path)) != 0) return -1;
    return read_message_file(path, out);
}

/* Looks for a "Subject:" line among the header lines at the top of the body
 * (the lines before the first empty line). Accepts "\n" or "\r\n" line
 * endings. */
static void extract_subject(const char *body, size_t body_len,
                            char *out, size_t out_size) {
    const char *prefix = "Subject:";
    size_t prefix_len = strlen(prefix);
    const char *p = body;
    const char *end = body + body_len;

    while (p < end) {
        const char *nl = memchr(p, '\n', (size_t)(end - p));
        const char *line_end = nl ? nl : end;
        size_t len = (size_t)(line_end - p);
        if (len > 0 && p[len - 1] == '\r') len--;
        if (len == 0) break; /* empty line: end of the headers */

        if (len >= prefix_len && strncmp(p, prefix, prefix_len) == 0) {
            const char *s = p + prefix_len;
            size_t n = len - prefix_len;
            while (n > 0 && (*s == ' ' || *s == '\t')) { s++; n--; }
            if (n >= out_size) n = out_size - 1;
            memcpy(out, s, n);
            out[n] = '\0';
            return;
        }
        if (!nl) break;
        p = nl + 1;
    }
    snprintf(out, out_size, "(no subject)");
}

int mailbox_list(const char *user, MailSummary *out, int max) {
    if (!mailbox_user_exists(user)) return -1;

    char dir[MAILBOX_PATH_MAX];
    if (user_dir_path(user, dir, sizeof(dir)) != 0) return -1;

    DIR *d = opendir(dir);
    if (!d) return -1;

    /* Collect ids first so we can list oldest-first regardless of the
     * filesystem's own directory-entry order. */
    int ids[4096];
    int count = 0;
    struct dirent *entry;
    while ((entry = readdir(d)) != NULL && count < 4096) {
        int id = parse_msg_file_name(entry->d_name);
        if (id > 0) ids[count++] = id;
    }
    closedir(d);

    for (int i = 0; i < count - 1; i++)
        for (int j = i + 1; j < count; j++)
            if (ids[j] < ids[i]) { int t = ids[i]; ids[i] = ids[j]; ids[j] = t; }

    int written = 0;
    for (int i = 0; i < count && written < max; i++) {
        MailMessage msg;
        if (mailbox_fetch(user, ids[i], &msg) != 0) continue;

        out[written].id = ids[i];
        snprintf(out[written].sender, sizeof(out[written].sender), "%s", msg.sender);
        extract_subject(msg.body, msg.body_len,
                        out[written].subject, sizeof(out[written].subject));

        size_t total = msg.body_len;
        for (int a = 0; a < msg.num_attachments; a++) total += msg.attachments[a].size;
        out[written].size = total;

        mailbox_free_message(&msg);
        written++;
    }
    return written;
}

void mailbox_free_message(MailMessage *msg) {
    if (!msg) return;
    free(msg->body);
    msg->body = NULL;
    msg->body_len = 0;
    if (msg->attachments) {
        for (int i = 0; i < msg->num_attachments; i++) {
            free(msg->attachments[i].data);
        }
        free(msg->attachments);
        msg->attachments = NULL;
    }
    msg->num_attachments = 0;
}
