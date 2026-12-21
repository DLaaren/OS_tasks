#define _POSIX_C_SOURCE 200809L

#include "http.h"
#include "net.h"
#include "vendor/picohttpparser/picohttpparser.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <unistd.h>

enum {
    DEFAULT_PORT = 80,
    HEADER_LIMIT = 16384,
    MAX_HEADERS = 128,
    BUFFER_SIZE = 16384,
};

enum { READ_NO_REPLY = -1 };

struct header {
    char *name;
    char *value;
};

struct request {
    /* Parsed strings point into this buffer. Bytes after body_offset stay untouched. */
    char buffer[HEADER_LIMIT];
    size_t body_offset;
    size_t buffered_body;
    char *method;
    char *target;
    struct header headers[MAX_HEADERS];
    size_t header_count;
    const char *host_header;
    bool has_content_length;
    uintmax_t content_length;
};

struct destination {
    char authority[264];
    char host[256];
    char port[6];
    const char *path;
};

static void send_error(int fd, int status)
{
    const char *reason;
    switch (status) {
    case 400: reason = "Bad Request"; break;
    case 408: reason = "Request Timeout"; break;
    case 417: reason = "Expectation Failed"; break;
    case 431: reason = "Request Header Fields Too Large"; break;
    case 501: reason = "Not Implemented"; break;
    case 502: reason = "Bad Gateway"; break;
    case 505: reason = "HTTP Version Not Supported"; break;
    default:
        fprintf(stderr, "send_error: unexpected HTTP status %d\n", status);
        status = 500;
        reason = "Internal Server Error";
        break;
    }

    char response[160];
    int size = snprintf(response, sizeof(response),
        "HTTP/1.0 %d %s\r\nConnection: close\r\nContent-Length: 0\r\n\r\n",
        status, reason);
    if (net_send_all(fd, response, (size_t)size)) {
        shutdown(fd, SHUT_WR);
        // Discard pending input so closing a rejected request can deliver the response.
        char pending[BUFFER_SIZE];
        for (size_t i = 0; i < 4; ++i) {
            if (recv(fd, pending, sizeof(pending), MSG_DONTWAIT) <= 0) {
                break;
            }
        }
    }
}

static bool parse_decimal(const char *text, uintmax_t *value)
{
    if (*text == '\0') {
        return false;
    }
    *value = 0;
    for (; *text != '\0'; ++text) {
        if (*text < '0' || *text > '9') {
            return false;
        }
        unsigned int digit = (unsigned int)(*text - '0');
        if (*value > (UINTMAX_MAX - digit) / 10) {
            return false;
        }
        *value = *value * 10 + digit;
    }
    return true;
}

/* PicoHTTPParser returns slices. Terminate them in the head buffer for forwarding. */
static bool store_headers(char *buffer, const struct phr_header *parsed,
    struct header *headers, size_t count)
{
    for (size_t i = 0; i < count; ++i) {
        const struct phr_header *field = &parsed[i];
        if (field->name == NULL) {
            // A continuation line has no field name. Reject obsolete line folding.
            return false;
        }
        char *name = buffer + (field->name - buffer);
        char *value = buffer + (field->value - buffer);
        name[field->name_len] = '\0';
        value[field->value_len] = '\0';
        headers[i] = (struct header){name, value};
    }
    return true;
}

static int check_request_headers(struct request *request)
{
    for (size_t i = 0; i < request->header_count; ++i) {
        const char *name = request->headers[i].name;
        const char *value = request->headers[i].value;

        if (strcasecmp(name, "Host") == 0) {
            if (request->host_header != NULL || *value == '\0') {
                return 400;
            }
            request->host_header = value;
        } else if (strcasecmp(name, "Content-Length") == 0) {
            if (request->has_content_length || !parse_decimal(value, &request->content_length)) {
                return 400;
            }
            request->has_content_length = true;
        } else if (strcasecmp(name, "Transfer-Encoding") == 0) {
            return 400;
        } else if (strcasecmp(name, "Expect") == 0) {
            return 417;
        }
    }
    return 0;
}

static int parse_request(struct request *request)
{
    struct phr_header parsed[MAX_HEADERS];
    size_t count = MAX_HEADERS;
    const char *method;
    const char *target;
    size_t method_length;
    size_t target_length;
    int minor_version;
    int parsed_size = phr_parse_request(request->buffer, request->body_offset,
        &method, &method_length, &target, &target_length, &minor_version, parsed, &count, 0);
    if (parsed_size != (int)request->body_offset) {
        return count == MAX_HEADERS ? 431 : 400;
    }
    if (minor_version > 1) {
        return 505;
    }
    for (size_t i = 0; i < target_length; ++i) {
        unsigned char ch = (unsigned char)target[i];
        if (ch >= 127 || ch == '#') {
            return 400;
        }
    }
    request->method = request->buffer + (method - request->buffer);
    request->target = request->buffer + (target - request->buffer);
    request->method[method_length] = '\0';
    request->target[target_length] = '\0';
    if (strcmp(request->method, "CONNECT") == 0) {
        return 501;
    }
    if (!store_headers(request->buffer, parsed, request->headers, count)) {
        return 400;
    }
    request->header_count = count;
    return check_request_headers(request);
}

static int read_head(int fd, char *buffer, size_t capacity, size_t *head_size, size_t *total_size)
{
    // A single read can include body bytes after the CRLF CRLF delimiter.
    size_t used = 0;
    size_t scan = 0;
    while (used < capacity) {
        ssize_t received = net_receive(fd, buffer + used, capacity - used);
        if (received == 0) {
            return used == 0 ? READ_NO_REPLY : 400;
        }
        if (received < 0) {
            return errno == EAGAIN || errno == EWOULDBLOCK ? 408 : READ_NO_REPLY;
        }
        used += (size_t)received;
        for (; scan + 4 <= used; ++scan) {
            if (memcmp(buffer + scan, "\r\n\r\n", 4) == 0) {
                *head_size = scan + 4;
                *total_size = used;
                return 0;
            }
        }
    }
    return 431;
}

static int read_request(int client, struct request *request)
{
    size_t total_size;
    int status = read_head(client, request->buffer, sizeof(request->buffer),
        &request->body_offset, &total_size);
    if (status != 0) {
        return status;
    }
    request->buffered_body = total_size - request->body_offset;
    return parse_request(request);
}

static bool parse_authority(struct destination *destination)
{
    const char *host = destination->authority;
    const char *host_end;
    const char *port;
    bool ipv6 = *host == '[';
    if (ipv6) {
        ++host;
        host_end = strchr(host, ']');
        if (host_end == NULL) {
            return false;
        }
        port = host_end + 1;
    } else {
        host_end = host + strcspn(host, ":");
        port = host_end;
        for (const char *ch = host; ch < host_end; ++ch) {
            if (!isalnum((unsigned char)*ch) && *ch != '.' && *ch != '-' && *ch != '_') {
                return false;
            }
        }
    }

    size_t host_length = (size_t)(host_end - host);
    if (host_length == 0 || host_length >= sizeof(destination->host)) {
        return false;
    }
    memcpy(destination->host, host, host_length);
    destination->host[host_length] = '\0';
    struct in6_addr ipv6_address;
    if (ipv6 && inet_pton(AF_INET6, destination->host, &ipv6_address) != 1) {
        return false;
    }

    uintmax_t number = DEFAULT_PORT;
    if (*port != '\0' && (*port != ':' || !parse_decimal(port + 1, &number)
            || number == 0 || number > UINT16_MAX)) {
        return false;
    }
    snprintf(destination->port, sizeof(destination->port), "%u", (unsigned int)number);
    return true;
}

static bool get_destination(const struct request *request, struct destination *destination)
{
    const char *authority;
    size_t length;
    if (strncasecmp(request->target, "http://", 7) == 0) {
        authority = request->target + 7;
        length = strcspn(authority, "/?");
        destination->path = authority + length;
    } else if (request->host_header != NULL && (request->target[0] == '/'
            || (strcmp(request->method, "OPTIONS") == 0 && strcmp(request->target, "*") == 0))) {
        authority = request->host_header;
        length = strlen(authority);
        destination->path = request->target;
    } else {
        return false;
    }
    if (length == 0 || length >= sizeof(destination->authority)) {
        return false;
    }
    memcpy(destination->authority, authority, length);
    destination->authority[length] = '\0';
    return parse_authority(destination);
}

static bool connection_lists(const char *value, const char *name)
{
    size_t name_length = strlen(name);
    while (*value != '\0') {
        value += strspn(value, " \t,");
        const char *end = value + strcspn(value, ",");
        const char *trimmed = end;
        while (trimmed > value && (trimmed[-1] == ' ' || trimmed[-1] == '\t')) {
            --trimmed;
        }
        if ((size_t)(trimmed - value) == name_length && strncasecmp(value, name, name_length) == 0) {
            return true;
        }
        value = end;
    }
    return false;
}

static bool forward_header(const struct header *headers, size_t header_count, const char *name)
{
    static const char *const excluded[] = {
        "Connection", "Proxy-Connection", "Keep-Alive",
        "Proxy-Authenticate", "Proxy-Authorization", "TE", "Trailer", "Upgrade",
    };
    for (size_t i = 0; i < sizeof(excluded) / sizeof(excluded[0]); ++i) {
        if (strcasecmp(name, excluded[i]) == 0) {
            return false;
        }
    }
    for (size_t i = 0; i < header_count; ++i) {
        const struct header *header = &headers[i];
        if ((strcasecmp(header->name, "Connection") == 0
                || strcasecmp(header->name, "Proxy-Connection") == 0)
                && connection_lists(header->value, name)) {
            return false;
        }
    }
    return true;
}

static bool send_request_headers(int server, const struct request *request,
    const struct destination *destination)
{
    char buffer[HEADER_LIMIT + 512];
    const char *path = destination->path;
    const char *prefix = (*path == '\0' || *path == '?') ? "/" : "";
    int written = snprintf(buffer, sizeof(buffer), "%s %s%s HTTP/1.0\r\nHost: %s\r\nConnection: close\r\n",
        request->method, prefix, path, destination->authority);
    if (written < 0 || (size_t)written >= sizeof(buffer)) {
        return false;
    }
    size_t used = (size_t)written;
    if (request->has_content_length) {
        written = snprintf(buffer + used, sizeof(buffer) - used, "Content-Length: %" PRIuMAX "\r\n",
            request->content_length);
        if (written < 0 || (size_t)written >= sizeof(buffer) - used) {
            return false;
        }
        used += (size_t)written;
    }
    for (size_t i = 0; i < request->header_count; ++i) {
        const struct header *header = &request->headers[i];
        if (strcasecmp(header->name, "Host") != 0 && strcasecmp(header->name, "Content-Length") != 0
                && forward_header(request->headers, request->header_count, header->name)) {
            written = snprintf(buffer + used, sizeof(buffer) - used, "%s: %s\r\n", header->name, header->value);
            if (written < 0 || (size_t)written >= sizeof(buffer) - used) {
                return false;
            }
            used += (size_t)written;
        }
    }
    return net_send_all(server, buffer, used) && net_send_all(server, "\r\n", 2);
}

static int forward_body(int client, int server, const struct request *request)
{
    uintmax_t remaining = request->content_length;
    size_t buffered = remaining < request->buffered_body ? (size_t)remaining : request->buffered_body;
    if (!net_send_all(server, request->buffer + request->body_offset, buffered)) {
        return 502;
    }
    remaining -= buffered;
    char buffer[BUFFER_SIZE];
    while (remaining > 0) {
        size_t size = remaining < sizeof(buffer) ? (size_t)remaining : sizeof(buffer);
        ssize_t received = net_receive(client, buffer, size);
        if (received < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            return 408;
        }
        if (received <= 0) {
            return 400;
        }
        if (!net_send_all(server, buffer, (size_t)received)) {
            return 502;
        }
        remaining -= (size_t)received;
    }
    return 0;
}

struct response {
    /* The status line and headers are views into the response buffer. */
    const char *reason;
    size_t reason_length;
    int status;
    struct header headers[MAX_HEADERS];
    size_t header_count;
    bool has_content_length;
    uintmax_t content_length;
};

static bool parse_response(char *buffer, size_t head_size, struct response *response)
{
    struct phr_header parsed[MAX_HEADERS];
    size_t count = MAX_HEADERS;
    int minor_version;
    int parsed_size = phr_parse_response(buffer, head_size, &minor_version, &response->status,
        &response->reason, &response->reason_length, parsed, &count, 0);
    if (parsed_size != (int)head_size || minor_version > 1
            || response->status < 200 || response->status > 599
            || !store_headers(buffer, parsed, response->headers, count)) {
        return false;
    }

    response->header_count = count;
    for (size_t i = 0; i < count; ++i) {
        const struct header *header = &response->headers[i];
        if (strcasecmp(header->name, "Content-Length") == 0) {
            if (response->has_content_length || !parse_decimal(header->value, &response->content_length)) {
                return false;
            }
            response->has_content_length = true;
        } else if (strcasecmp(header->name, "Transfer-Encoding") == 0) {
            // The upstream request uses HTTP/1.0, which cannot negotiate transfer codings.
            return false;
        }
    }
    return true;
}

static bool send_response_headers(int client, const struct response *response)
{
    char buffer[HEADER_LIMIT + 512];
    int written = snprintf(buffer, sizeof(buffer), "HTTP/1.0 %d %.*s\r\nConnection: close\r\n",
        response->status, (int)response->reason_length, response->reason);
    if (written < 0 || (size_t)written >= sizeof(buffer)) {
        return false;
    }
    size_t used = (size_t)written;
    for (size_t i = 0; i < response->header_count; ++i) {
        const struct header *header = &response->headers[i];
        if (forward_header(response->headers, response->header_count, header->name)) {
            written = snprintf(buffer + used, sizeof(buffer) - used, "%s: %s\r\n", header->name, header->value);
            if (written < 0 || (size_t)written >= sizeof(buffer) - used) {
                return false;
            }
            used += (size_t)written;
        }
    }
    return net_send_all(client, buffer, used) && net_send_all(client, "\r\n", 2);
}

static void forward_response(int server, int client, const char *method)
{
    char buffer[HEADER_LIMIT];
    size_t head_size;
    size_t total_size;
    struct response response = {0};
    if (read_head(server, buffer, sizeof(buffer), &head_size, &total_size) != 0
            || !parse_response(buffer, head_size, &response)) {
        send_error(client, 502);
        return;
    }
    if (!send_response_headers(client, &response) || strcmp(method, "HEAD") == 0
            || response.status == 204 || response.status == 304) {
        return;
    }

    size_t buffered = total_size - head_size;
    uintmax_t remaining = response.content_length;
    if (response.has_content_length && remaining < buffered) {
        buffered = (size_t)remaining;
    }
    if (!net_send_all(client, buffer + head_size, buffered)) {
        return;
    }
    if (response.has_content_length) {
        remaining -= buffered;
    }
    while (!response.has_content_length || remaining > 0) {
        size_t size = response.has_content_length && remaining < sizeof(buffer)
            ? (size_t)remaining : sizeof(buffer);
        ssize_t received = net_receive(server, buffer, size);
        if (received <= 0 || !net_send_all(client, buffer, (size_t)received)) {
            return;
        }
        if (response.has_content_length) {
            remaining -= (size_t)received;
        }
    }
}

void http_handle_client(int client)
{
    struct request request = {0};
    int status = read_request(client, &request);
    if (status == READ_NO_REPLY) {
        return;
    }
    if (status != 0) {
        send_error(client, status);
        return;
    }

    struct destination destination;
    if (!get_destination(&request, &destination)) {
        send_error(client, 400);
        return;
    }
    int server = net_connect_server(destination.host, destination.port);
    if (server < 0) {
        send_error(client, 502);
        return;
    }

    if (send_request_headers(server, &request, &destination)) {
        status = forward_body(client, server, &request);
    } else {
        status = 502;
    }
    if (status == 0) {
        forward_response(server, client, request.method);
    } else {
        send_error(client, status);
    }
    close(server);
}
