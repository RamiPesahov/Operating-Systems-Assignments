#include "dispatcher.h"

/* Supported basic commands inside a single worker job line */
typedef enum {
    CMD_MSLEEP,     /* arg = sleep duration in milliseconds */
    CMD_INCREMENT,  /* arg = counter file index (0 .. g_num_counters - 1) */
    CMD_DECREMENT,  /* arg = counter file index (0 .. g_num_counters - 1) */
    CMD_REPEAT      /* arg = number of times to execute all following commands */
} CmdType;

/* Parsed representation of one basic command and its numeric argument */
typedef struct {
    CmdType type;
    long long arg;
} BasicCmd;

/*
 * Atomically read, update, and rewrite countxx.txt directly on disk using its
 * per-counter mutex. Counters live strictly in files (never cached in RAM).
 */
static void update_counter_file(int counter_idx, long long delta) {
    /* Ignore out-of-range counter indices defensively */
    if (counter_idx < 0 || counter_idx >= g_num_counters) {
        return;
    }

    /*
     * 16 bytes is large enough for every valid HW2 runtime value ("count99.txt"
     * is 12 bytes including '\0'). However, GCC's -Wall checker often analyzes
     * snprintf() locally, sees an int argument that could be up to 11 chars
     * (-2147483648), and may warn about truncation on a 16-byte buffer. Using
     * 32 bytes avoids that warning completely at a cost of 16 stack bytes.
     */
    char filename[32];
    snprintf(filename, sizeof(filename), "count%02d.txt", counter_idx);

    /*
     * Per - counter lock: prevents lost updates / file corruption
     * when two threads target the same counter, while allowing other threads
     * to update different counter files in parallel.
     */
    pthread_mutex_lock(&g_counter_locks[counter_idx]);

    /* Read the current integer value from disk */
    long long val = 0;
    FILE *fp = fopen(filename, "r");
    if (fp != NULL) {
        if (fscanf(fp, "%lld", &val) != 1) {
            val = 0;
        }
        fclose(fp);
    }

    /* Apply the increment (+1) or decrement (-1) */
    val += delta;

    /*
     * Reopen with "w" to truncate the file cleanly before writing.
     * Truncating ensures that shrinking digit counts (e.g., 10 -> 9 or -1 -> 0)
     * never leave leftover trailing characters from the previous value.
     */
    fp = fopen(filename, "w");
    if (fp != NULL) {
        fprintf(fp, "%lld\n", val);
        fclose(fp);
    } else {
        fprintf(stderr, "Error: failed to write counter file %s\n", filename);
    }

    /* Release the lock so other workers waiting on this counter can proceed */
    pthread_mutex_unlock(&g_counter_locks[counter_idx]);
}

/* Execute one non-repeat basic command */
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
            /* Repeat control flow is handled at the job level in execute_job() */
            break;
    }
}

/*
 * Parse and execute a worker job line char-by-char.
 * We parse all commands into a local array first so that a "repeat N" command
 */
static void execute_job(const char *job_line) {

    BasicCmd cmds[MAX_CMDS];
    int num_cmds = 0;

    const char *p = job_line;
    char cmd_word[MAX_LINE_LEN + 1];
    char arg_word[MAX_LINE_LEN + 1];

    /* Skip the leading "worker" keyword at the start of the job line */
    p = read_word(p, cmd_word, MAX_LINE_LEN + 1);

    /* Extract all semicolon-separated basic commands into cmds[] */
    while (*p != '\0' && num_cmds < MAX_CMDS) {
        /* Skip leading whitespace before the next command */
        while (*p == ' ' || *p == '\t') {
            p++;
        }
        /* Skip empty segments such as consecutive semicolons (";;") */
        if (*p == ';') {
            p++;
            continue;
        }
        if (*p == '\0') {
            break;
        }

        /* Read the command name and its argument */
        p = read_word(p, cmd_word, MAX_LINE_LEN + 1);
        p = read_word(p, arg_word, MAX_LINE_LEN + 1);

        /* Record only recognized commands that have a valid base-10 integer arg */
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

        /* Advance past any trailing whitespace/tokens to the next ';' or end of line */
        while (*p != '\0' && *p != ';') {
            p++;
        }
        if (*p == ';') {
            p++;
        }
    }

    /*
     * Execute commands serially in order.
     * Per item, a job line contains at most one "repeat N", which repeats all
     * commands following it N times, then finishes the job.
     */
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

/* Append a START or END event to this thread's private log file (threadxx.txt) */
static void log_worker_event(const char *log_fname, const char *event,
                             long long timestamp, const char *job_line) {
    FILE *fp = fopen(log_fname, "a");
    if (fp != NULL) {
        fprintf(fp, "TIME %lld: %s job %s\n", timestamp, event, job_line);
        fclose(fp);
    }
}

/*
 * Update shared turnaround statistics inside a critical section protected by g_stats */
static void record_job_stats(long long turnaround_ms) {
    pthread_mutex_lock(&g_stats.lock);

    /* First completed job initializes both min and max directly */
    if (g_stats.job_count == 0) {
        g_stats.min_turnaround = turnaround_ms;
        g_stats.max_turnaround = turnaround_ms;
    } else {
        if (turnaround_ms < g_stats.min_turnaround) {
            g_stats.min_turnaround = turnaround_ms;
        }
        if (turnaround_ms > g_stats.max_turnaround) {
            g_stats.max_turnaround = turnaround_ms;
        }
    }

    g_stats.job_count++;
    g_stats.sum_turnaround += turnaround_ms;

    pthread_mutex_unlock(&g_stats.lock);
}

/* Entry point for each worker thread in the fixed thread pool */
void *worker_main(void *arg) {
    /* Read this thread's ID assigned in main()'s thread_ids[] array */
    int tid = *(int *)arg;
    char log_fname[32];

    if (g_log_enabled) {
        snprintf(log_fname, sizeof(log_fname), "thread%02d.txt", tid);
        /*
         * Create/truncate thread log file once on startup so even idle threads
         * produce an empty log file, then close immediately.
         */
        FILE *fp = fopen(log_fname, "w");
        if (fp != NULL) {
            fclose(fp);
        }
    }

    /* Worker pool loop: repeatedly pull and execute jobs until dispatcher shuts down */
    while (1) {
        /* Blocks on has_work conditional variable without busy-waiting when the queue is empty */
        Job *job = queue_dequeue(&g_queue);
        if (job == NULL) {
            break; /* Dispatcher signaled shutdown and no queued jobs remain */
        }

        /* Log job start right before executing its commands */
        if (g_log_enabled) {
            log_worker_event(log_fname, "START", get_elapsed_ms(), job->line);
        }

        execute_job(job->line);

        /* Capture end real time once so END log and turnaround calculation match */
        long long end_time = get_elapsed_ms();
        if (g_log_enabled) {
            log_worker_event(log_fname, "END", end_time, job->line);
        }

        /* Turnaround = time from dispatcher reading the line to worker finishing it */
        long long turnaround = end_time - job->read_time_ms;
        record_job_stats(turnaround);

        /* Free the heap-allocated Job node created in queue_enqueue() */
        free(job);

        /*
         * Notify the queue after logging and updating stats so dispatcher_wait
         * cannot wake up before this job is completely finished.
         */
        queue_job_done(&g_queue);
    }

    pthread_exit(NULL);
}