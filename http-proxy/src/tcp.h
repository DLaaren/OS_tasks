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
void tcp_finish(int fd);
ssize_t tcp_receive(int fd, void *buffer, size_t size);
int tcp_send_all(int fd, const void *buffer, size_t size);
int tcp_write_socket(void *context, const void *buffer, size_t size);
tcp_copy_result_t tcp_copy_to(int source_fd, const tcp_writer_t *writer, const char *buffer,
                             size_t buffered, const size_t *body_size);
tcp_copy_result_t tcp_copy(int source_fd, int target_fd, const char *buffer,
                           size_t buffered, const size_t *body_size);
