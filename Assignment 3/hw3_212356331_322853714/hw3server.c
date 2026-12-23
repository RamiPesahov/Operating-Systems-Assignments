/*
  hw3server.c - chat server.
 
  Usage: hw3server port
 
  select() watches the listening socket and all client sockets at once, 
  so new connections are accepted while messages from the connected clients are being handled.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include "common.h"

// State kept for every connected client.

typedef struct {
    int    fd;                     // client socket, -1 once disconnected   
    int    has_name;               // 0 until the name line has arrived     
    char   name[MAX_NAME];         // client name                           
    char   addr[INET_ADDRSTRLEN];  // client IP address as text             
    char   buf[MAX_LINE + 1];      // bytes received, not yet a full line   
    size_t len;                    // number of bytes currently in buf      

} client_t;

static client_t clients[MAX_CLIENTS];
static int      client_count = 0;

// Send exactly len bytes (send() may send less). Returns 0 or -1. 
static int send_all(int fd, const char *data, size_t len)
{
    while (len > 0) {
        // MSG_NOSIGNAL: a closed peer gives an error instead of SIGPIPE
        ssize_t n = send(fd, data, len, MSG_NOSIGNAL);
        if (n <= 0)
            return -1;
        data += n;
        len  -= (size_t)n;
    }
    return 0;
}

// Create a TCP socket, bind it to the port and start listening. 
static int open_listen_socket(int port)
{
    struct sockaddr_in sa;
    int opt = 1;
    int fd  = socket(AF_INET, SOCK_STREAM, 0);

    if (fd == -1)
        return -1;

    // allow restarting the server immediately on the same port
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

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

// Accept a pending connection and add it to the clients table.
static void accept_client(int listen_fd)
{
    struct sockaddr_in sa;
    socklen_t sa_len = sizeof(sa);
    client_t *c;
    int fd = accept(listen_fd, (struct sockaddr *)&sa, &sa_len);

    if (fd == -1)
        return;

    // refuse the connection if the table (or the fd_set) is full
    if (client_count >= MAX_CLIENTS || fd >= FD_SETSIZE) {
        close(fd);
        return;
    }

    c = &clients[client_count++];
    memset(c, 0, sizeof(*c));
    c->fd = fd;
    inet_ntop(AF_INET, &sa.sin_addr, c->addr, sizeof(c->addr));
    // "connected" is printed later, when the client's name arrives
}

// Mark a client as disconnected. The table is compacted by the main loop.
static void drop_client(client_t *c)
{
    if (c->has_name)
        printf("client %s disconnected\n", c->name);
    close(c->fd);
    c->fd = -1;
}

/*
  Forward one message of client src.
  Normal message: sent to all clients, including the sender.
  Whisper ("@friend msg"): sent only to the client named "friend".
  In both cases the prefix "sourcename: " is added to the original text.
 */

static void forward_message(const client_t *src, const char *line)
{
    char   out[MAX_NAME + MAX_LINE + 4];
    char   target[MAX_NAME] = "";
    int    whisper = (line[0] == '@');
    size_t out_len;
    int    i;

    if (whisper) {
        // the destination name is the text between '@' and the first space
        size_t n = strcspn(line + 1, " ");
        if (n >= MAX_NAME)
            n = MAX_NAME - 1;
        memcpy(target, line + 1, n);
        target[n] = '\0';
    }

    out_len = (size_t)snprintf(out, sizeof(out), "%s: %s\n", src->name, line);

    for (i = 0; i < client_count; i++) {
        client_t *dst = &clients[i];
        if (dst->fd == -1 || !dst->has_name)
            continue;                     // gone, or not identified yet
        if (whisper && strcmp(dst->name, target) != 0)
            continue;                     // whisper for somebody else
        // a failed send is ignored: the disconnection is detected on read 
        send_all(dst->fd, out, out_len);
    }
}

// Handle one complete line received from client c.
static void handle_line(client_t *c, const char *line)
{
    if (!c->has_name) {
        // the first line of a connection is the client name
        strncpy(c->name, line, MAX_NAME - 1);
        c->name[MAX_NAME - 1] = '\0';
        c->has_name = 1;
        printf("client %s connected from %s\n", c->name, c->addr);
    } else {
        forward_message(c, line);
    }
}

/*
  Read whatever is available from client c and handle every complete line.
  TCP is a byte stream, so one recv() may hold several lines or only part
  of a line; the remainder stays in c->buf until the rest arrives.
 */

static void read_client(client_t *c)
{
    char   *start, *nl;
    ssize_t n = recv(c->fd, c->buf + c->len, MAX_LINE - c->len, 0);

    if (n <= 0) {                         // 0: closed by peer, -1: error
        drop_client(c);
        return;
    }
    c->len += (size_t)n;

    start = c->buf;
    while ((nl = memchr(start, '\n', c->len - (size_t)(start - c->buf))) != NULL) {
        *nl = '\0';
        if (nl > start && nl[-1] == '\r') // tolerate "\r\n" line endings
            nl[-1] = '\0';
        handle_line(c, start);
        start = nl + 1;
    }

    // move the unfinished line to the beginning of the buffer
    c->len -= (size_t)(start - c->buf);
    memmove(c->buf, start, c->len);

    // a line longer than the buffer is handled as it is
    if (c->len == MAX_LINE) {
        c->buf[MAX_LINE] = '\0';
        handle_line(c, c->buf);
        c->len = 0;
    }
}

// Remove the disconnected clients (fd == -1) from the table.
static void compact_clients(void)
{
    int i, kept = 0;

    for (i = 0; i < client_count; i++)
        if (clients[i].fd != -1)
            clients[kept++] = clients[i];
    client_count = kept;
}

int main(int argc, char **argv)
{
    int listen_fd;

    if (argc != 2) {
        fprintf(stderr, "usage: %s port\n", argv[0]);
        return 1;
    }

    // make the output appear immediately, also when it is redirected
    setvbuf(stdout, NULL, _IOLBF, 0);

    // do not die when writing to a client that already disconnected
    signal(SIGPIPE, SIG_IGN);

    listen_fd = open_listen_socket(atoi(argv[1]));
    if (listen_fd == -1) {
        perror("hw3server: cannot listen on port");
        return 1;
    }

    for (;;) {
        fd_set read_fds;
        int    max_fd = listen_fd;
        int    i, count;

        // build the set: the listening socket and all client sockets
        FD_ZERO(&read_fds);
        FD_SET(listen_fd, &read_fds);
        for (i = 0; i < client_count; i++) {
            FD_SET(clients[i].fd, &read_fds);
            if (clients[i].fd > max_fd)
                max_fd = clients[i].fd;
        }

        // sleep until a new connection or an incoming message
        if (select(max_fd + 1, &read_fds, NULL, NULL, NULL) == -1) {
            perror("select");
            break;
        }

        // handle messages; clients accepted below are not scanned here
        count = client_count;
        for (i = 0; i < count; i++)
            if (clients[i].fd != -1 && FD_ISSET(clients[i].fd, &read_fds))
                read_client(&clients[i]);

        if (FD_ISSET(listen_fd, &read_fds))
            accept_client(listen_fd);

        compact_clients();
    }

    close(listen_fd);
    return 1;
}
