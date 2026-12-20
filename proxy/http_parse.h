#ifndef HTTP_PARSE_H
#define HTTP_PARSE_H

#include "proxy.h"

ssize_t read_until_head_end(int client_fd, char *buf, size_t buf_cap);
int read_request_head(int client_fd, http_request_t *req);
int parse_request_line(const char *line, http_request_t *req);
int parse_absolute_uri(const char *uri, http_request_t *req);

#endif
