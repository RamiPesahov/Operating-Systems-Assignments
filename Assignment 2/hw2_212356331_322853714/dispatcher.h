#ifndef DISPATCHER_H
#define DISPATCHER_H


#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <time.h>
#include <errno.h>
#include <limits.h>

#define MAX_THREADS   4096
#define MAX_COUNTERS  100
#define MAX_LINE_LEN  1024
#define MAX_CMDS      512
#define MAX_WORD_LEN  64

/* Single job node stored in the shared FIFO work queue */
typedef struct Job {
    char line[MAX_LINE_LEN + 1];  /* Copy of the job line (without newline) */
    long long read_time_ms;       /* Wall time when dispatcher read this line */
    struct Job *next;
} Job;

/* Thread-safe FIFO work queue (Producer-Consumer with mutex + CVs) */
typedef struct WorkQueue {
    Job *head;
    Job *tail;
    int pending_jobs;             /* Jobs currently queued or executing */
    int shutdown;                 /* Set to 1 when dispatcher finishes input */
    pthread_mutex_t lock;         /* Protects all queue fields */
    pthread_cond_t has_work;      /* Workers block here when queue is empty */
    pthread_cond_t all_done;      /* Dispatcher blocks here in dispatcher_wait */
} WorkQueue;

/* Shared job turnaround statistics */
typedef struct Stats {
    long long job_count;
    long long sum_turnaround;
    long long min_turnaround;
    long long max_turnaround;
    pthread_mutex_t lock;         /* Protects updates to stats fields */
} Stats;

/* Shared program state */
extern struct timespec g_start_time;
extern int g_num_threads;
extern int g_num_counters;
extern int g_log_enabled;
extern WorkQueue g_queue;
extern Stats g_stats;
extern pthread_mutex_t g_counter_locks[MAX_COUNTERS];

/* Time and sleep helpers (main.c) */
long long get_elapsed_ms(void);
void sleep_ms(long long ms);

/* Reentrant char-by-char parsing helpers (main.c) */
const char *read_word(const char *p, char *out_word, int max_len);
int parse_ll(const char *s, long long *out_val);
void copy_line(char *dst, const char *src, int max_len);

/* Work queue operations (queue.c) */
void queue_init(WorkQueue *q);
void queue_destroy(WorkQueue *q);
void queue_enqueue(WorkQueue *q, const char *line, long long read_time_ms);
Job *queue_dequeue(WorkQueue *q);
void queue_job_done(WorkQueue *q);
void queue_wait_all(WorkQueue *q);
void queue_shutdown(WorkQueue *q);

/* Worker thread entry point (worker.c) */
void *worker_main(void *arg);

#endif /* DISPATCHER_H */