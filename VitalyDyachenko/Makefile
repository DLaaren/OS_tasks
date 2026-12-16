CC ?= gcc
CFLAGS ?= -std=c11 -Wall -Wextra -pedantic -O2 -D_GNU_SOURCE
LDFLAGS ?= -pthread

HEADERS = config.h http.h net.h
proxy: main.c http.c net.c $(HEADERS)
	$(CC) $(CFLAGS) main.c http.c net.c -o proxy $(LDFLAGS)
asan: main.c http.c net.c $(HEADERS)
	$(CC) $(CFLAGS) -O1 -g -fsanitize=address -fno-omit-frame-pointer main.c http.c net.c -o proxy $(LDFLAGS) -fsanitize=address
clean:
	rm -f proxy
