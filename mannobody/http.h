#ifndef PROXY_HTTP_H
#define PROXY_HTTP_H

/* Forward one HTTP exchange. The caller retains ownership of the client socket. */
void http_handle_client(int client);

#endif
