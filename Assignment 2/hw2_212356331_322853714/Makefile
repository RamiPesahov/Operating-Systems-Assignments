CC = gcc
CFLAGS = -Wall -Wextra -pthread -O2
TARGET = hw2
OBJS = dispatcher.o queue.o worker.o

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CC) $(CFLAGS) -o $(TARGET) $(OBJS)

%.o: %.c dispatcher.h
	$(CC) $(CFLAGS) -c $< -o $@

clean:
	rm -f $(OBJS) $(TARGET)