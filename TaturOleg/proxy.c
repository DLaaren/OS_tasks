#define _POSIX_C_SOURCE 200809L
#include "http.h"
#include "target.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <netdb.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

enum { SOCKET_TIMEOUT = 30 };

static char proxy_via[HOST_NAME_MAX + sizeof(":65535")];

static int set_timeouts(int fd) {
    const struct timeval timeout = {.tv_sec = SOCKET_TIMEOUT};
    if (setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) < 0)
        return -1;
    return setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
}

//Opening a socket with one of the addresses returned by getaddrinfo for the host
static int connect_origin(const Target *target) {
    struct addrinfo hints = {.ai_family = AF_UNSPEC, .ai_socktype = SOCK_STREAM,
                             .ai_flags = AI_NUMERICSERV};
    struct addrinfo *addresses;
    if (getaddrinfo(target->host, target->port, &hints, &addresses) != 0)
        return -1;

    int fd = -1;
    for (const struct addrinfo *address = addresses; address; address = address->ai_next) {
        fd = socket(address->ai_family, address->ai_socktype, address->ai_protocol);
        if (fd < 0)
            continue;
        if (set_timeouts(fd) == 0 && connect(fd, address->ai_addr, address->ai_addrlen) == 0)
            break;
        close(fd);
        fd = -1;
    }
    freeaddrinfo(addresses);
    return fd;
}

static void send_error(int fd, const char *status) {
    char response[192];
    int length = snprintf(response, sizeof(response),
                          "HTTP/1.0 %s\r\nContent-Length: 0\r\nConnection: close\r\n\r\n",
                          status);
    if (length > 0 && (size_t)length < sizeof(response))
        send_all(fd, response, (size_t)length);
}

// GET http://example.com/ HTTP/1.0 -> GET\0http://example.com/\0HTTP/1.0, buffer points to GET, method = buffer 
//version to HTTP/1.0, uri to http://...
static const char *parse_request(Head *head, Target *target) {
    char *uri = strchr(head->buffer, ' ');
    if (uri == NULL)
        return "400 Bad Request";
    *uri++ = '\0';
    char *version = strchr(uri, ' ');
    if (version == NULL || !http_token(head->buffer))
        return "400 Bad Request";
    *version++ = '\0';
    head->method = head->buffer;
    if (strcmp(version, "HTTP/1.0") != 0 && strcmp(version, "HTTP/1.1") != 0)
        return "505 HTTP Version Not Supported";
    if (strcmp(head->method, "CONNECT") == 0 || header_value(head, "Upgrade") != NULL ||
        header_value(head, "Transfer-Encoding") != NULL)
        return "501 Not Implemented";
    if (header_value(head, "Expect") != NULL)
        return "417 Expectation Failed";
    if (!parse_target(target, head, uri))
        return "400 Bad Request";
    bool seen_host = false;
    for (size_t i = 0; i < head->count; ++i) {
        const Field *field = &head->fields[i];
        if (strcasecmp(field->name, "Host") == 0) {
            if (seen_host)
                return "400 Bad Request";
            seen_host = true;
        }
        if (strcasecmp(field->name, "Via") == 0 && list_contains(field->value, proxy_via))
            return "508 Loop Detected";
    }
    return NULL;
}

//validate response and return response code if correct
static int response_status(const char *line) {
    if (strlen(line) < 12 ||
        (strncmp(line, "HTTP/1.0 ", 9) != 0 && strncmp(line, "HTTP/1.1 ", 9) != 0) ||
        line[9] < '1' || line[9] > '5' ||
        !isdigit((unsigned char)line[10]) || !isdigit((unsigned char)line[11]) ||
        (line[12] != '\0' && line[12] != ' '))
        return 0;
    return (line[9] - '0') * 100 + (line[10] - '0') * 10 + (line[11] - '0');
}

//read the server response header; if it’s HTTP/1.1, we change it to 1.0; 
//we determine whether we need to send the response body, and then we send it.
static void relay_response(int upstream, int client, bool head_request) {
    Input input = {.fd = upstream};
    Head response;
    int status = 0;
    if (read_head(&input, &response) == HEAD_OK &&
        header_value(&response, "Transfer-Encoding") == NULL)
        status = response_status(response.buffer);
    if (status < 200) { //server shouldn't send 1xx HTTP 1.0 status codes to the client.
        send_error(client, "502 Bad Gateway");
        return;
    }

    //HTTP/1.1 -> HTTP/1.0
    response.buffer[7] = '0';
    if (response.buffer[12] == '\0') {
        response.buffer[12] = ' ';
        response.buffer[13] = '\0';
    }
    bool has_body = !head_request && status != 204 && status != 205 && status != 304;
    if (status == 205) {
        response.has_length = true;
        response.length = 0;
    }
    if (send_head(client, response.buffer, &response, NULL, proxy_via, status != 204) != 0)
        return;
    if (has_body)
        relay_body(&input, client, response.has_length, response.length);
}

//read the client’s request, determine the type and path of the request, 
//and send the request with headers and body, if necessary
static void serve_request(Input *input) {
    int client = input->fd;
    Head request;
    const enum head_result result = read_head(input, &request);
    if (result == HEAD_EOF)
        return;
    if (result != HEAD_OK) {
        if (result == HEAD_LARGE)
            send_error(client, "431 Request Header Fields Too Large");
        else if (result == HEAD_IO && (errno == EAGAIN || errno == EWOULDBLOCK))
            send_error(client, "408 Request Timeout");
        else
            send_error(client, "400 Bad Request");
        return;
    }

    Target target;
    const char *error = parse_request(&request, &target);
    if (error != NULL) {
        send_error(client, error);
        return;
    }

    char line[HEAD_LIMIT];
    snprintf(line, sizeof(line), "%s %s%s HTTP/1.0", request.method,
             target.prefix_slash ? "/" : "", target.path);
    int upstream = connect_origin(&target);
    if (upstream < 0) {
        send_error(client, "502 Bad Gateway");
        return;
    }

    if (send_head(upstream, line, &request, target.authority, proxy_via, true) != 0) {
        send_error(client, "502 Bad Gateway");
    } else {
        enum relay_result body = relay_body(input, upstream, true, request.length);
        if (body == RELAY_OK)
            relay_response(upstream, client, strcmp(request.method, "HEAD") == 0);
        else if (body == RELAY_WRITE_ERROR)
            send_error(client, "502 Bad Gateway");
        else if (errno == EAGAIN || errno == EWOULDBLOCK)
            send_error(client, "408 Request Timeout");
        else
            send_error(client, "400 Bad Request");
    }
    close(upstream);
}

static void *worker(void *argument) {
    int client = *(int *)argument;
    free(argument);
    if (set_timeouts(client) == 0) {
        Input input = {.fd = client};
        serve_request(&input);
    }
    close(client);
    return NULL;
}

static int open_listener(const struct sockaddr_in *address) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return -1;
    if (bind(fd, (const struct sockaddr *)address, sizeof(*address)) == 0 &&
        listen(fd, SOMAXCONN) == 0)
        return fd;
    int error = errno;
    close(fd);
    errno = error;
    return -1;
}

int main(int argc, char **argv) {
    unsigned int port = argc > 1 ? parse_port(argv[1]) : DEFAULT_PORT;
    const char *bind_ip = argc > 2 ? argv[2] : "127.0.0.1";
    struct sockaddr_in address = {.sin_family = AF_INET, .sin_port = htons(port)};
    if (argc > 3 || port == 0 || inet_pton(AF_INET, bind_ip, &address.sin_addr) != 1) {
        fprintf(stderr, "Usage: %s [port [listen_ipv4]]\n", argv[0]);
        return EXIT_FAILURE;
    }

    int listener = open_listener(&address);
    if (listener < 0) {
        perror("listen socket");
        return EXIT_FAILURE;
    }
    pthread_attr_t attributes;
    int error = pthread_attr_init(&attributes);
    if (error != 0) {
        fprintf(stderr, "pthread_attr_init: %s\n", strerror(error));
        close(listener);
        return EXIT_FAILURE;
    }
    error = pthread_attr_setdetachstate(&attributes, PTHREAD_CREATE_DETACHED);
    if (error != 0) {
        fprintf(stderr, "pthread_attr_setdetachstate: %s\n", strerror(error));
        pthread_attr_destroy(&attributes);
        close(listener);
        return EXIT_FAILURE;
    }

    char hostname[HOST_NAME_MAX + 1];
    const char *name = gethostname(hostname, sizeof(hostname)) == 0 && hostname[0] != '\0'
                       ? hostname : "nsu-proxy";
    snprintf(proxy_via, sizeof(proxy_via), "%s:%u", name, port);
    printf("HTTP proxy listening on %s:%u\n", bind_ip, port);
    fflush(stdout);
    
    for (;;) {
        int client = accept(listener, NULL, NULL);
        if (client < 0) {
            if (errno == EINTR || errno == ECONNABORTED)
                continue;
            perror("accept");
            break;
        }
        int *argument = malloc(sizeof(*argument));
        if (argument == NULL) {
            close(client);
            continue;
        }
        *argument = client;
        pthread_t thread;
        error = pthread_create(&thread, &attributes, worker, argument);
        if (error != 0) {
            fprintf(stderr, "pthread_create: %s\n", strerror(error));
            close(client);
            free(argument);
        }
    }

    pthread_attr_destroy(&attributes);
    close(listener);
    return EXIT_FAILURE;
}
