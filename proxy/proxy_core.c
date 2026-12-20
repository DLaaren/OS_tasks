#include "proxy_core.h"
#include "http_parse.h"

int send_all(int client_fd, const char *data, size_t len){
    size_t sent_total = 0;
    while (sent_total < len) {
        ssize_t sent = send(client_fd, data + sent_total, len - sent_total, NO_SOCKET_FLAGS);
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

int send_status_body(int client_fd, const char *status_line, const char *body){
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

int send_400(int client_fd){
    return send_status_body(client_fd, "HTTP/1.0 400 Bad Request","Bad request\n");
}

int send_502(int client_fd){
    return send_status_body(client_fd, "HTTP/1.0 502 Bad Gateway", "Bad gateway\n");
}

int connect_to_upstream(const char *host, int port){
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

int build_upstream_request(const http_request_t *req, char *buf, size_t cap){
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

int relay_response(int upstream_fd, int client_fd){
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

int forward_to_upstream(int client_fd, const http_request_t *req){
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

    fprintf(stderr, "upstream %s:%d\n%s---\n", req->host, req->port, req_buf);

    int send_rc = send_all(upstream_fd, req_buf, (size_t)req_len);
    if (send_rc == ERROR) {
        close(upstream_fd);
        return ERROR;
    }

    int relay_rc = relay_response(upstream_fd, client_fd);
    close(upstream_fd);

    return relay_rc;
}

void handle_client(int client_fd){
    http_request_t req;
    memset(&req, 0, sizeof(req));

    int parse_rc = read_request_head(client_fd, &req);
    if (parse_rc == ERROR) {
        fprintf(stderr, "[stage2] bad request\n");

        int send_rc = send_400(client_fd);
        if (send_rc == ERROR) {
            fprintf(stderr, "failed to send 400\n");
        }

        close(client_fd);
        return;
    }

    fprintf(stderr, "parsed: method=%s host=%s port=%d path=%s version=%s\n",
            req.method, req.host, req.port, req.path, req.version);

    int fwd_rc = forward_to_upstream(client_fd, &req);
    if (fwd_rc == ERROR) {
        int send_rc = send_502(client_fd);
        if (send_rc == ERROR) {
            fprintf(stderr, "failed to send 502\n");
        }
    }

    close(client_fd);
}
