#include "http.h"

#include "tcp.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/types.h>

#define IS_DIGIT(ch) ((unsigned char)(ch) >= '0' && (unsigned char)(ch) <= '9')
#define IS_OWS(ch) ((ch) == ' ' || (ch) == '\t')
#define IS_LETTER(ch)                                              \
    (((unsigned char)(ch) >= 'A' && (unsigned char)(ch) <= 'Z') || \
     ((unsigned char)(ch) >= 'a' && (unsigned char)(ch) <= 'z'))

enum
{
    ASCII_DEL = 127,
    HTTP_STATUS_CODE_SIZE = 3,
    HTTP_ERROR_RESPONSE_SIZE = 128
};

static const char http_scheme[] = "http://";
static const char http_version_10[] = "HTTP/1.0";
static const char http_version_11[] = "HTTP/1.1";
static const char http_head_end[] = "\r\n\r\n";

static bool is_token(const char *text, size_t size)
{
    if (size == 0)
    {
        return false;
    }

    for (size_t i = 0; i < size; i++)
    {
        unsigned char ch = (unsigned char)text[i];
        if (!IS_LETTER(ch) && !IS_DIGIT(ch) && strchr("!#$%&'*+-.^_|~\x60", ch) == NULL)
        {
            return false;
        }
    }
    return true;
}

static bool is_field_value(const char *value)
{
    for (const unsigned char *ch = (const unsigned char *)value; *ch != '\0'; ch++)
    {
        if ((*ch < ' ' && *ch != '\t') || *ch == ASCII_DEL)
        {
            return false;
        }
    }
    return true;
}

static bool parse_size(const char *text, size_t *value)
{
    if (*text == '\0')
    {
        return false;
    }

    size_t result = 0;
    for (; IS_DIGIT(*text); text++)
    {
        size_t digit = (size_t)(*text - '0');
        if (result > (SIZE_MAX - digit) / 10)
        {
            return false;
        }
        result = result * 10 + digit;
    }
    if (*text != '\0')
    {
        return false;
    }

    *value = result;
    return true;
}

static bool connection_has(const http_message_t *message, const char *name)
{
    size_t name_size = strlen(name);
    for (size_t i = 0; i < message->field_count; i++)
    {
        const http_field_t *field = &message->fields[i];
        if (strcasecmp(field->name, "Connection") != 0)
        {
            continue;
        }

        const char *token = field->value;
        while (*token != '\0')
        {
            token += strspn(token, " \t,");
            const char *separator = token + strcspn(token, ",");
            const char *end = separator;

            while (end > token && IS_OWS(end[-1]))
            {
                end--;
            }
            if ((size_t)(end - token) == name_size && strncasecmp(token, name, name_size) == 0)
            {
                return true;
            }
            token = separator;
        }
    }
    return false;
}

// Requests and responses both have this layout on the TCP byte stream:
//   <start-line>\r\n
//   <field-name>: <field-value>\r\n   (zero or more lines)
//   \r\n                             (empty line ends the header section)
//   <body bytes, if any>
// Split the header section in place. start_line and fields[] point into buffer.
static http_result_t parse_fields(http_message_t *message)
{
    char *line = message->buffer;
    char *end = strstr(line, "\r\n");
    *end = '\0';
    message->start_line = line;
    line = end + 2;

    while (*line != '\0')
    {
        end = strstr(line, "\r\n");
        *end = '\0';
        char *colon = strchr(line, ':');
        if (colon == NULL || !is_token(line, (size_t)(colon - line)))
        {
            return HTTP_BAD_REQUEST;
        }
        *colon = '\0';

        char *value = colon + 1;
        while (IS_OWS(*value))
        {
            value++;
        }
        char *value_end = end;
        while (value_end > value && IS_OWS(value_end[-1]))
        {
            value_end--;
        }
        *value_end = '\0';

        if (!is_field_value(value))
        {
            return HTTP_BAD_REQUEST;
        }
        if (message->field_count == HTTP_FIELD_LIMIT)
        {
            return HTTP_HEADERS_TOO_LARGE;
        }
        if (strcasecmp(line, "Content-Length") == 0)
        {
            // Content-Length gives the body size in bytes. Repeated values must agree.
            size_t body_size;
            if (!parse_size(value, &body_size) ||
                (message->has_body_size && message->body_size != body_size))
            {
                return HTTP_BAD_REQUEST;
            }
            message->body_size = body_size;
            message->has_body_size = true;
        }

        http_field_t field = {.name = line, .value = value};
        message->fields[message->field_count++] = field;
        line = end + 2;
    }

    if (message->has_body_size && connection_has(message, "Content-Length"))
    {
        return HTTP_BAD_REQUEST;
    }
    return HTTP_OK;
}

http_result_t http_read_message(int fd, http_message_t *message)
{
    // A previous read may have buffered the next status line after a 1xx response.
    size_t size = message->buffered_body;
    memmove(message->buffer, message->buffer + message->head_size, size);
    size_t scan = 0;
    message->field_count = 0;
    message->has_body_size = false;
    message->body_size = 0;

    const size_t head_end_size = sizeof(http_head_end) - 1;
    for (;;)
    {
        for (; scan + head_end_size <= size; scan++)
        {
            if (memcmp(message->buffer + scan, http_head_end, head_end_size) == 0)
            {
                // head_size is the offset past the empty line. Keep any bytes after it.
                message->head_size = scan + head_end_size;
                message->buffered_body = size - message->head_size;
                if (memchr(message->buffer, '\0', message->head_size) != NULL)
                {
                    return HTTP_BAD_REQUEST;
                }
                message->buffer[scan + 2] = '\0';
                return parse_fields(message);
            }
        }

        if (size == sizeof(message->buffer))
        {
            return HTTP_HEADERS_TOO_LARGE;
        }
        ssize_t received = tcp_receive(fd, message->buffer + size, sizeof(message->buffer) - size);
        if (received <= 0)
        {
            if (received == -1 && (errno == EAGAIN || errno == EWOULDBLOCK))
            {
                return HTTP_REQUEST_TIMEOUT;
            }
            return HTTP_BAD_REQUEST;
        }
        size += (size_t)received;
    }
}

// Split host[:port] or [IPv6][:port] for the upstream connection.
// Keep the original authority for the outgoing Host header.
static bool parse_authority(const char *authority, size_t size, http_request_t *request)
{
    if (size == 0 || size >= sizeof(request->authority))
    {
        return false;
    }

    const char *end = authority + size;
    const char *host = authority;
    const char *host_end;
    const char *port;
    bool is_ipv6 = *host == '[';

    if (is_ipv6)
    {
        host++;
        host_end = memchr(host, ']', (size_t)(end - host));
        if (host_end == NULL)
        {
            return false;
        }
        port = host_end + 1;
    }
    else
    {
        host_end = memchr(host, ':', size);
        if (host_end == NULL)
        {
            host_end = end;
        }
        port = host_end;
        for (const char *ch = host; ch < host_end; ch++)
        {
            if (!IS_LETTER(*ch) && !IS_DIGIT(*ch) && *ch != '-' && *ch != '_' && *ch != '.')
            {
                return false;
            }
        }
    }

    size_t host_size = (size_t)(host_end - host);
    if (host_size == 0 || host_size >= sizeof(request->host))
    {
        return false;
    }
    memcpy(request->host, host, host_size);
    request->host[host_size] = '\0';

    struct in6_addr ipv6;
    if (is_ipv6 && inet_pton(AF_INET6, request->host, &ipv6) != 1)
    {
        return false;
    }

    request->port = HTTP_DEFAULT_PORT;
    if (port != end)
    {
        if (*port != ':' || !tcp_parse_port(port + 1, (size_t)(end - port - 1), &request->port))
        {
            return false;
        }
    }

    memcpy(request->authority, authority, size);
    request->authority[size] = '\0';
    return true;
}

// An absolute HTTP URL supplies its own authority. A path or OPTIONS * uses Host.
static bool parse_target(const char *target, const char *host, http_request_t *request)
{
    for (const unsigned char *ch = (const unsigned char *)target; *ch != '\0'; ch++)
    {
        if (*ch <= ' ' || *ch >= ASCII_DEL || *ch == '#' || *ch == '\\')
        {
            return false;
        }
    }

    const bool is_options = strcmp(request->method, "OPTIONS") == 0;
    const size_t scheme_size = sizeof(http_scheme) - 1;
    if (strncasecmp(target, http_scheme, scheme_size) == 0)
    {
        const char *authority = target + scheme_size;
        size_t authority_size = strcspn(authority, "/?");
        request->path = authority + authority_size;
        if (is_options && *request->path == '\0')
        {
            request->path = "*";
        }
        request->prepend_slash = *request->path == '?' || *request->path == '\0';
        return parse_authority(authority, authority_size, request);
    }
    if (*target == '/' || (is_options && strcmp(target, "*") == 0))
    {
        request->path = target;
        request->prepend_slash = false;
        return host != NULL && parse_authority(host, strlen(host), request);
    }
    return false;
}

// Request line: <method> SP <request-target> SP <HTTP-version>
// Example: GET http://example.org:8080/search?q=cat HTTP/1.1
// method and path normally point into buffer. The OPTIONS path can be the literal "*".
http_result_t http_parse_request(http_message_t *message, http_request_t *request)
{
    char *target = strchr(message->start_line, ' ');
    if (target == NULL || !is_token(message->start_line, (size_t)(target - message->start_line)))
    {
        return HTTP_BAD_REQUEST;
    }
    *target++ = '\0';

    char *version = strchr(target, ' ');
    if (version == NULL || version == target)
    {
        return HTTP_BAD_REQUEST;
    }
    *version++ = '\0';

    const bool is_http_11 = strcmp(version, http_version_11) == 0;
    if (!is_http_11 && strcmp(version, http_version_10) != 0)
    {
        return HTTP_BAD_REQUEST;
    }

    request->method = message->start_line;
    request->is_http_11 = is_http_11;
    if (strcmp(request->method, "CONNECT") == 0)
    {
        return HTTP_NOT_IMPLEMENTED;
    }

    const char *host = NULL;
    for (size_t i = 0; i < message->field_count; i++)
    {
        const http_field_t *field = &message->fields[i];
        if (strcasecmp(field->name, "Host") == 0)
        {
            if (host != NULL)
            {
                return HTTP_BAD_REQUEST;
            }
            host = field->value;
        }
        else if (strcasecmp(field->name, "Transfer-Encoding") == 0)
        {
            return HTTP_NOT_IMPLEMENTED;
        }
        else if (strcasecmp(field->name, "Expect") == 0)
        {
            return HTTP_EXPECTATION_FAILED;
        }
    }

    return parse_target(target, host, request) ? HTTP_OK : HTTP_BAD_REQUEST;
}

// Status line: <HTTP-version> SP <3-digit status> [SP <reason-phrase>]
// Example: HTTP/1.0 200 OK
static int http_parse_response(const http_message_t *message)
{
    const char *line = message->start_line;
    const size_t version_size = sizeof(http_version_10) - 1;
    if ((strncmp(line, http_version_10, version_size) != 0 &&
         strncmp(line, http_version_11, version_size) != 0) ||
        line[version_size] != ' ')
    {
        return -1;
    }

    const char *code = line + version_size + 1;
    const char *reason = code + HTTP_STATUS_CODE_SIZE;
    if (code[0] < '1' || code[0] > '5' || !IS_DIGIT(code[1]) || !IS_DIGIT(code[2]) ||
        (*reason != '\0' && *reason != ' ') || !is_field_value(reason))
    {
        return -1;
    }

    for (size_t i = 0; i < message->field_count; i++)
    {
        if (strcasecmp(message->fields[i].name, "Transfer-Encoding") == 0)
        {
            return -1;
        }
    }

    return (code[0] - '0') * 100 + (code[1] - '0') * 10 + (code[2] - '0');
}

int http_read_response(int fd, http_message_t *message)
{
    int status;
    do
    {
        if (http_read_message(fd, message) != HTTP_OK)
        {
            return -1;
        }
        status = http_parse_response(message);
        if (status == -1 || status == HTTP_SWITCHING_PROTOCOLS)
        {
            return -1;
        }
    } while (status < HTTP_OK);

    if (status == HTTP_NO_CONTENT)
    {
        message->has_body_size = false;
    }
    return status;
}

static bool is_hop_field(const http_message_t *message, const char *name)
{
    const char *const hop_fields[] = {
        "Connection", "Keep-Alive", "Proxy-Authenticate", "Proxy-Authorization",
        "Proxy-Connection", "TE", "Trailer", "Upgrade"};
    for (size_t i = 0; i < sizeof(hop_fields) / sizeof(hop_fields[0]); i++)
    {
        if (strcasecmp(name, hop_fields[i]) == 0)
        {
            return true;
        }
    }
    return connection_has(message, name);
}

static int send_text(const tcp_writer_t *writer, const char *text)
{
    return writer->write(writer->context, text, strlen(text));
}

static int send_field(const tcp_writer_t *writer, const char *name, const char *value)
{
    if (send_text(writer, name) == -1 || send_text(writer, ": ") == -1 ||
        send_text(writer, value) == -1)
    {
        return -1;
    }
    return send_text(writer, "\r\n");
}

static int send_fields(const tcp_writer_t *writer, const http_message_t *message, const char *authority,
                       bool is_http_11)
{
    if (authority != NULL && send_field(writer, "Host", authority) == -1)
    {
        return -1;
    }

    for (size_t i = 0; i < message->field_count; i++)
    {
        const http_field_t *field = &message->fields[i];
        if ((authority != NULL && strcasecmp(field->name, "Host") == 0) ||
            (!message->has_body_size && strcasecmp(field->name, "Content-Length") == 0) ||
            is_hop_field(message, field->name))
        {
            continue;
        }

        if (send_field(writer, field->name, field->value) == -1)
        {
            return -1;
        }
    }

    if (send_field(writer, "Via", is_http_11 ? "1.1 http-proxy" : "1.0 http-proxy") == -1)
    {
        return -1;
    }
    return send_text(writer, "Connection: close\r\n\r\n");
}

int http_send_request(int fd, const http_message_t *message, const http_request_t *request)
{
    tcp_writer_t writer = {tcp_write_socket, &fd};
    if (send_text(&writer, request->method) == -1 ||
        send_text(&writer, request->prepend_slash ? " /" : " ") == -1 ||
        send_text(&writer, request->path) == -1 || send_text(&writer, " HTTP/1.0\r\n") == -1)
    {
        return -1;
    }
    return send_fields(&writer, message, request->authority, request->is_http_11);
}

int http_write_response(const tcp_writer_t *writer, const http_message_t *message)
{
    const char *line = message->start_line;
    const size_t version_size = sizeof(http_version_10) - 1;
    const char *status = line + version_size;
    const char *reason = status + 1 + HTTP_STATUS_CODE_SIZE;
    const char *line_end = *reason == '\0' ? " \r\n" : "\r\n";
    if (send_text(writer, http_version_10) == -1 || send_text(writer, status) == -1 ||
        send_text(writer, line_end) == -1)
    {
        return -1;
    }
    const bool is_http_11 = strncmp(line, http_version_11, version_size) == 0;
    return send_fields(writer, message, NULL, is_http_11);
}

tcp_copy_result_t http_copy_response_body(int origin_fd, const tcp_writer_t *writer,
                                          const http_message_t *message)
{
    const size_t *body_size = message->has_body_size ? &message->body_size : NULL;
    return tcp_copy_to(origin_fd, writer, message->buffer + message->head_size,
                       message->buffered_body, body_size);
}

void http_relay_response(int origin_fd, int client_fd, const http_message_t *message,
                         int status, bool head_request)
{
    tcp_writer_t writer = {tcp_write_socket, &client_fd};
    if (http_write_response(&writer, message) == -1 || head_request ||
        status == HTTP_NO_CONTENT || status == HTTP_NOT_MODIFIED)
    {
        return;
    }

    http_copy_response_body(origin_fd, &writer, message);
}

void http_send_error(int fd, http_result_t error)
{
    (void)fprintf(stderr, "[proxy] error fd=%d status=%d\n", fd, (int)error);
    const char *reason;
    switch (error)
    {
    case HTTP_REQUEST_TIMEOUT:
        reason = "Request Timeout";
        break;
    case HTTP_EXPECTATION_FAILED:
        reason = "Expectation Failed";
        break;
    case HTTP_HEADERS_TOO_LARGE:
        reason = "Request Header Fields Too Large";
        break;
    case HTTP_NOT_IMPLEMENTED:
        reason = "Not Implemented";
        break;
    case HTTP_BAD_GATEWAY:
        reason = "Bad Gateway";
        break;
    default:
        reason = "Bad Request";
        break;
    }

    char response[HTTP_ERROR_RESPONSE_SIZE];
    int size = snprintf(response, sizeof(response),
                        "HTTP/1.0 %d %s\r\nContent-Length: 0\r\nConnection: close\r\n\r\n",
                        error, reason);
    if (size > 0 && (size_t)size < HTTP_ERROR_RESPONSE_SIZE)
    {
        tcp_send_all(fd, response, (size_t)size);
    }
}
