#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

typedef enum
{
    TCP_COPY_OK,
    TCP_COPY_READ_FAILED,
    TCP_COPY_WRITE_FAILED
} tcp_copy_result_t;

typedef struct
{
    int (*write)(void *context, const void *buffer, size_t size);
    void *context;
} tcp_writer_t;

bool tcp_parse_port(const char *text, size_t size, uint16_t *port);
int tcp_listen(uint16_t port);
int tcp_connect(const char *host, uint16_t port);
int tcp_set_timeout(int fd);

// Prepares the connection for a graceful close by shutting down writes and draining queued input.
// The caller still closes the socket.
void tcp_finish(int fd);
ssize_t tcp_receive(int fd, void *buffer, size_t size);
int tcp_send_all(int fd, const void *buffer, size_t size);

// Sends data to a socket as a writer callback. The context points to its descriptor.
int tcp_write_socket(void *context, const void *buffer, size_t size);

// Streams data from a socket to a writer, starting with the buffered prefix.
// Copies exactly *body_size bytes on success. A NULL body_size means read to EOF.
tcp_copy_result_t tcp_copy_to(int source_fd, const tcp_writer_t *writer, const char *buffer,
                             size_t buffered, const size_t *body_size);
tcp_copy_result_t tcp_copy(int source_fd, int target_fd, const char *buffer,
                           size_t buffered, const size_t *body_size);
