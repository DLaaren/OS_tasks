CC      := gcc
CFLAGS  := -std=c11 -D_POSIX_C_SOURCE=200809L -Wall -Wextra -Werror -Wpedantic -O2 -pthread
LDFLAGS := -pthread

TARGET  := http_proxy
SRCS    := src/main.c src/http.c src/proxy.c
OBJS    := $(SRCS:.c=.o)

.PHONY: all clean

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CC) $(OBJS) -o $@ $(LDFLAGS)

src/%.o: src/%.c
	$(CC) $(CFLAGS) -c $< -o $@

src/main.o: src/main.c src/proxy.h
src/http.o: src/http.c src/http.h
src/proxy.o: src/proxy.c src/proxy.h src/http.h

clean:
	rm -f $(OBJS) $(TARGET)
