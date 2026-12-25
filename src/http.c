#include "http.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>

#define HTTP_ERROR_BUF_SIZE    512
#define HTTP_DECIMAL_BASE      10
#define HTTP_VERSION_PREFIX    "HTTP/"
#define HTTP_HOST_HDR          "Host:"
#define HTTP_CONN_HDR          "Connection:"
#define HTTP_PROXY_CONN_HDR    "Proxy-Connection:"
#define HTTP_KEEP_ALIVE_HDR    "Keep-Alive:"
#define HTTP_CONTENT_LEN_HDR   "Content-Length:"

static int copy_range(char *dst, size_t dst_size, const char *src, size_t len) {
    if (len >= dst_size) {
        return -1;
    }
    memcpy(dst, src, len);
    dst[len] = '\0';
    return 0;
}

static int is_valid_port_str(const char *port_str) {
    char *end = NULL;
    long val;

    if (port_str[0] == '\0') {
        return 0;
    }
    errno = 0;
    val = strtol(port_str, &end, HTTP_DECIMAL_BASE);
    if (errno != 0 || *end != '\0') {
        return 0;
    }
    return (val >= HTTP_MIN_PORT && val <= HTTP_MAX_PORT);
}

static int parse_host_port(const char *src, size_t len, char *host, size_t host_size,
                           char *port, size_t port_size) {
    const char *colon;
    size_t host_len;
    size_t port_len;

    if (len == 0) {
        return -1;
    }

    colon = memchr(src, ':', len);
    if (colon != NULL) {
        host_len = (size_t)(colon - src);
        port_len = len - host_len - 1;
        if (host_len == 0 || port_len == 0) {
            return -1;
        }
        if (copy_range(host, host_size, src, host_len) != 0) {
            return -1;
        }
        if (copy_range(port, port_size, colon + 1, port_len) != 0) {
            return -1;
        }
        if (!is_valid_port_str(port)) {
            return -1;
        }
    } else {
        if (copy_range(host, host_size, src, len) != 0) {
            return -1;
        }
        if (copy_range(port, port_size, HTTP_DEFAULT_PORT, strlen(HTTP_DEFAULT_PORT)) != 0) {
            return -1;
        }
    }

    return 0;
}

static int parse_target(const char *target, size_t target_len, struct http_request *req) {
    size_t scheme_len = strlen(HTTP_SCHEME_PREFIX);
    const char *authority;
    const char *path_start;
    size_t authority_len;
    size_t path_len;

    if (target_len > scheme_len && strncasecmp(target, HTTP_SCHEME_PREFIX, scheme_len) == 0) {
        authority = target + scheme_len;
        path_start = memchr(authority, '/', target_len - scheme_len);
        if (path_start == NULL) {
            path_start = memchr(authority, '?', target_len - scheme_len);
        }

        if (path_start != NULL) {
            authority_len = (size_t)(path_start - authority);
            path_len = target_len - scheme_len - authority_len;
            if (*path_start == '?') {
                if (path_len + 1 >= sizeof(req->path)) {
                    return -1;
                }
                req->path[0] = '/';
                memcpy(req->path + 1, path_start, path_len);
                req->path[path_len + 1] = '\0';
            } else {
                if (copy_range(req->path, sizeof(req->path), path_start, path_len) != 0) {
                    return -1;
                }
            }
        } else {
            authority_len = target_len - scheme_len;
            if (copy_range(req->path, sizeof(req->path), "/", 1) != 0) {
                return -1;
            }
        }

        return parse_host_port(authority, authority_len,
                               req->host, sizeof(req->host),
                               req->port, sizeof(req->port));
    }

    /* Origin-form URI (e.g. "/index.html"); host will be filled from Host header. */
    if (target_len > 0 && target[0] == '/') {
        return copy_range(req->path, sizeof(req->path), target, target_len);
    }

    return -1;
}

static const char *skip_optional_whitespace(const char *p, const char *end) {
    while (p < end && (*p == ' ' || *p == '\t')) {
        p++;
    }
    return p;
}

static int parse_content_length(const char *val, size_t len, size_t *out) {
    char buf[HTTP_MAX_PORT_LEN * 2];
    char *end = NULL;
    unsigned long long parsed;

    while (len > 0 && (val[len - 1] == ' ' || val[len - 1] == '\t')) {
        len--;
    }
    if (len == 0 || copy_range(buf, sizeof(buf), val, len) != 0) {
        return -1;
    }
    if (buf[0] == '-' || buf[0] == '+') {
        return -1;
    }

    errno = 0;
    parsed = strtoull(buf, &end, HTTP_DECIMAL_BASE);
    if (errno != 0 || *end != '\0') {
        return -1;
    }

    *out = (size_t)parsed;
    return 0;
}

static int header_matches(const char *line, size_t line_len, const char *name) {
    size_t name_len = strlen(name);
    return (line_len >= name_len && strncasecmp(line, name, name_len) == 0);
}

int http_parse_request(const char *raw, size_t header_len, struct http_request *req) {
    const char *buf_end = raw + header_len;
    const char *line_end;
    const char *sp1;
    const char *sp2;
    const char *cur;
    size_t version_len;

    memset(req, 0, sizeof(*req));

    line_end = strstr(raw, HTTP_LINE_END);
    if (line_end == NULL || line_end > buf_end) {
        return HTTP_PARSE_ERROR;
    }

    sp1 = memchr(raw, ' ', (size_t)(line_end - raw));
    if (sp1 == NULL || sp1 == raw) {
        return HTTP_PARSE_ERROR;
    }
    if (copy_range(req->method, sizeof(req->method), raw, (size_t)(sp1 - raw)) != 0) {
        return HTTP_PARSE_ERROR;
    }

    if (strcasecmp(req->method, "CONNECT") == 0) {
        return HTTP_PARSE_UNSUPPORTED;
    }

    sp2 = memchr(sp1 + 1, ' ', (size_t)(line_end - (sp1 + 1)));
    if (sp2 == NULL || sp2 == sp1 + 1) {
        return HTTP_PARSE_ERROR;
    }

    version_len = (size_t)(line_end - (sp2 + 1));
    if (version_len < strlen(HTTP_VERSION_PREFIX) ||
        strncmp(sp2 + 1, HTTP_VERSION_PREFIX, strlen(HTTP_VERSION_PREFIX)) != 0) {
        return HTTP_PARSE_ERROR;
    }

    if (parse_target(sp1 + 1, (size_t)(sp2 - (sp1 + 1)), req) != 0) {
        return HTTP_PARSE_ERROR;
    }

    cur = line_end + strlen(HTTP_LINE_END);
    while (cur < buf_end) {
        const char *next = strstr(cur, HTTP_LINE_END);
        size_t len;

        if (next == NULL || next > buf_end) {
            break;
        }
        len = (size_t)(next - cur);
        if (len == 0) {
            break;
        }

        if (req->host[0] == '\0' && header_matches(cur, len, HTTP_HOST_HDR)) {
            const char *val = skip_optional_whitespace(cur + strlen(HTTP_HOST_HDR), next);
            size_t val_len = (size_t)(next - val);
            while (val_len > 0 && (val[val_len - 1] == ' ' || val[val_len - 1] == '\t')) {
                val_len--;
            }
            if (parse_host_port(val, val_len,
                                req->host, sizeof(req->host),
                                req->port, sizeof(req->port)) != 0) {
                return HTTP_PARSE_ERROR;
            }
        } else if (header_matches(cur, len, HTTP_CONTENT_LEN_HDR)) {
            const char *val = skip_optional_whitespace(cur + strlen(HTTP_CONTENT_LEN_HDR), next);
            if (parse_content_length(val, (size_t)(next - val), &req->content_length) != 0) {
                return HTTP_PARSE_ERROR;
            }
            req->has_content_length = true;
        }

        cur = next + strlen(HTTP_LINE_END);
    }

    if (req->host[0] == '\0') {
        return HTTP_PARSE_ERROR;
    }

    return HTTP_PARSE_OK;
}

static int append_data(char *out, size_t out_size, size_t *pos, const char *data, size_t len) {
    if (*pos + len >= out_size) {
        return -1;
    }
    memcpy(out + *pos, data, len);
    *pos += len;
    out[*pos] = '\0';
    return 0;
}

int http_build_request(const struct http_request *req,
                       const char *raw,
                       size_t header_len,
                       char *out,
                       size_t out_size,
                       size_t *out_len) {
    const char *buf_end = raw + header_len;
    const char *line_end;
    const char *cur;
    size_t pos = 0;
    int has_host = 0;
    int written;

    written = snprintf(out, out_size, "%s %s HTTP/1.0\r\n", req->method, req->path);
    if (written < 0 || (size_t)written >= out_size) {
        return -1;
    }
    pos = (size_t)written;

    line_end = strstr(raw, HTTP_LINE_END);
    if (line_end == NULL || line_end > buf_end) {
        return -1;
    }

    cur = line_end + strlen(HTTP_LINE_END);
    while (cur < buf_end) {
        const char *next = strstr(cur, HTTP_LINE_END);
        size_t len;

        if (next == NULL || next > buf_end) {
            break;
        }
        len = (size_t)(next - cur);
        if (len == 0) {
            break;
        }

        if (header_matches(cur, len, HTTP_PROXY_CONN_HDR) ||
            header_matches(cur, len, HTTP_CONN_HDR) ||
            header_matches(cur, len, HTTP_KEEP_ALIVE_HDR)) {
            cur = next + strlen(HTTP_LINE_END);
            continue;
        }

        if (header_matches(cur, len, HTTP_HOST_HDR)) {
            has_host = 1;
        }

        if (append_data(out, out_size, &pos, cur, len) != 0 ||
            append_data(out, out_size, &pos, HTTP_LINE_END, strlen(HTTP_LINE_END)) != 0) {
            return -1;
        }

        cur = next + strlen(HTTP_LINE_END);
    }

    if (!has_host) {
        if (strcmp(req->port, HTTP_DEFAULT_PORT) == 0) {
            written = snprintf(out + pos, out_size - pos, "Host: %s\r\n", req->host);
        } else {
            written = snprintf(out + pos, out_size - pos, "Host: %s:%s\r\n", req->host, req->port);
        }
        if (written < 0 || (size_t)written >= out_size - pos) {
            return -1;
        }
        pos += (size_t)written;
    }

    if (append_data(out, out_size, &pos, "Connection: close\r\n\r\n",
                    strlen("Connection: close\r\n\r\n")) != 0) {
        return -1;
    }

    *out_len = pos;
    return 0;
}

static const char *http_status_reason(int status_code) {
    switch (status_code) {
        case HTTP_STATUS_BAD_REQUEST:
            return "Bad Request";
        case HTTP_STATUS_NOT_IMPLEMENTED:
            return "Not Implemented";
        case HTTP_STATUS_BAD_GATEWAY:
            return "Bad Gateway";
        default:
            return "Error";
    }
}

void http_send_error(int client_fd, int status_code) {
    const char *reason = http_status_reason(status_code);
    char buf[HTTP_ERROR_BUF_SIZE];
    int body_len = snprintf(NULL, 0, "%d %s\n", status_code, reason);
    int len;
    size_t sent = 0;

    if (body_len < 0) {
        return;
    }

    len = snprintf(buf, sizeof(buf),
                   "HTTP/1.0 %d %s\r\n"
                   "Content-Type: text/plain\r\n"
                   "Content-Length: %d\r\n"
                   "Connection: close\r\n"
                   "\r\n"
                   "%d %s\n",
                   status_code, reason, body_len, status_code, reason);
    if (len <= 0 || (size_t)len >= sizeof(buf)) {
        return;
    }

    while (sent < (size_t)len) {
        ssize_t n = send(client_fd, buf + sent, (size_t)len - sent, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return;
        }
        sent += (size_t)n;
    }
}
