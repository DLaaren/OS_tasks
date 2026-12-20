#include <stdio.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <errno.h>
#include <pthread.h>
#include <string.h>

#include "network.h"
#include "client_handler.h"
#include <unistd.h>

#define ACCEPT_RETRY_DELAY 1
static int accept_clients(int listen_fd);
static int start_worker(int client_fd, const pthread_attr_t *attr);
static void *worker(void *arg);

int main(){
    int listen_fd = create_listener();

    if (listen_fd == -1) {
        return EXIT_FAILURE;
    }

    if (accept_clients(listen_fd) == -1) {
        close_socket(listen_fd);
        return EXIT_FAILURE;
    }

    if (close_socket(listen_fd) == -1) {
        return EXIT_FAILURE;
    }

    return EXIT_SUCCESS;
}

static int accept_clients(int listen_fd) {
    pthread_attr_t attr;

    int err = pthread_attr_init(&attr);
    if (err != 0) {
        fprintf(stderr, "pthread_attr_init: %s\n", strerror(err));
        return -1;
    }

    err = pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    if (err != 0) {
        fprintf(stderr, "pthread_attr_setdetachstate: %s\n",strerror(err));
        err = pthread_attr_destroy(&attr);
        if (err != 0) {fprintf(stderr, "pthread_attr_destroy: %s\n", strerror(err));}
        return -1;
    }

    while (1) {
        int client_fd = accept(listen_fd, NULL, NULL);

        if (client_fd == -1) {
            if (errno == EINTR || errno == ECONNABORTED) {
                continue;
            }

            if (errno == EMFILE || errno == ENFILE || errno == ENOBUFS || errno == ENOMEM) {
                perror("accept");
                sleep(ACCEPT_RETRY_DELAY);
                continue;
            }

            perror("accept");
            break;
        }

        if (start_worker(client_fd, &attr) == -1) {
            close_socket(client_fd);
        }
    }

    err = pthread_attr_destroy(&attr);
    if (err != 0) {
        fprintf(stderr, "pthread_attr_destroy: %s\n", strerror(err));
    }

    return -1;
}

static int start_worker(int client_fd, const pthread_attr_t *attr) {
    int *arg = malloc(sizeof(*arg));

    if (arg == NULL) {
        perror("malloc");
        return -1;
    }

    *arg = client_fd;

    pthread_t tid;

    int err = pthread_create(&tid, attr, worker, arg);
    if (err != 0) {
        fprintf(stderr, "pthread_create: %s\n", strerror(err));
        free(arg);
        return -1;
    }

    return 0;
}

static void *worker(void *arg) {
    int client_fd = *(int *)arg;
    free(arg);

    if (set_socket_timeout(client_fd) == 0) {
        handle_client(client_fd);
    }

    close_socket(client_fd);

    return NULL;
}