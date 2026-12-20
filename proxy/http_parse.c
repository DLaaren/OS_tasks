#include "http_parse.h"


ssize_t read_until_head_end(int client_fd, char *buf, size_t buf_cap){
    size_t used = 0;

    while (used < buf_cap - 1) {
        ssize_t n = recv(client_fd, buf + used, buf_cap - used - 1, NO_SOCKET_FLAGS);
        if (n == ERROR) {
            perror("recv");
            return ERROR;
        }
        if (n == 0) {
            break;
        }

        used += (size_t)n;
        buf[used] = '\0';

        char *head_end = strstr(buf, "\r\n\r\n");
        if (head_end != NULL) {
            ssize_t head_len = (head_end - buf) + 4;
            return head_len;
        }
    }

    return (ssize_t)used;
}

int parse_absolute_uri(const char *uri, http_request_t *req){
    int prefix_cmp = strncmp(uri, "http://", 7);
    if (prefix_cmp != 0) {
        return ERROR;
    }

    const char *authority = uri + 7;
    const char *path_start = strchr(authority, '/');

    const char *host_end;
    if (path_start != NULL) {
        host_end = path_start;
    }
    else {
        host_end = authority + strlen(authority);
    }

    char authority_buf[HOST_FIELD_SIZE + VERSION_FIELD_SIZE];
    size_t authority_len = (size_t)(host_end - authority);
    if (authority_len == 0 || authority_len >= sizeof(authority_buf)) {
        return ERROR;
    }

    memcpy(authority_buf, authority, authority_len);
    authority_buf[authority_len] = '\0';

    char *colon = strchr(authority_buf, ':');
    if (colon != NULL) {
        *colon = '\0';
        req->port = atoi(colon + 1);
        if (req->port < MIN_PORT || req->port > MAX_PORT) {
            return ERROR;
        }
    } 
    else {
        req->port = DEFAULT_HTTP_PORT;
    }

    if (strlen(authority_buf) == 0) {
        return ERROR;
    }
    if (strlen(authority_buf) >= sizeof(req->host)) {
        return ERROR;
    }
    strcpy(req->host, authority_buf);

    if (path_start != NULL) {
        if (strlen(path_start) >= sizeof(req->path)) {
            return ERROR;
        }
        strcpy(req->path, path_start);
    } 
    else {
        strcpy(req->path, "/");
    }

    return OK;
}

int parse_request_line(const char *line, http_request_t *req){
    char work[BUF_SIZE];
    if (strlen(line) >= sizeof(work)) {
        return ERROR;
    }
    strcpy(work, line);

    char *method = work;
    char *sp1 = strchr(method, ' ');
    if (sp1 == NULL) {
        return ERROR;
    }
    *sp1 = '\0';

    char *uri = sp1 + 1;
    char *sp2 = strchr(uri, ' ');
    if (sp2 == NULL) {
        return ERROR;
    }
    *sp2 = '\0';

    char *version = sp2 + 1;

    if (strlen(method) == 0 || strlen(method) >= sizeof(req->method)) {
        return ERROR;
    }
    if (strlen(uri) == 0) {
        return ERROR;
    }
    if (strlen(version) == 0 || strlen(version) >= sizeof(req->version)) {
        return ERROR;
    }

    int version_cmp = strncmp(version, "HTTP/", 5);
    if (version_cmp != STR_CMP_EQUAL) {
        return ERROR;
    }

    strcpy(req->method, method);
    strcpy(req->version, version);

    int uri_rc = parse_absolute_uri(uri, req);
    if (uri_rc == ERROR) {
        return ERROR;
    }

    return OK;
}

int read_request_head(int client_fd, http_request_t *req){
    char buf[BUF_SIZE];

    ssize_t head_len = read_until_head_end(client_fd, buf, sizeof(buf));
    if (head_len == ERROR) {
        return ERROR;
    }
    if (head_len == 0) {
        return ERROR;
    }

    fprintf(stderr, "raw head (%zd bytes):\n%s\n---\n", head_len, buf);

    char *line_end = strstr(buf, "\r\n");
    if (line_end == NULL) {
        return ERROR;
    }
    *line_end = '\0';

    int line_rc = parse_request_line(buf, req);
    if (line_rc == ERROR) {
        return ERROR;
    }

    return OK;
}
