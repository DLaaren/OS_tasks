#pragma once

#include "tcp.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define HTTP_HEAD_LIMIT (32 * 1024)
#define HTTP_FIELD_LIMIT 128
#define HTTP_HOST_SIZE 254
#define HTTP_AUTHORITY_SIZE (HTTP_HOST_SIZE + sizeof(":65535"))
#define HTTP_DEFAULT_PORT 80

typedef enum
{
    HTTP_SWITCHING_PROTOCOLS = 101,
    HTTP_OK = 200,
    HTTP_NO_CONTENT = 204,
    HTTP_NOT_MODIFIED = 304,
    HTTP_BAD_REQUEST = 400,
    HTTP_REQUEST_TIMEOUT = 408,
    HTTP_EXPECTATION_FAILED = 417,
    HTTP_HEADERS_TOO_LARGE = 431,
    HTTP_NOT_IMPLEMENTED = 501,
    HTTP_BAD_GATEWAY = 502
} http_result_t;

typedef struct
{
    const char *name;
    const char *value;
} http_field_t;

typedef struct
{
    char buffer[HTTP_HEAD_LIMIT];
    char *start_line;
    http_field_t fields[HTTP_FIELD_LIMIT];
    size_t field_count;
    size_t head_size;
    size_t buffered_body;
    size_t body_size;
    bool has_body_size;
} http_message_t;

typedef struct
{
    const char *method;
    const char *path;
    char host[HTTP_HOST_SIZE];
    char authority[HTTP_AUTHORITY_SIZE];
    uint16_t port;
    bool prepend_slash;
    bool is_http_11;
} http_request_t;

http_result_t http_read_message(int fd, http_message_t *message);
http_result_t http_parse_request(http_message_t *message, http_request_t *request);
int http_read_response(int fd, http_message_t *message);
int http_send_request(int fd, const http_message_t *message, const http_request_t *request);
int http_write_response(const tcp_writer_t *writer, const http_message_t *message);
tcp_copy_result_t http_copy_response_body(int origin_fd, const tcp_writer_t *writer,
                                          const http_message_t *message);
void http_relay_response(int origin_fd, int client_fd, const http_message_t *message,
                         int status, bool head_request);
void http_send_error(int fd, http_result_t error);
