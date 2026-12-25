#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <unistd.h>
#include <pthread.h>
#include <string.h>
#include "picohttpparser.h"
#include <netdb.h>
#include <sys/time.h>
#include <stdatomic.h>
#include <stdint.h>

#define MAX_THREADS 100
#define DEFAULT_PORT 80
#define REQUEST_BUFFER_SIZE 32768
#define OUTGOING_REQUEST_SIZE 16384
#define HTTP_BAD_GATEWAY 502
#define HTTP_BAD_GATEWAY_REASON "Bad Gateway"

static atomic_int active_threads = 0;

static int parse_port(const char *text)
{
    char *end = NULL;

    errno = 0;
    long port = strtol(text, &end, 10);

    if (errno != 0 || end == text || *end != '\0'
        || port < 1 || port > 65535) {
        return -1;
    }

    return (int)port;
}

struct destination {
    char host[256];
    char port[8];
    char path[8192];
};

static int parse_destination(
    const char *target,
    size_t target_length,
    struct destination *destination
)
{
    const char prefix[] = "http://";
    size_t prefix_length = sizeof(prefix) - 1;

    if (target_length <= prefix_length
        || memcmp(target, prefix, prefix_length) != 0) {
        return -1;
    }

    const char *authority = target + prefix_length;
    const char *end = target + target_length;
    const char *authority_end = authority;

    while (authority_end < end
           && *authority_end != '/'
           && *authority_end != '?'
           && *authority_end != '#') {
        ++authority_end;
    }

    const char *colon = NULL;

    for (const char *p = authority; p < authority_end; ++p) {
        unsigned char character = (unsigned char)*p;

        if (character <= 32 || character >= 127
            || *p == '@' || *p == '[' || *p == ']'
            || *p == '\\') {
            return -1;
        }

        if (*p == ':') {
            if (colon != NULL) {
                return -1;
            }
            colon = p;
        }
    }

    const char *host_end = colon != NULL ? colon : authority_end;
    size_t host_length = (size_t)(host_end - authority);

    if (host_length == 0
        || host_length >= sizeof(destination->host)) {
        return -1;
    }

    memcpy(destination->host, authority, host_length);
    destination->host[host_length] = '\0';

    strcpy(destination->port, "80");

    if (colon != NULL) {
        size_t port_length = (size_t)(authority_end - colon - 1);

        if (port_length == 0
            || port_length >= sizeof(destination->port)) {
            return -1;
        }

        for (const char *p = colon + 1; p < authority_end; ++p) {
            if (*p < '0' || *p > '9') {
                return -1;
            }
        }

        memcpy(destination->port, colon + 1, port_length);
        destination->port[port_length] = '\0';

        if (parse_port(destination->port) == -1) {
            return -1;
        }
    }

    for (const char *p = authority_end; p < end; ++p) {
        if (*p == '#') {
            return -1;
        }
    }

    size_t remaining = (size_t)(end - authority_end);
    size_t prepend_slash =
        remaining == 0 || *authority_end == '?' ? 1 : 0;

    if (remaining + prepend_slash >= sizeof(destination->path)) {
        return -1;
    }

    if (prepend_slash != 0) {
        destination->path[0] = '/';
    }

    memcpy(destination->path + prepend_slash,
           authority_end, remaining);
    destination->path[remaining + prepend_slash] = '\0';

    return 0;
}

static int set_socket_timeouts(int socket_fd, int seconds)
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

static int connect_to_server(const struct destination *destination)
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

static int send_all(int socket_fd, const char *data, size_t length)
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

static void send_http_error(
    int client_fd,
    int status,
    const char *reason
)
{
    char body[256];

    int body_length = snprintf(
        body, sizeof(body), "%d %s\n", status, reason
    );

    if (body_length < 0 || (size_t)body_length >= sizeof(body)) {
        return;
    }

    char response[1024];

    int response_length = snprintf(
        response, sizeof(response),
        "HTTP/1.0 %d %s\r\n"
        "Content-Type: text/plain; charset=utf-8\r\n"
        "Content-Length: %d\r\n"
        "Connection: close\r\n"
        "\r\n"
        "%s",
        status, reason, body_length, body
    );

    if (response_length < 0
        || (size_t)response_length >= sizeof(response)) {
        return;
    }

    send_all(client_fd, response, (size_t)response_length);
}

static void forward_get(
    int client_fd,
    const struct destination *destination
)
{
    char *request = malloc(OUTGOING_REQUEST_SIZE);

    if (request == NULL) {
        perror("malloc");
        return;
    }

    int request_length = snprintf(
        request, OUTGOING_REQUEST_SIZE,
        "GET %s HTTP/1.0\r\n"
        "Host: %s:%s\r\n"
        "Connection: close\r\n"
        "\r\n",
        destination->path,
        destination->host,
        destination->port
    );

    if (request_length < 0 || (size_t)request_length >= OUTGOING_REQUEST_SIZE) {
        fprintf(stderr, "Outgoing request is too large\n");
        return;
    }

    int remote_fd = connect_to_server(destination);
    if (remote_fd == -1) {
        send_http_error(client_fd, HTTP_BAD_GATEWAY, HTTP_BAD_GATEWAY_REASON);
        return;
    }

    if (set_socket_timeouts(remote_fd, 60) == -1) {
        send_http_error(client_fd, HTTP_BAD_GATEWAY, HTTP_BAD_GATEWAY_REASON);
        close(remote_fd);
        return;
    }

    if (send_all(remote_fd, request, (size_t)request_length) == -1) {
        send_http_error(client_fd, HTTP_BAD_GATEWAY, HTTP_BAD_GATEWAY_REASON);
        close(remote_fd);
        return;
    }

    char buffer[16384];
    int response_started = 0;

    for (;;) {
        ssize_t received = recv(remote_fd, buffer, sizeof(buffer), 0);

        if (received == -1) {
            if (errno == EINTR) {
                continue;
            }

            int timed_out = errno == EAGAIN || errno == EWOULDBLOCK;

            if (timed_out) {
                fprintf(stderr, "Destination read timeout\n");
            } else {
                perror("recv from server");
            }

            if (!response_started) {
                if (timed_out) {
                    send_http_error(client_fd, 504, "Gateway Timeout");
                } else {
                    send_http_error(client_fd, HTTP_BAD_GATEWAY, HTTP_BAD_GATEWAY_REASON);
                }
            }

            break;
        }

        if (received == 0) {
            if (!response_started) {
                send_http_error(client_fd, HTTP_BAD_GATEWAY, HTTP_BAD_GATEWAY_REASON);
            }
            break;
        }

        response_started = 1;

        if (send_all(client_fd, buffer, (size_t)received) == -1) {
            break;
        }
    }

    close(remote_fd);
}

static void *handle_client(void *argument)
{
    int client_fd = (int)(intptr_t)argument;

    if (set_socket_timeouts(client_fd, 10) == -1) {
        close(client_fd);
        atomic_fetch_sub(&active_threads, 1);
        return NULL;
    }

    /* Ограничиваем размер заголовков и их количество. */
    char *buffer = malloc(REQUEST_BUFFER_SIZE);

    if (buffer == NULL) {
        perror("malloc");
        close(client_fd);
        atomic_fetch_sub(&active_threads, 1);
        return NULL;
    }
    size_t used = 0;

    const char *method;
    const char *target;
    size_t method_length;
    size_t target_length;
    int minor_version;

    struct phr_header headers[100];

    for (;;) {
        if (used == REQUEST_BUFFER_SIZE) {
            fprintf(stderr, "Request headers are too large\n");
            send_http_error(client_fd, 431, "Request Header Fields Too Large");
            break;
        }

        ssize_t received = recv(client_fd, buffer + used, REQUEST_BUFFER_SIZE - used, 0);

        if (received == -1) {
            if (errno == EINTR) {
                continue;
            }

            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                fprintf(stderr, "Client read timeout\n");
                send_http_error(client_fd, 408, "Request Timeout");
            } else {
                perror("recv");
            }

            break;
        }

        if (received == 0) {
            if (used != 0) {
                fprintf(stderr, "Client sent incomplete headers\n");
            }
            break;
        }

        size_t previous_length = used;
        used += (size_t)received;

        /* При каждом вызове заново указываем ёмкость массива. */
        size_t header_count = sizeof(headers) / sizeof(headers[0]);

        int result = phr_parse_request(
            buffer, used,
            &method, &method_length,
            &target, &target_length,
            &minor_version,
            headers, &header_count,
            previous_length
        );

        if (result == -2) {
            /* Запрос ещё не прочитан полностью. */
            continue;
        }

        if (result == -1) {
            fprintf(stderr, "Invalid HTTP request or too many headers\n");
            send_http_error(client_fd, 400, "Bad Request");
            break;
        }

        if (minor_version != 0 && minor_version != 1) {
            fprintf(stderr, "Unsupported HTTP version\n");
            send_http_error(client_fd, 505, "HTTP Version Not Supported");
            break;
        }

        struct destination destination;

        if (parse_destination(target, target_length, &destination) == -1) {
            fprintf(stderr, "Invalid or unsupported HTTP URL\n");
            send_http_error(client_fd, 400, "Bad Request");
            break;
        }

        flockfile(stdout);

        printf("Server: %s\n", destination.host);
        printf("Port: %s\n", destination.port);
        printf("Path: %s\n", destination.path);

        printf("Method: %.*s\n", (int)method_length, method);
        printf("Target: %.*s\n", (int)target_length, target);
        printf("Version: HTTP/1.%d\n", minor_version);

        for (size_t i = 0; i < header_count; ++i) {
            if (headers[i].name == NULL) {
                printf("  continuation: %.*s\n", (int)headers[i].value_len, headers[i].value);
                continue;
            }

            printf("Header: %.*s: %.*s\n",
                   (int)headers[i].name_len, headers[i].name,
                   (int)headers[i].value_len, headers[i].value);
        }

        printf("Header bytes: %d\n", result);
        fflush(stdout);
        funlockfile(stdout);

        if (method_length != 3 || memcmp(method, "GET", 3) != 0) {
            fprintf(stderr, "Unsupported method\n");
            send_http_error(client_fd, 501, "Not Implemented");
            break;
        }

        forward_get(client_fd, &destination);
        break;
    }

    free(buffer);
    close(client_fd);
    atomic_fetch_sub(&active_threads, 1);
    return NULL;
}

int main(int argc, char **argv)
{
    int port = DEFAULT_PORT;

    if (argc > 2) {
        fprintf(stderr, "Usage: %s [port]\n", argv[0]);
        return EXIT_FAILURE;
    }

    if (argc == 2) {
        port = parse_port(argv[1]);
        if (port == -1) {
            fprintf(stderr, "Invalid port: %s\n", argv[1]);
            return EXIT_FAILURE;
        }
    }

    int server_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (server_fd == -1) {
        perror("socket");
        return EXIT_FAILURE;
    }

    int reuse = 1;
    if (setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR,
                   &reuse, sizeof(reuse)) == -1) {
        perror("setsockopt");
        close(server_fd);
        return EXIT_FAILURE;
    }

    struct sockaddr_in address = {
        .sin_family = AF_INET,
        .sin_port = htons((unsigned short)port),
        .sin_addr = { .s_addr = htonl(INADDR_ANY) }
    };

    if (bind(server_fd, (struct sockaddr *)&address,
             sizeof(address)) == -1) {
        perror("bind");
        close(server_fd);
        return EXIT_FAILURE;
    }

    if (listen(server_fd, SOMAXCONN) == -1) {
        perror("listen");
        close(server_fd);
        return EXIT_FAILURE;
    }

    printf("Listening on port %d\n", port);
    fflush(stdout);

    pthread_attr_t thread_attributes;

    int error = pthread_attr_init(&thread_attributes);
    if (error != 0) {
        fprintf(stderr, "pthread_attr_init: %s\n", strerror(error));
        close(server_fd);
        return EXIT_FAILURE;
    }

    error = pthread_attr_setdetachstate(&thread_attributes, PTHREAD_CREATE_DETACHED);
    if (error != 0) {
        fprintf(stderr, "pthread_attr_setdetachstate: %s\n", strerror(error));

        error = pthread_attr_destroy(&thread_attributes);
        if (error != 0) {
            fprintf(stderr, "pthread_attr_destroy: %s\n", strerror(error));
        }

        close(server_fd);
        return EXIT_FAILURE;
    }

    for (;;) {
        int client_fd = accept(server_fd, NULL, NULL);

        if (client_fd == -1) {
            if (errno == EINTR) {
                continue;
            }

            perror("accept");

            error = pthread_attr_destroy(&thread_attributes);
            if (error != 0) {
                fprintf(stderr, "pthread_attr_destroy: %s\n",
                strerror(error));
            }

            close(server_fd);
            pthread_exit(NULL);
        }

        if (atomic_load(&active_threads) >= MAX_THREADS) {
            close(client_fd);
            continue;
        }

        pthread_t thread;

        atomic_fetch_add(&active_threads, 1);

        error = pthread_create(
            &thread, &thread_attributes,
            handle_client, (void *)(intptr_t)client_fd
        );

        if (error != 0) {
            fprintf(stderr, "pthread_create: %s\n", strerror(error));
            close(client_fd);

            atomic_fetch_sub(&active_threads, 1);

            continue;
        }

        puts("Client handler started");
    }
}
