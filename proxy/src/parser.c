#include "parser.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

int parse_port(const char *text)
{
    char *end = NULL;

    errno = 0;
    long port = strtol(text, &end, 10);

    if (errno != 0 || end == text || *end != '\0'
        || port < 1 || port > 65535) {
        return -1;
    }

    return (int)port;
}

int parse_destination(
    const char *target,
    size_t target_length,
    struct destination *destination
)
{
    const char prefix[] = "http://";
    size_t prefix_length = sizeof(prefix) - 1;

    if (target_length <= prefix_length
        || memcmp(target, prefix, prefix_length) != 0) {
        return -1;
    }

    const char *authority = target + prefix_length;
    const char *end = target + target_length;
    const char *authority_end = authority;

    while (authority_end < end
           && *authority_end != '/'
           && *authority_end != '?'
           && *authority_end != '#') {
        ++authority_end;
    }

    const char *colon = NULL;

    for (const char *p = authority; p < authority_end; ++p) {
        unsigned char character = (unsigned char)*p;

        if (character <= 32 || character >= 127
            || *p == '@' || *p == '[' || *p == ']'
            || *p == '\\') {
            return -1;
        }

        if (*p == ':') {
            if (colon != NULL) {
                return -1;
            }

            colon = p;
        }
    }

    const char *host_end = colon != NULL ? colon : authority_end;
    size_t host_length = (size_t)(host_end - authority);

    if (host_length == 0
        || host_length >= sizeof(destination->host)) {
        return -1;
    }

    memcpy(destination->host, authority, host_length);
    destination->host[host_length] = '\0';

    strcpy(destination->port, "80");

    if (colon != NULL) {
        size_t port_length = (size_t)(authority_end - colon - 1);

        if (port_length == 0
            || port_length >= sizeof(destination->port)) {
            return -1;
        }

        for (const char *p = colon + 1; p < authority_end; ++p) {
            if (*p < '0' || *p > '9') {
                return -1;
            }
        }

        memcpy(destination->port, colon + 1, port_length);
        destination->port[port_length] = '\0';

        if (parse_port(destination->port) == -1) {
            return -1;
        }
    }

    for (const char *p = authority_end; p < end; ++p) {
        if (*p == '#') {
            return -1;
        }
    }

    size_t remaining = (size_t)(end - authority_end);
    size_t prepend_slash =
        remaining == 0 || *authority_end == '?' ? 1 : 0;

    if (remaining + prepend_slash >= sizeof(destination->path)) {
        return -1;
    }

    if (prepend_slash != 0) {
        destination->path[0] = '/';
    }

    memcpy(destination->path + prepend_slash,
           authority_end, remaining);
    destination->path[remaining + prepend_slash] = '\0';

    return 0;
}