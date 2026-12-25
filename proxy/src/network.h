#ifndef NETWORK_H
#define NETWORK_H

#include <stddef.h>
#include "parser.h"

int set_socket_timeouts(int socket_fd, int seconds);

int connect_to_server(const struct destination *destination);

int send_all(int socket_fd, const char *data, size_t length);

#endif