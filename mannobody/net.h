#ifndef PROXY_NET_H
#define PROXY_NET_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

/* Return the number of bytes read, zero on EOF, or -1 on error. */
ssize_t net_receive(int fd, void *buffer, size_t size);

/* Write every byte unless the socket encounters an error. */
bool net_send_all(int fd, const void *buffer, size_t size);

/* Set the per-operation receive and send timeouts. */
bool net_set_timeouts(int fd);

/* Return a connected socket with I/O timeouts, or -1 on failure. */
int net_connect_server(const char *host, const char *port);

/* Listen on all IPv4 interfaces. Return the listener or -1 on failure. */
int net_listen_on(uint16_t port);

#endif
