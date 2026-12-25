#include "network.h"

#include <errno.h>
#include <stdio.h>
#include <netdb.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

int set_socket_timeouts(int socket_fd, int seconds)
{
    struct timeval timeout = {
        .tv_sec = seconds,
        .tv_usec = 0
    };

    if (setsockopt(socket_fd, SOL_SOCKET, SO_RCVTIMEO,
                   &timeout, sizeof(timeout)) == -1) {
        perror("SO_RCVTIMEO");
        return -1;
    }

    if (setsockopt(socket_fd, SOL_SOCKET, SO_SNDTIMEO,
                   &timeout, sizeof(timeout)) == -1) {
        perror("SO_SNDTIMEO");
        return -1;
    }

    return 0;
}

int connect_to_server(const struct destination *destination)
{
    struct addrinfo hints = {
        .ai_family = AF_UNSPEC,
        .ai_socktype = SOCK_STREAM
    };

    struct addrinfo *addresses = NULL;

    int error = getaddrinfo(
        destination->host, destination->port,
        &hints, &addresses
    );

    if (error != 0) {
        fprintf(stderr, "getaddrinfo: %s\n", gai_strerror(error));
        return -1;
    }

    int server_fd = -1;

    for (struct addrinfo *current = addresses;
         current != NULL;
         current = current->ai_next) {
        server_fd = socket(
            current->ai_family,
            current->ai_socktype,
            current->ai_protocol
        );

        if (server_fd == -1) {
            continue;
        }

        if (connect(server_fd, current->ai_addr,
                    current->ai_addrlen) == 0) {
            break;
        }

        close(server_fd);
        server_fd = -1;
    }

    freeaddrinfo(addresses);

    if (server_fd == -1) {
        fprintf(stderr, "Could not connect to destination server\n");
    }

    return server_fd;
}

int send_all(int socket_fd, const char *data, size_t length)
{
    size_t sent = 0;

    while (sent < length) {
        ssize_t result = send(
            socket_fd, data + sent, length - sent, MSG_NOSIGNAL
        );

        if (result == -1) {
            if (errno == EINTR) {
                continue;
            }

            perror("send");
            return -1;
        }

        if (result == 0) {
            return -1;
        }

        sent += (size_t)result;
    }

    return 0;
}