#include "cache_file.h"

#include "tcp.h"

#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#define CACHE_DIRECTORY ".http-proxy-cache"
#define CACHE_READ_SIZE 8192

int cache_file_open_directory(void)
{
    if (mkdir(CACHE_DIRECTORY, S_IRWXU) == -1 && errno != EEXIST)
    {
        return -1;
    }
    return open(CACHE_DIRECTORY, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
}

int cache_file_open(int directory_fd)
{
    return openat(directory_fd, ".", O_RDWR | O_TMPFILE | O_EXCL | O_CLOEXEC, S_IRUSR | S_IWUSR);
}

int cache_file_write(int file_fd, const void *buffer, size_t size, off_t *written)
{
    const char *data = buffer;
    while (size > 0)
    {
        ssize_t count = write(file_fd, data, size);
        if (count == -1 && errno == EINTR)
        {
            continue;
        }
        if (count <= 0)
        {
            return -1;
        }
        *written += count;
        data += count;
        size -= (size_t)count;
    }
    return 0;
}

int cache_file_send(int file_fd, int client_fd, off_t *offset, off_t limit)
{
    char buffer[CACHE_READ_SIZE];
    while (*offset < limit)
    {
        off_t pending = limit - *offset;
        size_t size = pending < (off_t)sizeof(buffer) ? (size_t)pending : sizeof(buffer);
        ssize_t received;
        do
        {
            received = pread(file_fd, buffer, size, *offset);
        } while (received == -1 && errno == EINTR);
        if (received <= 0 || tcp_send_all(client_fd, buffer, (size_t)received) == -1)
        {
            return -1;
        }
        *offset += received;
    }
    return 0;
}
