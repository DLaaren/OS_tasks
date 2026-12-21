#define _POSIX_C_SOURCE 200809L

#include "http.h"
#include "net.h"

#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

enum {
    DEFAULT_PORT = 80,
    RESOURCE_RETRY_DELAY_NS = 100000000,
};

static void pause_after_resource_error(void)
{
    const struct timespec delay = { .tv_nsec = RESOURCE_RETRY_DELAY_NS };
    nanosleep(&delay, NULL);
}

static void *client_thread(void *argument)
{
    int client = *(int *)argument;
    free(argument);
    if (net_set_timeouts(client)) {
        http_handle_client(client);
    } else {
        perror("client socket timeouts");
    }
    close(client);
    return NULL;
}

static void start_client_thread(int client, const pthread_attr_t *attributes)
{
    int *argument = malloc(sizeof(*argument));
    if (argument == NULL) {
        perror("malloc");
        close(client);
        pause_after_resource_error();
        return;
    }

    *argument = client;
    pthread_t thread;
    int error = pthread_create(&thread, attributes, client_thread, argument);
    if (error == 0) {
        // The worker now owns the argument and the client socket.
        return;
    }
    fprintf(stderr, "pthread_create: %s\n", strerror(error));
    free(argument);
    close(client);
    if (error == EAGAIN) {
        // Let existing workers release resources before accepting another client.
        pause_after_resource_error();
    }
}

static bool parse_port(const char *text, uint16_t *port)
{
    if (*text == '\0' || text[strspn(text, "0123456789")] != '\0') {
        return false;
    }
    errno = 0;
    unsigned long number = strtoul(text, NULL, 10);
    if (errno == ERANGE || number == 0 || number > UINT16_MAX) {
        return false;
    }
    *port = (uint16_t)number;
    return true;
}

int main(int argc, char **argv)
{
    uint16_t port = DEFAULT_PORT;
    if (argc > 2 || (argc == 2 && !parse_port(argv[1], &port))) {
        fprintf(stderr, "Usage: %s [port]\n", argv[0]);
        return EXIT_FAILURE;
    }
    // A disconnected peer makes send() fail without terminating other workers.
    struct sigaction action = { .sa_handler = SIG_IGN };
    if (sigemptyset(&action.sa_mask) < 0 || sigaction(SIGPIPE, &action, NULL) < 0) {
        perror("configure SIGPIPE");
        return EXIT_FAILURE;
    }

    int listener = net_listen_on(port);
    if (listener < 0) {
        return EXIT_FAILURE;
    }
    pthread_attr_t attributes;
    int error = pthread_attr_init(&attributes);
    if (error != 0) {
        fprintf(stderr, "pthread_attr_init: %s\n", strerror(error));
        close(listener);
        return EXIT_FAILURE;
    }
    error = pthread_attr_setdetachstate(&attributes, PTHREAD_CREATE_DETACHED);
    if (error != 0) {
        fprintf(stderr, "pthread_attr_setdetachstate: %s\n", strerror(error));
        pthread_attr_destroy(&attributes);
        close(listener);
        return EXIT_FAILURE;
    }

    fprintf(stderr, "HTTP proxy listening on 0.0.0.0:%u\n", (unsigned int)port);
    for (;;) {
        int client = accept(listener, NULL, NULL);
        if (client < 0) {
            int accept_error = errno;
            if (accept_error == EINTR || accept_error == ECONNABORTED) {
                continue;
            }
            perror("accept");
            if (accept_error == EMFILE || accept_error == ENFILE
                    || accept_error == ENOBUFS || accept_error == ENOMEM) {
                pause_after_resource_error();
                continue;
            }
            break;
        }
        start_client_thread(client, &attributes);
    }

    pthread_attr_destroy(&attributes);
    close(listener);
    return EXIT_FAILURE;
}
