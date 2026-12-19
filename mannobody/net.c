#define _POSIX_C_SOURCE 200809L

#include "net.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netdb.h>
#include <stdio.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

enum { SOCKET_TIMEOUT = 15 };

ssize_t net_receive(int fd, void *buffer, size_t size)
{
    ssize_t received;
    do {
        received = recv(fd, buffer, size, 0);
    } while (received < 0 && errno == EINTR);
    return received;
}

bool net_send_all(int fd, const void *buffer, size_t size)
{
    const char *pos = buffer;
    while (size > 0) {
        ssize_t sent = send(fd, pos, size, 0);
        if (sent < 0 && errno == EINTR) {
            continue;
        }
        if (sent <= 0) {
            return false;
        }
        pos += sent;
        size -= (size_t)sent;
    }
    return true;
}

bool net_set_timeouts(int fd)
{
    struct timeval timeout = { .tv_sec = SOCKET_TIMEOUT };
    return setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) == 0
        && setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)) == 0;
}

int net_connect_server(const char *host, const char *port)
{
    struct addrinfo hints = { .ai_family = AF_UNSPEC, .ai_socktype = SOCK_STREAM };
    struct addrinfo *addresses;
    if (getaddrinfo(host, port, &hints, &addresses) != 0) {
        return -1;
    }
    int server = -1;
    for (const struct addrinfo *address = addresses; address != NULL; address = address->ai_next) {
        server = socket(address->ai_family, address->ai_socktype, address->ai_protocol);
        if (server < 0) {
            continue;
        }
        if (net_set_timeouts(server) && connect(server, address->ai_addr, address->ai_addrlen) == 0) {
            break;
        }
        close(server);
        server = -1;
    }
    freeaddrinfo(addresses);
    return server;
}

int net_listen_on(uint16_t port)
{
    int listener = socket(AF_INET, SOCK_STREAM, 0);
    if (listener < 0) {
        perror("socket");
        return -1;
    }
    struct sockaddr_in address = {
        .sin_family = AF_INET,
        .sin_port = htons(port),
        .sin_addr.s_addr = htonl(INADDR_LOOPBACK),
    };
    // Allow a quick restart while earlier connections are still in TIME_WAIT.
    if (setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &(int){1}, sizeof(int)) < 0) {
        perror("setsockopt SO_REUSEADDR");
        close(listener);
        return -1;
    }
    if (bind(listener, (const struct sockaddr *)&address, sizeof(address)) < 0) {
        perror("bind 127.0.0.1");
        close(listener);
        return -1;
    }
    if (listen(listener, SOMAXCONN) < 0) {
        perror("listen");
        close(listener);
        return -1;
    }
    return listener;
}
