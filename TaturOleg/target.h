#ifndef PROXY_TARGET_H
#define PROXY_TARGET_H

#include <stdbool.h>
#include <stdint.h>

#include "http.h"

enum { DEFAULT_PORT = 80 };

typedef struct {
    char authority[320];
    char host[256];
    char port[6];
    const char *path;
    bool prefix_slash;
} Target;

uint16_t parse_port(const char *text);
bool parse_target(Target *target, const Head *head, const char *uri);

#endif
