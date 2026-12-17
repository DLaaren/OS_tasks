#pragma once

#include <stddef.h>
#include <sys/types.h>

// Creates the cache directory if needed and opens it for anonymous files.
int cache_file_open_directory(void);

// Creates an anonymous response file in the cache directory.
int cache_file_open(int directory_fd);

// Appends bytes to the response file and advances the written count for each successful write.
int cache_file_write(int file_fd, const void *buffer, size_t size, off_t *written);

// Sends bytes from the reader's offset up to the published limit.
int cache_file_send(int file_fd, int client_fd, off_t *offset, off_t limit);
