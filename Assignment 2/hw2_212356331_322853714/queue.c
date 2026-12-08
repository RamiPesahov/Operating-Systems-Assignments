#include "dispatcher.h"

void queue_init(WorkQueue *q) {
    q->head = NULL;
    q->tail = NULL;
    q->pending_jobs = 0;
    q->shutdown = 0;
    pthread_mutex_init(&q->lock, NULL);
    pthread_cond_init(&q->has_work, NULL);
    pthread_cond_init(&q->all_done, NULL);
}

/* Must only be called after all worker threads have been joined */
void queue_destroy(WorkQueue *q) {
    Job *curr = q->head;
    while (curr != NULL) {
        Job *next = curr->next;
        free(curr);
        curr = next;
    }
    q->head = NULL;
    q->tail = NULL;

    pthread_cond_destroy(&q->has_work);
    pthread_cond_destroy(&q->all_done);
    pthread_mutex_destroy(&q->lock);
}

/* Producer operation: add a new job to the FIFO tail and wake one worker */
void queue_enqueue(WorkQueue *q, const char *line, long long read_time_ms) {
    /* Allocate and copy outside the critical section to minimize lock hold time */
    Job *job = malloc(sizeof(Job));
    if (job == NULL) {
        fprintf(stderr, "Error: malloc failed while allocating job\n");
        exit(EXIT_FAILURE);
    }

    copy_line(job->line, line, MAX_LINE_LEN);
    job->read_time_ms = read_time_ms;
    job->next = NULL;

    pthread_mutex_lock(&q->lock);
    if (q->tail == NULL) {
        q->head = job;
        q->tail = job;
    } else {
        q->tail->next = job;
        q->tail = job;
    }
    /* pending_jobs counts both queued jobs and jobs currently being executed */
    q->pending_jobs++;
    pthread_cond_signal(&q->has_work);
    pthread_mutex_unlock(&q->lock);
}

/* Consumer operation: sleep until work arrives or shutdown is signaled */
Job *queue_dequeue(WorkQueue *q) {
    pthread_mutex_lock(&q->lock);

    /* Atomically unlocks q->lock while sleeping; while-loop guards against spurious wakeups */
    while (q->head == NULL && !q->shutdown) {
        pthread_cond_wait(&q->has_work, &q->lock);
    }

    /* Exit only after the queue is completely drained AND shutdown is set */
    if (q->head == NULL && q->shutdown) {
        pthread_mutex_unlock(&q->lock);
        return NULL;
    }

    Job *job = q->head;
    q->head = job->next;
    if (q->head == NULL) {
        q->tail = NULL;
    }

    /* Leave pending_jobs incremented until the worker finishes executing the job */
    pthread_mutex_unlock(&q->lock);
    return job;
}

/* Called by a worker after finishing a job; wakes dispatcher if none remain */
void queue_job_done(WorkQueue *q) {
    pthread_mutex_lock(&q->lock);
    q->pending_jobs--;
    if (q->pending_jobs == 0) {
        pthread_cond_signal(&q->all_done);
    }
    pthread_mutex_unlock(&q->lock);
}

/* Block dispatcher until all queued and currently running jobs finish */
void queue_wait_all(WorkQueue *q) {
    pthread_mutex_lock(&q->lock);
    while (q->pending_jobs > 0) {
        pthread_cond_wait(&q->all_done, &q->lock);
    }
    pthread_mutex_unlock(&q->lock);
}

/* Wake all sleeping workers (broadcast, not signal) so every idle thread exits */
void queue_shutdown(WorkQueue *q) {
    pthread_mutex_lock(&q->lock);
    q->shutdown = 1;
    pthread_cond_broadcast(&q->has_work);
    pthread_mutex_unlock(&q->lock);
}