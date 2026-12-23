#define _POSIX_C_SOURCE 200809L
#include "target.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

enum { DEFAULT_HTTP_PORT = 80 };

uint16_t parse_port(const char *text) {
    size_t digits = strspn(text, "0123456789");
    if (digits == 0 || digits >= TARGET_PORT_CAPACITY || text[digits] != '\0')
        return 0;
    unsigned long value = strtoul(text, NULL, 10);
    return value <= UINT16_MAX ? (uint16_t)value : 0;
}

static bool parse_authority(Target *target) {
    const char *start = target->authority;
    bool ipv6 = start[0] == '[';
    const char *end;
    if (ipv6) {
        ++start;
        end = strchr(start, ']');
        if (end == NULL)
            return false;
    } else {
        end = start + strcspn(start, ":");
    }

    size_t length = (size_t)(end - start);
    if (length == 0 || length >= sizeof(target->host))
        return false;
    memcpy(target->host, start, length);
    target->host[length] = '\0';

    const char *suffix = end;
    if (ipv6) {
        struct in6_addr address;
        if (inet_pton(AF_INET6, target->host, &address) != 1)
            return false;
        ++suffix;
    } else {
        for (size_t i = 0; i < length; ++i) {
            unsigned char c = (unsigned char)start[i];
            if (!isalnum(c) && c != '.' && c != '-' && c != '_')
                return false;
        }
    }

    uint16_t port = DEFAULT_HTTP_PORT;
    if (*suffix == ':')
        port = parse_port(suffix + 1);
    else if (*suffix != '\0')
        return false;
    if (port == 0)
        return false;

    snprintf(target->port, sizeof(target->port), "%u", (unsigned int)port);
    return true;
}

bool parse_target(Target *target, const Head *head, const char *uri) {
    if (*uri == '\0' || strchr(uri, '#') != NULL)
        return false;
    for (const unsigned char *p = (const unsigned char *)uri; *p != '\0'; ++p) {
        if (*p <= ' ' || *p >= 127)
            return false;
    }

    const char *authority;
    size_t length;
    target->prefix_slash = false;
    if (strncasecmp(uri, "http://", 7) == 0) {
        authority = uri + 7;
        length = strcspn(authority, "/?");
        target->path = authority + length;
        if (*target->path == '\0')
            target->path = "/";
        else if (*target->path == '?')
            target->prefix_slash = true;
    } else {
        if (*uri != '/')
            return false;
        authority = header_value(head, "Host");
        if (authority == NULL)
            return false;
        length = strlen(authority);
        target->path = uri;
    }

    if (length == 0 || length >= sizeof(target->authority))
        return false;
    memcpy(target->authority, authority, length);
    target->authority[length] = '\0';
    return parse_authority(target);
}
