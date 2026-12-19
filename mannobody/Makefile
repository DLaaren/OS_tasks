CC ?= cc
CFLAGS ?= -O2 -Wall -Wextra -Wpedantic
PARSER_DIR := vendor/picohttpparser

.PHONY: all clean

all: proxy

proxy: proxy.c http.c net.c http.h net.h $(PARSER_DIR)/picohttpparser.c $(PARSER_DIR)/picohttpparser.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -std=c11 -pthread $(LDFLAGS) -o $@ $(filter %.c,$^) $(LDLIBS)

clean:
	$(RM) proxy
