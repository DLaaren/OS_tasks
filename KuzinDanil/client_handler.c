#define _GNU_SOURCE
#include <unistd.h>
#include <stdio.h>
#include <errno.h>
#include <sys/socket.h>
#include "client_handler.h"
#include "http_request.h"
#include "network.h"

#define BUFFER_SIZE_BYTES 16384
#define MAX_BUFFER_SIZE_BYTES 65536

_Static_assert(BUFFER_SIZE_BYTES <= MAX_BUFFER_SIZE_BYTES, "Buffer size exceeds stack allocation limit");

static int forward_response(int server_fd, int client_fd);
static int send_error(int client_fd, const char *status);
static int forward_request_body(int client_fd, int server_fd, const http_request_t *request);

void handle_client(int client_fd) {
    http_request_t request;

    if (receive_request(client_fd, &request) == -1) {
        send_error(client_fd, "400 Bad Request");
        return;
    }

    int server_fd = connect_to_server(request.host, request.port);

    if (server_fd == -1) {
        send_error(client_fd, "502 Bad Gateway");
        return;
    }

    if (send_all(server_fd, request.data, request.length) == -1) {
        send_error(client_fd, "502 Bad Gateway");
    } else if (forward_request_body(client_fd, server_fd, &request) == 0) {

        if (forward_response(server_fd, client_fd) == -1) {
            fprintf(stderr, "Failed to forward response\n");
        }
    }

    close_socket(server_fd);
}

static int forward_response(int server_fd, int client_fd) {
    char buffer[BUFFER_SIZE_BYTES];

    while (1) {
        ssize_t n = TEMP_FAILURE_RETRY(recv(server_fd, buffer, sizeof(buffer), 0));
        if (n == -1) {
            perror("recv");
            return -1;
        }

        if (n == 0) {
            return 0;
        }

        if (send_all(client_fd, buffer, (size_t)n) == -1) {
            return -1;
        }
    }
}

static int send_error(int client_fd, const char *status) {
    char response[BUFFER_SIZE_BYTES];

    int n = snprintf(response, sizeof(response),
                     "HTTP/1.0 %s\r\n"
                     "Content-Length: 0\r\n"
                     "Connection: close\r\n\r\n",
                     status);

    if (n < 0 || (size_t)n >= sizeof(response)) {
        return -1;
    }

    return send_all(client_fd, response, (size_t)n);
}


static int forward_request_body(int client_fd, int server_fd, const http_request_t *request) {
    if (send_all(server_fd, request->body, request->body_received) == -1) {
        return -1;
    }

    size_t remaining = request->body_length - request->body_received;
    char buffer[BUFFER_SIZE_BYTES];

    while (remaining > 0) {
        size_t chunk = remaining < sizeof(buffer)
                       ? remaining : sizeof(buffer);

        ssize_t n = TEMP_FAILURE_RETRY(recv(client_fd, buffer, chunk, 0));

        if (n == -1) {
            perror("recv");
            return -1;
        }

        if (n == 0) {
            return -1;
        }

        if (send_all(server_fd, buffer, (size_t)n) == -1) {
            return -1;
        }

        remaining -= (size_t)n;
    }

    return 0;
}
