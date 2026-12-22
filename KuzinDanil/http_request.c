#include <stdio.h>
#include <errno.h>
#include <string.h>
#include <sys/socket.h>

#include "http_request.h"
#include "libs/picohttpparser/picohttpparser.h"
#include <stdbool.h>
#include <stdlib.h>
#include <stdint.h>
#include <strings.h>

#define HTTP_PREFIX "http://"
#define DEFAULT_HTTP_PORT "80"

#define MAX_HEADERS 100 
#define REQUEST_INCOMPLETE (-2)

typedef struct {
    const char *method;
    size_t method_length;

    const char *url;
    size_t url_length;

    int minor_version;

    struct phr_header headers[MAX_HEADERS];
    size_t headers_count;
} parsed_request_t;

static int method_is(const parsed_request_t *parsed, const char *method) {
    return parsed->method_length == strlen(method) && memcmp(parsed->method, method, parsed->method_length) == 0;
}

static int parse_address(const char *address, size_t length, http_request_t *request);

static int append_headers(const parsed_request_t *parsed, http_request_t *request);
static int build_request(const parsed_request_t *parsed, http_request_t *request);

int receive_request(int client_fd, http_request_t *request) {
    char buffer[MAX_REQUEST_SIZE];
    size_t total = 0;

    parsed_request_t parsed;

    while (total < sizeof(buffer)) {
        ssize_t received = recv(client_fd, buffer + total, sizeof(buffer) - total, 0);

        if (received == -1) {
            if (errno == EINTR) {
                continue;
            }

            perror("recv");
            return -1;
        }

        if (received == 0) {
            return -1;
        }

        size_t previous = total;
        total += (size_t)received;

        parsed.headers_count = MAX_HEADERS;

        int result = phr_parse_request(
            buffer, total,
            &parsed.method, &parsed.method_length,
            &parsed.url, &parsed.url_length,
            &parsed.minor_version,
            parsed.headers, &parsed.headers_count,
            previous
        );

        if (result == REQUEST_INCOMPLETE) {
            continue;
        }

        if (result == -1) {
            return -1;
        }

        if (build_request(&parsed, request) == -1) {
            return -1;
        }

        size_t body_received = total - (size_t)result;

        if (body_received > request->body_length) {
            body_received = request->body_length;
        }

        memcpy(request->body, buffer + result, body_received);

        request->body_received = body_received;

        return 0;
    }

    return -1;
}

static int build_request(const parsed_request_t *parsed, http_request_t *request) {
    if (!method_is(parsed, "GET") &&
        !method_is(parsed, "HEAD") &&
        !method_is(parsed, "POST")) {
        return -1;
    }
        
    if (parsed->url_length > MAX_REQUEST_SIZE) {
        return -1;
    }
    
    char url[MAX_REQUEST_SIZE + 1];
    memcpy(url, parsed->url, parsed->url_length);
    url[parsed->url_length] = '\0';

    size_t prefix_len = strlen(HTTP_PREFIX);
    if (strncasecmp(url, HTTP_PREFIX, prefix_len) != 0 ||strchr(url, '#')) {
        return -1;
    }

    const char *address = url + prefix_len;
    size_t length = strcspn(address, "/?");
    const char *path = address + length;

    if (parse_address(address, length, request) == -1) {
        return -1;
    }

    int n = snprintf(request->data, sizeof(request->data),
                 "%.*s %s%s HTTP/1.0\r\nHost: %.*s\r\n",
                 (int)parsed->method_length, parsed->method,
                 *path == '/' ? "" : "/", path,
                 (int)length, address);

    if (n < 0 || (size_t)n >= sizeof(request->data)) {
        return -1;
    }

    request->length = (size_t)n;

    return append_headers(parsed, request);
}

static int parse_address(const char *address, size_t length,http_request_t *request) {
    size_t host_len = 0;

    while (host_len < length && address[host_len] != ':') {
        host_len++;
    }

    if (host_len == 0 || host_len >= sizeof(request->host)) {
        return -1;
    }

    memcpy(request->host, address, host_len);
    request->host[host_len] = '\0';

    static const char host_chars[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-_";

    if (strspn(request->host, host_chars) != host_len) {
        return -1;
    }

    if (host_len == length) {
        memcpy(request->port, DEFAULT_HTTP_PORT, sizeof(DEFAULT_HTTP_PORT));
        return 0;
    }

    size_t port_start = host_len + 1;
    size_t port_len = length - port_start;

    if (port_len == 0 || port_len >= sizeof(request->port)) {
        return -1;
    }

    memcpy(request->port, address + port_start, port_len);
    request->port[port_len] = '\0';

    if (strspn(request->port, "0123456789") != port_len) {
        return -1;
    }

    unsigned long port = strtoul(request->port, NULL, 10);

    if (port == 0 || port > UINT16_MAX) {
        return -1;
    }

    return 0;
}

static int equals_ignore_case(const char *data, size_t length, const char *text) {
    return length == strlen(text) && strncasecmp(data, text, length) == 0;
}

static int header_is(const struct phr_header *header, const char *name) {
    return equals_ignore_case(header->name, header->name_len, name);
}

static int append_headers(const parsed_request_t *parsed, http_request_t *request) 
{
    bool has_length = false;
    request->body_length = 0;

    for (size_t i = 0; i < parsed->headers_count; i++) {
        const struct phr_header *h = &parsed->headers[i];

        if (h->name == NULL || header_is(h, "Transfer-Encoding") ||
            header_is(h, "Expect")) {
            return -1;
        }

        if (header_is(h, "Content-Length")) {
            if (has_length || h->value_len == 0) {
                return -1;
            }

            has_length = true;

            for (size_t j = 0; j < h->value_len; j++) {
                char c = h->value[j];

                if (c < '0' || c > '9') {
                    return -1;
                }

                size_t digit = (size_t)(c - '0');

                if (request->body_length > (SIZE_MAX - digit) / 10) {
                    return -1;
                }

                request->body_length = request->body_length * 10 + digit;
            }
        }

        if (header_is(h, "Connection") || header_is(h, "Proxy-Connection")) {
            if (!equals_ignore_case(h->value, h->value_len, "close") &&
                !equals_ignore_case(h->value, h->value_len, "keep-alive")) {
                return -1;
            }

            continue;
        }

        if (header_is(h, "Host") || header_is(h, "Keep-Alive") || header_is(h, "Proxy-Authorization") ||
            header_is(h, "TE") || header_is(h, "Trailer") || header_is(h, "Upgrade")) {
            continue;
        }

        size_t left = sizeof(request->data) - request->length;

        int n = snprintf(request->data + request->length, left, "%.*s: %.*s\r\n",
                         (int)h->name_len, h->name, (int)h->value_len, h->value);

        if (n < 0 || (size_t)n >= left) {
            return -1;
        }

        request->length += (size_t)n;
    }

    if (method_is(parsed, "POST") && !has_length) {
        return -1;
    }
    
    const char end[] = "Connection: close\r\n\r\n";

    if (sizeof(end) > sizeof(request->data) - request->length) {
        return -1;
    }

    memcpy(request->data + request->length, end, sizeof(end));

    request->length += sizeof(end) - 1;

    return 0;
}
