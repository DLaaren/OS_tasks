CC ?= gcc
CPPFLAGS ?= -D_POSIX_C_SOURCE=200809L -Ivendor/picohttpparser
CFLAGS ?= -std=c11 -Wall -Wextra -Wpedantic -g
LDLIBS ?= -pthread

TARGET = http-proxy
SOURCES = $(wildcard src/*.c) vendor/picohttpparser/picohttpparser.c
HEADERS = $(wildcard src/*.h) vendor/picohttpparser/picohttpparser.h

.PHONY: all clean

all: $(TARGET)

$(TARGET): $(SOURCES) $(HEADERS)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(SOURCES) -o $@ $(LDLIBS)

clean:
	rm -f $(TARGET)
