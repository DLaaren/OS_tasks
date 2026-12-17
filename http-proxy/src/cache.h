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

// Finds a reusable entry for the request or creates one for a new download.
// The request strings are borrowed during the call and copied into the slot on insertion.
// The caller owns a reference. A new entry also reserves one for the loader.
cache_entry_t *cache_acquire(const char *host, uint16_t port, const char *path, bool *created);

// Drops the caller's reference and returns an unusable entry's slot after its last reference.
void cache_release(cache_entry_t *entry);

// Creates the anonymous response file for an entry.
int cache_open(cache_entry_t *entry);

// Writes response headers to the cache file for later publication.
int cache_write_head(void *context, const void *buffer, size_t size);

// Makes the complete response headers available to waiting readers.
void cache_publish_head(cache_entry_t *entry);

// Appends a body chunk and wakes readers once it is available.
int cache_write_body(void *context, const void *buffer, size_t size);

// Bypasses caching for the response.
// The loader serves the initiating client while other clients fetch their own responses.
void cache_make_private(cache_entry_t *entry);

// Finalizes the download and wakes clients waiting on its outcome.
// Starts the TTL after a successful cache fill and drops the loader's reference.
void cache_finish_download(cache_entry_t *entry, bool success);

// Streams the cached response to the client as bytes become available.
// On bypass, the initiating client waits for the loader to finish the direct relay.
cache_result_t cache_serve(cache_entry_t *entry, int client_fd, bool initiator);
