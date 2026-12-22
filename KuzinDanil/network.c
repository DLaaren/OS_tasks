#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <unistd.h>
#include <sys/socket.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netdb.h>
#include <errno.h>
#include "network.h"
#include <sys/time.h>

#define SOCKET_TIMEOUT_SEC 30
#define PROXY_PORT 1234
#define BACKLOG 128

int set_socket_timeout(int fd) {
    struct timeval timeout = {
        .tv_sec = SOCKET_TIMEOUT_SEC,
        .tv_usec = 0
    };

    if (setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) == -1) {
        perror("SO_RCVTIMEO");
        return -1;
    }

    if (setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)) == -1) {
        perror("SO_SNDTIMEO");
        return -1;
    }

    return 0;
}

int create_listener(void){
    int listen_fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);

    if (listen_fd == -1) {
        perror("socket");
        return -1;
    }
    
    const int reuse_addr = 1;
    if (setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &reuse_addr, sizeof(reuse_addr)) == -1) {
        perror("setsockopt");
        close_socket(listen_fd);
        return -1;
    }
    struct sockaddr_in addr = {
        .sin_family = AF_INET,
        .sin_port = htons(PROXY_PORT),
        .sin_addr.s_addr = htonl(INADDR_ANY)
    };
    
    if (bind(listen_fd, (struct sockaddr *)&addr, sizeof(addr)) == -1) {
        perror("bind");
        close_socket(listen_fd);
        return -1;
    }

    if (listen(listen_fd, BACKLOG) == -1) {
        perror("listen");
        close_socket(listen_fd);
        return -1;
    }

    return listen_fd;
}

int close_socket(int fd){
    if (close(fd) == -1) {
        perror("close");
        return -1;
    }

    return 0;
}

int connect_to_server(const char *host, const char *port) {
    struct addrinfo hints = {
        .ai_family = AF_UNSPEC,
        .ai_socktype = SOCK_STREAM,
        .ai_protocol = IPPROTO_TCP,
        .ai_flags = AI_NUMERICSERV
    };

    struct addrinfo *addresses = NULL;

    int err = getaddrinfo(host, port, &hints, &addresses);
    if (err != 0) {
        fprintf(stderr, "getaddrinfo: %s\n", gai_strerror(err));
        return -1;
    }

    int server_fd = -1;
    int last_error = 0;

    for (struct addrinfo *addr = addresses; addr != NULL; addr = addr->ai_next) {

        server_fd = socket(addr->ai_family, addr->ai_socktype, addr->ai_protocol);
        if (server_fd == -1) {
            last_error = errno;
            continue;
        }

        if (set_socket_timeout(server_fd) == 0 && connect(server_fd, addr->ai_addr, addr->ai_addrlen) == 0) {
            break;
        }

        last_error = errno;
        close_socket(server_fd);
        server_fd = -1;
    }

    freeaddrinfo(addresses);
    if (server_fd == -1 && last_error != 0) {
        errno = last_error;
        perror("connect_to_server");
    }

    return server_fd;
}

int send_all(int fd, const void *buffer, size_t size) {
    const char *data = buffer;
    size_t sent = 0;

    while (sent < size) {
        ssize_t n = send(fd, data + sent, size - sent, MSG_NOSIGNAL);

        if (n == -1) {
            if (errno == EINTR) {
                continue;
            }

            perror("send");
            return -1;
        }

        if (n == 0) {
            return -1;
        }

        sent += (size_t)n;
    }

    return 0;
}
