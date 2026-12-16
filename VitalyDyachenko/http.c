#include "http.h"

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>

static bool is_tchar(unsigned char c) {
    if ((c >= '0' && c <= '9') ||
        (c >= 'A' && c <= 'Z') ||
        (c >= 'a' && c <= 'z')) {
        return true;
    }
    switch (c) {
    case '!': case '#': case '$': case '%': case '&': case '\'':
    case '*': case '+': case '-': case '.': case '^': case '_':
    case '`': case '|': case '~':
        return true;
    default:
        return false;
    }
}

static const char *find_crlf(const char *start, const char *end) {
    if (start >= end) return NULL;
    return memmem(start, (size_t)(end - start), "\r\n", 2);
}

read_status_t read_headers(int fd, char *buf, size_t cap,
                           size_t *header_end_out, size_t *total_read_out) {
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

int parse_request(const char *buf, size_t header_end,
                  http_request_t *out, size_t *first_hdr_off) {
    *out = (http_request_t){0};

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
        out->is_ipv6 = true;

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

int parse_headers(const char *hdrs, const char *hdrs_end,
                  parsed_headers_t *out) {
    out->content_length = 0;
    out->has_expect = false;

    bool has_cl = false;
    bool has_host = false;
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

            has_cl = true;
            out->content_length = val;
        } else if (line_len >= 5 && strncasecmp(p, "Host:", 5) == 0) {
            if (has_host) return -1;
            has_host = true;
        } else if (line_len >= 7 && strncasecmp(p, "Expect:", 7) == 0) {
            out->has_expect = true;
        }

        p = line_end + 2;
    }

    return 0;
}

int send_forward_headers(int server_fd, const char *raw_hdrs,
                         size_t raw_hdrs_len, const http_request_t *req) {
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
        bool skip = (line_len >= 5  && strncasecmp(p, "Host:", 5) == 0) ||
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

void send_error(int client_fd, int status_code, const char *message) {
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
