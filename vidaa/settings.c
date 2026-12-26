/* vidaa/settings.c - one versioned, fixed-length record in an operator-provided private directory. */
#define _POSIX_C_SOURCE 200809L
#include "hotaru.h"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

uint32_t vidaa_time(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)ts.tv_sec * 1000u + ts.tv_nsec / 1000000;
}

bool vidaa_private(const char *ip) {
    struct in_addr addr;
    if (inet_pton(AF_INET, ip, &addr) != 1) return false;
    uint32_t a = ntohl(addr.s_addr);
    return (a >> 24) == 10 || (a >> 20) == 0xac1 || (a >> 16) == 0xc0a8;
}

bool vidaa_account(const char *decimal, uint8_t account[8]) {
    if (!*decimal || strspn(decimal, "0123456789") != strlen(decimal)) return false;
    errno = 0;
    uint64_t id = strtoull(decimal, NULL, 10);
    if (errno || !id) return false;
    for (unsigned i = 0; i < 8; ++i) account[i] = (uint8_t)(id >> (8 * i));
    return true;
}

static int private_dir(void) {
    const char *path = getenv("HOTARU_DATA_DIR");
    if (!path || path[0] != '/') return -1;
    int d = open(path, O_RDONLY | O_CLOEXEC | O_DIRECTORY | O_NOFOLLOW);
    struct stat s;
    if (d >= 0 && (!fstat(d, &s) && s.st_uid == geteuid() && (s.st_mode & 0777) == 0700)) return d;
    if (d >= 0) close(d);
    return -1;
}

#define RECORD "hotaru.v1"
_Static_assert(sizeof(Pair) == 62, "persistent record uses byte arrays only");
typedef struct {
    char magic[4];
    uint8_t english, paired;
    Pair pair;
} Record;

bool vidaa_load(Profile *p) {
    *p = (Profile){0};
    int d = private_dir();
    if (d < 0) return false;
    int fd = openat(d, RECORD, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    int err = errno;
    close(d);
    if (fd < 0) return err == ENOENT;
    Record r;
    struct stat s;
    bool ok = !fstat(fd, &s) && S_ISREG(s.st_mode) && s.st_uid == geteuid() && (s.st_mode & 0777) == 0600 &&
              s.st_size == sizeof(r) && read(fd, &r, sizeof r) == sizeof r && !memcmp(r.magic, "HT01", 4) &&
              r.english <= 1 && r.paired <= 1 && (!r.paired || (!r.pair.ip[15] && vidaa_private(r.pair.ip) &&
              memcmp(r.pair.mac, (uint8_t[6]){0}, 6)));
    close(fd);
    if (ok) {
        p->english = r.english;
        p->paired = r.paired;
        if (r.paired) p->pair = r.pair;
    }
    return ok;
}

bool vidaa_save(const Profile *p) {
    int d = private_dir();
    if (d < 0) return false;
    Record r = {.magic = "HT01", .english = p->english, .paired = p->paired};
    if (p->paired) r.pair = p->pair;
    char tmp[64];
    snprintf(tmp, sizeof tmp, ".hotaru-%ld-%u", (long)getpid(), vidaa_time());
    int fd = openat(d, tmp, O_WRONLY | O_CLOEXEC | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
    bool ok = fd >= 0;
    if (ok) {
        ok = write(fd, &r, sizeof r) == sizeof r && fsync(fd) == 0;
        if (close(fd) != 0) ok = false;
        if (ok) ok = renameat(d, tmp, d, RECORD) == 0;
        if (!ok) unlinkat(d, tmp, 0);
        else (void)fsync(d);
    }
    close(d);
    return ok;
}
