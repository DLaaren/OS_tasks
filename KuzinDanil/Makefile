CC ?= gcc
CFLAGS ?= -std=c11 -Wall -Wextra -Werror -g
ASAN_FLAGS ?= -fsanitize=address,undefined -fno-omit-frame-pointer
THREAD_FLAGS ?= -pthread

LIB_SRC = libs/picohttpparser/picohttpparser.c
LIB_HEADERS = libs/picohttpparser/picohttpparser.h

SRC = main.c network.c client_handler.c http_request.c
HEADERS = network.h client_handler.h http_request.h

.PHONY: all asan clean

all: proxy

proxy: $(SRC) $(HEADERS) $(LIB_SRC) $(LIB_HEADERS) Makefile
	$(CC) $(CFLAGS) $(THREAD_FLAGS) $(SRC) $(LIB_SRC) -o $@

asan: proxy-asan

proxy-asan: $(SRC) $(HEADERS) $(LIB_SRC) $(LIB_HEADERS) Makefile
	$(CC) $(CFLAGS) $(THREAD_FLAGS) $(ASAN_FLAGS) $(SRC) $(LIB_SRC) -o $@

clean:
	rm -f proxy proxy-asan
	