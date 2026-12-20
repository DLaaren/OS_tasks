CC = gcc
CFLAGS = -std=c11 -Wall -Wextra -Werror -pthread -g
ASAN_FLAGS = -fsanitize=address,undefined -fno-omit-frame-pointer

SRC = main.c network.c client_handler.c http_request.c libs/picohttpparser.c
HEADERS = network.h client_handler.h http_request.h libs/picohttpparser.h

.PHONY: all asan clean

all: proxy

proxy: $(SRC) $(HEADERS) Makefile
	$(CC) $(CFLAGS) $(SRC) -o $@

asan: proxy-asan

proxy-asan: $(SRC) $(HEADERS) Makefile
	$(CC) $(CFLAGS) $(ASAN_FLAGS) $(SRC) -o $@

clean:
	rm -f proxy proxy-asan