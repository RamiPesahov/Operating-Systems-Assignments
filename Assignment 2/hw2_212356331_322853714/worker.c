#include "dispatcher.h"

typedef enum {
    CMD_MSLEEP,
    CMD_INCREMENT,
    CMD_DECREMENT,
    CMD_REPEAT
} CmdType;

typedef struct {
    CmdType type;
    long long arg;
} BasicCmd;

/* Atomically read, update, and rewrite countxx.txt using its per-counter mutex */
static void update_counter_file(int counter_idx, long long delta) {
    if (counter_idx < 0 || counter_idx >= g_num_counters) {
        return;
    }

    char filename[32];
    snprintf(filename, sizeof(filename), "count%02d.txt", counter_idx);

    /* Per-counter lock prevents race conditions while allowing parallel access to other files */
    pthread_mutex_lock(&g_counter_locks[counter_idx]);

    long long val = 0;
    FILE *fp = fopen(filename, "r");
    if (fp != NULL) {
        if (fscanf(fp, "%lld", &val) != 1) {
            val = 0;
        }
        fclose(fp);
    }

    val += delta;

    /* Reopen with "w" to truncate cleanly so shrinking digit counts leave no leftover chars */
    fp = fopen(filename, "w");
    if (fp != NULL) {
        fprintf(fp, "%lld\n", val);
        fclose(fp);
    } else {
        fprintf(stderr, "Error: failed to write counter file %s\n", filename);
    }

    pthread_mutex_unlock(&g_counter_locks[counter_idx]);
}

static void execute_single_cmd(BasicCmd cmd) {
    switch (cmd.type) {
        case CMD_MSLEEP:
            sleep_ms(cmd.arg);
            break;
        case CMD_INCREMENT:
            update_counter_file((int)cmd.arg, 1);
            break;
        case CMD_DECREMENT:
            update_counter_file((int)cmd.arg, -1);
            break;
        case CMD_REPEAT:
            break;
    }
}

/* Parse and execute a worker job line char-by-char (100% reentrant, no strtok) */
static void execute_job(const char *job_line) {
    BasicCmd cmds[MAX_CMDS];
    int num_cmds = 0;

    const char *p = job_line;
    char cmd_word[MAX_WORD_LEN];
    char arg_word[MAX_WORD_LEN];

    /* Skip the leading "worker" keyword */
    p = read_word(p, cmd_word, MAX_WORD_LEN);

    /* Extract all semicolon-separated basic commands */
    while (*p != '\0' && num_cmds < MAX_CMDS) {
        while (*p == ' ' || *p == '\t') {
            p++;
        }
        if (*p == ';') {
            p++;
            continue;
        }
        if (*p == '\0') {
            break;
        }

        p = read_word(p, cmd_word, MAX_WORD_LEN);
        p = read_word(p, arg_word, MAX_WORD_LEN);

        long long val = 0;
        if (cmd_word[0] != '\0' && parse_ll(arg_word, &val)) {
            if (strcmp(cmd_word, "msleep") == 0) {
                cmds[num_cmds++] = (BasicCmd){CMD_MSLEEP, val};
            } else if (strcmp(cmd_word, "increment") == 0) {
                cmds[num_cmds++] = (BasicCmd){CMD_INCREMENT, val};
            } else if (strcmp(cmd_word, "decrement") == 0) {
                cmds[num_cmds++] = (BasicCmd){CMD_DECREMENT, val};
            } else if (strcmp(cmd_word, "repeat") == 0) {
                cmds[num_cmds++] = (BasicCmd){CMD_REPEAT, val};
            }
        }

        /* Advance to the next ';' or end of string */
        while (*p != '\0' && *p != ';') {
            p++;
        }
        if (*p == ';') {
            p++;
        }
    }

    /* Execute commands serially; at most one repeat applies to all remaining commands */
    for (int i = 0; i < num_cmds; i++) {
        if (cmds[i].type == CMD_REPEAT) {
            for (long long r = 0; r < cmds[i].arg; r++) {
                for (int j = i + 1; j < num_cmds; j++) {
                    execute_single_cmd(cmds[j]);
                }
            }
            break;
        } else {
            execute_single_cmd(cmds[i]);
        }
    }
}

/* Append a START or END event to this thread's log file */
static void log_worker_event(const char *log_fname, const char *event,
                             long long timestamp, const char *job_line) {
    FILE *fp = fopen(log_fname, "a");
    if (fp != NULL) {
        fprintf(fp, "TIME %lld: %s job %s\n", timestamp, event, job_line);
        fclose(fp);
    }
}

/* Update shared turnaround statistics inside a critical section */
static void record_job_stats(long long turnaround_ms) {
    pthread_mutex_lock(&g_stats.lock);
    g_stats.job_count++;
    g_stats.sum_turnaround += turnaround_ms;
    if (turnaround_ms < g_stats.min_turnaround) {
        g_stats.min_turnaround = turnaround_ms;
    }
    if (turnaround_ms > g_stats.max_turnaround) {
        g_stats.max_turnaround = turnaround_ms;
    }
    pthread_mutex_unlock(&g_stats.lock);
}

void *worker_main(void *arg) {
    int tid = *(int *)arg;
    char log_fname[32];

    if (g_log_enabled) {
        snprintf(log_fname, sizeof(log_fname), "thread%02d.txt", tid);
        /* Create/truncate thread log file once on startup, then close to avoid FD exhaustion */
        FILE *fp = fopen(log_fname, "w");
        if (fp != NULL) {
            fclose(fp);
        }
    }

    while (1) {
        Job *job = queue_dequeue(&g_queue);
        if (job == NULL) {
            break; /* Dispatcher signaled shutdown and queue is empty */
        }

        if (g_log_enabled) {
            log_worker_event(log_fname, "START", get_elapsed_ms(), job->line);
        }

        execute_job(job->line);

        long long end_time = get_elapsed_ms();
        if (g_log_enabled) {
            log_worker_event(log_fname, "END", end_time, job->line);
        }

        long long turnaround = end_time - job->read_time_ms;
        record_job_stats(turnaround);

        free(job);
        queue_job_done(&g_queue);
    }

    pthread_exit(NULL);
}