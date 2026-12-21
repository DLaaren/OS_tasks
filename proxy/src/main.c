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

static void *handle_client(void *argument)
{
    int client_fd = *(int *)argument;
    free(argument);

    /* Ограничиваем размер заголовков и их количество. */
    char buffer[32768];
    size_t used = 0;

    const char *method = NULL;
    const char *target = NULL;
    size_t method_length = 0;
    size_t target_length = 0;
    int minor_version = 0;

    struct phr_header headers[100];

    for (;;) {
        if (used == sizeof(buffer)) {
            fprintf(stderr, "Request headers are too large\n");
            break;
        }

        ssize_t received = recv(
            client_fd, buffer + used, sizeof(buffer) - used, 0
        );

        if (received == -1) {
            if (errno == EINTR) {
                continue;
            }

            perror("recv");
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
            break;
        }

        if (minor_version != 0 && minor_version != 1) {
            fprintf(stderr, "Unsupported HTTP version\n");
            break;
        }

        /*
         * Части запроса не заканчиваются нулевым байтом.
         * Поэтому при выводе обязательно указываем длину.
         */
        flockfile(stdout);

        printf("Method: %.*s\n", (int)method_length, method);
        printf("Target: %.*s\n", (int)target_length, target);
        printf("Version: HTTP/1.%d\n", minor_version);

        for (size_t i = 0; i < header_count; ++i) {
            if (headers[i].name == NULL) {
                printf("  continuation: %.*s\n",
                       (int)headers[i].value_len, headers[i].value);
                continue;
            }

            printf("Header: %.*s: %.*s\n",
                   (int)headers[i].name_len, headers[i].name,
                   (int)headers[i].value_len, headers[i].value);
        }

        printf("Header bytes: %d\n", result);
        fflush(stdout);
        funlockfile(stdout);

        break;
    }

    close(client_fd);
    return NULL;
}

int main(int argc, char **argv)
{
    int port = 80;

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
        fprintf(stderr, "pthread_attr_setdetachstate: %s\n",
                strerror(error));
        pthread_attr_destroy(&thread_attributes);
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
            pthread_attr_destroy(&thread_attributes);
            close(server_fd);
            return EXIT_FAILURE;
        }

        int *client_argument = malloc(sizeof(*client_argument));
        if (client_argument == NULL) {
            perror("malloc");
            close(client_fd);
            continue;
        }

        *client_argument = client_fd;

        pthread_t thread;
        error = pthread_create(
            &thread, &thread_attributes,
            handle_client, client_argument
        );

        if (error != 0) {
            fprintf(stderr, "pthread_create: %s\n", strerror(error));
            free(client_argument);
            close(client_fd);
            continue;
        }

        puts("Client handler started");
    }
}