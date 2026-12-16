/*
 * cli.c — reference implementation (Week 9 version). See cli.h.
 */
#include "cli.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int cli_ask(const char *label, char *out, size_t max) {
    printf("%s: ", label);
    fflush(stdout);
    if (fgets(out, (int)max, stdin) == NULL) return -1;
    size_t n = strcspn(out, "\r\n");
    if (out[n] == '\0' && n == max - 1) {   /* longer than out: drop the rest */
        int ch;
        while ((ch = getchar()) != EOF && ch != '\n') {}
    }
    out[n] = '\0';
    return 0;
}

CliCommand cli_next_command(void) {
    char line[CLI_LINE_MAX];
    for (;;) {
        printf("mail> ");
        fflush(stdout);
        if (fgets(line, sizeof(line), stdin) == NULL) return CLI_QUIT;
        line[strcspn(line, "\r\n")] = '\0';
        if (strcmp(line, "send") == 0)  return CLI_SEND;
        if (strcmp(line, "list") == 0)  return CLI_LIST;
        if (strcmp(line, "fetch") == 0) return CLI_FETCH;
        if (strcmp(line, "quit") == 0)  return CLI_QUIT;
        if (line[0] != '\0') printf("commands: send, list, fetch, quit\n");
    }
}

/* Appends `len` bytes to the growing buffer *buf (*cap bytes allocated,
 * *used in use), keeping room for a final NUL. Returns 0, or -1 if out of
 * memory. */
static int append(char **buf, size_t *cap, size_t *used, const char *data, size_t len) {
    if (*used + len + 1 > *cap) {
        size_t new_cap = *cap ? *cap : 1024;
        while (*used + len + 1 > new_cap) new_cap *= 2;
        char *bigger = realloc(*buf, new_cap);
        if (bigger == NULL) return -1;
        *buf = bigger;
        *cap = new_cap;
    }
    memcpy(*buf + *used, data, len);
    *used += len;
    (*buf)[*used] = '\0';
    return 0;
}



/* Reads the body: lines until one with only "." (or end of input). Each
 * line is stored with "\n" at its end. getline() reads a line of any
 * length. */
static int read_body(CliMessage *m) {
    char *line = NULL;
    size_t line_cap = 0, cap = 0;
    printf("Body (end with a line with only \".\"):\n");
    fflush(stdout);
    m->body = NULL;
    m->body_len = 0;
    if (append(&m->body, &cap, &m->body_len, "", 0) != 0) return -1;
    while (getline(&line, &line_cap, stdin) >= 0) {
        line[strcspn(line, "\r\n")] = '\0';
        if (strcmp(line, ".") == 0) break;
        if (append(&m->body, &cap, &m->body_len, line, strlen(line)) != 0 ||
            append(&m->body, &cap, &m->body_len, "\n", 1) != 0) {
            free(line);
            return -1;
        }
    }
    free(line);
    return 0;
}

/* Reads a whole file into memory. Returns a malloc'd buffer (NULL on error,
 * with errno set) and its size in *size. */
static char *read_file(const char *path, size_t *size) {
    FILE *f = fopen(path, "rb");
    if (f == NULL) return NULL;
    char *data = NULL;
    size_t cap = 0, used = 0;
    char chunk[65536];
    size_t n;
    while ((n = fread(chunk, 1, sizeof(chunk), f)) > 0) {
        if (append(&data, &cap, &used, chunk, n) != 0) {
            free(data);
            fclose(f);
            errno = ENOMEM;
            return NULL;
        }
    }
    int failed = ferror(f);
    fclose(f);
    if (failed) {
        free(data);
        errno = EIO;
        return NULL;
    }
    if (data == NULL) data = malloc(1);    /* an empty file */
    *size = used;
    return data;
}

/* The name sent in ATTACH: the file name without its directories, with
 * spaces replaced, so that "ATTACH <name> <size>" stays three words. */
static void attach_name(const char *path, char *out, size_t max) {
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    snprintf(out, max, "%s", base[0] ? base : "attachment");
    for (char *p = out; *p; p++) {
        if (*p == ' ' || *p == '\t') *p = '_';
    }
}

void cli_read_attachments(CliMessage *m) {
    char path[CLI_LINE_MAX];
    while (cli_ask("Attach", path, sizeof(path)) == 0 && path[0] != '\0') {
        if (m->num_files == CLI_MAX_FILES) {
            printf("at most %d attachments: %s skipped\n", CLI_MAX_FILES, path);
            continue;
        }
        CliFile *file = &m->files[m->num_files];
        file->data = read_file(path, &file->size);
        if (file->data == NULL) {
            printf("cannot read %s: %s (skipped)\n", path, strerror(errno));
            continue;
        }
        attach_name(path, file->name, sizeof(file->name));
        m->num_files++;
    }
}

int cli_read_message(CliMessage *m) {
    memset(m, 0, sizeof(*m));
    if (cli_ask("From", m->from, sizeof(m->from)) < 0 ||
        cli_ask("To", m->to, sizeof(m->to)) < 0 ||
        cli_ask("Subject", m->subject, sizeof(m->subject)) < 0) return -1;
    if (read_body(m) != 0) {
        cli_free_message(m);
        return -1;
    }
    return 0;
}

void cli_free_message(CliMessage *m) {
    free(m->body);
    m->body = NULL;
    m->body_len = 0;
    for (int i = 0; i < m->num_files; i++) {
        free(m->files[i].data);
        m->files[i].data = NULL;
    }
    m->num_files = 0;
}

int cli_save_attachment(const char *name, const void *data, size_t size) {
    const char *base = strrchr(name, '/');
    base = base ? base + 1 : name;
    if (base[0] == '\0' || strcmp(base, ".") == 0 || strcmp(base, "..") == 0) {
        base = "attachment";
    }
    char path[CLI_LINE_MAX + 16];
    snprintf(path, sizeof(path), "attachment-%s", base);
    for (char *p = path; *p; p++) {
        if (*p == ' ' || *p == '\\' || (*p > 0 && *p < 32)) *p = '_';
    }

    FILE *f = fopen(path, "wb");
    if (f == NULL) {
        printf("cannot write %s: %s\n", path, strerror(errno));
        return -1;
    }
    int ok = fwrite(data, 1, size, f) == size;
    if (fclose(f) != 0) ok = 0;
    if (!ok) {
        printf("cannot write %s\n", path);
        return -1;
    }
    printf("[attachment %s, %zu bytes, saved as %s]\n", name, size, path);
    return 0;
}
