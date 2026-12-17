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
CPPFLAGS += -D_POSIX_C_SOURCE=200809L
CACHE_FILE_CPPFLAGS = -D_GNU_SOURCE
C_STANDARD = c17

BUILD_DIR = build
TARGET = $(BUILD_DIR)/http-proxy
SOURCES = src/main.c src/proxy.c src/http.c src/tcp.c src/cache.c src/download.c \
    src/cache_file.c src/libs/slot_pool.c src/libs/hash_table.c src/libs/cache_key.c
OBJECTS = $(SOURCES:src/%.c=$(BUILD_DIR)/%.o)

.PHONY: all clean lint lint-clang-tidy lint-cppcheck

all: $(TARGET)

$(TARGET): $(OBJECTS)
	$(CC) $(LDFLAGS) -pthread $^ $(LDLIBS) -o $@

$(BUILD_DIR)/cache_file.o: CPPFLAGS += $(CACHE_FILE_CPPFLAGS)

$(BUILD_DIR)/%.o: src/%.c
	mkdir -p $(@D)
	$(CC) $(CPPFLAGS) $(CFLAGS) -std=$(C_STANDARD) -pthread -MMD -MP -c $< -o $@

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
	$(CLANG_TIDY) --quiet --config-file=.clang-tidy $(filter-out src/cache_file.c,$(SOURCES)) -- \
		$(CPPFLAGS) $(CFLAGS) -std=$(C_STANDARD) -pthread
	$(CLANG_TIDY) --quiet --config-file=.clang-tidy src/cache_file.c -- \
		$(CPPFLAGS) $(CACHE_FILE_CPPFLAGS) $(CFLAGS) -std=$(C_STANDARD) -pthread

-include $(OBJECTS:.o=.d)
