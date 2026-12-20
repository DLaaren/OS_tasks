#include "proxy.h"

#include "cache.h"
#include "download.h"
#include "http.h"
#include "tcp.h"

#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static void relay_response(int origin_fd, int client_fd, const char *method)
{
    http_message_t response = {0};
    int status = http_read_response(origin_fd, &response);
    if (status == -1)
    {
        http_send_error(client_fd, HTTP_BAD_GATEWAY);
        return;
    }
    http_relay_response(origin_fd, client_fd, &response, status, strcmp(method, "HEAD") == 0);
    (void)fprintf(stderr, "[proxy] direct response fd=%d status=%d\n", client_fd, status);
}

static void relay_request(int client_fd, int origin_fd, const http_message_t *message,
                          const http_request_t *request)
{
    if (http_send_request(origin_fd, message, request) == -1)
    {
        http_send_error(client_fd, HTTP_BAD_GATEWAY);
        return;
    }

    tcp_copy_result_t result = tcp_copy(client_fd, origin_fd, message->buffer + message->head_size,
                                        message->buffered_body, &message->body_size);
    if (result != TCP_COPY_OK)
    {
        http_send_error(client_fd, result == TCP_COPY_READ_FAILED ? HTTP_BAD_REQUEST : HTTP_BAD_GATEWAY);
        return;
    }

    relay_response(origin_fd, client_fd, request->method);
}

static void handle_connection(int client_fd)
{
    if (tcp_set_timeout(client_fd) == -1)
    {
        return;
    }

    http_message_t message = {0};
    http_request_t request;
    http_result_t result = http_read_message(client_fd, &message);
    if (result == HTTP_OK)
    {
        result = http_parse_request(&message, &request);
    }
    if (result != HTTP_OK)
    {
        http_send_error(client_fd, result);
        return;
    }

    (void)fprintf(stderr, "[proxy] request fd=%d method=%.32s host=%s port=%u\n",
                  client_fd, request.method, request.host, (unsigned)request.port);
    if (download_try_cache(client_fd, &message, &request))
    {
        return;
    }

    (void)fprintf(stderr, "[proxy] direct request fd=%d\n", client_fd);
    int origin_fd = tcp_connect(request.host, request.port);
    if (origin_fd == -1)
    {
        http_send_error(client_fd, HTTP_BAD_GATEWAY);
        return;
    }
    relay_request(client_fd, origin_fd, &message, &request);
    close(origin_fd);
}

static void *connection_worker(void *arg)
{
    int client_fd = (int)(intptr_t)arg;

    handle_connection(client_fd);
    tcp_finish(client_fd);
    close(client_fd);
    return NULL;
}

static int start_worker(int client_fd, const pthread_attr_t *attr)
{
    pthread_t thread;
    return pthread_create(&thread, attr, connection_worker, (void *)(intptr_t)client_fd);
}

static void accept_connections(int listener_fd, const pthread_attr_t *attr)
{
    for (;;)
    {
        int client_fd = accept(listener_fd, NULL, NULL);
        if (client_fd == -1)
        {
            if (errno == EINTR || errno == ECONNABORTED)
            {
                continue;
            }

            perror("accept");
            return;
        }

        // A successful start transfers ownership of the socket to the worker.
        int error = start_worker(client_fd, attr);
        if (error != 0)
        {
            (void)fprintf(stderr, "Cannot start connection worker: %s\n", strerror(error));
            close(client_fd);
        }
    }
}

int proxy_run(uint16_t port)
{
    pthread_attr_t attr;
    int error = pthread_attr_init(&attr);
    if (error != 0)
    {
        (void)fprintf(stderr, "pthread_attr_init: %s\n", strerror(error));
        return EXIT_FAILURE;
    }
    error = pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    if (error != 0)
    {
        (void)fprintf(stderr, "pthread_attr_setdetachstate: %s\n", strerror(error));
        pthread_attr_destroy(&attr);
        return EXIT_FAILURE;
    }

    int listener_fd = tcp_listen(port);
    if (listener_fd == -1)
    {
        perror("listen socket");
    }
    else
    {
        if (cache_start() == -1)
        {
            perror("cache");
        }
        else
        {
            (void)fprintf(stderr, "[proxy] listening port=%u\n", (unsigned)port);
            accept_connections(listener_fd, &attr);
        }
        close(listener_fd);
    }

    pthread_attr_destroy(&attr);
    return EXIT_FAILURE;
}
