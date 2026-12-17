#include "tcp.h"

#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/types.h>
#include <unistd.h>

#define SOCKET_TIMEOUT_SECONDS 30
#define COPY_BUFFER_SIZE 8192
#define FINISH_READ_LIMIT ((size_t)32 * 1024)

bool tcp_parse_port(const char *text, size_t size, uint16_t *port)
{
    uint32_t number = 0;
    for (size_t i = 0; i < size; i++)
    {
        if (text[i] < '0' || text[i] > '9')
        {
            return false;
        }
        number = number * 10 + (uint32_t)(text[i] - '0');
        if (number > UINT16_MAX)
        {
            return false;
        }
    }

    if (number == 0)
    {
        return false;
    }
    *port = (uint16_t)number;
    return true;
}

int tcp_listen(uint16_t port)
{
    int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd == -1)
    {
        return -1;
    }

    struct sockaddr_in address = {
        .sin_family = AF_INET,
        .sin_port = htons(port),
        .sin_addr.s_addr = htonl(INADDR_ANY)
    };
    const int reuse = 1;

    if (setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse)) == -1 ||
        bind(fd, (const struct sockaddr *)&address, sizeof(address)) == -1 ||
        listen(fd, SOMAXCONN) == -1)
    {
        int error = errno;
        close(fd);
        errno = error;
        return -1;
    }

    return fd;
}

int tcp_set_timeout(int fd)
{
    const struct timeval timeout = {.tv_sec = SOCKET_TIMEOUT_SECONDS};

    if (setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) == -1)
    {
        return -1;
    }
    return setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
}

int tcp_connect(const char *host, uint16_t port)
{
    char service[sizeof("65535")];
    int size = snprintf(service, sizeof(service), "%u", (unsigned int)port);
    if (size < 0 || (size_t)size >= sizeof(service))
    {
        return -1;
    }

    const struct addrinfo hints = {
        .ai_family = AF_UNSPEC,
        .ai_socktype = SOCK_STREAM,
        .ai_flags = AI_NUMERICSERV
    };
    struct addrinfo *addresses;
    if (getaddrinfo(host, service, &hints, &addresses) != 0)
    {
        return -1;
    }

    int fd = -1;
    for (const struct addrinfo *address = addresses; address != NULL; address = address->ai_next)
    {
        fd = socket(address->ai_family, address->ai_socktype, address->ai_protocol);
        if (fd == -1)
        {
            continue;
        }
        if (tcp_set_timeout(fd) == 0 && connect(fd, address->ai_addr, address->ai_addrlen) == 0)
        {
            break;
        }
        close(fd);
        fd = -1;
    }

    freeaddrinfo(addresses);
    return fd;
}

ssize_t tcp_receive(int fd, void *buffer, size_t size)
{
    ssize_t received;
    do
    {
        received = recv(fd, buffer, size, 0);
    } while (received == -1 && errno == EINTR);

    return received;
}

void tcp_finish(int fd)
{
    shutdown(fd, SHUT_WR);

    // Discard queued input so closing after an early response does not reset the connection.
    char buffer[COPY_BUFFER_SIZE];
    for (size_t remaining = FINISH_READ_LIMIT; remaining > 0;)
    {
        size_t size = remaining < sizeof(buffer) ? remaining : sizeof(buffer);
        ssize_t received = recv(fd, buffer, size, MSG_DONTWAIT);
        if (received <= 0)
        {
            break;
        }
        remaining -= (size_t)received;
    }
}

int tcp_send_all(int fd, const void *buffer, size_t size)
{
    const char *data = buffer;
    while (size > 0)
    {
        ssize_t sent = send(fd, data, size, MSG_NOSIGNAL);
        if (sent == -1 && errno == EINTR)
        {
            continue;
        }
        if (sent <= 0)
        {
            return -1;
        }
        data += sent;
        size -= (size_t)sent;
    }

    return 0;
}

int tcp_write_socket(void *context, const void *buffer, size_t size)
{
    return tcp_send_all(*(int *)context, buffer, size);
}

tcp_copy_result_t tcp_copy_to(int source_fd, const tcp_writer_t *writer, const char *buffer,
                             size_t buffered, const size_t *body_size)
{
    size_t remaining = body_size == NULL ? 0 : *body_size;
    if (body_size != NULL && buffered > remaining)
    {
        buffered = remaining;
    }
    if (writer->write(writer->context, buffer, buffered) == -1)
    {
        return TCP_COPY_WRITE_FAILED;
    }
    if (body_size != NULL)
    {
        remaining -= buffered;
    }

    char data[COPY_BUFFER_SIZE];
    while (body_size == NULL || remaining > 0)
    {
        size_t next_size = sizeof(data);
        if (body_size != NULL && remaining < next_size)
        {
            next_size = remaining;
        }

        ssize_t received = tcp_receive(source_fd, data, next_size);
        if (received <= 0)
        {
            return received == 0 && body_size == NULL ? TCP_COPY_OK : TCP_COPY_READ_FAILED;
        }
        if (writer->write(writer->context, data, (size_t)received) == -1)
        {
            return TCP_COPY_WRITE_FAILED;
        }
        if (body_size != NULL)
        {
            remaining -= (size_t)received;
        }
    }

    return TCP_COPY_OK;
}

tcp_copy_result_t tcp_copy(int source_fd, int target_fd, const char *buffer,
                          size_t buffered, const size_t *body_size)
{
    tcp_writer_t writer = {tcp_write_socket, &target_fd};
    return tcp_copy_to(source_fd, &writer, buffer, buffered, body_size);
}
