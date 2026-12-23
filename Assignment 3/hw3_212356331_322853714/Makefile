CC     = gcc
CFLAGS = -Wall -Wextra -O2

# default target: build both executables
all: hw3server hw3client

hw3server: hw3server.o
	$(CC) $(CFLAGS) -o $@ $^

hw3client: hw3client.o
	$(CC) $(CFLAGS) -o $@ $^

# every object file depends on its source file and on the shared header
%.o: %.c common.h
	$(CC) $(CFLAGS) -c $< -o $@

# remove the executables and the object files
clean:
	rm -f hw3server hw3client *.o

.PHONY: all clean
