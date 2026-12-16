/*
 * outqueue.c — reference implementation. See outqueue.h for the API
 * contract. A singly linked list in memory: jobs go in at the tail;
 * dequeue() takes out the oldest job that is DUE (whose not_before has
 * passed), wherever it is in the list.
 *
 * The list is the only thing the two threads share, so it is protected by
 * ONE mutex, queue_lock: every function that reads or changes the list
 * locks it before and unlocks it right after, so only one thread at a time
 * is ever inside it.
 *
 * The main loop is the PRODUCER of jobs and the relay thread the CONSUMER.
 * Waiting is done with the wait/notify pattern, with a condition variable,
 * queue_changed:
 *   - dequeue(), with the lock held, looks for a job that is due; while
 *     there is none, it WAITS on queue_changed: forever if the queue is
 *     empty, or until the earliest not_before if jobs are waiting for a
 *     retry. While it waits, the lock is released (so enqueue() can get in),
 *     and it is held again when the wait ends;
 *   - enqueue() adds the job and SIGNALS queue_changed (notify), which wakes
 *     dequeue() up to look again.
 * The look-and-wait is a while loop, never an if: when the wait ends, the
 * job may not be there (the timeout, or a wake-up with nothing new), so
 * dequeue() always looks again before it returns.
 */
#define _POSIX_C_SOURCE 200809L   /* struct timespec, with -std=c11 */

#include "outqueue.h"

#include <limits.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static OutgoingJob *g_head = NULL;
static OutgoingJob *g_tail = NULL;
static int g_next_id = 1;

static pthread_mutex_t queue_lock    = PTHREAD_MUTEX_INITIALIZER;  /* the lock     */
static pthread_cond_t  queue_changed = PTHREAD_COND_INITIALIZER;   /* wait/notify  */

/* ---- jobs ---------------------------------------------------------------- */

/* Copies `s` into a buffer of `size` bytes. Returns 0, or -1 if `s` is NULL
 * or does not fit: a cut IP address or recipient would silently relay to
 * the wrong place, so it is refused instead. */
static int copy_string(char *dst, size_t size, const char *s) {
    if (s == NULL) return -1;
    size_t len = strlen(s);
    if (len >= size) return -1;
    memcpy(dst, s, len + 1);
    return 0;
}

/* Frees the job's body, each attachment's data, the attachments array, and
 * the job itself. Not in the queue: the caller owns the job. */
void free_job(OutgoingJob *job) {
    if (job == NULL) return;
    free(job->body);
    if (job->attachments) {
        for (int i = 0; i < job->num_attachments; i++) free(job->attachments[i].data);
        free(job->attachments);
    }
    free(job);
}

/* Fills job->attachments with a deep copy of `src`. Returns 0 or -1; on
 * failure, whatever was already copied is left in `job` for free_job(). */
static int copy_attachments(OutgoingJob *job, const MailAttachment *src, int n) {
    if (n == 0) return 0;
    job->attachments = calloc((size_t)n, sizeof(MailAttachment));
    if (!job->attachments) return -1;
    for (int i = 0; i < n; i++) {
        MailAttachment *a = &job->attachments[i];
        /* Counted before it is filled, so that free_job() frees it. */
        job->num_attachments++;
        if (src[i].data == NULL && src[i].size > 0) return -1;
        snprintf(a->name, sizeof(a->name), "%s", src[i].name);
        a->data = malloc(src[i].size > 0 ? src[i].size : 1);
        if (!a->data) return -1;
        if (src[i].size > 0) memcpy(a->data, src[i].data, src[i].size);
        a->size = src[i].size;
    }
    return 0;
}

/* Checks the arguments, then fills a new job with copies of everything (so
 * the caller may free its own buffers), and gives it the next id. */
OutgoingJob *new_job(const char *target_ip, const char *sender, const char *recipient,
                     const char *body, size_t body_len,
                     const MailAttachment *attachments, int num_attachments) {
    if (body == NULL && body_len > 0) return NULL;
    if (body_len == SIZE_MAX) return NULL; /* body_len + 1 would overflow */
    if (num_attachments < 0 || (attachments == NULL && num_attachments > 0))
        return NULL;
    if (target_ip == NULL || target_ip[0] == '\0') return NULL;
    if (recipient == NULL || recipient[0] == '\0') return NULL;
    if (sender == NULL) sender = "";

    OutgoingJob *job = calloc(1, sizeof(OutgoingJob));   /* attempts = 0, not_before = 0 */
    if (!job) return NULL;

    if (copy_string(job->target_ip, sizeof(job->target_ip), target_ip) != 0 ||
        copy_string(job->sender, sizeof(job->sender), sender) != 0 ||
        copy_string(job->recipient, sizeof(job->recipient), recipient) != 0) {
        free_job(job);
        return NULL;
    }

    job->body = malloc(body_len + 1);
    if (!job->body) {
        free_job(job);
        return NULL;
    }
    if (body_len > 0) memcpy(job->body, body, body_len);
    job->body[body_len] = '\0';
    job->body_len = body_len;

    if (copy_attachments(job, attachments, num_attachments) != 0) {
        free_job(job);
        return NULL;
    }

    pthread_mutex_lock(&queue_lock);     /* the id counter is shared too */
    job->id = g_next_id;
    g_next_id = (g_next_id == INT_MAX) ? 1 : g_next_id + 1;
    pthread_mutex_unlock(&queue_lock);
    return job;
}

/* ---- the blocking queue -------------------------------------------------- */

/* The producer's side: append the job at the tail, then notify (signal)
 * the relay thread, in case it is waiting in dequeue(). */
void enqueue(OutgoingJob *job) {
    if (job == NULL) return;
    job->next = NULL;
    pthread_mutex_lock(&queue_lock);          /* only one thread in the list */
    if (g_tail) g_tail->next = job;           /* append at the tail          */
    else g_head = job;
    g_tail = job;
    pthread_cond_signal(&queue_changed);      /* notify: a job is there      */
    pthread_mutex_unlock(&queue_lock);
}

/* Takes out of the list the oldest job that is due at `now`, and returns
 * it; NULL if there is none. Called with the lock held. */
static OutgoingJob *take_due_job(time_t now) {
    OutgoingJob *prev = NULL, *job = g_head;
    while (job != NULL && job->not_before > now) {
        prev = job;
        job = job->next;
    }
    if (job != NULL) {                        /* found one: unlink it */
        if (prev) prev->next = job->next;
        else g_head = job->next;
        if (g_tail == job) g_tail = prev;
        job->next = NULL;
    }
    return job;
}

/* The earliest not_before in the list, which must not be empty. Called with
 * the lock held. */
static time_t earliest_retry(void) {
    time_t first = g_head->not_before;
    for (OutgoingJob *j = g_head->next; j != NULL; j = j->next)
        if (j->not_before < first) first = j->not_before;
    return first;
}

/* The consumer's side: with the lock held, take the oldest job that is due;
 * while there is none, wait (releasing the lock while asleep), either for a
 * notify from enqueue() or until the earliest retry is due, and look again. */
OutgoingJob *dequeue(void) {
    OutgoingJob *job;
    pthread_mutex_lock(&queue_lock);
    while ((job = take_due_job(time(NULL))) == NULL) {
        if (g_head == NULL) {                 /* empty: wait for a notify */
            pthread_cond_wait(&queue_changed, &queue_lock);
        } else {                              /* or until the first retry is due */
            struct timespec until = { .tv_sec = earliest_retry(), .tv_nsec = 0 };
            pthread_cond_timedwait(&queue_changed, &queue_lock, &until);
        }
    }
    pthread_mutex_unlock(&queue_lock);
    return job;
}
