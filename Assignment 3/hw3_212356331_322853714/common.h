#ifndef COMMON_H
#define COMMON_H

// Constants given in the assignment:
// at most 16 clients connected at the same time,
// and up to 256 characters for a username or a message.
#define MAX_CLIENTS 16
#define MAX_NAME    256
#define MAX_MSG     256

// Max number of pending connections waiting in the OS queue before accept().
// Setting it to 16 means even if all 16 clients connect at the exact same time,
// none of them will be dropped.
#define BACKLOG     16

// Protocol between client and server (plain text over TCP, each line ends with '\n'):
// 1. Right after connecting, the client sends its name + '\n'.
// 2. Every line after that is either:
//    - normal message:  "text\n"         -> sent to all clients as "sender: text\n"
//    - whisper message: "@friend text\n" -> sent only to "friend" as "sender: @friend text\n"
//    - exit command:    "!exit\n"        -> sent like a normal message, then client exits

#endif