#include "proxy.h"
#include "http.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netdb.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static int send_all(int fd, const char *buf, size_t len) {
    size_t sent = 0;

    while (sent < len) {
        ssize_t n = send(fd, buf + sent, len - sent, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        if (n == 0) {
            return -1;
        }
        sent += (size_t)n;
    }

    return 0;
}

int create_listen_socket(int port) {
    int fd;
    int opt = 1;
    struct sockaddr_in addr;

    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        perror("socket");
        return -1;
    }

    if (setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt)) < 0) {
        perror("setsockopt");
        close(fd);
        return -1;
    }

    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons((uint16_t)port);

    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("bind");
        close(fd);
        return -1;
    }

    if (listen(fd, LISTEN_BACKLOG) < 0) {
        perror("listen");
        close(fd);
        return -1;
    }

    return fd;
}

static int connect_to_server(const char *host, const char *port) {
    struct addrinfo hints;
    struct addrinfo *res = NULL;
    struct addrinfo *it;
    int server_fd = -1;

    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;

    if (getaddrinfo(host, port, &hints, &res) != 0) {
        return -1;
    }

    for (it = res; it != NULL; it = it->ai_next) {
        server_fd = socket(it->ai_family, it->ai_socktype, it->ai_protocol);
        if (server_fd < 0) {
            continue;
        }
        if (connect(server_fd, it->ai_addr, it->ai_addrlen) == 0) {
            break;
        }
        close(server_fd);
        server_fd = -1;
    }

    freeaddrinfo(res);
    return server_fd;
}

static int read_request_headers(int client_fd, char *buf, size_t buf_size,
                                size_t *total_read, size_t *header_len) {
    size_t received = 0;

    while (received < buf_size - 1) {
        ssize_t n = recv(client_fd, buf + received, buf_size - 1 - received, 0);
        const char *end;

        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        if (n == 0) {
            return -1;
        }

        received += (size_t)n;
        buf[received] = '\0';

        end = strstr(buf, HTTP_HEADER_END);
        if (end != NULL) {
            *total_read = received;
            *header_len = (size_t)(end - buf) + strlen(HTTP_HEADER_END);
            return 0;
        }
    }

    return -1;
}

static int forward_request_body(int client_fd, int server_fd,
                                const char *initial_data, size_t initial_len,
                                size_t content_length) {
    char buf[RELAY_BUF_SIZE];
    size_t forwarded = 0;

    if (initial_len > 0) {
        size_t to_send = (initial_len < content_length) ? initial_len : content_length;
        if (send_all(server_fd, initial_data, to_send) != 0) {
            return -1;
        }
        forwarded = to_send;
    }

    while (forwarded < content_length) {
        size_t remaining = content_length - forwarded;
        size_t chunk = (remaining < sizeof(buf)) ? remaining : sizeof(buf);
        ssize_t n = recv(client_fd, buf, chunk, 0);

        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        if (n == 0) {
            return -1;
        }
        if (send_all(server_fd, buf, (size_t)n) != 0) {
            return -1;
        }
        forwarded += (size_t)n;
    }

    return 0;
}

static void relay_response(int server_fd, int client_fd) {
    char buf[RELAY_BUF_SIZE];

    for (;;) {
        ssize_t n = recv(server_fd, buf, sizeof(buf), 0);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        if (n == 0) {
            break;
        }
        if (send_all(client_fd, buf, (size_t)n) != 0) {
            break;
        }
    }
}

void *client_thread(void *arg) {
    int client_fd = *(int *)arg;
    int server_fd = -1;
    char req_buf[HTTP_REQUEST_BUF_SIZE];
    char out_buf[HTTP_REQUEST_BUF_SIZE];
    size_t total_read = 0;
    size_t header_len = 0;
    size_t out_len = 0;
    struct http_request req;
    int parse_res;

    free(arg);

    if (read_request_headers(client_fd, req_buf, sizeof(req_buf),
                             &total_read, &header_len) != 0) {
        close(client_fd);
        return NULL;
    }

    parse_res = http_parse_request(req_buf, header_len, &req);
    if (parse_res == HTTP_PARSE_UNSUPPORTED) {
        http_send_error(client_fd, HTTP_STATUS_NOT_IMPLEMENTED, "Not Implemented");
        close(client_fd);
        return NULL;
    }
    if (parse_res != HTTP_PARSE_OK) {
        http_send_error(client_fd, HTTP_STATUS_BAD_REQUEST, "Bad Request");
        close(client_fd);
        return NULL;
    }

    if (http_build_request(&req, req_buf, header_len, out_buf, sizeof(out_buf), &out_len) != 0) {
        http_send_error(client_fd, HTTP_STATUS_BAD_REQUEST, "Bad Request");
        close(client_fd);
        return NULL;
    }

    server_fd = connect_to_server(req.host, req.port);
    if (server_fd < 0) {
        http_send_error(client_fd, HTTP_STATUS_BAD_GATEWAY, "Bad Gateway");
        close(client_fd);
        return NULL;
    }

    if (send_all(server_fd, out_buf, out_len) != 0) {
        close(server_fd);
        close(client_fd);
        return NULL;
    }

    if (req.has_content_length && req.content_length > 0) {
        const char *extra = req_buf + header_len;
        size_t extra_len = total_read - header_len;
        if (forward_request_body(client_fd, server_fd, extra, extra_len, req.content_length) != 0) {
            close(server_fd);
            close(client_fd);
            return NULL;
        }
    }

    relay_response(server_fd, client_fd);

    close(server_fd);
    close(client_fd);
    return NULL;
}
