#ifndef SERVER_H
#define SERVER_H

#include "proxy.h"

void parse_args(int argc, char **argv, config_t *cfg);
int make_listen_socket(int port);
int accept_one_connection(int listen_fd);
void *client_thread(void *arg);

#endif
