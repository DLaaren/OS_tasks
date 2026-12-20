#ifndef PROXY_H
#define PROXY_H

#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <signal.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <pthread.h>

#define LISTEN_BACKLOG      16
#define BUF_SIZE            4096
#define DEFAULT_PORT        80
#define DEFAULT_HTTP_PORT   80
#define EXIT_USAGE_CODE     2
#define MIN_PORT            1
#define MAX_PORT            65535
#define DEFAULT_PROTOCOL    0
#define NO_SOCKET_FLAGS     0
#define ERROR               (-1)
#define OK                  0
#define STR_CMP_EQUAL       0
#define HOST_FIELD_SIZE     256
#define PATH_FIELD_SIZE     2048
#define METHOD_FIELD_SIZE   16
#define VERSION_FIELD_SIZE  16

typedef struct {
    int port;
} config_t;

typedef struct {
    char method[METHOD_FIELD_SIZE];
    char host[HOST_FIELD_SIZE];
    int  port;
    char path[PATH_FIELD_SIZE];
    char version[VERSION_FIELD_SIZE];
} http_request_t;

#endif
