// PROXY_PORT=1234 ./proxy

#include "config.h"
#include "http.h"
#include "net.h"

#include <time.h>
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <unistd.h>
#include <stdatomic.h>
#include <stdbool.h>

typedef struct {
    int client_fd;
    struct sockaddr_in client_addr;
} thread_arg_t;

static int g_wake_fd = -1;

static atomic_int g_active_threads = 0;

static bool try_acquire_thread_slot(void) {
    int current = atomic_load(&g_active_threads);
    while (current < MAX_THREADS) {
        if (atomic_compare_exchange_weak(&g_active_threads, &current, current + 1)) {
            return true;
        }
    }
    return false;
}

/*
 * Async-signal-safe shutdown handler (self-pipe/eventfd trick).
 * Writing to g_wake_fd wakes up poll() in the main loop without a race
 * condition, while preserving errno for any interrupted syscall.
 */
static void wake_main_loop_on_shutdown(int sig) {
    (void)sig;
    int saved_errno = errno;
    if (g_wake_fd >= 0) {
        uint64_t val = 1;
        ssize_t r = write(g_wake_fd, &val, sizeof(val));
        (void)r;
    }
    errno = saved_errno;
}

static int get_port_from_env(void) {
    const char *env = getenv("PROXY_PORT");
    if (!env || *env == '\0') return DEFAULT_PORT;

    int port = 0;
    if (parse_port(env, &port) != 0) {
        fprintf(stderr,
                "Ошибка: некорректное значение PROXY_PORT='%s'. "
                "Ожидается число 1..65535.\n", env);
        exit(EXIT_FAILURE);
    }
    return port;
}

typedef struct {
    http_request_t   req;
    parsed_headers_t hdrs;
    const char      *raw_hdrs;
    size_t           raw_hdrs_len;
    const char      *body_prefix;
    size_t           body_prefix_len;
} client_request_t;

static int receive_client_request(int client_fd, char *header_buf,
                                  client_request_t *out) {
    size_t header_end = 0;
    size_t total_read = 0;
    read_status_t st = read_headers(
        client_fd, header_buf, MAX_HEADER_SIZE, &header_end, &total_read
    );
    if (st != READ_OK) {
        switch (st) {
        case READ_TIMEOUT:   send_error(client_fd, 408, "Request Timeout"); break;
        case READ_MALFORMED: send_error(client_fd, 400, "Bad Request"); break;
        case READ_TOO_LARGE: send_error(client_fd, 431, "Request Header Fields Too Large"); break;
        default: break;
        }
        return -1;
    }

    size_t first_hdr_off = 0;
    if (parse_request(header_buf, header_end, &out->req, &first_hdr_off) != 0) {
        send_error(client_fd, 400, "Bad Request");
        return -1;
    }

    out->raw_hdrs = header_buf + first_hdr_off;
    out->raw_hdrs_len = (header_end - 2) - first_hdr_off;

    if (parse_headers(out->raw_hdrs, out->raw_hdrs + out->raw_hdrs_len, &out->hdrs) != 0) {
        send_error(client_fd, 400, "Bad Request");
        return -1;
    }

    if (out->hdrs.has_expect) {
        send_error(client_fd, 417, "Expectation Failed");
        return -1;
    }

    out->body_prefix = header_buf + header_end;
    out->body_prefix_len = total_read - header_end;
    return 0;
}

static int forward_request_body(int client_fd, int server_fd,
                                const client_request_t *creq) {
    size_t remaining = creq->hdrs.content_length;

    if (remaining > 0 && creq->body_prefix_len > 0) {
        size_t to_send = (creq->body_prefix_len < remaining)
                       ? creq->body_prefix_len
                       : remaining;
        if (send_all(server_fd, creq->body_prefix, to_send) != 0) {
            perror("send body prefix to server");
            send_error(client_fd, 502, "Bad Gateway");
            return -1;
        }
        remaining -= to_send;
    }

    if (remaining > 0) {
        read_status_t bst = relay_exact(client_fd, server_fd, remaining);
        if (bst != READ_OK) {
            if (bst == READ_TIMEOUT)    send_error(client_fd, 408, "Request Timeout");
            else if (bst == READ_ERROR) send_error(client_fd, 502, "Bad Gateway");
            return -1;
        }
    }

    return 0;
}

static void handle_client(int client_fd, const char *client_ip, int client_port) {
    int server_fd = -1;
    char *header_buf = NULL;

    set_socket_timeouts(client_fd, CLIENT_RCV_TIMEOUT, CLIENT_SND_TIMEOUT);
    printf("Новое соединение от %s:%d\n", client_ip, client_port);

    header_buf = malloc(MAX_HEADER_SIZE);
    if (!header_buf) {
        send_error(client_fd, 500, "Internal Server Error");
        goto cleanup;
    }

    client_request_t creq = {0};
    if (receive_client_request(client_fd, header_buf, &creq) != 0) {
        goto cleanup;
    }

    printf("Запрос [%s:%d]: %s %s:%d/%s (body=%zu байт)\n",
           client_ip, client_port, creq.req.method, creq.req.host, creq.req.port,
           creq.req.path, creq.hdrs.content_length);

    server_fd = connect_to_server(creq.req.host, creq.req.port);
    if (server_fd < 0) {
        send_error(client_fd, 502, "Bad Gateway");
        goto cleanup;
    }

    if (send_forward_headers(server_fd, creq.raw_hdrs, creq.raw_hdrs_len, &creq.req) != 0) {
        perror("send headers to server");
        send_error(client_fd, 502, "Bad Gateway");
        goto cleanup;
    }

    if (forward_request_body(client_fd, server_fd, &creq) != 0) {
        goto cleanup;
    }

    free(header_buf);
    header_buf = NULL;

    relay_to_eof(server_fd, client_fd);
    printf("Соединение с %s:%d завершено.\n", client_ip, client_port);

cleanup:
    free(header_buf);
    if (server_fd >= 0) {
        close(server_fd);
    }
}

static void *handle_connection(void *arg) {
    thread_arg_t *targ = (thread_arg_t *)arg;
    int client_fd = targ->client_fd;

    char client_ip[INET_ADDRSTRLEN];
    if (!inet_ntop(AF_INET, &targ->client_addr.sin_addr, client_ip, sizeof(client_ip))) {
        snprintf(client_ip, sizeof(client_ip), "unknown");
    }
    int client_port = ntohs(targ->client_addr.sin_port);
    free(targ);

    handle_client(client_fd, client_ip, client_port);

    close(client_fd);
    atomic_fetch_sub(&g_active_threads, 1);
    return NULL;
}

static int setup_signals(void) {
    signal(SIGPIPE, SIG_IGN);

    g_wake_fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (g_wake_fd < 0) {
        perror("eventfd");
        return -1;
    }

    struct sigaction sa = {0};
    sa.sa_handler = wake_main_loop_on_shutdown;
    sigemptyset(&sa.sa_mask);

    if (sigaction(SIGINT, &sa, NULL) < 0 ||
        sigaction(SIGTERM, &sa, NULL) < 0) {
        perror("sigaction");
        return -1;
    }
    return 0;
}

static int create_listen_socket(int port) {
    /* Non-blocking listen socket avoids blocking in accept4() if a client
       resets the connection between poll() and accept4(), and lets us drain
       the accept queue in a loop until EAGAIN. */
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        perror("socket");
        return -1;
    }

    /* Allow immediate bind() after restart while old sockets are in TIME_WAIT */
    int opt = 1;
    if (setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt)) < 0) {
        perror("setsockopt");
        close(fd);
        return -1;
    }

    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons((uint16_t)port);

    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("bind");
        close(fd);
        return -1;
    }

    if (listen(fd, BACKLOG) < 0) {
        perror("listen");
        close(fd);
        return -1;
    }

    return fd;
}

static void dispatch_client(int client_fd, struct sockaddr_in client_addr) {
    if (!try_acquire_thread_slot()) {
        set_socket_timeouts(client_fd, 5, 5);
        send_error(client_fd, 503, "Service Unavailable");
        close(client_fd);
        return;
    }

    thread_arg_t *arg = malloc(sizeof(thread_arg_t));
    if (!arg) {
        perror("malloc");
        atomic_fetch_sub(&g_active_threads, 1);
        close(client_fd);
        return;
    }
    arg->client_fd = client_fd;
    arg->client_addr = client_addr;

    pthread_t tid;
    int rc = pthread_create(&tid, NULL, handle_connection, arg);
    if (rc != 0) {
        fprintf(stderr, "pthread_create: %s\n", strerror(rc));
        atomic_fetch_sub(&g_active_threads, 1);
        close(client_fd);
        free(arg);
        return;
    }

    rc = pthread_detach(tid);
    if (rc != 0) {
        fprintf(stderr, "pthread_detach: %s\n", strerror(rc));
    }
}

static void accept_pending_clients(int listen_fd) {
    while (1) {
        struct sockaddr_in client_addr;
        socklen_t addr_len = sizeof(client_addr);
        int client_fd = accept4(
            listen_fd, (struct sockaddr *)&client_addr, &addr_len, SOCK_CLOEXEC
        );
        if (client_fd < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) break;
            perror("accept4");
            break;
        }
        dispatch_client(client_fd, client_addr);
    }
}

static void run_event_loop(int listen_fd) {
    struct pollfd pfds[2] = {
        { .fd = listen_fd, .events = POLLIN },
        { .fd = g_wake_fd, .events = POLLIN }
    };

    while (1) {
        int prc = poll(pfds, 2, -1);
        if (prc < 0) {
            if (errno == EINTR) continue;
            perror("poll");
            break;
        }
        if (pfds[1].revents & POLLIN) break;
        if (pfds[0].revents & POLLIN) {
            accept_pending_clients(listen_fd);
        }
    }
}

static void wait_for_active_threads(int timeout_ms) {
    struct timespec ts = { .tv_sec = 0, .tv_nsec = 10 * 1000 * 1000L }; /* 10 ms */
    int waited_ms = 0;

    while (atomic_load(&g_active_threads) > 0 && waited_ms < timeout_ms) {
        nanosleep(&ts, NULL);
        waited_ms += 10;
    }
}

int main(void) {
    int exit_code = EXIT_FAILURE;
    int listen_fd = -1;

    /* Force line-buffered stdout even when redirected to a file or pipe */
    setvbuf(stdout, NULL, _IOLBF, 0);

    if (setup_signals() != 0) {
        goto cleanup;
    }

    int listen_port = get_port_from_env();
    listen_fd = create_listen_socket(listen_port);
    if (listen_fd < 0) {
        goto cleanup;
    }

    printf("Прокси запущен на порту %d (макс. потоков: %d)\n", listen_port, MAX_THREADS);
    run_event_loop(listen_fd);

    close(listen_fd);
    listen_fd = -1;

    int remaining = atomic_load(&g_active_threads);
    if (remaining > 0) {
        printf("Ожидание завершения активных потоков (%d)...\n", remaining);
        wait_for_active_threads(5000);
    }

    printf("Прокси остановлен.\n");
    exit_code = EXIT_SUCCESS;

cleanup:
    if (listen_fd >= 0) close(listen_fd);
    if (g_wake_fd >= 0) close(g_wake_fd);
    return exit_code;
}
