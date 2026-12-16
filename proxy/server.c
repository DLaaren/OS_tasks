#include "server.h"
#include "proxy_core.h"


void parse_args(int argc, char **argv, config_t *cfg){
    cfg->port = DEFAULT_PORT;

    for (int i = 1; i < argc; i++) {
        int cmp_result = strcmp(argv[i], "--port");

        if (cmp_result == 0 && i + 1 < argc) {
            const char *port_str = argv[i + 1];
            cfg->port = atoi(port_str);
            i++;
        } 
        else {
            fprintf(stderr, "usage: %s [--port N]\n", argv[0]);
            exit(EXIT_USAGE_CODE);
        }
    }

    if (cfg->port < MIN_PORT || cfg->port > MAX_PORT) {
        fprintf(stderr, "invalid port: %d\n", cfg->port);
        exit(EXIT_USAGE_CODE);
    }
}

int make_listen_socket(int port){
    int fd = socket(AF_INET, SOCK_STREAM, DEFAULT_PROTOCOL);
    if (fd == ERROR) {
        perror("socket");
        return ERROR;
    }

    int yes = 1;
    int sockopt_rc = setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    if (sockopt_rc == ERROR) {
        perror("setsockopt");
        close(fd);
        return ERROR;
    }

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons((uint16_t)port);

    int bind_rc = bind(fd, (struct sockaddr *)&addr, sizeof(addr));
    if (bind_rc == ERROR) {
        perror("bind");
        close(fd);
        return ERROR;
    }

    int listen_rc = listen(fd, LISTEN_BACKLOG);
    if (listen_rc == ERROR) {
        perror("listen");
        close(fd);
        return ERROR;
    }

    return fd;
}

int accept_one_connection(int listen_fd){
    struct sockaddr_in peer;
    socklen_t peer_len = sizeof(peer);

    int client_fd = accept(listen_fd, (struct sockaddr *)&peer, &peer_len);
    if (client_fd == ERROR) {
        perror("accept");
        return ERROR;
    }

    char ip[INET_ADDRSTRLEN];
    inet_ntop(AF_INET, &peer.sin_addr, ip, sizeof(ip));
    fprintf(stderr, "connection from %s:%u\n",ip, (unsigned)ntohs(peer.sin_port));

    return client_fd;
}

void *client_thread(void *arg){
    int client_fd = (int)(intptr_t)arg;

    fprintf(stderr, "thread start fd=%d\n", client_fd);

    handle_client(client_fd);

    fprintf(stderr, "thread end fd=%d\n", client_fd);
    return NULL;
}


int main(int argc, char **argv){
    config_t cfg;
    parse_args(argc, argv, &cfg);

    signal(SIGPIPE, SIG_IGN);

    int listen_fd = make_listen_socket(cfg.port);
    if (listen_fd == ERROR) {
        return EXIT_FAILURE;
    }

    fprintf(stderr, "listening on port %d\n", cfg.port);

    while (1) {
        int client_fd = accept_one_connection(listen_fd);
        if (client_fd == ERROR) {
            fprintf(stderr, "accept failed\n");
            continue;
        }

        pthread_t tid;
        int create_rc = pthread_create(&tid, NULL, client_thread, (void *)(intptr_t)client_fd);
        if (create_rc != 0) {
            fprintf(stderr, "pthread_create: %s\n", strerror(create_rc));
            close(client_fd);
            continue;
        }

        int detach_rc = pthread_detach(tid);
        if (detach_rc != 0) {
            fprintf(stderr, "pthread_detach: %s\n", strerror(detach_rc));
            exit(EXIT_FAILURE);
        }
    }

    close(listen_fd);
    return EXIT_SUCCESS;
}
