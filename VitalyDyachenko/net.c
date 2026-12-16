#include "net.h"
#include "config.h"

#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

int parse_port(const char *s, int *out_port) {
    if (!s || *s < '0' || *s > '9') return -1;

    errno = 0;
    char *endp = NULL;
    long val = strtol(s, &endp, 10);
    if (errno != 0 || endp == s || *endp != '\0' || val < 1 || val > 65535)
        return -1;

    *out_port = (int)val;
    return 0;
}

void set_socket_timeouts(int fd, int rcv_sec, int snd_sec) {
    if (rcv_sec > 0) {
        struct timeval tv = { .tv_sec = rcv_sec, .tv_usec = 0 };
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    }
    if (snd_sec > 0) {
        struct timeval tv = { .tv_sec = snd_sec, .tv_usec = 0 };
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    }
}

int send_all(int fd, const char *buf, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        ssize_t s = send(fd, buf + sent, len - sent, 0);
        if (s < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (s == 0) return -1;
        sent += (size_t)s;
    }
    return 0;
}

read_status_t relay_exact(int src_fd, int dst_fd, size_t bytes) {
    char buf[BUFFER_SIZE];
    while (bytes > 0) {
        size_t chunk = (bytes < sizeof(buf)) ? bytes : sizeof(buf);
        ssize_t n = recv(src_fd, buf, chunk, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) return READ_TIMEOUT;
            return READ_CLIENT_CLOSED;
        }
        if (n == 0) return READ_CLIENT_CLOSED;

        if (send_all(dst_fd, buf, (size_t)n) != 0) return READ_ERROR;
        bytes -= (size_t)n;
    }
    return READ_OK;
}

void relay_to_eof(int src_fd, int dst_fd) {
    char buf[BUFFER_SIZE];
    while (1) {
        ssize_t n = recv(src_fd, buf, sizeof(buf), 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            perror("recv from server");
            return;
        }
        if (n == 0) return;

        if (send_all(dst_fd, buf, (size_t)n) != 0) {
            perror("send to client");
            return;
        }
    }
}

static int connect_with_timeout(int sockfd, const struct sockaddr *addr,
                                socklen_t addrlen, int timeout_sec) {
    int rc = connect(sockfd, addr, addrlen);
    if (rc < 0 && errno != EINPROGRESS) {
        return -1;
    }

    if (rc < 0) {
        struct timespec start, now;
        clock_gettime(CLOCK_MONOTONIC, &start);
        int timeout_ms = timeout_sec * 1000;

        while (1) {
            clock_gettime(CLOCK_MONOTONIC, &now);
            long elapsed_ms = (now.tv_sec - start.tv_sec) * 1000L
                            + (now.tv_nsec - start.tv_nsec) / 1000000L;
            if (elapsed_ms >= timeout_ms) {
                errno = ETIMEDOUT;
                return -1;
            }

            struct pollfd pfd = { .fd = sockfd, .events = POLLOUT, .revents = 0 };
            int prc = poll(&pfd, 1, (int)(timeout_ms - elapsed_ms));
            if (prc < 0) {
                if (errno == EINTR) continue;
                return -1;
            }
            if (prc == 0) {
                errno = ETIMEDOUT;
                return -1;
            }

            int so_err = 0;
            socklen_t len = sizeof(so_err);
            if (getsockopt(sockfd, SOL_SOCKET, SO_ERROR, &so_err, &len) < 0) {
                return -1;
            }
            if (so_err != 0) {
                errno = so_err;
                return -1;
            }
            break;
        }
    }

    int flags = fcntl(sockfd, F_GETFL, 0);
    if (flags < 0) return -1;
    return fcntl(sockfd, F_SETFL, flags & ~O_NONBLOCK);
}

int connect_to_server(const char *host, int port) {
    struct addrinfo hints = {0};
    struct addrinfo *res = NULL;
    struct addrinfo *p = NULL;
    char port_str[16];

    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;

    snprintf(port_str, sizeof(port_str), "%d", port);

    int rc = getaddrinfo(host, port_str, &hints, &res);
    if (rc != 0) {
        fprintf(stderr, "getaddrinfo(%s:%d): %s\n", host, port, gai_strerror(rc));
        return -1;
    }

    int sockfd = -1;
    for (p = res; p != NULL; p = p->ai_next) {
        sockfd = socket(p->ai_family,
                        p->ai_socktype | SOCK_NONBLOCK | SOCK_CLOEXEC,
                        p->ai_protocol);
        if (sockfd < 0) continue;

        if (connect_with_timeout(sockfd, p->ai_addr, p->ai_addrlen,
                                 SERVER_CONNECT_TIMEOUT) == 0) {
            set_socket_timeouts(sockfd, SERVER_IO_TIMEOUT, SERVER_IO_TIMEOUT);
            break;
        }
        close(sockfd);
        sockfd = -1;
    }

    freeaddrinfo(res);
    return sockfd;
}
