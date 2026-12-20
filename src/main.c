#include "http.h"
#include "proxy.h"

#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define CLI_DECIMAL_BASE 10
#define CLI_MAX_ARGS     2

static volatile sig_atomic_t g_running = 1;

static void handle_stop_signal(int sig) {
    (void)sig;
    g_running = 0;
}

static int setup_signals(void) {
    struct sigaction sa;

    if (signal(SIGPIPE, SIG_IGN) == SIG_ERR) {
        perror("signal");
        return -1;
    }

    sa.sa_handler = handle_stop_signal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;

    if (sigaction(SIGINT, &sa, NULL) < 0 || sigaction(SIGTERM, &sa, NULL) < 0) {
        perror("sigaction");
        return -1;
    }

    return 0;
}

static int parse_port(const char *arg, int *port) {
    char *end = NULL;
    long val;

    errno = 0;
    val = strtol(arg, &end, CLI_DECIMAL_BASE);
    if (errno != 0 || *end != '\0' || val < HTTP_MIN_PORT || val > HTTP_MAX_PORT) {
        return -1;
    }

    *port = (int)val;
    return 0;
}

int main(int argc, char *argv[]) {
    int port = DEFAULT_PROXY_PORT;
    int listen_fd;
    pthread_attr_t attr;

    if (argc > CLI_MAX_ARGS) {
        fprintf(stderr, "Usage: %s [port]\n", argv[0]);
        return EXIT_FAILURE;
    }

    if (argc == CLI_MAX_ARGS && parse_port(argv[1], &port) != 0) {
        fprintf(stderr, "Invalid port: %s (expected %d-%d)\n",
                argv[1], HTTP_MIN_PORT, HTTP_MAX_PORT);
        return EXIT_FAILURE;
    }

    if (setup_signals() != 0) {
        return EXIT_FAILURE;
    }

    listen_fd = create_listen_socket(port);
    if (listen_fd < 0) {
        return EXIT_FAILURE;
    }

    if (pthread_attr_init(&attr) != 0) {
        perror("pthread_attr_init");
        close(listen_fd);
        return EXIT_FAILURE;
    }
    if (pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED) != 0) {
        perror("pthread_attr_setdetachstate");
        pthread_attr_destroy(&attr);
        close(listen_fd);
        return EXIT_FAILURE;
    }

    printf("HTTP/1.0 proxy listening on port %d\n", port);
    fflush(stdout);

    while (g_running) {
        int client_fd = accept(listen_fd, NULL, NULL);
        int *fd_arg;
        pthread_t tid;
        int err;

        if (client_fd < 0) {
            if (errno == EINTR) {
                continue;
            }
            perror("accept");
            continue;
        }

        fd_arg = malloc(sizeof(*fd_arg));
        if (fd_arg == NULL) {
            perror("malloc");
            close(client_fd);
            continue;
        }
        *fd_arg = client_fd;

        err = pthread_create(&tid, &attr, client_thread, fd_arg);
        if (err != 0) {
            fprintf(stderr, "pthread_create: %s\n", strerror(err));
            free(fd_arg);
            close(client_fd);
        }
    }

    pthread_attr_destroy(&attr);
    close(listen_fd);
    printf("\nProxy stopped.\n");
    return EXIT_SUCCESS;
}
