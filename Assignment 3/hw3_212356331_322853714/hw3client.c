/*
  hw3client.c - chat client.
 
  Usage: hw3client addr port name
 
  select() watches the keyboard (stdin) and the server socket at once, so
  incoming messages are displayed even while the user is typing a line.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <netdb.h>
#include "common.h"

// Send exactly len bytes (send() may send less). Returns 0 or -1.
static int send_all(int fd, const char *data, size_t len)
{
    while (len > 0) {
        ssize_t n = send(fd, data, len, MSG_NOSIGNAL);
        if (n <= 0)
            return -1;
        data += n;
        len  -= (size_t)n;
    }
    return 0;
}

// Write exactly len bytes to the screen.
static void write_all(const char *data, size_t len)
{
    while (len > 0) {
        ssize_t n = write(STDOUT_FILENO, data, len);
        if (n <= 0)
            return;
        data += n;
        len  -= (size_t)n;
    }
}

// Open a TCP connection to addr:port. addr is an IP address or host name.
static int connect_to_server(const char *addr, const char *port)
{
    struct addrinfo hints, *res, *p;
    int fd = -1;

    memset(&hints, 0, sizeof(hints));
    hints.ai_family   = AF_INET;       // IPv4
    hints.ai_socktype = SOCK_STREAM;   // TCP

    if (getaddrinfo(addr, port, &hints, &res) != 0)
        return -1;

    // try the returned addresses until one of them connects
    for (p = res; p != NULL; p = p->ai_next) {
        fd = socket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (fd == -1)
            continue;
        if (connect(fd, p->ai_addr, p->ai_addrlen) == 0)
            break;
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    return fd;
}

/*
  Leave the chat after "!exit" was sent. The sending side is closed first
  and the socket is read until the server closes it, which guarantees that
  the server received the "!exit" message before the connection goes away.
 */

static void exit_client(int fd)
{
    char tmp[MAX_LINE];

    printf("client exiting\n");
    fflush(stdout);
    shutdown(fd, SHUT_WR);
    
    while (recv(fd, tmp, sizeof(tmp), 0) > 0)
        ;                              // discard

    close(fd);
    exit(0);
}

// Send one typed line to the server; "!exit" also terminates the client.
static void handle_user_line(int fd, const char *line)
{
    char   out[MAX_LINE + 2];
    size_t len = (size_t)snprintf(out, sizeof(out), "%s\n", line);

    if (send_all(fd, out, len) == -1) {
        fprintf(stderr, "hw3client: connection to server lost\n");
        close(fd);
        exit(1);
    }
    // "!exit" is sent like a normal message, and then the client exits
    if (strcmp(line, "!exit") == 0)
        exit_client(fd);
}

int main(int argc, char **argv)
{
    char   input[MAX_LINE + 1];   // typed bytes, not yet a full line
    size_t input_len = 0;
    char   hello[MAX_NAME + 1];
    int    fd;

    if (argc != 4) {
        fprintf(stderr, "usage: %s addr port name\n", argv[0]);
        return 1;
    }
    signal(SIGPIPE, SIG_IGN);

    fd = connect_to_server(argv[1], argv[2]);
    if (fd == -1) {
        fprintf(stderr, "hw3client: cannot connect to %s:%s\n", argv[1], argv[2]);
        return 1;
    }

    // notify the server of our name: it is the first line we send
    snprintf(hello, sizeof(hello), "%.*s\n", MAX_NAME - 1, argv[3]);
    if (send_all(fd, hello, strlen(hello)) == -1) {
        fprintf(stderr, "hw3client: connection to server lost\n");
        close(fd);
        return 1;
    }

    for (;;) {
        fd_set read_fds;

        // wait for a typed line or for a message from the server
        FD_ZERO(&read_fds);
        FD_SET(STDIN_FILENO, &read_fds);
        FD_SET(fd, &read_fds);
        if (select(fd + 1, &read_fds, NULL, NULL, NULL) == -1) {
            perror("select");
            break;
        }

        // incoming data from the server is displayed as is
        if (FD_ISSET(fd, &read_fds)) {
            char    msg[MAX_LINE];
            ssize_t n = recv(fd, msg, sizeof(msg), 0);
            if (n <= 0) {
                printf("server disconnected\n");
                break;
            }
            write_all(msg, (size_t)n);
        }

        // keyboard input: collect bytes and send every complete line
        if (FD_ISSET(STDIN_FILENO, &read_fds)) {
            char   *start, *nl;
            ssize_t n = read(STDIN_FILENO, input + input_len, MAX_LINE - input_len);
            if (n <= 0)
                break;                 // end of input (Ctrl-D)
            input_len += (size_t)n;

            start = input;
            while ((nl = memchr(start, '\n', input_len - (size_t)(start - input))) != NULL) {
                *nl = '\0';
                handle_user_line(fd, start);
                start = nl + 1;
            }
            // keep the unfinished line for the next read
            input_len -= (size_t)(start - input);
            memmove(input, start, input_len);

            // a line longer than the buffer is sent as it is
            if (input_len == MAX_LINE) {
                input[MAX_LINE] = '\0';
                handle_user_line(fd, input);
                input_len = 0;
            }
        }
    }

    close(fd);
    return 0;
}
