#ifndef HTTP_H
#define HTTP_H

#include "config.h"
#include "net.h"

#include <stdbool.h>
#include <stddef.h>

typedef struct {
    char method[16];
    char host[256];
    int  port;
    bool is_ipv6;
    char path[MAX_URL_SIZE];
} http_request_t;

typedef struct {
    size_t content_length;
    bool   has_expect;
} parsed_headers_t;

read_status_t read_headers(int fd, char *buf, size_t cap,
                           size_t *header_end_out, size_t *total_read_out);
int parse_request(const char *buf, size_t header_end,
                  http_request_t *out, size_t *first_hdr_off);
int parse_headers(const char *hdrs, const char *hdrs_end,
                  parsed_headers_t *out);
int send_forward_headers(int server_fd, const char *raw_hdrs,
                         size_t raw_hdrs_len, const http_request_t *req);
void send_error(int client_fd, int status_code, const char *message);

#endif
