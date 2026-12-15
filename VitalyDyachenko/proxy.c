// gcc -g -O0 -Wall -Wextra -pedantic proxy.c -o proxy -lpthread
// gcc -g -O0 -Wall -Wextra -pedantic -fsanitize=address -fno-omit-frame-pointer proxy.c -o proxy -lpthread
// PROXY_PORT=1234 ./proxy

#define _GNU_SOURCE

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define DEFAULT_PORT 80
#define BUFFER_SIZE 32768
#define BACKLOG 600
#define MAX_THREADS 600
#define MAX_HEADER_SIZE (64 * 1024)
#define MAX_URL_SIZE 4096
#define CLIENT_RCV_TIMEOUT 30
#define CLIENT_SND_TIMEOUT 30
#define SERVER_CONNECT_TIMEOUT 15
#define SERVER_IO_TIMEOUT 60

typedef struct {
    char method[16];
    char host[256];
    int  port;
    int  is_ipv6;
    char path[MAX_URL_SIZE];
} http_request_t;

typedef struct {
    size_t content_length;
    int    has_expect;
} parsed_headers_t;

typedef struct {
    int client_fd;
    struct sockaddr_in client_addr;
} thread_arg_t;

typedef enum {
    READ_OK = 0,
    READ_TIMEOUT, /* 408 */
    READ_MALFORMED, /* 400 */
    READ_TOO_LARGE, /* 431 */
    READ_CLIENT_CLOSED, /* клиент закрыл соединение */
    READ_ERROR /* ошибка чтения/записи */
} read_status_t;

static volatile sig_atomic_t g_running = 1;
static int g_wake_fd = -1;

static pthread_mutex_t g_threads_mtx = PTHREAD_MUTEX_INITIALIZER;
static int g_active_threads = 0;

static void handle_signal(int sig);
static int  is_tchar(unsigned char c);
static int  parse_port(const char *s, int *out_port);
static int  get_port_from_env(void);
static const char *find_crlf(const char *start, const char *end);
static read_status_t read_headers(int fd, char *buf, size_t cap,
    size_t *header_end_out, size_t *total_read_out);
static int  parse_request(const char *buf, size_t header_end,
    http_request_t *out, size_t *first_hdr_off);
static int  parse_headers(const char *hdrs, const char *hdrs_end,
    parsed_headers_t *out);
static int  send_forward_headers(int server_fd, const char *raw_hdrs,
    size_t raw_hdrs_len, const http_request_t *req);
static int  connect_to_server(const char *host, int port);
static int  send_all(int fd, const char *buf, size_t len);
static read_status_t relay_exact(int src_fd, int dst_fd, size_t bytes);
static void relay_to_eof(int src_fd, int dst_fd);
static void send_error(int client_fd, int status_code, const char *message);
static void set_socket_timeouts(int fd, int rcv_sec, int snd_sec);
static void handle_client(int client_fd, const char *client_ip, int client_port);
static void *handle_connection(void *arg);

static void handle_signal(int sig) {
    (void)sig;
    int saved_errno = errno;
    g_running = 0;
    if (g_wake_fd >= 0) {
        uint64_t val = 1;
        ssize_t r = write(g_wake_fd, &val, sizeof(val));
        (void)r;
    }
    errno = saved_errno;
}

int main(void) {
    signal(SIGPIPE, SIG_IGN);
    setvbuf(stdout, NULL, _IOLBF, 0);

    g_wake_fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (g_wake_fd < 0) {
        perror("eventfd");
        return EXIT_FAILURE;
    }

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = handle_signal;
    sigemptyset(&sa.sa_mask);

    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);

    int listen_port = get_port_from_env();

    int listen_fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (listen_fd < 0) {
        perror("socket");
        close(g_wake_fd);
        return EXIT_FAILURE;
    }

    int opt = 1;
    if (setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt)) < 0) {
        perror("setsockopt");
        close(listen_fd);
        close(g_wake_fd);
        return EXIT_FAILURE;
    }

    struct sockaddr_in server_addr;
    memset(&server_addr, 0, sizeof(server_addr));
    server_addr.sin_family = AF_INET;
    server_addr.sin_addr.s_addr = htonl(INADDR_ANY);
    server_addr.sin_port = htons((uint16_t)listen_port);

    if (bind(listen_fd, (struct sockaddr *)&server_addr, sizeof(server_addr)) < 0) {
        perror("bind");
        close(listen_fd);
        close(g_wake_fd);
        return EXIT_FAILURE;
    }

    if (listen(listen_fd, BACKLOG) < 0) {
        perror("listen");
        close(listen_fd);
        close(g_wake_fd);
        return EXIT_FAILURE;
    }
    printf("Прокси запущен на порту %d (макс. потоков: %d)\n", listen_port, MAX_THREADS);

    struct pollfd pfds[2];
    pfds[0].fd = listen_fd;
    pfds[0].events = POLLIN;
    pfds[1].fd = g_wake_fd;
    pfds[1].events = POLLIN;

    while (g_running) {
        int prc = poll(pfds, 2, -1);
        if (prc < 0) {
            if (errno == EINTR) continue;
            perror("poll");
            break;
        }
        if (!g_running || (pfds[1].revents & POLLIN)) break;
        if (!(pfds[0].revents & POLLIN)) continue;

        while (1) { // Clients connection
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

            pthread_mutex_lock(&g_threads_mtx);
            if (g_active_threads >= MAX_THREADS) {
                pthread_mutex_unlock(&g_threads_mtx);
                set_socket_timeouts(client_fd, 5, 5);
                send_error(client_fd, 503, "Service Unavailable");
                close(client_fd);
                continue;
            }
            g_active_threads++;
            pthread_mutex_unlock(&g_threads_mtx);

            thread_arg_t *arg = malloc(sizeof(thread_arg_t));
            if (!arg) {
                perror("malloc");
                pthread_mutex_lock(&g_threads_mtx);
                g_active_threads--;
                pthread_mutex_unlock(&g_threads_mtx);
                close(client_fd);
                continue;
            }
            arg->client_fd = client_fd;
            arg->client_addr = client_addr;

            pthread_t tid;
            int rc = pthread_create(&tid, NULL, handle_connection, arg);
            if (rc != 0) {
                fprintf(stderr, "pthread_create: %s\n", strerror(rc));
                pthread_mutex_lock(&g_threads_mtx);
                g_active_threads--;
                pthread_mutex_unlock(&g_threads_mtx);
                close(client_fd);
                free(arg);
            } else {
                pthread_detach(tid);
            }
        }
    }

    close(listen_fd);
    close(g_wake_fd);
    printf("Прокси остановлен.\n");
    return EXIT_SUCCESS;
}


static int is_tchar(unsigned char c) {
    if ((c >= '0' && c <= '9') ||
        (c >= 'A' && c <= 'Z') ||
        (c >= 'a' && c <= 'z')) {
        return 1;
    }
    switch (c) {
    case '!': case '#': case '$': case '%': case '&': case '\'':
    case '*': case '+': case '-': case '.': case '^': case '_':
    case '`': case '|': case '~':
        return 1;
    default:
        return 0;
    }
}

static int parse_port(const char *s, int *out_port) {
    if (!s || *s < '0' || *s > '9') return -1;

    errno = 0;
    char *endp = NULL;
    long val = strtol(s, &endp, 10);
    if (errno != 0 || endp == s || *endp != '\0' || val < 1 || val > 65535)
        return -1;

    *out_port = (int)val;
    return 0;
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

static const char *find_crlf(const char *start, const char *end) {
    if (start >= end) return NULL;
    return memmem(start, (size_t)(end - start), "\r\n", 2);
}

static void set_socket_timeouts(int fd, int rcv_sec, int snd_sec) {
    if (rcv_sec > 0) {
        struct timeval tv = { .tv_sec = rcv_sec, .tv_usec = 0 };
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    }
    if (snd_sec > 0) {
        struct timeval tv = { .tv_sec = snd_sec, .tv_usec = 0 };
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    }
}


static read_status_t read_headers(int fd, char *buf, size_t cap,size_t *header_end_out, size_t *total_read_out) {
    size_t len = 0;
    size_t search_from = 0;

    while (1) {
        if (len >= cap) return READ_TOO_LARGE;

        ssize_t n = recv(fd, buf + len, cap - len, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) return READ_TIMEOUT;
            return READ_ERROR;
        }
        if (n == 0) return READ_CLIENT_CLOSED;

        len += (size_t)n;

        char *hdr_end = memmem(buf + search_from, len - search_from, "\r\n\r\n", 4);
        if (hdr_end) {
            size_t i = (size_t)(hdr_end - buf);
            if (memchr(buf, '\0', i) != NULL) return READ_MALFORMED;

            *header_end_out = i + 4;
            *total_read_out = len;
            return READ_OK;
        }
        search_from = (len > 3) ? len - 3 : 0;
    }
}

static int parse_request(const char *buf, size_t header_end, http_request_t *out, size_t *first_hdr_off) {
    memset(out, 0, sizeof(*out));

    const char *eol = find_crlf(buf, buf + header_end);
    if (!eol || eol == buf) return -1;

    size_t line_len = (size_t)(eol - buf);
    if (memchr(buf, '\n', line_len) != NULL ||
        memchr(buf, '\r', line_len) != NULL) {
        return -1;
    }

    *first_hdr_off = line_len + 2;

    const char *sp1 = memchr(buf, ' ', line_len);
    if (!sp1 || sp1 == buf) return -1;

    const char *sp2 = memchr(sp1 + 1, ' ', (size_t)(eol - (sp1 + 1)));
    if (!sp2 || sp2 == sp1 + 1 || sp2 + 1 >= eol) return -1;

    if (memchr(sp2 + 1, ' ', (size_t)(eol - (sp2 + 1))) != NULL) return -1;

    size_t method_len  = (size_t)(sp1 - buf);
    size_t url_len     = (size_t)(sp2 - (sp1 + 1));
    size_t version_len = (size_t)(eol - (sp2 + 1));

    if (method_len >= sizeof(out->method) || url_len >= MAX_URL_SIZE)
        return -1;

    for (size_t i = 0; i < method_len; i++) {
        if (!is_tchar((unsigned char)buf[i])) return -1;
    }

    if (version_len != 8 ||
        (memcmp(sp2 + 1, "HTTP/1.0", 8) != 0 &&
         memcmp(sp2 + 1, "HTTP/1.1", 8) != 0)) {
        fprintf(stderr, "Неподдерживаемая версия HTTP\n");
        return -1;
    }
    memcpy(out->method, buf, method_len);
    out->method[method_len] = '\0';

    char url[MAX_URL_SIZE];
    memcpy(url, sp1 + 1, url_len);
    url[url_len] = '\0';

    if (strncasecmp(url, "http://", 7) != 0) {
        fprintf(stderr, "Относительный или неподдерживаемый URL\n");
        return -1;
    }

    char *host_start = url + 7;

    char *frag = strchr(host_start, '#');
    if (frag) *frag = '\0';

    char *slash = strchr(host_start, '/');
    char *qmark = strchr(host_start, '?');
    if (slash && (!qmark || slash < qmark)) {
        *slash = '\0';
        size_t path_len = strlen(slash + 1);
        if (path_len >= sizeof(out->path)) return -1;
        memcpy(out->path, slash + 1, path_len + 1);
    } else if (qmark) {
        size_t path_len = strlen(qmark);
        if (path_len >= sizeof(out->path)) return -1;
        memcpy(out->path, qmark, path_len + 1);
        *qmark = '\0';
    } else {
        out->path[0] = '\0';
    }

    if (host_start[0] == '[') {
        char *rb = strchr(host_start + 1, ']');
        if (!rb || rb == host_start + 1) return -1;

        size_t host_len = (size_t)(rb - (host_start + 1));
        if (host_len >= sizeof(out->host)) return -1;
        memcpy(out->host, host_start + 1, host_len);
        out->host[host_len] = '\0';
        out->is_ipv6 = 1;

        if (rb[1] == ':') {
            if (parse_port(rb + 2, &out->port) != 0) return -1;
        } else if (rb[1] == '\0') {
            out->port = 80;
        } else {
            return -1;
        }
    } else {
        char *colon = strchr(host_start, ':');
        if (colon) {
            *colon = '\0';
            if (parse_port(colon + 1, &out->port) != 0) return -1;
        } else {
            out->port = 80;
        }

        size_t host_len = strlen(host_start);
        if (host_len == 0 || host_len >= sizeof(out->host)) return -1;
        memcpy(out->host, host_start, host_len + 1);
    }

    return 0;
}


static int parse_headers(const char *hdrs, const char *hdrs_end, parsed_headers_t *out) {
    out->content_length = 0;
    out->has_expect = 0;

    int has_cl = 0;
    int has_host = 0;
    const char *p = hdrs;

    while (p < hdrs_end) {
        const char *line_end = find_crlf(p, hdrs_end);
        if (!line_end) return -1;

        size_t line_len = (size_t)(line_end - p);
        if (memchr(p, '\n', line_len) != NULL ||
            memchr(p, '\r', line_len) != NULL) {
            return -1;
        }

        if (line_len >= 18 && strncasecmp(p, "Transfer-Encoding:", 18) == 0) {
            return -1;
        } else if (line_len >= 15 && strncasecmp(p, "Content-Length:", 15) == 0) {
            if (has_cl) return -1;

            const char *v = p + 15;
            while (v < line_end && (*v == ' ' || *v == '\t')) v++;
            if (v >= line_end || *v < '0' || *v > '9') return -1;

            size_t val = 0;
            while (v < line_end && *v >= '0' && *v <= '9') {
                size_t digit = (size_t)(*v - '0');
                if (val > (SIZE_MAX - digit) / 10) return -1;
                val = val * 10 + digit;
                v++;
            }
            while (v < line_end && (*v == ' ' || *v == '\t')) v++;
            if (v != line_end) return -1;

            has_cl = 1;
            out->content_length = val;
        } else if (line_len >= 5 && strncasecmp(p, "Host:", 5) == 0) {
            if (has_host) return -1;
            has_host = 1;
        } else if (line_len >= 7 && strncasecmp(p, "Expect:", 7) == 0) {
            out->has_expect = 1;
        }

        p = line_end + 2;
    }

    return 0;
}


static int send_forward_headers(int server_fd, const char *raw_hdrs, size_t raw_hdrs_len, const http_request_t *req) {
    size_t cap = strlen(req->method) + strlen(req->path) + strlen(req->host) + raw_hdrs_len + 96;

    char *buf = malloc(cap);
    if (!buf) return -1;

    size_t pos = 0;
    int n = snprintf(buf, cap, "%s /%s HTTP/1.0\r\n", req->method, req->path);
    if (n < 0 || (size_t)n >= cap) {
        free(buf);
        return -1;
    }
    pos = (size_t)n;

    if (req->is_ipv6) {
        n = (req->port == 80)
            ? snprintf(buf + pos, cap - pos, "Host: [%s]\r\n", req->host)
            : snprintf(buf + pos, cap - pos, "Host: [%s]:%d\r\n", req->host, req->port);
    } else {
        n = (req->port == 80)
            ? snprintf(buf + pos, cap - pos, "Host: %s\r\n", req->host)
            : snprintf(buf + pos, cap - pos, "Host: %s:%d\r\n", req->host, req->port);
    }
    if (n < 0 || (size_t)n >= cap - pos) {
        free(buf);
        return -1;
    }
    pos += (size_t)n;

    const char *p = raw_hdrs;
    const char *end = raw_hdrs + raw_hdrs_len;
    while (p < end) {
        const char *line_end = find_crlf(p, end);
        if (!line_end) break;

        size_t line_len = (size_t)(line_end - p);
        int skip = (line_len >= 5  && strncasecmp(p, "Host:", 5) == 0) ||
                   (line_len >= 11 && strncasecmp(p, "Connection:", 11) == 0) ||
                   (line_len >= 17 && strncasecmp(p, "Proxy-Connection:", 17) == 0) ||
                   (line_len >= 11 && strncasecmp(p, "Keep-Alive:", 11) == 0) ||
                   (line_len >= 7  && strncasecmp(p, "Expect:", 7) == 0);

        if (!skip) {
            if (pos + line_len + 2 > cap) {
                free(buf);
                return -1;
            }
            memcpy(buf + pos, p, line_len + 2);
            pos += line_len + 2;
        }
        p = line_end + 2;
    }

    static const char tail[] = "Connection: close\r\n\r\n";
    size_t tail_len = sizeof(tail) - 1;
    if (pos + tail_len > cap) {
        free(buf);
        return -1;
    }
    memcpy(buf + pos, tail, tail_len);
    pos += tail_len;

    int rc = send_all(server_fd, buf, pos);
    free(buf);
    return rc;
}

static int send_all(int fd, const char *buf, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        ssize_t s = send(fd, buf + sent, len - sent, 0);
        if (s < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (s == 0) return -1;
        sent += (size_t)s;
    }
    return 0;
}

static read_status_t relay_exact(int src_fd, int dst_fd, size_t bytes) {
    char buf[BUFFER_SIZE];
    while (bytes > 0) {
        size_t chunk = (bytes < sizeof(buf)) ? bytes : sizeof(buf);
        ssize_t n = recv(src_fd, buf, chunk, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) return READ_TIMEOUT;
            return READ_CLIENT_CLOSED;
        }
        if (n == 0) return READ_CLIENT_CLOSED;

        if (send_all(dst_fd, buf, (size_t)n) != 0) return READ_ERROR;
        bytes -= (size_t)n;
    }
    return READ_OK;
}

static void relay_to_eof(int src_fd, int dst_fd) {
    char buf[BUFFER_SIZE];
    while (1) {
        ssize_t n = recv(src_fd, buf, sizeof(buf), 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            perror("recv from server");
            return;
        }
        if (n == 0) return;

        if (send_all(dst_fd, buf, (size_t)n) != 0) {
            perror("send to client");
            return;
        }
    }
}

static int connect_with_timeout(int sockfd, const struct sockaddr *addr, socklen_t addrlen, int timeout_sec) {
    int rc = connect(sockfd, addr, addrlen);
    if (rc < 0 && errno != EINPROGRESS) {
        return -1;
    }

    if (rc < 0) {
        struct timespec start, now;
        clock_gettime(CLOCK_MONOTONIC, &start);
        int timeout_ms = timeout_sec * 1000;

        while (1) {
            clock_gettime(CLOCK_MONOTONIC, &now);
            long elapsed_ms = (now.tv_sec - start.tv_sec) * 1000L
                            + (now.tv_nsec - start.tv_nsec) / 1000000L;
            if (elapsed_ms >= timeout_ms) {
                errno = ETIMEDOUT;
                return -1;
            }

            struct pollfd pfd = { .fd = sockfd, .events = POLLOUT, .revents = 0 };
            int prc = poll(&pfd, 1, (int)(timeout_ms - elapsed_ms));
            if (prc < 0) {
                if (errno == EINTR) continue;
                return -1;
            }
            if (prc == 0) {
                errno = ETIMEDOUT;
                return -1;
            }

            int so_err = 0;
            socklen_t len = sizeof(so_err);
            if (getsockopt(sockfd, SOL_SOCKET, SO_ERROR, &so_err, &len) < 0) {
                return -1;
            }
            if (so_err != 0) {
                errno = so_err;
                return -1;
            }
            break;
        }
    }

    int flags = fcntl(sockfd, F_GETFL, 0);
    if (flags < 0) return -1;
    return fcntl(sockfd, F_SETFL, flags & ~O_NONBLOCK);
}

static int connect_to_server(const char *host, int port) {
    struct addrinfo hints, *res = NULL, *p = NULL;
    char port_str[16];

    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;

    snprintf(port_str, sizeof(port_str), "%d", port);

    int rc = getaddrinfo(host, port_str, &hints, &res);
    if (rc != 0) {
        fprintf(stderr, "getaddrinfo(%s:%d): %s\n", host, port, gai_strerror(rc));
        return -1;
    }

    int sockfd = -1;
    for (p = res; p != NULL; p = p->ai_next) {
        sockfd = socket(p->ai_family,
                        p->ai_socktype | SOCK_NONBLOCK | SOCK_CLOEXEC,
                        p->ai_protocol);
        if (sockfd < 0) continue;

        if (connect_with_timeout(sockfd, p->ai_addr, p->ai_addrlen,
                                 SERVER_CONNECT_TIMEOUT) == 0) {
            set_socket_timeouts(sockfd, SERVER_IO_TIMEOUT, SERVER_IO_TIMEOUT);
            break;
        }
        close(sockfd);
        sockfd = -1;
    }

    freeaddrinfo(res);
    return sockfd;
}

static void send_error(int client_fd, int status_code, const char *message) {
    char body[256];
    int body_len = snprintf(body, sizeof(body),
                            "<html><body><h1>%d %s</h1></body></html>",
                            status_code, message);
    if (body_len < 0 || body_len >= (int)sizeof(body)) return;

    char response[512];
    int resp_len = snprintf(response, sizeof(response),
        "HTTP/1.0 %d %s\r\n"
        "Content-Type: text/html\r\n"
        "Connection: close\r\n"
        "Content-Length: %d\r\n"
        "\r\n"
        "%s",
        status_code, message, body_len, body);
    if (resp_len < 0 || resp_len >= (int)sizeof(response)) return;

    (void)send_all(client_fd, response, (size_t)resp_len);
}


static void handle_client(int client_fd, const char *client_ip, int client_port) {
    set_socket_timeouts(client_fd, CLIENT_RCV_TIMEOUT, CLIENT_SND_TIMEOUT);
    printf("Новое соединение от %s:%d\n", client_ip, client_port);

    char *header_buf = malloc(MAX_HEADER_SIZE);
    if (!header_buf) {
        send_error(client_fd, 500, "Internal Server Error");
        return;
    }

    size_t header_end = 0;
    size_t total_read = 0;
    read_status_t st = read_headers(
        client_fd, header_buf, MAX_HEADER_SIZE, &header_end, &total_read
    );
    if (st != READ_OK) {
        switch (st) {
        case READ_TIMEOUT: send_error(client_fd, 408, "Request Timeout"); break;
        case READ_MALFORMED: send_error(client_fd, 400, "Bad Request"); break;
        case READ_TOO_LARGE: send_error(client_fd, 431, "Request Header Fields Too Large"); break;
        default: break;
        }
        free(header_buf);
        return;
    }

    http_request_t req;
    size_t first_hdr_off = 0;
    if (parse_request(header_buf, header_end, &req, &first_hdr_off) != 0) {
        send_error(client_fd, 400, "Bad Request");
        free(header_buf);
        return;
    }

    const char *raw_hdrs = header_buf + first_hdr_off;
    size_t raw_hdrs_len = (header_end - 2) - first_hdr_off;

    parsed_headers_t hdrs;
    if (parse_headers(raw_hdrs, raw_hdrs + raw_hdrs_len, &hdrs) != 0) {
        send_error(client_fd, 400, "Bad Request");
        free(header_buf);
        return;
    }

    if (hdrs.has_expect) {
        send_error(client_fd, 417, "Expectation Failed");
        free(header_buf);
        return;
    }

    printf("Запрос [%s:%d]: %s %s:%d/%s (body=%zu байт)\n",
           client_ip, client_port, req.method, req.host, req.port,
           req.path, hdrs.content_length);

    int server_fd = connect_to_server(req.host, req.port);
    if (server_fd < 0) {
        send_error(client_fd, 502, "Bad Gateway");
        free(header_buf);
        return;
    }

    if (send_forward_headers(server_fd, raw_hdrs, raw_hdrs_len, &req) != 0) {
        perror("send headers to server");
        send_error(client_fd, 502, "Bad Gateway");
        free(header_buf);
        close(server_fd);
        return;
    }

    size_t remaining = hdrs.content_length;
    size_t prefix_len = total_read - header_end;
    if (remaining > 0 && prefix_len > 0) {
        size_t to_send = (prefix_len < remaining) ? prefix_len : remaining;
        if (send_all(server_fd, header_buf + header_end, to_send) != 0) {
            perror("send body prefix to server");
            send_error(client_fd, 502, "Bad Gateway");
            free(header_buf);
            close(server_fd);
            return;
        }
        remaining -= to_send;
    }

    free(header_buf);
    header_buf = NULL;

    if (remaining > 0) {
        read_status_t bst = relay_exact(client_fd, server_fd, remaining);
        if (bst != READ_OK) {
            if (bst == READ_TIMEOUT)    send_error(client_fd, 408, "Request Timeout");
            else if (bst == READ_ERROR) send_error(client_fd, 502, "Bad Gateway");
            close(server_fd);
            return;
        }
    }

    relay_to_eof(server_fd, client_fd);
    close(server_fd);
    printf("Соединение с %s:%d завершено.\n", client_ip, client_port);
}

static void *handle_connection(void *arg) {
    thread_arg_t *targ = (thread_arg_t *)arg;
    int client_fd = targ->client_fd;

    char client_ip[INET_ADDRSTRLEN];
    inet_ntop(AF_INET, &targ->client_addr.sin_addr, client_ip, sizeof(client_ip));
    int client_port = ntohs(targ->client_addr.sin_port);
    free(targ);

    handle_client(client_fd, client_ip, client_port);

    close(client_fd);
    pthread_mutex_lock(&g_threads_mtx);
    g_active_threads--;
    pthread_mutex_unlock(&g_threads_mtx);
    return NULL;
}