#include "cache_key.h"

#include <ctype.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <strings.h>

#define FNV_OFFSET UINT64_C(14695981039346656037)
#define FNV_PRIME UINT64_C(1099511628211)

cache_key_t cache_key_make(const char *host, const char *path, uint16_t port)
{
    cache_key_t key = {.host = host, .path = path, .port = port};
    return key;
}

static uint64_t hash_text(uint64_t hash, const char *text, bool fold_case)
{
    for (; *text != '\0'; ++text)
    {
        unsigned char byte = (unsigned char)*text;
        hash = (hash ^ (uint64_t)(fold_case ? tolower(byte) : byte)) * FNV_PRIME;
    }

    // Include the terminator to keep the host and path boundaries distinct.
    return hash * FNV_PRIME;
}

uint64_t cache_key_hash(const void *value)
{
    const cache_key_t *key = value;
    uint64_t hash = hash_text(FNV_OFFSET, key->host, true);
    hash = hash_text(hash, key->path, false);
    return (hash ^ key->port) * FNV_PRIME;
}

bool cache_key_equal(const void *left, const void *right)
{
    const cache_key_t *first = left;
    const cache_key_t *second = right;
    return first->port == second->port && strcasecmp(first->host, second->host) == 0 &&
           strcmp(first->path, second->path) == 0;
}
