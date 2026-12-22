#ifndef NETWORK_H
#define NETWORK_H

#include <stddef.h>

int create_listener(void);
int close_socket(int fd);
int connect_to_server(const char *host, const char *port);
int send_all(int fd, const void *buffer, size_t size);
int set_socket_timeout(int fd);
#endif
