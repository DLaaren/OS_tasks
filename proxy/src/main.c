#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <unistd.h>
#include <pthread.h>
#include <string.h>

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

    char buffer[4096];
    ssize_t received;

    do {
        received = recv(client_fd, buffer, sizeof(buffer), 0);
    } while (received == -1 && errno == EINTR);

    if (received == -1) {
        perror("recv");
    } else {
        printf("Client sent %zd bytes\n", received);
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