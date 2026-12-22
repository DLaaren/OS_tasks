#ifndef HTTP_REQUEST_H
#define HTTP_REQUEST_H

#include <stddef.h>

#define MAX_HOST_SIZE 256
#define MAX_PORT_SIZE 8
#define MAX_REQUEST_SIZE 16384

typedef struct {
    char host[MAX_HOST_SIZE];
    char port[MAX_PORT_SIZE];
    char data[MAX_REQUEST_SIZE];
    size_t length;
    char body[MAX_REQUEST_SIZE];
    size_t body_length;
    size_t body_received;
} http_request_t;

int receive_request(int client_fd, http_request_t *request);

#endif
