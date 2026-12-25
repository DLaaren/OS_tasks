#ifndef HTTP_H
#define HTTP_H

#include <stdbool.h>
#include <stddef.h>

#define HTTP_DEFAULT_PORT      "80"
#define HTTP_SCHEME_PREFIX     "http://"
#define HTTP_HEADER_END        "\r\n\r\n"
#define HTTP_LINE_END          "\r\n"

#define HTTP_MAX_METHOD_LEN    16
#define HTTP_MAX_HOST_LEN      256
#define HTTP_MAX_PORT_LEN      16
#define HTTP_MAX_PATH_LEN      4096
#define HTTP_REQUEST_BUF_SIZE  16384

#define HTTP_MIN_PORT          1
#define HTTP_MAX_PORT          65535

#define HTTP_PARSE_OK          0
#define HTTP_PARSE_ERROR       (-1)
#define HTTP_PARSE_UNSUPPORTED (-2)

#define HTTP_STATUS_BAD_REQUEST     400
#define HTTP_STATUS_NOT_IMPLEMENTED 501
#define HTTP_STATUS_BAD_GATEWAY     502

struct http_request {
    char method[HTTP_MAX_METHOD_LEN];
    char host[HTTP_MAX_HOST_LEN];
    char port[HTTP_MAX_PORT_LEN];
    char path[HTTP_MAX_PATH_LEN];
    bool has_content_length;
    size_t content_length;
};

int http_parse_request(const char *raw, size_t header_len, struct http_request *req);
int http_build_request(const struct http_request *req,
                       const char *raw,
                       size_t header_len,
                       char *out,
                       size_t out_size,
                       size_t *out_len);
void http_send_error(int client_fd, int status_code);

#endif /* HTTP_H */
