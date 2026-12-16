/*
 * outqueue — the outgoing relay queue, provided starting Week 11.
 *
 * A queue of jobs (one job = one message to relay to another server),
 * shared by two threads of your server:
 *   - the main loop creates a job with new_job() when a message for another
 *     server is complete, and puts it in the queue with enqueue();
 *   - the relay thread takes jobs out with dequeue(), which WAITS until a
 *     job is due. It tries to deliver each job, and then either frees it
 *     with free_job() (delivered, or given up) or puts it back with
 *     enqueue(), after setting its not_before (to try again later).
 *
 * Safe between threads: inside outqueue.c, the list is protected by one
 * mutex (the lock), and dequeue() waits on a condition variable that
 * enqueue() signals: the wait/notify pattern (read outqueue.c: it is
 * short). You call these functions without any lock of your own.
 *
 * Pure bookkeeping, no networking: the relay thread does the connect() and
 * the protocol exchange itself. The queue never decides how long to wait
 * before a retry, or when to give up: that is your relay thread's job, with
 * the two fields marked "yours" below.
 *
 * Not persisted to disk: if the server restarts, queued jobs are lost. This
 * is an accepted simplification for a lab exercise.
 */
#ifndef OUTQUEUE_H
#define OUTQUEUE_H

#include "mailbox.h"
#include <time.h>

typedef struct OutgoingJob {
    int             id;                /* 1, 2, 3, ...: for your log lines */
    char            target_ip[64];     /* where to connect() */
    char            sender[MAILBOX_MAX_NAME];    /* for MAIL FROM */
    char            recipient[MAILBOX_MAX_NAME]; /* for RCPT TO: the full user@ip */
    char           *body;              /* malloc'd copy, NUL-terminated */
    size_t          body_len;          /* not counting the NUL */
    MailAttachment *attachments;       /* malloc'd copy, NULL if none */
    int             num_attachments;
    int             attempts;          /* yours: failed attempts so far (0 when created) */
    time_t          not_before;        /* yours: do not try before this time (0 when
                                          created, which means "at once") */
    struct OutgoingJob *next;          /* internal use: do not touch */
} OutgoingJob;

/* Creates a job, NOT yet in the queue, with copies of everything given: the
 * caller may free or reuse its own buffers right after this call. `body`
 * does not need to be NUL-terminated; `sender` may be NULL (stored as "").
 * attempts and not_before start at 0. Returns the job, or NULL if an
 * argument is invalid (NULL or empty target_ip/recipient, a string too long
 * for its field above, NULL data with a non-zero length) or memory runs
 * out. */
OutgoingJob *new_job(const char *target_ip, const char *sender, const char *recipient,
                     const char *body, size_t body_len,
                     const MailAttachment *attachments, int num_attachments);

/* Puts a job at the END of the queue: a new one, or one taken out with
 * dequeue() and put back for another attempt, and wakes up the relay thread
 * if it is waiting in dequeue() (notify). Never waits for long (only while
 * another thread is inside enqueue() or dequeue()). From this call on, the
 * job belongs to the queue: do not use it until dequeue() returns it again. */
void enqueue(OutgoingJob *job);

/* Takes out the OLDEST job that is due (not_before has passed), and returns
 * it. WAITS while there is none: while the queue is empty, until enqueue()
 * adds a job; while every job in it waits for a retry, until the first of
 * them is due, or until enqueue() adds a job, whichever comes first. So a
 * new job is tried at once, and a retry exactly at its not_before. The job
 * now belongs to the caller, who must later either enqueue() it again or
 * free_job() it. */
OutgoingJob *dequeue(void);

/* Frees a job and everything in it. Use it for a job that is not in the
 * queue: after it was delivered, or when you give up on it. */
void free_job(OutgoingJob *job);

#endif /* OUTQUEUE_H */
