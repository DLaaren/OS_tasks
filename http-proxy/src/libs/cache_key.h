#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct
{
    const char *host;
    const char *path;
    uint16_t port;
} cache_key_t;

// Hashes the host case-insensitively and includes the path and port.
uint64_t cache_key_hash(const void *value);

// Compares all fields, ignoring case only in the host.
bool cache_key_equal(const void *left, const void *right);
