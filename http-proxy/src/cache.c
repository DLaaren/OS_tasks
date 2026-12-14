#include "cache.h"

#include "tcp.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#define CACHE_DIRECTORY ".http-proxy-cache"
#define CLEANUP_INTERVAL 30
#define MS_PER_SECOND 1000
#define CACHE_TTL_MS (UINTMAX_C(60) * MS_PER_SECOND)
#define NS_PER_MS 1000000
#define CACHE_READ_SIZE 8192

typedef enum
{
    ENTRY_LOADING,
    ENTRY_STREAMING,
    ENTRY_READY,
    ENTRY_PRIVATE,
    ENTRY_PRIVATE_DONE,
    ENTRY_FAILED
} entry_state_t;

struct cache_entry
{
    cache_entry_t *next;
    char *host;
    char *path;
    uint16_t port;
    size_t references;

    pthread_cond_t changed;
    entry_state_t state;
    uintmax_t expires_at;
    off_t available;

    int fd;
    off_t written;
};

typedef struct
{
    pthread_mutex_t mutex;
    cache_entry_t *entries;
    int directory_fd;
} cache_index_t;

static cache_index_t *get_index(void)
{
    static cache_index_t index = {
        .mutex = PTHREAD_MUTEX_INITIALIZER,
        .directory_fd = -1
    };
    return &index;
}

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
    }
    pthread_cond_destroy(&entry->changed);
    free(entry->path);
    free(entry->host);
    free(entry);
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

static cache_entry_t *create_entry(const char *host, uint16_t port, const char *path)
{
    cache_entry_t *entry = calloc(1, sizeof(*entry));
    if (entry == NULL)
    {
        return NULL;
    }

    entry->fd = -1;
    entry->port = port;
    entry->state = ENTRY_LOADING;
    entry->host = strdup(host);
    entry->path = strdup(path);
    if (entry->host != NULL && entry->path != NULL && init_changes(&entry->changed) == 0)
    {
        return entry;
    }

    free(entry->path);
    free(entry->host);
    free(entry);
    return NULL;
}

// The index mutex protects entry state, published offsets and references.
static bool entry_reusable(const cache_entry_t *entry, uintmax_t now)
{
    return entry->state == ENTRY_LOADING || entry->state == ENTRY_STREAMING ||
           (entry->state == ENTRY_READY && now < entry->expires_at);
}

void cache_release(cache_entry_t *entry)
{
    cache_index_t *index = get_index();
    pthread_mutex_lock(&index->mutex);
    entry->references--;
    bool destroy = entry->references == 0 && !entry_reusable(entry, monotonic_ms());
    if (destroy)
    {
        cache_entry_t **link = &index->entries;
        while (*link != entry)
        {
            link = &(*link)->next;
        }
        *link = entry->next;
    }
    pthread_mutex_unlock(&index->mutex);
    if (destroy)
    {
        destroy_entry(entry);
    }
}

cache_entry_t *cache_acquire(const char *host, uint16_t port, const char *path, bool *created)
{
    cache_index_t *index = get_index();
    *created = false;
    pthread_mutex_lock(&index->mutex);
    uintmax_t now = monotonic_ms();
    for (cache_entry_t *entry = index->entries; entry != NULL; entry = entry->next)
    {
        if (entry->port == port && strcasecmp(entry->host, host) == 0 &&
            strcmp(entry->path, path) == 0 && entry_reusable(entry, now))
        {
            entry->references++;
            pthread_mutex_unlock(&index->mutex);
            return entry;
        }
    }

    cache_entry_t *entry = create_entry(host, port, path);
    if (entry != NULL)
    {
        // The initiating client and download each own one reference.
        entry->references = 2;
        entry->next = index->entries;
        index->entries = entry;
        *created = true;
    }
    pthread_mutex_unlock(&index->mutex);
    return entry;
}

static void remove_expired(void)
{
    cache_index_t *index = get_index();
    uintmax_t now = monotonic_ms();
    cache_entry_t *removed = NULL;
    pthread_mutex_lock(&index->mutex);
    cache_entry_t **link = &index->entries;
    while (*link != NULL)
    {
        cache_entry_t *entry = *link;
        if (entry->references != 0 || entry_reusable(entry, now))
        {
            link = &entry->next;
            continue;
        }
        *link = entry->next;
        entry->next = removed;
        removed = entry;
    }
    pthread_mutex_unlock(&index->mutex);

    while (removed != NULL)
    {
        cache_entry_t *entry = removed;
        removed = entry->next;
        destroy_entry(entry);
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
        if (result == -1)
        {
            return NULL;
        }
        remove_expired();
    }
}

int cache_start(void)
{
    cache_index_t *index = get_index();
    if (mkdir(CACHE_DIRECTORY, S_IRWXU) == -1 && errno != EEXIST)
    {
        return -1;
    }
    int fd = open(CACHE_DIRECTORY, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd == -1)
    {
        return -1;
    }

    index->directory_fd = fd;
    pthread_t thread;
    int error = pthread_create(&thread, NULL, cleanup_worker, NULL);
    if (error == 0)
    {
        (void)pthread_detach(thread);
        return 0;
    }

    index->directory_fd = -1;
    close(fd);
    errno = error;
    return -1;
}

int cache_open(cache_entry_t *entry)
{
    int fd = get_index()->directory_fd;
    if (fd == -1)
    {
        return -1;
    }
    entry->fd = openat(fd, ".", O_RDWR | O_TMPFILE | O_EXCL | O_CLOEXEC, S_IRUSR | S_IWUSR);
    return entry->fd == -1 ? -1 : 0;
}

int cache_write_head(void *context, const void *buffer, size_t size)
{
    cache_entry_t *entry = context;
    const char *data = buffer;
    if ((uintmax_t)size > (uintmax_t)(INT64_MAX - entry->written))
    {
        return -1;
    }
    while (size > 0)
    {
        ssize_t written = write(entry->fd, data, size);
        if (written == -1 && errno == EINTR)
        {
            continue;
        }
        if (written <= 0)
        {
            return -1;
        }
        entry->written += written;
        data += written;
        size -= (size_t)written;
    }
    return 0;
}

void cache_publish_head(cache_entry_t *entry)
{
    cache_index_t *index = get_index();
    pthread_mutex_lock(&index->mutex);
    entry->available = entry->written;
    entry->state = ENTRY_STREAMING;
    pthread_cond_broadcast(&entry->changed);
    pthread_mutex_unlock(&index->mutex);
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
    cache_index_t *index = get_index();
    pthread_mutex_lock(&index->mutex);
    entry->available = entry->written;
    pthread_cond_broadcast(&entry->changed);
    pthread_mutex_unlock(&index->mutex);
    return 0;
}

void cache_make_private(cache_entry_t *entry)
{
    cache_index_t *index = get_index();
    pthread_mutex_lock(&index->mutex);
    entry->state = ENTRY_PRIVATE;
    pthread_cond_broadcast(&entry->changed);
    pthread_mutex_unlock(&index->mutex);
}

void cache_finish_download(cache_entry_t *entry, bool success)
{
    cache_index_t *index = get_index();
    pthread_mutex_lock(&index->mutex);
    if (entry->state == ENTRY_PRIVATE)
    {
        entry->state = ENTRY_PRIVATE_DONE;
    }
    else if (success)
    {
        entry->expires_at = monotonic_ms() + CACHE_TTL_MS;
        entry->state = ENTRY_READY;
    }
    else
    {
        entry->state = ENTRY_FAILED;
    }
    pthread_cond_broadcast(&entry->changed);
    pthread_mutex_unlock(&index->mutex);
    cache_release(entry);
}

static entry_state_t wait_for_data(cache_entry_t *entry, off_t offset, bool initiator, off_t *available)
{
    cache_index_t *index = get_index();
    pthread_mutex_lock(&index->mutex);
    while (entry->state == ENTRY_LOADING || (entry->state == ENTRY_PRIVATE && initiator) ||
           (entry->state == ENTRY_STREAMING && entry->available == offset))
    {
        pthread_cond_wait(&entry->changed, &index->mutex);
    }
    entry_state_t state = entry->state;
    *available = entry->available;
    pthread_mutex_unlock(&index->mutex);
    return state;
}

static int send_file(int file_fd, int client_fd, off_t *offset, off_t limit)
{
    char buffer[CACHE_READ_SIZE];
    while (*offset < limit)
    {
        off_t pending = limit - *offset;
        size_t size = pending < (off_t)sizeof(buffer) ? (size_t)pending : sizeof(buffer);
        ssize_t received;
        do
        {
            received = pread(file_fd, buffer, size, *offset);
        } while (received == -1 && errno == EINTR);
        if (received <= 0 || tcp_send_all(client_fd, buffer, (size_t)received) == -1)
        {
            return -1;
        }
        *offset += received;
    }
    return 0;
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

    while (offset < available && send_file(entry->fd, client_fd, &offset, available) == 0)
    {
        wait_for_data(entry, offset, initiator, &available);
    }
    return CACHE_SERVED;
}
