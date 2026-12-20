#include "cache.h"

#include "cache_file.h"
#include "http.h"
#include "libs/cache_key.h"
#include "libs/hash_table.h"
#include "libs/slot_pool.h"

#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#define CLEANUP_INTERVAL 30
#define MS_PER_SECOND 1000
#define CACHE_TTL_MS (UINTMAX_C(60) * MS_PER_SECOND)
#define NS_PER_MS 1000000
#define CACHE_MAX_ENTRIES 512

typedef enum
{
    ENTRY_LOADING,      // Readers wait for the first cached bytes or a bypass decision.
    ENTRY_STREAMING,    // Readers can consume bytes as the cache file grows.
    ENTRY_READY,        // The complete response is available until it expires.
    ENTRY_PRIVATE,      // The loader relays the response only to the initiating client (cache bypassing).
    ENTRY_PRIVATE_DONE, // The loader has finished using the initiating client's socket.
    ENTRY_FAILED        // The load failed and the entry cannot be reused.
} entry_state_t;

typedef struct cache_entry
{
    cache_key_t key;
    uint32_t slot;
    bool indexed;
    size_t references;
    cache_entry_t *next_removed;

    pthread_cond_t changed;
    entry_state_t state;
    uintmax_t expires_at;
    off_t available;

    int fd;
    off_t written;
    char host[HTTP_HOST_SIZE];
    char path[HTTP_HEAD_LIMIT];
} cache_entry_t;

typedef struct
{
    pthread_mutex_t mutex;
    slot_pool_t slots;
    hash_table_t keys;
    int directory_fd;
} cache_index_t;

// One cache index is shared by the client, download and cleanup threads.
// NOLINTNEXTLINE
static cache_index_t cache_index = {
    .mutex = PTHREAD_MUTEX_INITIALIZER,
    .directory_fd = -1,
};

static uintmax_t monotonic_ms(void)
{
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) == -1)
    {
        return 0;
    }
    return (uintmax_t)now.tv_sec * MS_PER_SECOND + (uintmax_t)now.tv_nsec / NS_PER_MS;
}

static void destroy_entry(cache_entry_t *entry)
{
    if (entry->fd != -1)
    {
        (void)close(entry->fd);
        entry->fd = -1;
    }
    pthread_cond_destroy(&entry->changed);
}

static void destroy_removed(cache_entry_t *removed)
{
    if (removed == NULL)
    {
        return;
    }

    for (cache_entry_t *entry = removed; entry != NULL; entry = entry->next_removed)
    {
        destroy_entry(entry);
    }

    pthread_mutex_lock(&cache_index.mutex);
    for (const cache_entry_t *entry = removed; entry != NULL; entry = entry->next_removed)
    {
        slot_pool_release(&cache_index.slots, entry->slot);
    }
    pthread_mutex_unlock(&cache_index.mutex);
}

static int init_changes(pthread_cond_t *condition)
{
    pthread_condattr_t attr;
    int error = pthread_condattr_init(&attr);
    if (error == 0)
    {
        error = pthread_cond_init(condition, &attr);
        pthread_condattr_destroy(&attr);
    }
    return error;
}

static int init_entry(cache_entry_t *entry, uint32_t slot, const cache_key_t *key)
{
    size_t host_size = strlen(key->host) + 1;
    size_t path_size = strlen(key->path) + 1;
    if (host_size > sizeof(entry->host) || path_size > sizeof(entry->path))
    {
        errno = EOVERFLOW;
        return -1;
    }
    int error = init_changes(&entry->changed);
    if (error != 0)
    {
        errno = error;
        return -1;
    }

    entry->fd = -1;
    entry->state = ENTRY_LOADING;
    entry->slot = slot;
    entry->indexed = false;
    entry->references = 0;
    entry->available = 0;
    entry->written = 0;

    memcpy(entry->host, key->host, host_size);
    memcpy(entry->path, key->path, path_size);
    entry->key = cache_key_make(entry->host, entry->path, key->port);
    return 0;
}

// The index mutex protects entry state, published offsets and references.
static bool entry_reusable(const cache_entry_t *entry, uintmax_t now)
{
    return entry->state == ENTRY_LOADING || entry->state == ENTRY_STREAMING ||
           (entry->state == ENTRY_READY && now < entry->expires_at);
}

static void detach_entry(cache_entry_t *entry, cache_entry_t **removed)
{
    if (entry->indexed)
    {
        (void)hash_table_remove(&cache_index.keys, &entry->key);

        // Keep the slot occupied until readers and the loader drop their references.
        entry->indexed = false;
    }
    if (entry->references == 0)
    {
        entry->next_removed = *removed;
        *removed = entry;
    }
}

static cache_entry_t *insert_entry(const cache_key_t *key, cache_entry_t **removed)
{
    uint32_t slot = slot_pool_take(&cache_index.slots);
    if (slot == SLOT_POOL_NONE)
    {
        return NULL;
    }

    cache_entry_t *entry = slot_pool_get(&cache_index.slots, slot);
    if (init_entry(entry, slot, key) == -1)
    {
        slot_pool_release(&cache_index.slots, slot);
        return NULL;
    }
    if (hash_table_insert(&cache_index.keys, &entry->key, slot) == -1)
    {
        detach_entry(entry, removed);
        return NULL;
    }

    // The initiating client and download each own one reference.
    entry->references = 2;
    entry->indexed = true;
    return entry;
}

void cache_release(cache_entry_t *entry)
{
    cache_entry_t *removed = NULL;
    pthread_mutex_lock(&cache_index.mutex);
    entry->references--;
    if (entry->references == 0 && (!entry->indexed || !entry_reusable(entry, monotonic_ms())))
    {
        detach_entry(entry, &removed);
    }
    pthread_mutex_unlock(&cache_index.mutex);
    destroy_removed(removed);
}

cache_entry_t *cache_acquire(const char *host, uint16_t port, const char *path, bool *created)
{
    const cache_key_t key = cache_key_make(host, path, port);
    cache_entry_t *removed = NULL;
    const char *event = "miss";
    *created = false;
    pthread_mutex_lock(&cache_index.mutex);
    uint32_t slot;
    cache_entry_t *entry = hash_table_find(&cache_index.keys, &key, &slot)
                               ? slot_pool_get(&cache_index.slots, slot)
                               : NULL;
    if (entry != NULL && !entry_reusable(entry, monotonic_ms()))
    {
        detach_entry(entry, &removed);
        entry = NULL;
    }

    if (entry == NULL)
    {
        entry = insert_entry(&key, &removed);
        *created = entry != NULL;
    }
    else
    {
        entry->references++;
        event = entry->state == ENTRY_READY ? "hit" : "join";
    }
    int error = errno;
    pthread_mutex_unlock(&cache_index.mutex);
    destroy_removed(removed);
    if (entry != NULL)
    {
        (void)fprintf(stderr, "[cache] %s slot=%u host=%s port=%u\n", event, entry->slot, host, (unsigned)port);
    }
    else
    {
        (void)fprintf(stderr, "[cache] bypass host=%s errno=%d\n", host, error);
    }
    errno = error;
    return entry;
}

static void remove_expired(void)
{
    cache_entry_t *removed = NULL;
    size_t count = 0;
    pthread_mutex_lock(&cache_index.mutex);
    uintmax_t now = monotonic_ms();
    uint32_t slot = slot_pool_first(&cache_index.slots);
    while (slot != SLOT_POOL_NONE)
    {
        cache_entry_t *entry = slot_pool_get(&cache_index.slots, slot);
        slot = slot_pool_next(&cache_index.slots, slot);
        if (entry->indexed && entry->references == 0 && !entry_reusable(entry, now))
        {
            detach_entry(entry, &removed);
            ++count;
        }
    }
    pthread_mutex_unlock(&cache_index.mutex);
    destroy_removed(removed);
    if (count > 0)
    {
        (void)fprintf(stderr, "[cache] cleanup removed=%zu\n", count);
    }
}

static void *cleanup_worker(void *arg)
{
    (void)arg;
    for (;;)
    {
        struct timespec remaining = {CLEANUP_INTERVAL, 0};
        int result;
        do
        {
            result = nanosleep(&remaining, &remaining);
        } while (result == -1 && errno == EINTR);
        assert(result != -1);
        remove_expired();
    }
}

static int start_cleanup(void)
{
    pthread_t thread;
    int error = pthread_create(&thread, NULL, cleanup_worker, NULL);
    if (error != 0)
    {
        errno = error;
        return -1;
    }
    (void)pthread_detach(thread);
    return 0;
}

int cache_start(void)
{
    int fd = cache_file_open_directory();
    if (fd == -1)
    {
        return -1;
    }

    if (slot_pool_init(&cache_index.slots, sizeof(cache_entry_t), CACHE_MAX_ENTRIES) == -1 ||
        hash_table_init(&cache_index.keys, cache_key_hash, cache_key_equal) == -1 || start_cleanup() == -1)
    {
        int error = errno;
        hash_table_destroy(&cache_index.keys);
        slot_pool_destroy(&cache_index.slots);
        close(fd);
        errno = error;
        return -1;
    }

    cache_index.directory_fd = fd;
    return 0;
}

int cache_open(cache_entry_t *entry)
{
    int fd = cache_index.directory_fd;
    assert(fd != -1);

    entry->fd = cache_file_open(fd);
    return entry->fd == -1 ? -1 : 0;
}

int cache_write_head(void *context, const void *buffer, size_t size)
{
    cache_entry_t *entry = context;
    return cache_file_write(entry->fd, buffer, size, &entry->written);
}

void cache_publish_head(cache_entry_t *entry)
{
    pthread_mutex_lock(&cache_index.mutex);
    entry->available = entry->written;
    entry->state = ENTRY_STREAMING;
    pthread_cond_broadcast(&entry->changed);
    pthread_mutex_unlock(&cache_index.mutex);
}

int cache_write_body(void *context, const void *buffer, size_t size)
{
    cache_entry_t *entry = context;
    if (size == 0)
    {
        return 0;
    }
    if (cache_write_head(entry, buffer, size) == -1)
    {
        return -1;
    }
    pthread_mutex_lock(&cache_index.mutex);
    entry->available = entry->written;
    pthread_cond_broadcast(&entry->changed);
    pthread_mutex_unlock(&cache_index.mutex);
    return 0;
}

void cache_make_private(cache_entry_t *entry)
{
    pthread_mutex_lock(&cache_index.mutex);
    entry->state = ENTRY_PRIVATE;
    pthread_cond_broadcast(&entry->changed);
    pthread_mutex_unlock(&cache_index.mutex);
}

void cache_finish_download(cache_entry_t *entry, bool success)
{
    const char *event;
    pthread_mutex_lock(&cache_index.mutex);
    if (entry->state == ENTRY_PRIVATE)
    {
        entry->state = ENTRY_PRIVATE_DONE;
        event = "bypass";
    }
    else if (success)
    {
        entry->expires_at = monotonic_ms() + CACHE_TTL_MS;
        entry->state = ENTRY_READY;
        event = "stored";
    }
    else
    {
        entry->state = ENTRY_FAILED;
        event = "failed";
    }
    pthread_cond_broadcast(&entry->changed);
    pthread_mutex_unlock(&cache_index.mutex);
    (void)fprintf(stderr, "[download] %s slot=%u\n", event, entry->slot);
    cache_release(entry);
}

static entry_state_t wait_for_data(cache_entry_t *entry, off_t offset, bool initiator, off_t *available)
{
    pthread_mutex_lock(&cache_index.mutex);
    while (entry->state == ENTRY_LOADING || (entry->state == ENTRY_PRIVATE && initiator) ||
           (entry->state == ENTRY_STREAMING && entry->available == offset))
    {
        pthread_cond_wait(&entry->changed, &cache_index.mutex);
    }
    entry_state_t state = entry->state;
    *available = entry->available;
    pthread_mutex_unlock(&cache_index.mutex);
    return state;
}

cache_result_t cache_serve(cache_entry_t *entry, int client_fd, bool initiator)
{
    off_t available;
    off_t offset = 0;
    entry_state_t state = wait_for_data(entry, offset, initiator, &available);
    if (state == ENTRY_PRIVATE || state == ENTRY_PRIVATE_DONE)
    {
        return initiator ? CACHE_SERVED : CACHE_BYPASS;
    }
    if (state == ENTRY_FAILED)
    {
        return CACHE_FAILED;
    }

    while (offset < available && cache_file_send(entry->fd, client_fd, &offset, available) == 0)
    {
        wait_for_data(entry, offset, initiator, &available);
    }
    return CACHE_SERVED;
}
