CC ?= cc
CLANG_TIDY ?= clang-tidy
CPPCHECK ?= cppcheck
CFLAGS ?= -O2 -g \
    -Wall \
    -Wextra \
    -Wpedantic \
    -Werror \
    -Wformat=2 \
    -Wshadow \
    -Wconversion \
    -Wsign-conversion \
    -Wstrict-prototypes \
    -Wmissing-prototypes \
    -Wcast-qual \
    -Wvla \
    -Wundef 
CPPFLAGS += -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64
CACHE_CPPFLAGS = -D_GNU_SOURCE
C_STANDARD = c17

BUILD_DIR = build
TARGET = $(BUILD_DIR)/http-proxy
SOURCES = src/main.c src/proxy.c src/http.c src/tcp.c src/cache.c src/download.c
OBJECTS = $(SOURCES:src/%.c=$(BUILD_DIR)/%.o)

.PHONY: all clean lint lint-clang-tidy lint-cppcheck

all: $(TARGET)

$(TARGET): $(OBJECTS)
	$(CC) $(LDFLAGS) -pthread $^ $(LDLIBS) -o $@

$(BUILD_DIR)/cache.o: CPPFLAGS += $(CACHE_CPPFLAGS)

$(BUILD_DIR)/%.o: src/%.c | $(BUILD_DIR)
	$(CC) $(CPPFLAGS) $(CFLAGS) -std=$(C_STANDARD) -pthread -MMD -MP -c $< -o $@

$(BUILD_DIR):
	mkdir -p $@

clean:
	$(RM) $(TARGET) $(OBJECTS) $(OBJECTS:.o=.d)

lint: lint-cppcheck lint-clang-tidy

lint-cppcheck:
	$(CPPCHECK) --language=c --std=$(C_STANDARD) $(CPPFLAGS) \
		--enable=all --inconclusive --library=posix --platform=unix64 \
		--check-level=exhaustive --suppress=missingIncludeSystem \
		--suppress=constParameterCallback:src/proxy.c \
		--suppress=checkersReport --error-exitcode=1 $(SOURCES)

lint-clang-tidy:
	$(CLANG_TIDY) --quiet --config-file=.clang-tidy $(filter-out src/cache.c,$(SOURCES)) -- \
		$(CPPFLAGS) $(CFLAGS) -std=$(C_STANDARD) -pthread
	$(CLANG_TIDY) --quiet --config-file=.clang-tidy src/cache.c -- \
		$(CPPFLAGS) $(CACHE_CPPFLAGS) $(CFLAGS) -std=$(C_STANDARD) -pthread

-include $(OBJECTS:.o=.d)
