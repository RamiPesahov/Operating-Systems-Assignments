CC     = gcc
CFLAGS = -Wall -Wextra -O2 -pthread

all: hw3server hw3client

hw3server: hw3server.o
	$(CC) $(CFLAGS) -o $@ $^

hw3client: hw3client.o
	$(CC) $(CFLAGS) -o $@ $^

%.o: %.c common.h
	$(CC) $(CFLAGS) -c $< -o $@

clean:
	rm -f hw3server hw3client *.o

.PHONY: all clean