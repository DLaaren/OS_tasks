#ifndef PARSER_H
#define PARSER_H

#include <stddef.h>

struct destination {
    char host[256];
    char port[8];
    char path[8192];
};

int parse_port(const char *text);

int parse_destination(
    const char *target,
    size_t target_length,
    struct destination *destination
);

#endif