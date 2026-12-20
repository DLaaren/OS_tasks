.DEFAULT_GOAL := all

CC = gcc
BUILD_DIR ?= build
TARGET = $(BUILD_DIR)/proxy
PORT ?= 8080

CPPFLAGS ?=
CFLAGS ?= -std=c11 -Wall -Wextra -O2
LDFLAGS ?=
LDLIBS ?=

THREAD_FLAGS := -pthread

SOURCES := server.c http_parse.c proxy_core.c
OBJECTS := $(patsubst %.c,$(BUILD_DIR)/%.o,$(SOURCES))
DEPFILES := $(OBJECTS:.o=.d)

.PHONY: all run debug rebuild clean help

all: $(TARGET)

$(TARGET): $(OBJECTS)
	@mkdir -p $(dir $@)
	$(CC) $(LDFLAGS) $(THREAD_FLAGS) -o $@ $^ $(LDLIBS)

$(BUILD_DIR)/%.o: %.c | $(BUILD_DIR)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(THREAD_FLAGS) -MMD -MP -c $< -o $@

$(BUILD_DIR):
	mkdir -p $@

-include $(DEPFILES)

run: $(TARGET)
	./$(TARGET) --port $(PORT)

debug:
	$(MAKE) clean
	$(MAKE) CFLAGS="-std=c11 -Wall -Wextra -O0 -g3" all

rebuild:
	$(MAKE) clean
	$(MAKE) all

clean:
	rm -rf $(BUILD_DIR)

help:
	@echo "make         - build"
	@echo "make run     - run proxy"
	@echo "make debug   - debug build"
	@echo "make rebuild - clean and rebuild"
	@echo "make clean   - remove build files"