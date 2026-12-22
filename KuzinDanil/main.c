#define _POSIX_C_SOURCE 200809L
#include <signal.h>
#include <sys/select.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <errno.h>
#include <pthread.h>
#include <string.h>
#include <assert.h>
#include "network.h"
#include "client_handler.h"
#include <unistd.h>
#include <stdint.h>

#define ACCEPT_RETRY_DELAY_SEC 1
#define SHUTDOWN_TIMEOUT_SEC 10

static volatile sig_atomic_t shutdown_requested = 0;

static int accept_clients(int listen_fd);
static int start_worker(int client_fd, const pthread_attr_t *attr);
static void *worker(void *arg);
static void handle_signal(int signo);
static int setup_signals(void);

int main(void) {
    if (setup_signals() == -1) {
        return EXIT_FAILURE;
    }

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

    alarm(SHUTDOWN_TIMEOUT_SEC);
    pthread_exit(NULL);
}

static int accept_clients(int listen_fd) {
    if (listen_fd >= FD_SETSIZE) {
        fprintf(stderr, "listen_fd exceeds pselect limit\n");
        return -1;
    }
    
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
        assert(err == 0);
        return -1;
    }

    sigset_t wait_mask;

    if (sigemptyset(&wait_mask) == -1) {
        perror("sigemptyset");
        err = pthread_attr_destroy(&attr);
        assert(err == 0);
        return -1;
    }
    while (!shutdown_requested) {
        fd_set read_fds;

        FD_ZERO(&read_fds);
        FD_SET(listen_fd, &read_fds);

        int ready = pselect(listen_fd + 1, &read_fds, NULL, NULL, NULL, &wait_mask);

        if (ready == -1) {
            if (errno == EINTR) {
                continue;
            }

            perror("pselect");
            break;
        }

        if (shutdown_requested) {
            break;
        }

        int client_fd = accept(listen_fd, NULL, NULL);

        if (client_fd == -1) {
            if (errno == EINTR || errno == ECONNABORTED || errno == EAGAIN || errno == EWOULDBLOCK) {
                continue;
            }

            if (errno == EMFILE || errno == ENFILE || errno == ENOBUFS || errno == ENOMEM) {
                perror("accept");
                sleep(ACCEPT_RETRY_DELAY_SEC);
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
    assert(err == 0);

    return shutdown_requested ? 0 : -1;
}

static int start_worker(int client_fd, const pthread_attr_t *attr) {
    pthread_t tid;

    int err = pthread_create(&tid, attr, worker, (void *)(intptr_t)client_fd);
    if (err != 0) {
        fprintf(stderr, "pthread_create: %s\n", strerror(err));
        return -1;
    }

    return 0;
}

static void *worker(void *arg) {
    int client_fd = (int)(intptr_t)arg;

    if (set_socket_timeout(client_fd) == 0) {
        handle_client(client_fd);
    }

    close_socket(client_fd);

    return NULL;
}

static void handle_signal(int signo) {
    (void)signo;
    shutdown_requested = 1;
}

static int setup_signals(void) {
    sigset_t mask;

    if (sigemptyset(&mask) == -1) {
        perror("sigemptyset");
        return -1;
    }

    if (sigaddset(&mask, SIGINT) == -1 ||
        sigaddset(&mask, SIGTERM) == -1) {
        perror("sigaddset");
        return -1;
    }

    int err = pthread_sigmask(SIG_BLOCK, &mask, NULL);
    if (err != 0) {
        fprintf(stderr, "pthread_sigmask: %s\n", strerror(err));
        return -1;
    }

    struct sigaction action = {
        .sa_handler = handle_signal,
        .sa_flags = 0
    };

    if (sigemptyset(&action.sa_mask) == -1) {
        perror("sigemptyset");
        return -1;
    }

    if (sigaction(SIGINT, &action, NULL) == -1) {
        perror("sigaction SIGINT");
        return -1;
    }

    if (sigaction(SIGTERM, &action, NULL) == -1) {
        perror("sigaction SIGTERM");
        return -1;
    }

    return 0;
}
