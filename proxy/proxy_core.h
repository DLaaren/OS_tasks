#ifndef PROXY_CORE_H
#define PROXY_CORE_H

#include "proxy.h"

void handle_client(int client_fd);
int connect_to_upstream(const char *host, int port);
int build_upstream_request(const http_request_t *req, char *buf, size_t cap);
int forward_to_upstream(int client_fd, const http_request_t *req);
int relay_response(int upstream_fd, int client_fd);
int send_all(int client_fd, const char *data, size_t len);
int send_status_body(int client_fd, const char *status_line, const char *body);
int send_400(int client_fd);
int send_502(int client_fd);

#endif 
