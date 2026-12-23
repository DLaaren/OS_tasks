#ifndef PROXY_HTTP_H
#define PROXY_HTTP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { HEAD_LIMIT = 32 * 1024, FIELD_LIMIT = 128, IO_SIZE = 8192 };

//data obtained from the socket
typedef struct {
    int fd;
    char buffer[IO_SIZE];
    size_t received;
    size_t next;
} Input;

//field and value from the request/response headers
typedef struct {
    const char *name;
    const char *value;
} Field;

//request/response header
typedef struct {
    char buffer[HEAD_LIMIT];
    const char *method;
    Field fields[FIELD_LIMIT];
    size_t count;
    bool has_length;
    uint64_t length;
} Head;

enum head_result { HEAD_OK, HEAD_EOF, HEAD_BAD, HEAD_LARGE, HEAD_IO };
enum relay_result { RELAY_OK, RELAY_READ_ERROR, RELAY_WRITE_ERROR };

enum head_result read_head(Input *input, Head *head);
bool parse_request_line(Head *head, const char **uri, const char **version);
int response_status(const char *line);
const char *header_value(const Head *head, const char *name);
bool list_contains(const char *list, const char *value);
bool http_token(const char *text);
int send_all(int fd, const void *data, size_t size);
void send_error(int fd, const char *status);
int send_head(int fd, const char *line, const Head *head, const char *host,
              const char *via, bool send_length);
enum relay_result relay_body(Input *source, int destination, bool limited, uint64_t length);

#endif
