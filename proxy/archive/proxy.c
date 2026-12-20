#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <pthread.h>

#define LISTEN_BACKLOG      16
#define BUF_SIZE            4096
#define DEFAULT_PORT        80
#define DEFAULT_HTTP_PORT   80
#define EXIT_USAGE_CODE     2
#define MIN_PORT            1
#define MAX_PORT            65535

#define DEFAULT_PROTOCOL    0
#define NO_SOCKET_FLAGS     0
#define ERROR               (-1)
#define OK                  0
#define STR_CMP_EQUAL       0

#define HOST_FIELD_SIZE     256
#define PATH_FIELD_SIZE     2048
#define METHOD_FIELD_SIZE   16
#define VERSION_FIELD_SIZE  16


typedef struct {
    int port;
} config_t;

typedef struct {
    char method[METHOD_FIELD_SIZE];
    char host[HOST_FIELD_SIZE];
    int  port;
    char path[PATH_FIELD_SIZE];
    char version[VERSION_FIELD_SIZE];
} http_request_t;


static void parse_args(int argc, char **argv, config_t *cfg)
{
    cfg->port = DEFAULT_PORT;

    for (int i = 1; i < argc; i++) {
        int cmp_result = strcmp(argv[i], "--port");

        if (cmp_result == 0 && i + 1 < argc) {
            cfg->port = atoi(argv[++i]);
        } else {
            fprintf(stderr, "usage: %s [--port N]\n", argv[0]);
            exit(EXIT_USAGE_CODE);
        }
    }

    if (cfg->port < 1 || cfg->port > 65535) {
        fprintf(stderr, "invalid port: %d\n", cfg->port);
        exit(EXIT_USAGE_CODE);
    }
}

static int make_listen_socket(int port)
{
    int fd = socket(AF_INET, SOCK_STREAM, DEFAULT_PROTOCOL);
    if (fd == ERROR) {
        perror("socket");
        return ERROR;
    }

    int yes = 1;
    int sockopt_rc = setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    if (sockopt_rc == ERROR) {
        perror("setsockopt");
        close(fd);
        return ERROR;
    }

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons((uint16_t)port);

    int bind_rc = bind(fd, (struct sockaddr *)&addr, sizeof(addr));
    if (bind_rc == ERROR) {
        perror("bind");
        close(fd);
        return ERROR;
    }

    int listen_rc = listen(fd, LISTEN_BACKLOG);
    if (listen_rc == ERROR) {
        perror("listen");
        close(fd);
        return ERROR;
    }

    return fd;
}

static int accept_one_connection(int listen_fd)
{
    struct sockaddr_in peer;
    socklen_t peer_len = sizeof(peer);

    int client_fd = accept(listen_fd, (struct sockaddr *)&peer, &peer_len);
    if (client_fd == ERROR) {
        perror("accept");
        return ERROR;
    }

    char ip[INET_ADDRSTRLEN];
    inet_ntop(AF_INET, &peer.sin_addr, ip, sizeof(ip));
    fprintf(stderr, "[stage2] connection from %s:%u\n",
            ip, (unsigned)ntohs(peer.sin_port));

    return client_fd;
}

static ssize_t read_until_head_end(int client_fd, char *buf, size_t buf_cap)
{
    size_t used = 0;

    while (used < buf_cap - 1) {
        ssize_t n = recv(client_fd, buf + used, buf_cap - used - 1, NO_SOCKET_FLAGS);
        if (n == ERROR) {
            perror("recv");
            return ERROR;
        }
        if (n == 0) {
            break;
        }

        used += (size_t)n;
        buf[used] = '\0';

        char *head_end = strstr(buf, "\r\n\r\n");
        if (head_end != NULL) {
            ssize_t head_len = (head_end - buf) + 4;
            return head_len;
        }
    }

    return (ssize_t)used;
}

static int parse_absolute_uri(const char *uri, http_request_t *req)
{
    int prefix_cmp = strncmp(uri, "http://", 7);
    if (prefix_cmp != 0) {
        return ERROR;
    }

    const char *authority = uri + 7;
    const char *path_start = strchr(authority, '/');

    const char *host_end;
    if (path_start != NULL) {
        host_end = path_start;
    } else {
        host_end = authority + strlen(authority);
    }

    char authority_buf[HOST_FIELD_SIZE + VERSION_FIELD_SIZE];
    size_t authority_len = (size_t)(host_end - authority);
    if (authority_len == 0 || authority_len >= sizeof(authority_buf)) {
        return ERROR;
    }

    memcpy(authority_buf, authority, authority_len);
    authority_buf[authority_len] = '\0';

    char *colon = strchr(authority_buf, ':');
    if (colon != NULL) {
        *colon = '\0';
        req->port = atoi(colon + 1);
        if (req->port < MIN_PORT || req->port > MAX_PORT) {
            return ERROR;
        }
    } else {
        req->port = DEFAULT_HTTP_PORT;
    }

    if (strlen(authority_buf) == 0) {
        return ERROR;
    }
    if (strlen(authority_buf) >= sizeof(req->host)) {
        return ERROR;
    }
    strcpy(req->host, authority_buf);

    if (path_start != NULL) {
        if (strlen(path_start) >= sizeof(req->path)) {
            return ERROR;
        }
        strcpy(req->path, path_start);
    } else {
        strcpy(req->path, "/");
    }

    return OK;
}

static int parse_request_line(const char *line, http_request_t *req)
{
    char work[BUF_SIZE];
    if (strlen(line) >= sizeof(work)) {
        return ERROR;
    }
    strcpy(work, line);

    char *method = work;
    char *sp1 = strchr(method, ' ');
    if (sp1 == NULL) {
        return ERROR;
    }
    *sp1 = '\0';

    char *uri = sp1 + 1;
    char *sp2 = strchr(uri, ' ');
    if (sp2 == NULL) {
        return ERROR;
    }
    *sp2 = '\0';

    char *version = sp2 + 1;

    if (strlen(method) == 0 || strlen(method) >= sizeof(req->method)) {
        return ERROR;
    }
    if (strlen(uri) == 0) {
        return ERROR;
    }
    if (strlen(version) == 0 || strlen(version) >= sizeof(req->version)) {
        return ERROR;
    }

    int version_cmp = strncmp(version, "HTTP/", 5);
    if (version_cmp != STR_CMP_EQUAL) {
        return ERROR;
    }

    strcpy(req->method, method);
    strcpy(req->version, version);

    int uri_rc = parse_absolute_uri(uri, req);
    if (uri_rc == ERROR) {
        return ERROR;
    }

    return OK;
}

static int read_request_head(int client_fd, http_request_t *req)
{
    char buf[BUF_SIZE];

    ssize_t head_len = read_until_head_end(client_fd, buf, sizeof(buf));
    if (head_len == ERROR) {
        return ERROR;
    }
    if (head_len == 0) {
        return ERROR;
    }

    fprintf(stderr, "[stage2] raw head (%zd bytes):\n%s\n---\n", head_len, buf);

    char *line_end = strstr(buf, "\r\n");
    if (line_end == NULL) {
        return ERROR;
    }
    *line_end = '\0';

    int line_rc = parse_request_line(buf, req);
    if (line_rc == ERROR) {
        return ERROR;
    }

    return OK;
}

static int send_all(int client_fd, const char *data, size_t len)
{
    size_t sent_total = 0;
    while (sent_total < len) {
        ssize_t sent = send(client_fd, data + sent_total,
                            len - sent_total, NO_SOCKET_FLAGS);
        if (sent == ERROR) {
            perror("send");
            return ERROR;
        }
        if (sent == 0) {
            return ERROR;
        }
        sent_total += (size_t)sent;
    }
    return OK;
}

static int send_status_body(int client_fd, const char *status_line, const char *body)
{
    char resp[BUF_SIZE];
    int len = snprintf(resp, sizeof(resp),
        "%s\r\n"
        "Content-Type: text/plain\r\n"
        "Content-Length: %zu\r\n"
        "Connection: close\r\n"
        "\r\n"
        "%s",
        status_line, strlen(body), body);

    if (len < 0) {
        return ERROR;
    }
    if ((size_t)len >= sizeof(resp)) {
        return ERROR;
    }

    int send_rc = send_all(client_fd, resp, (size_t)len);
    if (send_rc == ERROR) {
        return ERROR;
    }

    return OK;
}

static int send_400(int client_fd)
{
    return send_status_body(client_fd,
        "HTTP/1.0 400 Bad Request",
        "Bad request\n");
}

static int send_502(int client_fd)
{
    return send_status_body(client_fd,
        "HTTP/1.0 502 Bad Gateway",
        "Bad gateway\n");
}

static int connect_to_upstream(const char *host, int port)
{
    struct addrinfo hints;
    struct addrinfo *res = NULL;
    char port_str[16];

    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;

    snprintf(port_str, sizeof(port_str), "%d", port);

    int gai_rc = getaddrinfo(host, port_str, &hints, &res);
    if (gai_rc != 0) {
        fprintf(stderr, "getaddrinfo(%s): %s\n", host, gai_strerror(gai_rc));
        return ERROR;
    }

    int upstream_fd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (upstream_fd == ERROR) {
        perror("socket upstream");
        freeaddrinfo(res);
        return ERROR;
    }

    int connect_rc = connect(upstream_fd, res->ai_addr, res->ai_addrlen);
    if (connect_rc == ERROR) {
        perror("connect upstream");
        close(upstream_fd);
        freeaddrinfo(res);
        return ERROR;
    }

    freeaddrinfo(res);
    return upstream_fd;
}

static int build_upstream_request(const http_request_t *req, char *buf, size_t cap)
{
    int len = snprintf(buf, cap,
        "%s %s HTTP/1.0\r\n"
        "Host: %s\r\n"
        "\r\n",
        req->method, req->path, req->host);

    if (len < 0) {
        return ERROR;
    }
    if ((size_t)len >= cap) {
        return ERROR;
    }
    return len;
}

static int relay_response(int upstream_fd, int client_fd){
    char buf[BUF_SIZE];

    while (1) {
        ssize_t n = recv(upstream_fd, buf, sizeof(buf), 0);
        if (n == ERROR) {
            perror("recv upstream");
            return ERROR;
        }
        if (n == 0) {
            return OK;
        }

        int send_rc = send_all(client_fd, buf, (size_t)n);
        if (send_rc == ERROR) {
            return ERROR;
        }
    }
}

static int forward_to_upstream(int client_fd, const http_request_t *req)
{
    int upstream_fd = connect_to_upstream(req->host, req->port);
    if (upstream_fd == ERROR) {
        return ERROR;
    }

    char req_buf[BUF_SIZE];
    int req_len = build_upstream_request(req, req_buf, sizeof(req_buf));
    if (req_len == ERROR) {
        close(upstream_fd);
        return ERROR;
    }

    fprintf(stderr, "[stage2] -> upstream %s:%d\n%s---\n",
            req->host, req->port, req_buf);

    int send_rc = send_all(upstream_fd, req_buf, (size_t)req_len);
    if (send_rc == ERROR) {
        close(upstream_fd);
        return ERROR;
    }

    int relay_rc = relay_response(upstream_fd, client_fd);
    close(upstream_fd);

    return relay_rc;
}

static void handle_client(int client_fd)
{
    http_request_t req;
    memset(&req, 0, sizeof(req));

    int parse_rc = read_request_head(client_fd, &req);
    if (parse_rc == ERROR) {
        fprintf(stderr, "[stage2] bad request\n");
        int send_rc = send_400(client_fd);
        if (send_rc == ERROR) {
            fprintf(stderr, "[stage2] failed to send 400\n");
        }

        close(client_fd);
        return;
    }

    fprintf(stderr, "[stage2] parsed: method=%s host=%s port=%d path=%s version=%s\n",
            req.method, req.host, req.port, req.path, req.version);

    int fwd_rc = forward_to_upstream(client_fd, &req);
    if (fwd_rc == ERROR) {
        int send_rc = send_502(client_fd);
        if (send_rc == ERROR) {
            fprintf(stderr, "[stage2] failed to send 502\n");
        }
    }

    close(client_fd);
}

static void *client_thread(void *arg)
{
    int client_fd = (int)(intptr_t)arg;

    fprintf(stderr, "[stage4] thread start fd=%d\n", client_fd);

    handle_client(client_fd);

    fprintf(stderr, "[stage4] thread end fd=%d\n", client_fd);
    return NULL;
}

int main(int argc, char **argv)
{
    config_t cfg;
    parse_args(argc, argv, &cfg);

    signal(SIGPIPE, SIG_IGN);

    int listen_fd = make_listen_socket(cfg.port);
    if (listen_fd == ERROR) {
        return EXIT_FAILURE;
    }

    fprintf(stderr, "[stage4] listening on port %d\n", cfg.port);

    while (1) {
        int client_fd = accept_one_connection(listen_fd);
        if (client_fd == ERROR) {
            fprintf(stderr, "accept failed\n");
            continue;
        }

        pthread_t tid;
        int create_rc = pthread_create(&tid, NULL, client_thread, (void *)(intptr_t)client_fd);
        if (create_rc != 0) {
            fprintf(stderr, "[stage4] pthread_create: %s\n", strerror(create_rc));
            close(client_fd);
            continue;
        }

        int detach_rc = pthread_detach(tid);
        if (detach_rc != 0) {
            fprintf(stderr, "[stage4] pthread_detach: %s\n", strerror(detach_rc));
        }
    }

    close(listen_fd);
    return EXIT_SUCCESS;
}
