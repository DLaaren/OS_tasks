#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <unistd.h>
#include <pthread.h>
#include <string.h>
#include <stdatomic.h>
#include <stdint.h>

#include "picohttpparser.h"
#include "parser.h"
#include "network.h"
#include "http.h"

#define MAX_THREADS 100
#define DEFAULT_PORT 80
#define REQUEST_BUFFER_SIZE 32768

static atomic_int active_threads = 0;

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

        ssize_t received = recv(
            client_fd, buffer + used,
            REQUEST_BUFFER_SIZE - used, 0
        );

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
                printf("  continuation: %.*s",
                       (int)headers[i].value_len, headers[i].value);
                printf("\n");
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

    error = pthread_attr_setdetachstate(
        &thread_attributes, PTHREAD_CREATE_DETACHED
    );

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