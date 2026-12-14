#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct cache_entry cache_entry_t;

typedef enum
{
    CACHE_SERVED,
    CACHE_BYPASS,
    CACHE_FAILED
} cache_result_t;

int cache_start(void);
cache_entry_t *cache_acquire(const char *host, uint16_t port, const char *path, bool *created);
void cache_release(cache_entry_t *entry);

int cache_open(cache_entry_t *entry);
int cache_write_head(void *context, const void *buffer, size_t size);
void cache_publish_head(cache_entry_t *entry);
int cache_write_body(void *context, const void *buffer, size_t size);
void cache_make_private(cache_entry_t *entry);
void cache_finish_download(cache_entry_t *entry, bool success);
cache_result_t cache_serve(cache_entry_t *entry, int client_fd, bool initiator);
