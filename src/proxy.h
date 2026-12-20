#ifndef PROXY_H
#define PROXY_H

#define DEFAULT_PROXY_PORT  80
#define LISTEN_BACKLOG      128
#define RELAY_BUF_SIZE      16384

int create_listen_socket(int port);
void *client_thread(void *arg);

#endif /* PROXY_H */
