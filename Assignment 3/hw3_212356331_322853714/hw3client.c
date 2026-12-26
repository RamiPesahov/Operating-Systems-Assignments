// hw3client.c - multithreaded TCP chat client
// Usage: hw3client addr port name
//
// How it works:
// - We use two threads so incoming messages from the server show up right away,
//   even while the user is in the middle of typing a line:
//     1. receiver_thread: reads from the server socket and prints to stdout.
//     2. main thread:     reads lines from stdin and sends them to the server.
// - One mutex (io_lock) protects the 'exiting' flag and stdout during "!exit".

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <signal.h>
#include <unistd.h>
#include <pthread.h>
#include <sys/types.h>    // system types like ssize_t (for read/write);
                          // older POSIX/BSD systems require including it before <sys/socket.h>
#include <sys/socket.h>   // core BSD socket API: socket(), connect(), shutdown()
#include <netdb.h>        // getaddrinfo(), freeaddrinfo(), struct addrinfo for resolving
                          // IP addresses or hostnames (DNS) into socket addresses;
                          // this handles the IPv4 struct for us, so <netinet/in.h> and
                          // <arpa/inet.h> aren't needed in the client
#include "common.h"

static int             sock_fd = -1; // socket connected to the server
static int             exiting = 0;  // becomes 1 when user types "!exit"
static pthread_mutex_t io_lock = PTHREAD_MUTEX_INITIALIZER;

// Write all len bytes to fd (used for both the socket and stdout)
static int write_all(int fd, const char *buf, size_t len)
{
    while (len > 0) {
        // ssize_t (from <sys/types.h>) is a signed size type for bytes written or -1 on error
        ssize_t n = write(fd, buf, len);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        if (n == 0)
            return -1;
        buf += n;
        len -= (size_t)n;
    }
    return 0;
}

// Resolve addr:port and open a TCP connection to the server.
// Using getaddrinfo() works for both IP addresses ("127.0.0.1") and
// hostnames ("localhost"). Returns the socket fd or -1 on failure.
static int connect_to_server(const char *addr, const char *port)
{
    // struct addrinfo (from <netdb.h>) holds a linked list of candidate socket addresses
    struct addrinfo hints, *res, *p;
    int fd = -1;

    memset(&hints, 0, sizeof(hints));
    hints.ai_family   = AF_INET;      // IPv4
    hints.ai_socktype = SOCK_STREAM;  // TCP

    // getaddrinfo() (from <netdb.h>) converts addr + port strings into ready-to-use
    // binary socket addresses (using DNS if addr is a hostname)
    if (getaddrinfo(addr, port, &hints, &res) != 0)
        return -1;

    // Try the resolved addresses until connect() succeeds (completes 3-way handshake).
    // The OS automatically chooses a free client source port (1024-65535).
    for (p = res; p != NULL; p = p->ai_next) {
        fd = socket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (fd == -1)
            continue;
        if (connect(fd, p->ai_addr, p->ai_addrlen) == 0)
            break;
        close(fd);
        fd = -1;
    }

    // freeaddrinfo() (from <netdb.h>) frees the linked list allocated by getaddrinfo()
    freeaddrinfo(res);
    return fd;
}

// Background thread: reads incoming messages from the server and prints them as-is
static void *receiver_thread(void *arg)
{
    char buf[MAX_NAME + MAX_MSG + 16];
    (void)arg;

    while (1) {
        // ssize_t (from <sys/types.h>) holds bytes read, 0 on server close, or -1 on error
        ssize_t n = read(sock_fd, buf, sizeof(buf));
        if (n < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (n == 0)
            break; // server closed the connection

        // Lock io_lock so we don't print anything after "!exit" sets exiting = 1
        pthread_mutex_lock(&io_lock);
        if (!exiting)
            write_all(STDOUT_FILENO, buf, (size_t)n);
        pthread_mutex_unlock(&io_lock);
    }

    // If the server went down while main() is still waiting on fgets(stdin),
    // exit the whole program so the client doesn't hang
    pthread_mutex_lock(&io_lock);
    if (!exiting) {
        pthread_mutex_unlock(&io_lock);
        close(sock_fd);
        exit(0);
    }
    pthread_mutex_unlock(&io_lock);
    return NULL;
}

int main(int argc, char **argv)
{
    pthread_t recv_tid;
    char hello[MAX_NAME + 2]; // up to 256 name chars + '\n' + '\0'
    char line[MAX_MSG + 3];   // up to 256 msg chars + '\r' + '\n' + '\0'
    int port;

    if (argc != 4) {
        fprintf(stderr, "usage: %s addr port name\n", argv[0]);
        return 1;
    }

    port = atoi(argv[2]);
    if (port <= 0 || port > 65535) {
        fprintf(stderr, "invalid port: %s\n", argv[2]);
        return 1;
    }

    // Don't crash on SIGPIPE if the server closes the connection mid-write
    signal(SIGPIPE, SIG_IGN);

    // Step 1: Connect to the server
    sock_fd = connect_to_server(argv[1], argv[2]);
    if (sock_fd == -1) {
        fprintf(stderr, "cannot connect to %s:%s\n", argv[1], argv[2]);
        return 1;
    }

    // Step 2: Tell the server our name as the very first line
    snprintf(hello, sizeof(hello), "%.*s\n", MAX_NAME, argv[3]);
    if (write_all(sock_fd, hello, strlen(hello)) == -1) {
        close(sock_fd);
        return 1;
    }

    // Step 3: Start the receiver thread to display server messages in parallel
    if (pthread_create(&recv_tid, NULL, receiver_thread, NULL) != 0) {
        perror("pthread_create");
        close(sock_fd);
        return 1;
    }

    // Step 4: Read user lines from stdin and send them to the server
    while (fgets(line, sizeof(line), stdin) != NULL) {
        size_t len = strlen(line);
        char out[MAX_MSG + 4];
        int is_exit;

        // Remove trailing '\n' (and '\r' if present) before checking "!exit"
        if (len > 0 && line[len - 1] == '\n')
            line[--len] = '\0';
        if (len > 0 && line[len - 1] == '\r')
            line[--len] = '\0';

        is_exit = (strcmp(line, "!exit") == 0);
        snprintf(out, sizeof(out), "%s\n", line);

        // Set exiting before sending "!exit" so receiver_thread won't print
        // the server's echo of "!exit" after we print "client exiting"
        if (is_exit) {
            pthread_mutex_lock(&io_lock);
            exiting = 1;
            pthread_mutex_unlock(&io_lock);
        }

        // Send the line to the server (normal, whisper, or "!exit")
        if (write_all(sock_fd, out, strlen(out)) == -1) {
            close(sock_fd);
            return 1;
        }

        if (is_exit) {
            pthread_mutex_lock(&io_lock);
            printf("client exiting\n");
            fflush(stdout);
            pthread_mutex_unlock(&io_lock);
            break;
        }
    }

    // Half-close the write side first (sends TCP FIN to the server).
    // That way the server finishes reading our last line ("!exit"), broadcasts it,
    // sees EOF, and closes its side—which lets receiver_thread finish cleanly.
    shutdown(sock_fd, SHUT_WR);
    pthread_join(recv_tid, NULL);
    close(sock_fd);
    return 0;
}