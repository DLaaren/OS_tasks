#ifndef NET_H
#define NET_H

#include <stddef.h>

typedef enum {
    READ_OK = 0,
    READ_TIMEOUT,       /* 408 */
    READ_MALFORMED,     /* 400 */
    READ_TOO_LARGE,     /* 431 */
    READ_CLIENT_CLOSED, /* client closed connection */
    READ_ERROR          /* read/write error */
} read_status_t;

int parse_port(const char *s, int *out_port);
void set_socket_timeouts(int fd, int rcv_sec, int snd_sec);
int connect_to_server(const char *host, int port);
int send_all(int fd, const char *buf, size_t len);
read_status_t relay_exact(int src_fd, int dst_fd, size_t bytes);
void relay_to_eof(int src_fd, int dst_fd);

#endif
