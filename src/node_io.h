#ifndef CP_NODE_IO_H
#define CP_NODE_IO_H

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

/* Short, single-line sysfs values. Keep fgets semantics for short reads,
 * multiline fixtures and EOF, without creating a buffered stream per poll. */
static inline int cp_read_node_line(const char *path, char *buf, size_t size) {
    if (!path || !*path || !buf || size < 2) return -1;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    size_t used = 0;
    while (used < size - 1) {
        ssize_t n = read(fd, buf + used, size - 1 - used);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            if (n < 0) used = 0;
            break;
        }
        char *end = memchr(buf + used, '\n', (size_t)n);
        if (end) {
            used = (size_t)(end - buf) + 1;
            break;
        }
        used += (size_t)n;
    }
    close(fd);
    buf[used] = '\0';
    return used ? 0 : -1;
}

#endif
