#include "download.h"

#include "cache.h"
#include "http.h"
#include "tcp.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#define CACHE_BODY_SIZE_LIMIT ((size_t)64 * 1024 * 1024)

typedef struct
{
    cache_entry_t *entry;
    int client_fd;
    const http_message_t *message;
    const http_request_t *request;
} download_t;

static bool cache_request_allowed(const http_message_t *message, const http_request_t *request)
{
    if (strcmp(request->method, "GET") != 0 || message->body_size != 0)
    {
        return false;
    }

    for (size_t i = 0; i < message->field_count; i++)
    {
        const char *name = message->fields[i].name;
        if (strcasecmp(name, "Authorization") == 0 || strcasecmp(name, "Cookie") == 0 ||
            strcasecmp(name, "Range") == 0 || strncasecmp(name, "If-", sizeof("If-") - 1) == 0 ||
            strcasecmp(name, "Cache-Control") == 0 || strcasecmp(name, "Pragma") == 0)
        {
            return false;
        }
    }
    return true;
}

static bool cache_response_allowed(const http_message_t *message)
{
    if (!message->has_body_size || message->body_size > CACHE_BODY_SIZE_LIMIT)
    {
        return false;
    }

    for (size_t i = 0; i < message->field_count; i++)
    {
        const char *name = message->fields[i].name;
        if (strcasecmp(name, "Cache-Control") == 0 || strcasecmp(name, "Expires") == 0 ||
            strcasecmp(name, "Age") == 0 || strcasecmp(name, "Vary") == 0 ||
            strcasecmp(name, "Set-Cookie") == 0 || strcasecmp(name, "Content-Range") == 0)
        {
            return false;
        }
    }
    return true;
}

static bool load_response(const download_t *download, int origin_fd)
{
    if (http_send_request(origin_fd, download->message, download->request) == -1)
    {
        return false;
    }

    http_message_t response = {0};
    int status = http_read_response(origin_fd, &response);
    if (status == -1)
    {
        return false;
    }

    if (status != HTTP_OK || !cache_response_allowed(&response))
    {
        cache_make_private(download->entry);
        http_relay_response(origin_fd, download->client_fd, &response, status, false);
        return true;
    }

    tcp_writer_t writer = {cache_write_head, download->entry};
    if (cache_open(download->entry) == -1 || http_write_response(&writer, &response) == -1)
    {
        return false;
    }
    cache_publish_head(download->entry);
    writer.write = cache_write_body;
    return http_copy_response_body(origin_fd, &writer, &response) == TCP_COPY_OK;
}

static void *download_worker(void *arg)
{
    download_t *download = arg;
    int origin_fd = tcp_connect(download->request->host, download->request->port);
    bool success = false;
    if (origin_fd != -1)
    {
        success = load_response(download, origin_fd);
        close(origin_fd);
    }

    cache_finish_download(download->entry, success);
    free(download);
    return NULL;
}

static cache_result_t start_download(cache_entry_t *entry, int client_fd, const http_message_t *message,
                                     const http_request_t *request)
{
    download_t *download = malloc(sizeof(*download));
    if (download != NULL)
    {
        download_t job = {entry, client_fd, message, request};
        *download = job;

        pthread_t thread;
        if (pthread_create(&thread, NULL, download_worker, download) == 0)
        {
            (void)pthread_detach(thread);
            // The client waits for the response state to change before releasing the request.
            return cache_serve(entry, client_fd, true);
        }
        free(download);
    }
    cache_finish_download(entry, false);
    return CACHE_FAILED;
}

bool download_try_cache(int client_fd, const http_message_t *message, const http_request_t *request)
{
    if (!cache_request_allowed(message, request))
    {
        return false;
    }

    // The key omits the first slash, including when the request omitted it.
    const char *path = *request->path == '/' ? request->path + 1 : request->path;
    bool created;
    cache_entry_t *entry = cache_acquire(request->host, request->port, path, &created);
    if (entry == NULL)
    {
        return false;
    }

    cache_result_t result = created ? start_download(entry, client_fd, message, request)
                                    : cache_serve(entry, client_fd, false);
    cache_release(entry);
    if (result == CACHE_FAILED)
    {
        http_send_error(client_fd, HTTP_BAD_GATEWAY);
    }
    return result != CACHE_BYPASS;
}
