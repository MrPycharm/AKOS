CC = gcc
CFLAGS = -Wall -Wextra -O2 -std=gnu11

BINS = server client observer

all: $(BINS)
server: server.c proto.h
	$(CC) $(CFLAGS) -o $@ server.c

client: client.c proto.h
	$(CC) $(CFLAGS) -o $@ client.c

observer: observer.c proto.h
	$(CC) $(CFLAGS) -o $@ observer.c

clean:
	rm -f $(BINS)

.PHONY: all clean