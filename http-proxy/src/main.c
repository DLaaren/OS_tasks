#include "http.h"
#include "proxy.h"
#include "tcp.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char *argv[])
{
    uint16_t port = HTTP_DEFAULT_PORT;
    if (argc > 2 || (argc == 2 && !tcp_parse_port(argv[1], strlen(argv[1]), &port)))
    {
        (void)fprintf(stderr, "Usage: %s [port]\n", argv[0]);
        return EXIT_FAILURE;
    }

    return proxy_run(port);
}
