/* vidaa/settings.c - one private, versioned record shared by successive launches. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "hotaru.h"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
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

#ifndef VIDAA_PACKAGE
#define VIDAA_PACKAGE "tv.kraster.hotaru"
#endif
#ifndef VIDAA_DATA_EXTERNAL
#define VIDAA_DATA_EXTERNAL "/APPS/" VIDAA_PACKAGE "-data"
#define VIDAA_DATA_LOCAL "/APPS/pkgs/" VIDAA_PACKAGE "/data"
#endif

/* Accessed on the UI thread only. Once a record exists, a transient failure
 * must not redirect a later update (especially Forget) to an empty directory. */
static const char *active_path;
static int storage_error;

int vidaa_storage_error(void) {
    return storage_error;
}

static void close_preserving_errno(int d) {
    int saved = errno;
    close(d);
    errno = saved;
}

/* Walk from the root without following links. Only create the final directory,
 * never a missing mount point, package directory or operator-supplied parent. */
static int open_dir(const char *path, bool create) {
    char copy[PATH_MAX];
    if (*path != '/') { errno = EINVAL; return -1; }
    if (strlen(path) >= sizeof copy) { errno = ENAMETOOLONG; return -1; }
    strcpy(copy, path);
    char *rest, *part = strtok_r(copy, "/", &rest);
    if (!part) { errno = EINVAL; return -1; }
    const int flags = O_CLOEXEC | O_DIRECTORY | O_NOFOLLOW;
    int d = open("/", O_PATH | flags);
    while (d >= 0 && part) {
        char *next = strtok_r(NULL, "/", &rest);
        if (!strcmp(part, ".") || !strcmp(part, "..")) {
            close(d);
            errno = EINVAL;
            return -1;
        }
        int child = openat(d, part, flags | (next ? O_PATH : O_RDONLY));
        if (child < 0 && errno == ENOENT && !next && create &&
            (!mkdirat(d, part, 0700) || errno == EEXIST))
            child = openat(d, part, flags | O_RDONLY);
        close_preserving_errno(d);
        d = child;
        part = next;
    }
    return d;
}

static int private_dir(const char *path, bool create) {
    int d = open_dir(path, create);
    if (d < 0) return -1;
    struct stat s;
    if (!fstat(d, &s)) {
        if (s.st_uid == geteuid() && (s.st_mode & 0777) == 0700) return d;
        errno = EACCES;
    }
    close_preserving_errno(d);
    return -1;
}

#define RECORD "hotaru.v1"
_Static_assert(sizeof(Pair) == 62, "persistent record uses byte arrays only");
typedef struct {
    char magic[4];
    uint8_t english, paired;
    Pair pair;
} Record;
typedef struct {
    Record base;
    uint8_t resolution, fps, bitrate, smoothing;
    char log_ip[16];
} Record2;
typedef struct {
    Record base;
    VideoQuality quality;
    char log_ip[16];
} Record3;
_Static_assert(sizeof(Record) == 68 && sizeof(Record2) == 88, "legacy settings record sizes");
_Static_assert(sizeof(Record3) == 89 && offsetof(VideoQuality, codec) == 4, "HT03 layout");

/* HT02 placed the IP immediately after smoothing. Decode the old record
 * explicitly so the first digit of the IP can never be taken as a codec. */
static bool decode_record(Record3 *full, size_t size) {
    if (size == sizeof(Record)) return !memcmp(full->base.magic, "HT01", 4);
    if (size == sizeof(Record2)) {
        Record2 old;
        memcpy(&old, full, sizeof old);
        if (memcmp(old.base.magic, "HT02", 4) || old.bitrate >= 7) return false;
        full->quality = (VideoQuality){old.resolution, old.fps, old.bitrate, old.smoothing, STREAM_AVC};
        memcpy(full->log_ip, old.log_ip, sizeof old.log_ip);
    } else if (size != sizeof *full || memcmp(full->base.magic, "HT03", 4)) return false;
    return quality_valid(full->quality) && !full->log_ip[15] &&
           (!full->log_ip[0] || vidaa_private(full->log_ip));
}

static bool read_record(int d, Profile *p) {
    int fd = openat(d, RECORD, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return errno == ENOENT;
    Record3 full = {0};
    struct stat s;
    bool ok = !fstat(fd, &s);
    if (ok && (!S_ISREG(s.st_mode) || s.st_uid != geteuid() ||
               (s.st_mode & 0777) != 0600 || s.st_nlink != 1)) {
        errno = EACCES;
        ok = false;
    }
    if (ok && (s.st_size < (off_t)sizeof(Record) || s.st_size > (off_t)sizeof full)) {
        errno = EBADMSG;
        ok = false;
    }
    if (ok) {
        ssize_t n = read(fd, &full, (size_t)s.st_size);
        ok = n == s.st_size;
        if (!ok && n >= 0) errno = EIO;
    }
    close_preserving_errno(fd);
    if (!ok) return false;
    Record r = full.base;
    if (!decode_record(&full, (size_t)s.st_size) || r.english > 1 || r.paired > 1 ||
        (r.paired && (r.pair.ip[15] || !vidaa_private(r.pair.ip) ||
                      !memcmp(r.pair.mac, (uint8_t[6]){0}, 6)))) {
        errno = EBADMSG;
        return false;
    }
    p->english = r.english;
    p->paired = r.paired;
    if (r.paired) p->pair = r.pair;
    p->quality = full.quality;
    memcpy(p->log_ip, full.log_ip, sizeof p->log_ip);
    return true;
}

static bool write_record(int d, const Profile *p) {
    if (!quality_valid(p->quality) || p->log_ip[15] || (p->log_ip[0] && !vidaa_private(p->log_ip))) {
        errno = EINVAL;
        return false;
    }
    Record3 r = {.base = {.magic = "HT01", .english = p->english, .paired = p->paired}, .quality = p->quality};
    if (p->paired) r.base.pair = p->pair;
    memcpy(r.log_ip, p->log_ip, sizeof r.log_ip);
    bool extended = p->quality.resolution || p->quality.fps || p->quality.bitrate ||
                    p->quality.smoothing || p->quality.codec || p->log_ip[0];
    size_t size = extended ? sizeof r : sizeof r.base;
    if (extended) memcpy(r.base.magic, "HT03", 4);
    char tmp[64];
    snprintf(tmp, sizeof tmp, ".hotaru-%ld-%u", (long)getpid(), vidaa_time());
    int fd = openat(d, tmp, O_WRONLY | O_CLOEXEC | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
    if (fd < 0) return false;
    ssize_t n = write(fd, &r, size);
    if (n >= 0 && (size_t)n != size) errno = EIO;
    bool ok = n >= 0 && (size_t)n == size && !fsync(fd);
    if (ok) ok = !close(fd);
    else close_preserving_errno(fd);
    if (ok) ok = !renameat(d, tmp, d, RECORD);
    if (!ok) {
        int saved = errno;
        unlinkat(d, tmp, 0);
        errno = saved;
    } else {
        (void)fsync(d);
    }
    return ok;
}

/* Check for the filename before deciding whether a directory can be used.
 * A changed mode on an existing save must not cause a second save elsewhere.
 * Even an unpaired HT01 record is authoritative after an update. */
static bool find_existing(const char *paths[2]) {
    const char *found = NULL;
    int error = 0;
    for (int i = 0; i < 2; ++i) {
        int d = open_dir(paths[i], false);
        if (d < 0) {
            if (errno != ENOENT && errno != ENOTDIR && errno != ELOOP) error = errno;
            continue;
        }
        struct stat s;
        int rc = fstatat(d, RECORD, &s, AT_SYMLINK_NOFOLLOW);
        close_preserving_errno(d);
        if (rc < 0) {
            if (errno != ENOENT) error = errno;
        } else {
            if (found) { errno = EEXIST; return false; }
            found = paths[i];
        }
    }
    if (!found && error) { errno = error; return false; }
    active_path = found;
    return true;
}

static bool access_record(Profile *load, const Profile *save) {
    const char *paths[] = {VIDAA_DATA_EXTERNAL, VIDAA_DATA_LOCAL};
    const char *override = getenv("HOTARU_DATA_DIR");
    if (override) {
        paths[0] = override;
        paths[1] = NULL;
    } else if (!active_path && !find_existing(paths)) return false;
    if (!override && active_path) {
        paths[0] = active_path;
        paths[1] = NULL;
    }
    int error = 0;
    for (int i = 0; i < 2 && paths[i]; ++i) {
        int d = private_dir(paths[i], override || !active_path);
        if (d >= 0) {
            bool ok = load ? read_record(d, load) : write_record(d, save);
            close_preserving_errno(d);
            if (ok) {
                if (save && !override) active_path = paths[i];
                return true;
            }
            if (load || active_path) return false;
        }
        if (!error || error == ENOENT) error = errno;
    }
    errno = error;
    return false;
}

bool vidaa_load(Profile *p) {
    *p = (Profile){0};
    active_path = NULL;
    bool ok = access_record(p, NULL);
    storage_error = ok ? 0 : errno;
    return ok;
}

bool vidaa_save(const Profile *p) {
    bool ok = access_record(NULL, p);
    storage_error = ok ? 0 : errno;
    return ok;
}
