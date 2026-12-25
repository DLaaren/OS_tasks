#ifndef HTTP_H
#define HTTP_H

#include "parser.h"

void send_http_error(
    int client_fd,
    int status,
    const char *reason
);

void forward_get(
    int client_fd,
    const struct destination *destination
);

#endif