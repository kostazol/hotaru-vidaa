/* Internal to remote.c. Inspect just the stream socket owned by this attempt.
 * The session thread sizes it once. Only the control thread reads procfs. */
#pragma once
#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>

typedef struct {
    int fd, family;
    unsigned port, before, target, after;
    bool applied;
    ino_t inode;
} StreamSocket;

static unsigned socket_capacity(int fd) {
    int bytes = 0;
    socklen_t len = sizeof bytes;
    return !getsockopt(fd, SOL_SOCKET, SO_RCVBUF, &bytes, &len) && bytes > 0 ? (unsigned)bytes : 0;
}

static StreamSocket stream_socket(int fd, bool stock) {
    const int size = stock ? 100 * 1024 : 4 * 1024 * 1024;
    StreamSocket result = {.fd = fd, .target = (unsigned)size};
    struct sockaddr_storage address;
    socklen_t len = sizeof address;
    int type = 0;
    socklen_t type_len = sizeof type;
    if (fd < 0 || getsockname(fd, (struct sockaddr *)&address, &len) ||
        (address.ss_family != AF_INET && address.ss_family != AF_INET6) ||
        getsockopt(fd, SOL_SOCKET, SO_TYPE, &type, &type_len) || type != SOCK_DGRAM) return result;
    result.before = socket_capacity(fd);
    result.applied = !setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &size, sizeof size);
    result.after = socket_capacity(fd);
    result.family = address.ss_family;
    result.port = result.family == AF_INET ? ntohs(((struct sockaddr_in *)&address)->sin_port)
                                           : ntohs(((struct sockaddr_in6 *)&address)->sin6_port);
    struct stat st;
    if (!fstat(fd, &st) && S_ISSOCK(st.st_mode)) result.inode = st.st_ino;
    return result;
}

static bool socket_number(const char *s, int base, unsigned long long *number) {
    if (!s || !(base == 16 ? isxdigit((unsigned char)*s) : isdigit((unsigned char)*s))) return false;
    char *end;
    errno = 0;
    *number = strtoull(s, &end, base);
    return !errno && !*end;
}

/* /proc/net/udp and udp6 have the same whitespace-delimited data columns.
 * A reused port, an unfamiliar layout, or a truncated row is not a zero. */
static bool socket_row(char *line, const StreamSocket *stream, uint32_t *drops) {
    char *save = NULL;
    unsigned long long value;
    for (unsigned i = 0; i <= 12; ++i) {
        char *field = strtok_r(i ? NULL : line, " \t\r\n", &save);
        if (!field) return false;
        if (i == 1) {
            char *port = strrchr(field, ':');
            if (!port || !socket_number(port + 1, 16, &value) || value != stream->port) return false;
        } else if (i == 9) {
            if (!socket_number(field, 10, &value) || value != stream->inode) return false;
        } else if (i == 12) {
            if (!socket_number(field, 10, &value) || value > UINT32_MAX ||
                strtok_r(NULL, " \t\r\n", &save)) return false;
            *drops = (uint32_t)value;
        }
    }
    return true;
}

static bool socket_current(const StreamSocket *stream) {
    struct stat st;
    return stream->inode && stream->port && !fstat(stream->fd, &st) &&
           S_ISSOCK(st.st_mode) && st.st_ino == stream->inode;
}

static bool socket_drops(const StreamSocket *stream, uint32_t *drops) {
    if (!socket_current(stream)) return false;
    FILE *f = fopen(stream->family == AF_INET ? "/proc/net/udp" : "/proc/net/udp6", "r");
    if (!f) return false;
    char line[512];
    bool found = false;
    for (unsigned i = 0; i < 8192 && fgets(line, sizeof line, f); ++i) {
        if (!strchr(line, '\n')) break;
        if (socket_row(line, stream, drops)) {
            found = true;
            break;
        }
    }
    fclose(f);
    return found && socket_current(stream);
}
