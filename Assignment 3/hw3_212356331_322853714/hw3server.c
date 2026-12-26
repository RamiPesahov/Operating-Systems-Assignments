// hw3server.c - multithreaded TCP chat server
// Usage: hw3server port
//
// How it works:
// - The main thread sits in an accept() loop waiting for new clients.
// - Each accepted client gets its own thread so the server can read messages
//   from all clients at the same time while still accepting new connections.
// - All threads share the clients[] array, so we protect it with one mutex
//   (clients_lock). We don't need condition variables or semaphores because
//   every thread simply blocks on socket I/O (accept or read).

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <signal.h>
#include <unistd.h>
#include <pthread.h>
#include <sys/types.h>    // system types like ssize_t (for read/write) and socklen_t (for accept);
                          // older POSIX/BSD systems require including it before <sys/socket.h>
#include <sys/socket.h>   // core BSD socket API: socket(), bind(), listen(), accept(), setsockopt()
#include <netinet/in.h>   // IPv4 structures and constants: struct sockaddr_in, INADDR_ANY,
                          // INET_ADDRSTRLEN, and byte-order converters htonl() / htons()
#include <arpa/inet.h>    // IP address conversion functions, specifically inet_ntop()
#include "common.h"

// Data we keep for each connected client in the shared array
typedef struct {
    int  active;                   // 1 if this slot is taken by a client, 0 if free
    int  has_name;                 // 0 until we receive the client's name (first line)
    int  fd;                       // socket descriptor returned by accept()
    char name[MAX_NAME + 1];       // client name (+1 for '\0')
    // INET_ADDRSTRLEN (from <netinet/in.h>) is 16: enough for "255.255.255.255" + '\0'
    char addr[INET_ADDRSTRLEN];    // client IPv4 address as a readable string
} client_t;

// Global array of clients (all fields start as 0)
static client_t        clients[MAX_CLIENTS];
// Mutex that protects clients[] and makes sure two threads don't write
// to the same client socket at the same time
static pthread_mutex_t clients_lock = PTHREAD_MUTEX_INITIALIZER;

// Write all len bytes to fd.
// TCP write() is allowed to send fewer bytes than we asked for, so we loop
// until everything is sent (and retry if interrupted by a signal).
// Returns 0 on success, -1 on error.
static int write_all(int fd, const char *buf, size_t len)
{
    while (len > 0) {
        // ssize_t (from <sys/types.h>) is a signed size type so write() can
        // return either the number of bytes written (>= 0) or -1 on error
        ssize_t n = write(fd, buf, len);
        if (n < 0) {
            if (errno == EINTR)
                continue;          // interrupted by signal, just retry
            return -1;
        }
        if (n == 0)
            return -1;
        buf += n;
        len -= (size_t)n;
    }
    return 0;
}

// Read one '\n'-terminated line from a TCP socket.
// Because TCP is a stream of bytes (not separate messages), a single read()
// could return half a line or two lines stuck together. Reading 1 byte at a
// time until '\n' makes sure we stop at the exact end of each message.
// Returns: 1 if we got a line, 0 if the client disconnected, -1 on error.
static int read_line(int fd, char *buf, size_t max_len)
{
    size_t i = 0;
    char c;

    while (1) {
        // ssize_t (from <sys/types.h>) holds bytes read, 0 on EOF, or -1 on error
        ssize_t n = read(fd, &c, 1);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        if (n == 0) {
            // Peer closed the socket (TCP FIN).
            // If we already read some characters before EOF, return them as a line.
            if (i > 0) {
                buf[i] = '\0';
                return 1;
            }
            return 0;
        }
        if (c == '\n') {
            // Strip '\r' too in case the line ended with "\r\n"
            if (i > 0 && buf[i - 1] == '\r')
                i--;
            buf[i] = '\0';
            return 1;
        }
        // Store the character if there is still room; extra chars are ignored
        // until '\n' so we stay synced for the next line
        if (i < max_len - 1)
            buf[i++] = c;
    }
}

// Create an IPv4 TCP socket, bind it to the port, and start listening.
// Returns the listening socket fd, or -1 if something fails.
static int open_listen_socket(int port)
{
    // struct sockaddr_in (from <netinet/in.h>) holds an IPv4 address + TCP port
    struct sockaddr_in sa;
    int opt = 1;
    int fd  = socket(AF_INET, SOCK_STREAM, 0);

    if (fd == -1)
        return -1;

    // SO_REUSEADDR lets us restart the server right away on the same port
    // without getting "Address already in use"
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    // Fill the IPv4 address struct for bind() using <netinet/in.h> helpers:
    // - INADDR_ANY (0.0.0.0) means accept connections on any local IP interface.
    // - htonl() ("host to network long", 32-bit) and htons() ("host to network
    //   short", 16-bit) convert numbers from our CPU's byte order to network
    //   byte order (big-endian) so all machines interpret the IP/port the same way.
    memset(&sa, 0, sizeof(sa));
    sa.sin_family      = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_ANY);
    sa.sin_port        = htons((unsigned short)port);

    if (bind(fd, (struct sockaddr *)&sa, sizeof(sa)) == -1 ||
        listen(fd, BACKLOG) == -1) {
        close(fd);
        return -1;
    }
    return fd;
}

// Forward one message from 'sender':
// - If it starts with '@', it's a whisper ("@friend msg"): send only to "friend".
// - Otherwise, it's a normal message: send to all connected clients (including sender).
// In both cases we add "sender: " before the original incoming message.
static void forward_message(const char *sender, const char *line)
{
    char out[MAX_NAME + MAX_MSG + 8];
    char target[MAX_NAME + 1];
    int  is_whisper = (line[0] == '@');
    int  out_len, i;
    size_t send_len;

    if (is_whisper) {
        // Copy the destination name: everything between '@' and the first space
        int j = 0;
        while (line[1 + j] != '\0' && line[1 + j] != ' ' && j < MAX_NAME) {
            target[j] = line[1 + j];
            j++;
        }
        target[j] = '\0';
    }

    out_len = snprintf(out, sizeof(out), "%s: %s\n", sender, line);
    if (out_len < 0)
        return;
    send_len = ((size_t)out_len >= sizeof(out)) ? sizeof(out) - 1 : (size_t)out_len;

    // Hold the mutex while iterating and writing so:
    // 1. No client disconnects and closes its fd while we're writing to it.
    // 2. Two threads sending at the same time won't mix their bytes together.
    pthread_mutex_lock(&clients_lock);
    for (i = 0; i < MAX_CLIENTS; i++) {
        // Skip empty slots and clients that connected but haven't sent their name yet
        if (!clients[i].active || !clients[i].has_name)
            continue;
        if (is_whisper && strcmp(clients[i].name, target) != 0)
            continue;

        // If a client already disconnected, write_all fails and we ignore it here;
        // that client's own thread will notice on read() and clean it up.
        write_all(clients[i].fd, out, send_len);
    }
    pthread_mutex_unlock(&clients_lock);
}

// Runs in a separate thread for each connected client.
// arg points to this client's slot inside clients[].
static void *client_thread(void *arg)
{
    client_t *c = (client_t *)arg;
    char line[MAX_MSG + 2];   // +2 for optional '\r' and '\0'
    char name[MAX_NAME + 1];

    // Step 1: The first line the client sends after connecting is its name.
    // If it disconnects before sending a name, just close the socket and free the slot.
    if (read_line(c->fd, line, sizeof(line)) <= 0) {
        pthread_mutex_lock(&clients_lock);
        close(c->fd);
        c->fd     = -1;
        c->active = 0;
        pthread_mutex_unlock(&clients_lock);
        return NULL;
    }

    // Save a local copy of the name so we can pass it to forward_message without locking
    strncpy(name, line, MAX_NAME);
    name[MAX_NAME] = '\0';

    // Step 2: Register the client's name in the shared table and announce it
    pthread_mutex_lock(&clients_lock);
    strcpy(c->name, name);
    c->has_name = 1;
    printf("client %s connected from %s\n", c->name, c->addr);
    pthread_mutex_unlock(&clients_lock);

    // Step 3: Keep reading messages from this client until it disconnects
    while (read_line(c->fd, line, sizeof(line)) > 0) {
        forward_message(name, line);
    }

    // Step 4: read_line returned <= 0, which means the client disconnected.
    // Print the disconnect message, close the socket, and mark the slot free.
    pthread_mutex_lock(&clients_lock);
    printf("client %s disconnected\n", c->name);
    c->has_name = 0;
    close(c->fd);
    c->fd     = -1;
    c->active = 0;
    pthread_mutex_unlock(&clients_lock);

    return NULL;
}

int main(int argc, char **argv)
{
    int port, listen_fd;

    if (argc != 2) {
        fprintf(stderr, "usage: %s port\n", argv[0]);
        return 1;
    }

    // Make sure the port is a valid TCP port (1..65535)
    port = atoi(argv[1]);
    if (port <= 0 || port > 65535) {
        fprintf(stderr, "invalid port: %s\n", argv[1]);
        return 1;
    }

    // Flush stdout after every newline (useful if output is redirected to a file)
    setvbuf(stdout, NULL, _IOLBF, 0);

    // Ignore SIGPIPE so writing to a client that closed its socket returns -1
    // instead of crashing the whole server
    signal(SIGPIPE, SIG_IGN);

    listen_fd = open_listen_socket(port);
    if (listen_fd == -1) {
        perror("open_listen_socket");
        return 1;
    }

    // Main loop: accept new connections and give each one its own thread
    while (1) {
        // struct sockaddr_in (from <netinet/in.h>) receives the connecting client's IP/port.
        // socklen_t (from <sys/types.h>/<sys/socket.h>) is the required length type for accept().
        struct sockaddr_in sa;
        socklen_t sa_len = sizeof(sa);
        pthread_t tid;
        int client_fd, slot, i;

        // accept() blocks until a client finishes the TCP 3-way handshake,
        // and returns a new socket just for that client (listen_fd stays open)
        client_fd = accept(listen_fd, (struct sockaddr *)&sa, &sa_len);
        if (client_fd == -1) {
            if (errno == EINTR)
                continue;
            perror("accept");
            continue;
        }

        // Look for an unused slot in clients[] under the lock
        pthread_mutex_lock(&clients_lock);
        slot = -1;
        for (i = 0; i < MAX_CLIENTS; i++) {
            if (!clients[i].active) {
                slot = i;
                memset(&clients[i], 0, sizeof(clients[i]));
                clients[i].active = 1;
                clients[i].fd     = client_fd;
                // inet_ntop() ("network to presentation", from <arpa/inet.h>) converts
                // the client's binary 32-bit IPv4 address (sa.sin_addr) into a text
                // string like "127.0.0.1" so we can print it later
                inet_ntop(AF_INET, &sa.sin_addr, clients[i].addr, sizeof(clients[i].addr));
                break;
            }
        }
        pthread_mutex_unlock(&clients_lock);

        // If all 16 slots are full, reject the extra connection
        if (slot == -1) {
            close(client_fd);
            continue;
        }

        // Create a worker thread for this client
        if (pthread_create(&tid, NULL, client_thread, &clients[slot]) != 0) {
            perror("pthread_create");
            pthread_mutex_lock(&clients_lock);
            close(clients[slot].fd);
            clients[slot].fd     = -1;
            clients[slot].active = 0;
            pthread_mutex_unlock(&clients_lock);
            continue;
        }

        // Detach the thread so its resources are cleaned up automatically
        // when it finishes (since main never calls pthread_join on it)
        pthread_detach(tid);
    }

    close(listen_fd);
    return 0;
}