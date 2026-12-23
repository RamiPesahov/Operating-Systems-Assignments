/*
  common.h - definitions shared by the chat server and the chat client.
 
  Wire protocol (plain text over TCP, every message ends with '\n'):
    1. The first line a client sends after connecting is its name.
    2. Every following line is a chat message:
         "text"          - normal message, forwarded to all clients
         "@friend text"  - whisper, forwarded only to the client "friend"
    3. The server forwards a message as "sourcename: original message\n".
 */

#ifndef COMMON_H
#define COMMON_H

#define MAX_NAME    64     /* maximum client name length, including '\0'  */
#define MAX_LINE    1024   /* maximum length of a single message line     */
#define MAX_CLIENTS 100    /* maximum number of simultaneous clients      */
#define BACKLOG     16     /* length of the pending-connections queue     */

#endif
