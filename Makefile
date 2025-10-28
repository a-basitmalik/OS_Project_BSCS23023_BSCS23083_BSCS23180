CC = gcc
CFLAGS = -g -Wall -pthread
LDFLAGS = -lsqlite3

all: server

server: server.c
	$(CC) $(CFLAGS) -o server server.c $(LDFLAGS)

clean:
	rm -f server
