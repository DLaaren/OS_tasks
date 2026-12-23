#include "http.h"

#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>

//read data from the socket after we’ve used the previous data
static ssize_t refill(Input *input) {
    ssize_t received;
    do {
        received = recv(input->fd, input->buffer, sizeof(input->buffer), 0);
    } while (received < 0 && errno == EINTR);
    
    if (received > 0) {
        input->received = (size_t)received;
        input->next = 0;
    }
    return received;
}

//read one line from the header until '\r\n', replace '\r' with null char
static enum head_result read_line(Input *input, char *line, size_t capacity,
                                  size_t *length) {
    *length = 0;
    if (capacity < 2)
        return HEAD_LARGE;
    for (;;) {
        if (input->next == input->received) {
            ssize_t received = refill(input);
            if (received < 0)
                return HEAD_IO;
            if (received == 0)
                return *length == 0 ? HEAD_EOF : HEAD_BAD;
        }

        const char *start = input->buffer + input->next;
        size_t size = input->received - input->next;
        const char *newline = memchr(start, '\n', size);
        if (newline != NULL)
            size = (size_t)(newline - start) + 1;

        if (size > capacity - *length)
            return HEAD_LARGE;
        memcpy(line + *length, start, size);
        input->next += size;
        *length += size;

        if (newline == NULL)
            continue;
        if (*length < 2 || line[*length - 2] != '\r')
            return HEAD_BAD;

        for (size_t i = 0; i < *length - 2; ++i) {
            unsigned char c = (unsigned char)line[i];
            if ((c < 32 && c != '\t') || c == 127)
                return HEAD_BAD;
        }
        line[*length - 2] = '\0';
        return HEAD_OK;
    }
}

//checks whether text is a nonempty HTTP token
bool http_token(const char *text) {
    if (*text == '\0')
        return false;
    for (; *text != '\0'; ++text) {
        if (!isalnum((unsigned char)*text) && strchr("!#$%&'*+-.^_`|~", *text) == NULL)
            return false;
    }
    return true;
}

//splits the request line in place and leaves all three parts in head->buffer
bool parse_request_line(Head *head, const char **uri, const char **version) {
    char *uri_start = strchr(head->buffer, ' ');
    if (uri_start == NULL)
        return false;
    *uri_start++ = '\0';
    char *version_start = strchr(uri_start, ' ');
    if (version_start == NULL || !http_token(head->buffer))
        return false;
    *version_start++ = '\0';
    head->method = head->buffer;
    *uri = uri_start;
    *version = version_start;
    return true;
}

//returns the response status code, or zero for an invalid status line
int response_status(const char *line) {
    if (strlen(line) < 12 ||
        (strncmp(line, "HTTP/1.0 ", 9) != 0 && strncmp(line, "HTTP/1.1 ", 9) != 0) ||
        line[9] < '1' || line[9] > '5' ||
        !isdigit((unsigned char)line[10]) || !isdigit((unsigned char)line[11]) ||
        (line[12] != '\0' && line[12] != ' '))
        return 0;
    return (line[9] - '0') * 100 + (line[10] - '0') * 10 + (line[11] - '0');
}

//checks the validity of the Content-length field value
static bool parse_length(const char *text, uint64_t *length) {
    if (*text == '\0')
        return false;
    uint64_t value = 0;
    for (; *text != '\0'; ++text) {
        if (*text < '0' || *text > '9')
            return false;
        unsigned int digit = (unsigned int)(*text - '0');
        if (value > (UINT64_MAX - digit) / 10)
            return false;
        value = value * 10 + digit;
    }
    *length = value;
    return true;
}

//reads the start line and header fields up to the empty line,
//trims spaces and tabs around field values and leaves body bytes unread
enum head_result read_head(Input *input, Head *head) {
    head->method = NULL;
    head->count = 0;
    head->has_length = false;
    head->length = 0;
    size_t used;
    enum head_result result = read_line(input, head->buffer, HEAD_LIMIT, &used);
    if (result != HEAD_OK)
        return result;
    if (head->buffer[0] == '\0')
        return HEAD_BAD;

    for (;;) {
        char *line = head->buffer + used;
        size_t length;
        result = read_line(input, line, HEAD_LIMIT - used, &length);
        if (result != HEAD_OK)
            return result == HEAD_EOF ? HEAD_BAD : result;
        if (line[0] == '\0')
            return HEAD_OK;
        if (head->count == FIELD_LIMIT)
            return HEAD_LARGE;
        used += length;

        char *colon = strchr(line, ':');
        if (colon == NULL)
            return HEAD_BAD;
        *colon = '\0';
        if (!http_token(line))
            return HEAD_BAD;

        char *value = colon + 1;
        value += strspn(value, " \t");
        char *end = value + strlen(value);
        while (end > value && (end[-1] == ' ' || end[-1] == '\t'))
            *--end = '\0';

        if (strcasecmp(line, "Content-Length") == 0) {
            if (head->has_length || !parse_length(value, &head->length))
                return HEAD_BAD;
            head->has_length = true;
        }
        head->fields[head->count++] = (Field){line, value};
    }
}

//returns the value of the field of an already read header
const char *header_value(const Head *head, const char *name) {
    for (size_t i = 0; i < head->count; ++i) {
        if (strcasecmp(head->fields[i].name, name) == 0)
            return head->fields[i].value;
    }
    return NULL;
}

//check whether the field has such value in comma-separated list
bool list_contains(const char *list, const char *value) {
    size_t length = strlen(value);
    while (*list != '\0') {
        list += strspn(list, " \t");
        size_t width = strcspn(list, ",");
        size_t end = width;
        while (end != 0 && (list[end - 1] == ' ' || list[end - 1] == '\t'))
            --end;
        if (length == end && strncasecmp(list, value, length) == 0)
            return true;
        list += width;
        if (*list == ',')
            ++list;
    }
    return false;
}

static bool skip_field(const Head *head, const char *name, bool replace_host) {
    const char *skip[] = {"Connection", "Proxy-Connection", "Keep-Alive", "TE",
                          "Trailer", "Transfer-Encoding", "Upgrade",
                          "Proxy-Authorization", "Proxy-Authenticate", "Content-Length"};
    for (size_t i = 0; i < sizeof(skip) / sizeof(skip[0]); ++i) {
        if (strcasecmp(name, skip[i]) == 0)
            return true;
    }
    if (replace_host && strcasecmp(name, "Host") == 0)
        return true;
    for (size_t i = 0; i < head->count; ++i) {
        const Field *option = &head->fields[i];
        if ((strcasecmp(option->name, "Connection") == 0 ||
             strcasecmp(option->name, "Proxy-Connection") == 0) &&
            list_contains(option->value, name))
            return true;
    }
    return false;
}

//sends exactly size bytes, retrying partial writes and interruptions
int send_all(int fd, const void *data, size_t size) {
    const char *buffer = data;
    while (size != 0) {
        ssize_t sent = send(fd, buffer, size, MSG_NOSIGNAL);
        if (sent < 0 && errno == EINTR)
            continue;
        if (sent <= 0)
            return -1;
        size -= (size_t)sent;
        buffer += sent;
    }
    return 0;
}

void send_error(int fd, const char *status) {
    char response[192];
    int length = snprintf(response, sizeof(response),
                          "HTTP/1.0 %s\r\nContent-Length: 0\r\nConnection: close\r\n\r\n",
                          status);
    if (length > 0 && (size_t)length < sizeof(response))
        send_all(fd, response, (size_t)length);
}

//builds and sends the outgoing start line and header fields,
//filters fields and sets Host, Content-Length, Via, and Connection as needed
int send_head(int fd, const char *line, const Head *head, const char *host,
              const char *via, bool send_length) {
    char buffer[HEAD_LIMIT + 1024];
    int written = snprintf(buffer, sizeof(buffer), "%s\r\n", line);
    if (written < 0 || (size_t)written >= sizeof(buffer))
        return -1;
    size_t used = (size_t)written;

    if (host != NULL) {
        written = snprintf(buffer + used, sizeof(buffer) - used, "Host: %s\r\n", host);
        if (written < 0 || (size_t)written >= sizeof(buffer) - used)
            return -1;
        used += (size_t)written;
    }   
    for (size_t i = 0; i < head->count; ++i) {
        const Field *field = &head->fields[i];
        if (skip_field(head, field->name, host != NULL))
            continue;
        written = snprintf(buffer + used, sizeof(buffer) - used, "%s: %s\r\n",
                           field->name, field->value);
        if (written < 0 || (size_t)written >= sizeof(buffer) - used)
            return -1;
        used += (size_t)written;
    }
    if (send_length && head->has_length) {
        written = snprintf(buffer + used, sizeof(buffer) - used,
                           "Content-Length: %lu" "\r\n", head->length);
        if (written < 0 || (size_t)written >= sizeof(buffer) - used)
            return -1;
        used += (size_t)written;
    }
    written = snprintf(buffer + used, sizeof(buffer) - used,
                       "Via: %s\r\nConnection: close\r\n\r\n", via);
    if (written < 0 || (size_t)written >= sizeof(buffer) - used)
        return -1;
    return send_all(fd, buffer, used + (size_t)written);
}

//forwards a request or response body, consuming buffered bytes first,
//сopies exactly length bytes when limited, otherwise reads until EOF
enum relay_result relay_body(Input *source, int destination, bool limited, uint64_t length) {
    while (!limited || length != 0) {
        if (source->next == source->received) {
            ssize_t received = refill(source);
            if (received < 0)
                return RELAY_READ_ERROR;
            if (received == 0) {
                errno = EPROTO;
                return limited ? RELAY_READ_ERROR : RELAY_OK;
            }
        }
        size_t size = source->received - source->next;
        if (limited && length < size)
            size = (size_t)length;
        if (send_all(destination, source->buffer + source->next, size) != 0)
            return RELAY_WRITE_ERROR;
        source->next += size;
        if (limited)
            length -= size;
    }
    return RELAY_OK;
}
