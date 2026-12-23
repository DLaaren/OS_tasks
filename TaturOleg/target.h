#ifndef PROXY_TARGET_H
#define PROXY_TARGET_H

#include <stdbool.h>
#include <stdint.h>

#include "http.h"

enum {
    TARGET_HOST_CAPACITY = 256,
    TARGET_PORT_CAPACITY = sizeof("65535"),
    TARGET_AUTHORITY_CAPACITY = TARGET_HOST_CAPACITY + sizeof("[]:65535") - 1
};

typedef struct {
    char authority[TARGET_AUTHORITY_CAPACITY];
    char host[TARGET_HOST_CAPACITY];
    char port[TARGET_PORT_CAPACITY];
    const char *path;
    bool prefix_slash;
} Target;

uint16_t parse_port(const char *text);
bool parse_target(Target *target, const Head *head, const char *uri);

#endif
