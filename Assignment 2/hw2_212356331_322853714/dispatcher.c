#include "dispatcher.h"

/* Global shared state definitions */
struct timespec g_start_time;
int g_num_threads = 0;
int g_num_counters = 0;
int g_log_enabled = 0;
WorkQueue g_queue;
Stats g_stats;
pthread_mutex_t g_counter_locks[MAX_COUNTERS];

/* Return monotonic wall time elapsed since program start in milliseconds */
long long get_elapsed_ms(void) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (now.tv_sec - g_start_time.tv_sec) * 1000LL +
           (now.tv_nsec - g_start_time.tv_nsec) / 1000000LL;
}

/* Put calling thread to sleep for ms milliseconds without busy waiting */
void sleep_ms(long long ms) {
    if (ms <= 0) {
        return;
    }
    struct timespec req, rem;
    req.tv_sec  = ms / 1000;
    req.tv_nsec = (ms % 1000) * 1000000L;
    while (nanosleep(&req, &rem) == -1 && errno == EINTR) {
        req = rem;
    }
}

/* Skip spaces/tabs and read one token char-by-char until space, tab, ';', or '\0' */
const char *read_word(const char *p, char *out_word, int max_len) {
    while (*p == ' ' || *p == '\t') {
        p++;
    }
    int i = 0;
    while (*p != '\0' && *p != ' ' && *p != '\t' && *p != ';') {
        if (i < max_len - 1) {
            out_word[i++] = *p;
        }
        p++;
    }
    out_word[i] = '\0';
    return p;
}

/* Parse a base-10 signed integer char-by-char; returns 1 on success, 0 on error */
int parse_ll(const char *s, long long *out_val) {
    if (*s == '\0') {
        return 0;
    }

    int sign = 1;
    if (*s == '-') {
        sign = -1;
        s++;
    }
    if (*s < '0' || *s > '9') {
        return 0;
    }

    long long val = 0;
    while (*s >= '0' && *s <= '9') {
        val = val * 10 + (*s - '0');
        s++;
    }
    if (*s != '\0') {
        return 0;
    }

    *out_val = val * sign;
    return 1;
}

/* Copy up to max_len characters (excluding '\0') char-by-char */
void copy_line(char *dst, const char *src, int max_len) {
    int i = 0;
    while (i < max_len && src[i] != '\0') {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
}

/* Strip trailing '\r' or '\n' in place */
static void strip_newline(char *s) {
    char *p = s;
    while (*p != '\0') {
        if (*p == '\n' || *p == '\r') {
            *p = '\0';
            break;
        }
        p++;
    }
}

/* Create count00.txt .. count(N-1).txt initialized to 0 and init their mutexes */
static void init_counter_files(void) {
    for (int i = 0; i < g_num_counters; i++) {
        pthread_mutex_init(&g_counter_locks[i], NULL);

        char filename[32];
        snprintf(filename, sizeof(filename), "count%02d.txt", i);
        FILE *fp = fopen(filename, "w");
        if (fp == NULL) {
            fprintf(stderr, "Error: failed to create counter file %s\n", filename);
            exit(EXIT_FAILURE);
        }
        fprintf(fp, "%lld\n", 0LL);
        fclose(fp);
    }
}

/* Write final wall-clock and turnaround statistics to stats.txt */
static void write_stats_file(long long total_time_ms) {
    FILE *fp = fopen("stats.txt", "w");
    if (fp == NULL) {
        fprintf(stderr, "Error: failed to open stats.txt\n");
        return;
    }

    long long min_t = (g_stats.job_count > 0) ? g_stats.min_turnaround : 0;
    long long max_t = (g_stats.job_count > 0) ? g_stats.max_turnaround : 0;
    double avg_t    = (g_stats.job_count > 0)
                        ? (double)g_stats.sum_turnaround / (double)g_stats.job_count
                        : 0.0;

    fprintf(fp, "total running time: %lld milliseconds\n", total_time_ms);
    fprintf(fp, "sum of jobs turnaround time: %lld milliseconds\n", g_stats.sum_turnaround);
    fprintf(fp, "min job turnaround time: %lld milliseconds\n", min_t);
    fprintf(fp, "average job turnaround time: %f milliseconds\n", avg_t);
    fprintf(fp, "max job turnaround time: %lld milliseconds\n", max_t);
    fclose(fp);
}

int main(int argc, char *argv[]) {
    /* Capture start time before initialization */
    clock_gettime(CLOCK_MONOTONIC, &g_start_time);

    if (argc != 5) {
        fprintf(stderr, "Usage: %s cmdfile.txt num_threads num_counters log_enabled\n", argv[0]);
        return EXIT_FAILURE;
    }

    const char *cmdfile = argv[1];
    long long n_threads_ll = 0;
    long long n_counters_ll = 0;
    long long log_ll = 0;

    if (!parse_ll(argv[2], &n_threads_ll) ||
        !parse_ll(argv[3], &n_counters_ll) ||
        !parse_ll(argv[4], &log_ll) ||
        n_threads_ll < 0 || n_threads_ll > MAX_THREADS ||
        n_counters_ll < 0 || n_counters_ll > MAX_COUNTERS ||
        (log_ll != 0 && log_ll != 1)) {
        fprintf(stderr, "Error: invalid command line arguments\n");
        return EXIT_FAILURE;
    }

    g_num_threads  = (int)n_threads_ll;
    g_num_counters = (int)n_counters_ll;
    g_log_enabled  = (int)log_ll;

    FILE *cmd_fp = fopen(cmdfile, "r");
    if (cmd_fp == NULL) {
        fprintf(stderr, "Error: failed to open command file %s\n", cmdfile);
        return EXIT_FAILURE;
    }

    FILE *disp_log = NULL;
    if (g_log_enabled) {
        disp_log = fopen("dispatcher.txt", "w");
        if (disp_log == NULL) {
            fprintf(stderr, "Error: failed to open dispatcher.txt\n");
            fclose(cmd_fp);
            return EXIT_FAILURE;
        }
    }

    /* Initialize stats, counter files, and shared FIFO work queue */
    g_stats.job_count = 0;
    g_stats.sum_turnaround = 0;
    g_stats.min_turnaround = LLONG_MAX;
    g_stats.max_turnaround = 0;
    pthread_mutex_init(&g_stats.lock, NULL);

    init_counter_files();
    queue_init(&g_queue);

    /* Spawn the fixed worker thread pool once during initialization */
    static pthread_t threads[MAX_THREADS];
    static int thread_ids[MAX_THREADS];

    for (int i = 0; i < g_num_threads; i++) {
        thread_ids[i] = i;
        if (pthread_create(&threads[i], NULL, worker_main, &thread_ids[i]) != 0) {
            fprintf(stderr, "Error: pthread_create failed for thread %d\n", i);
            exit(EXIT_FAILURE);
        }
    }

    /* Dispatcher main loop: read and handle commands line by line */
    char line[MAX_LINE_LEN + 4];
    while (fgets(line, sizeof(line), cmd_fp) != NULL) {
        strip_newline(line);

        char first_word[MAX_WORD_LEN];
        const char *p = read_word(line, first_word, MAX_WORD_LEN);
        if (first_word[0] == '\0') {
            continue; /* Skip blank lines */
        }

        long long read_time = get_elapsed_ms();
        if (g_log_enabled) {
            fprintf(disp_log, "TIME %lld: read cmd line: %s\n", read_time, line);
            fflush(disp_log);
        }

        if (strcmp(first_word, "dispatcher_msleep") == 0) {
            char arg_word[MAX_WORD_LEN];
            long long ms = 0;
            read_word(p, arg_word, MAX_WORD_LEN);
            if (parse_ll(arg_word, &ms)) {
                sleep_ms(ms);
            }
        } else if (strcmp(first_word, "dispatcher_wait") == 0) {
            queue_wait_all(&g_queue);
        } else if (strcmp(first_word, "worker") == 0) {
            if (g_num_threads == 0) {
                fprintf(stderr, "Error: worker job received with num_threads == 0\n");
                exit(EXIT_FAILURE);
            }
            queue_enqueue(&g_queue, line, read_time);
        }
    }

    /* Wait for all pending jobs to complete, then shut down and join workers */
    queue_wait_all(&g_queue);
    queue_shutdown(&g_queue);

    for (int i = 0; i < g_num_threads; i++) {
        pthread_join(threads[i], NULL);
    }

    long long total_time = get_elapsed_ms();
    write_stats_file(total_time);

    /* Release resources */
    fclose(cmd_fp);
    if (disp_log != NULL) {
        fclose(disp_log);
    }
    queue_destroy(&g_queue);
    pthread_mutex_destroy(&g_stats.lock);
    for (int i = 0; i < g_num_counters; i++) {
        pthread_mutex_destroy(&g_counter_locks[i]);
    }

    return EXIT_SUCCESS;
}