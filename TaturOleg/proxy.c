#define _POSIX_C_SOURCE 200809L
#include "http.h"
#include "target.h"

#include <arpa/inet.h>
#include <errno.h>
#include <limits.h>
#include <netdb.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#define BAD_REQUEST "400 Bad Request"
#define REQUEST_TIMEOUT "408 Request Timeout"
#define BAD_GATEWAY "502 Bad Gateway"
#define SERVICE_UNAVAILABLE "503 Service Unavailable"

enum { DEFAULT_LISTEN_PORT = 80, SOCKET_TIMEOUT = 30, MAX_ACTIVE_THREADS = 500 };

enum {
    HTTP_FINAL_STATUS_MIN = 200,
    HTTP_NO_CONTENT = 204,
    HTTP_RESET_CONTENT = 205,
    HTTP_NOT_MODIFIED = 304
};

static char proxy_via[HOST_NAME_MAX + sizeof(":65535")];
static unsigned int active_threads;
static pthread_mutex_t workers_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t workers_done = PTHREAD_COND_INITIALIZER;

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

static const char *parse_request(Head *head, Target *target) {
    const char *uri;
    const char *version;
    if (!parse_request_line(head, &uri, &version))
        return BAD_REQUEST;
    if (strcmp(version, "HTTP/1.0") != 0 && strcmp(version, "HTTP/1.1") != 0)
        return "505 HTTP Version Not Supported";
    if (strcmp(head->method, "CONNECT") == 0 || header_value(head, "Upgrade") != NULL ||
        header_value(head, "Transfer-Encoding") != NULL)
        return "501 Not Implemented";
    if (header_value(head, "Expect") != NULL)
        return "417 Expectation Failed";
    if (!parse_target(target, head, uri))
        return BAD_REQUEST;
    bool seen_host = false;
    for (size_t i = 0; i < head->count; ++i) {
        const Field *field = &head->fields[i];
        if (strcasecmp(field->name, "Host") == 0) {
            if (seen_host)
                return BAD_REQUEST;
            seen_host = true;
        }
        if (strcasecmp(field->name, "Via") == 0 && list_contains(field->value, proxy_via))
            return "508 Loop Detected";
    }
    return NULL;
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
    if (status < HTTP_FINAL_STATUS_MIN) {
        send_error(client, BAD_GATEWAY);
        return;
    }

    //HTTP/1.1 -> HTTP/1.0
    response.buffer[7] = '0';
    if (response.buffer[12] == '\0') {
        response.buffer[12] = ' ';
        response.buffer[13] = '\0';
    }
    bool has_body = !head_request && status != HTTP_NO_CONTENT &&
                    status != HTTP_RESET_CONTENT && status != HTTP_NOT_MODIFIED;
    if (status == HTTP_RESET_CONTENT) {
        response.has_length = true;
        response.length = 0;
    }
    if (send_head(client, response.buffer, &response, NULL, proxy_via, status != HTTP_NO_CONTENT) != 0)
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
            send_error(client, REQUEST_TIMEOUT);
        else
            send_error(client, BAD_REQUEST);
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
        send_error(client, BAD_GATEWAY);
        return;
    }

    if (send_head(upstream, line, &request, target.authority, proxy_via, true) != 0) {
        send_error(client, BAD_GATEWAY);
    } else {
        enum relay_result body = relay_body(input, upstream, true, request.length);
        if (body == RELAY_OK)
            relay_response(upstream, client, strcmp(request.method, "HEAD") == 0);
        else if (body == RELAY_WRITE_ERROR)
            send_error(client, BAD_GATEWAY);
        else if (errno == EAGAIN || errno == EWOULDBLOCK)
            send_error(client, REQUEST_TIMEOUT);
        else
            send_error(client, BAD_REQUEST);
    }
    close(upstream);
}

static void release_worker_slot(void) {
    pthread_mutex_lock(&workers_lock);
    if (--active_threads == 0)
        pthread_cond_signal(&workers_done);
    pthread_mutex_unlock(&workers_lock);
}

static void *worker(void *argument) {
    int client = *(int *)argument;
    free(argument);
    if (set_timeouts(client) == 0) {
        Input input = {.fd = client};
        serve_request(&input);
    }
    close(client);
    release_worker_slot();
    return NULL;
}

static int open_listener(const struct sockaddr_in *address) {
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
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

static int open_signal_fd(void) {
    sigset_t signals;
    sigemptyset(&signals);
    sigaddset(&signals, SIGINT);
    sigaddset(&signals, SIGTERM);
    int error = pthread_sigmask(SIG_BLOCK, &signals, NULL);
    if (error != 0) {
        fprintf(stderr, "pthread_sigmask: %s\n", strerror(error));
        return -1;
    }

    int fd = signalfd(-1, &signals, SFD_CLOEXEC);
    if (fd < 0)
        perror("signalfd");
    return fd;
}

int main(int argc, char **argv) {
    unsigned int port = argc > 1 ? parse_port(argv[1]) : DEFAULT_LISTEN_PORT;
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
    int signal_fd = open_signal_fd();
    if (signal_fd < 0) {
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
    
    int status = EXIT_FAILURE;
    struct pollfd events[] = {
        {.fd = signal_fd, .events = POLLIN},
        {.fd = listener, .events = POLLIN}
    };
    for (;;) {
        if (poll(events, 2, -1) < 0) {
            if (errno == EINTR)
                continue;
            perror("poll");
            break;
        }
        if (events[0].revents & POLLIN) {
            status = EXIT_SUCCESS;
            break;
        }
        if ((events[0].revents | events[1].revents) & (POLLERR | POLLHUP | POLLNVAL)) {
            fprintf(stderr, "Error waiting for a connection or shutdown signal\n");
            break;
        }
        if (!(events[1].revents & POLLIN))
            continue;

        int client = accept(listener, NULL, NULL);
        if (client < 0) {
            int accept_error = errno;
            if (accept_error == EINTR || accept_error == ECONNABORTED ||
                accept_error == EAGAIN || accept_error == EWOULDBLOCK)
                continue;
            perror("accept");
            if (accept_error == EMFILE || accept_error == ENFILE) {
                //wait for a descriptor to become available, or for a shutdown signal
                poll(events, 1, 1000);
                continue;
            }
            break;
        }
        pthread_mutex_lock(&workers_lock);
        bool have_slot = active_threads < MAX_ACTIVE_THREADS;
        if (have_slot)
            ++active_threads;
        pthread_mutex_unlock(&workers_lock);
        if (!have_slot) {
            send_error(client, SERVICE_UNAVAILABLE);
            close(client);
            continue;
        }
        int *argument = malloc(sizeof(*argument));
        if (argument == NULL) {
            close(client);
            release_worker_slot();
            continue;
        }
        *argument = client;
        pthread_t thread;
        error = pthread_create(&thread, &attributes, worker, argument);
        if (error != 0) {
            fprintf(stderr, "pthread_create: %s\n", strerror(error));
            close(client);
            free(argument);
            release_worker_slot();
        }
    }

    close(listener);
    close(signal_fd);
    pthread_attr_destroy(&attributes);

    pthread_mutex_lock(&workers_lock);
    while (active_threads != 0)
        pthread_cond_wait(&workers_done, &workers_lock);
    pthread_mutex_unlock(&workers_lock);
    return status;
}
