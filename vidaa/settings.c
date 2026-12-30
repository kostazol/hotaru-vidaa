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
/* HT01 ends after the pairing. HT02..04 append the first 4, 5 or 6
 * quality bytes. HT05 adds the controller options after all six bytes.
 * HT06 is HT05 with automatic smoothing. HT07 adds the stats corner,
 * accepts all smoothing modes and treats all selections as explicit.
 * All extensions end with the same 16-byte diagnostic address. */
enum { RUMBLE_OFF = 1, TOUCH_OFF = 2 };
typedef struct {
    Record base;
    uint8_t extra[6 + 1 + 1 + 16];
} Stored;
_Static_assert(sizeof(Record) == 68 && sizeof(Stored) == 92, "settings layout");
_Static_assert(sizeof(VideoQuality) == 5 && offsetof(VideoQuality, codec) == 4, "quality layout");

static bool decode_record(const Stored *full, size_t size, Profile *p) {
    if (size == sizeof(Record)) return !memcmp(full->base.magic, "HT01", 4);
    size_t width;
    if (!memcmp(full->base.magic, "HT02", 4)) width = 4;
    else if (!memcmp(full->base.magic, "HT03", 4)) width = 5;
    else if (!memcmp(full->base.magic, "HT04", 4)) width = 6;
    else if (!memcmp(full->base.magic, "HT05", 4) || !memcmp(full->base.magic, "HT06", 4)) width = 7;
    else if (!memcmp(full->base.magic, "HT07", 4)) width = 8;
    else return false;
    if (size != sizeof(Record) + width + sizeof p->log_ip) return false;
    VideoQuality quality = {0};
    uint8_t legacy_buffer = width >= 6 ? full->extra[5] : 0;
    if (legacy_buffer > 1) return false;
    uint8_t options = width >= 7 ? full->extra[6] : 0;
    uint8_t corner = width == 8 ? full->extra[7] : STATS_OFF;
    if ((options & ~(RUMBLE_OFF | TOUCH_OFF)) || corner >= STATS_COUNT) return false;
    memcpy(&quality, full->extra, width < sizeof quality ? width : sizeof quality);
    const char *ip = (const char *)full->extra + width;
    if (!quality_valid(quality) || (width == 4 && quality.bitrate >= 7) ||
        (width < 8 && (quality.smoothing == QUALITY_AUTO) != (full->base.magic[3] == '6')) ||
        (width < 6 && quality.smoothing >= 3) || ip[15] || (*ip && !vidaa_private(ip))) return false;
    /* Earlier formats cannot distinguish the former defaults from manual choices. */
    if (width < 8) {
        VideoQuality defaults = quality_default();
        if (!quality.smoothing) quality.smoothing = defaults.smoothing;
        if (quality.codec == STREAM_AVC) quality.codec = defaults.codec;
    }
    p->quality = quality;
    p->legacy_buffer = legacy_buffer;
    p->stats_corner = corner;
    p->rumble_off = options & RUMBLE_OFF;
    p->touch_off = options & TOUCH_OFF;
    memcpy(p->log_ip, ip, sizeof p->log_ip);
    return true;
}

/* A core entry without a LAN address can still be selected for Internet
 * play, but must never replace a readable local pairing with an invalid one. */
static bool storable_pair(const Pair *p) {
    return !p->ip[15] && vidaa_private(p->ip) && memcmp(p->mac, (uint8_t[6]){0}, 6);
}

static bool read_record(int d, Profile *p) {
    int fd = openat(d, RECORD, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return errno == ENOENT;
    Stored full = {0};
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
    if (r.english > 1 || r.paired > 1 ||
        (r.paired && !storable_pair(&r.pair)) ||
        !decode_record(&full, (size_t)s.st_size, p)) {
        errno = EBADMSG;
        return false;
    }
    p->english = r.english;
    p->paired = r.paired;
    if (r.paired) p->pair = r.pair;
    return true;
}

static bool write_record(int d, const Profile *p) {
    if ((p->paired && !storable_pair(&p->pair)) || p->stats_corner >= STATS_COUNT ||
        !quality_valid(p->quality) || p->legacy_buffer > 1 || p->log_ip[15] ||
        (p->log_ip[0] && !vidaa_private(p->log_ip))) {
        errno = EINVAL;
        return false;
    }
    Stored r = {.base = {.magic = "HT07", .english = p->english, .paired = p->paired}};
    if (p->paired) r.base.pair = p->pair;
    memcpy(r.extra, &p->quality, sizeof p->quality);
    r.extra[5] = p->legacy_buffer;
    r.extra[6] = (p->rumble_off ? RUMBLE_OFF : 0) | (p->touch_off ? TOUCH_OFF : 0);
    r.extra[7] = p->stats_corner;
    memcpy(r.extra + 8, p->log_ip, strlen(p->log_ip));
    size_t size = sizeof r;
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
    *p = (Profile){.quality = quality_default()};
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

const char *vidaa_data_dir(void) {
    const char *override = getenv("HOTARU_DATA_DIR");
    if (override && *override) return override;
    if (!active_path) {
        const char *paths[] = {VIDAA_DATA_EXTERNAL, VIDAA_DATA_LOCAL};
        (void)find_existing(paths);
        if (!active_path) {
            int d = open_dir(VIDAA_DATA_EXTERNAL, false);
            if (d >= 0) { close(d); return VIDAA_DATA_EXTERNAL; }
        }
    }
    return active_path ? active_path : VIDAA_DATA_LOCAL;
}

#define ROUTE_RECORD "hotaru.route"

RouteMode vidaa_load_route(void) {
    const char *dir = vidaa_data_dir();
    int d = open_dir(dir, false);
    if (d < 0) return ROUTE_LAN_ONLY;
    int fd = openat(d, ROUTE_RECORD, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    close_preserving_errno(d);
    if (fd < 0) return ROUTE_LAN_ONLY;
    struct stat s;
    uint8_t v = 0;
    bool ok = !fstat(fd, &s) && S_ISREG(s.st_mode) && s.st_uid == geteuid() &&
              (s.st_mode & 0777) == 0600 && s.st_size == 1 && read(fd, &v, 1) == 1 && v <= ROUTE_INTERNET;
    close_preserving_errno(fd);
    return ok ? (RouteMode)v : ROUTE_LAN_ONLY;
}

static bool write_preference(int d, const char *record, const void *bytes, size_t size) {
    char tmp[64];
    snprintf(tmp, sizeof tmp, ".prefs-%ld-%u", (long)getpid(), vidaa_time());
    int fd = openat(d, tmp, O_WRONLY | O_CLOEXEC | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
    if (fd < 0) { close_preserving_errno(d); return false; }
    bool ok = write(fd, bytes, size) == (ssize_t)size && !fsync(fd);
    if (ok) ok = !close(fd); else close_preserving_errno(fd);
    if (ok) ok = !renameat(d, tmp, d, record);
    if (!ok) unlinkat(d, tmp, 0); else (void)fsync(d);
    close_preserving_errno(d);
    return ok;
}

bool vidaa_save_route(RouteMode mode) {
    if (mode < ROUTE_LAN_ONLY || mode > ROUTE_INTERNET) return false;
    int d = private_dir(vidaa_data_dir(), true);
    if (d < 0) return false;
    uint8_t v = (uint8_t)mode;
    return write_preference(d, ROUTE_RECORD, &v, 1);
}

/* TV-only labels. Store no addresses, registration material or credentials.
 * Keep the v1 layout. Player aliases follow the account across hardware. */
#define NAMES_RECORD "hotaru.names.v1"
typedef struct {
    uint8_t mac[6], account[8], console;
    char alias[NAME_BYTES];
} LocalName;

/* Only characters present in the TV font and keyboard, up to 24 glyphs. */
static bool valid_name(const char *s) {
    if (!memchr(s, 0, NAME_BYTES)) return false;
    const unsigned char *p = (const unsigned char *)s;
    for (unsigned n = 0; *p; ++n) {
        if (n == NAME_CHARS) return false;
        if (*p >= 32 && *p <= 126) { ++p; continue; }
        if (!((*p == 0xd0 && (p[1] == 0x81 || (p[1] >= 0x90 && p[1] <= 0xbf))) ||
              (*p == 0xd1 && ((p[1] >= 0x80 && p[1] <= 0x8f) || p[1] == 0x91)))) return false;
        p += 2;
    }
    return true;
}

static int read_names(int d, LocalName names[2*VIDAA_MAX_CONSOLES]) {
    int fd = openat(d, NAMES_RECORD, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return errno == ENOENT ? 0 : -1;
    struct stat s;
    bool ok = !fstat(fd, &s) && S_ISREG(s.st_mode) && s.st_uid == geteuid() &&
        (s.st_mode & 0777) == 0600 && s.st_size >= 0 &&
        (size_t)s.st_size <= 2*VIDAA_MAX_CONSOLES*sizeof *names && !(s.st_size % sizeof *names) &&
        read(fd, names, s.st_size) == s.st_size;
    close(fd);
    if (!ok) return -1;
    int count = s.st_size/sizeof *names;
    for (int i = 0; i < count; ++i)
        if (names[i].console > 1 || !valid_name(names[i].alias)) return -1;
    return count;
}

static bool matches_name(const LocalName *n, const Pair *p, bool console) {
    return n->console == console && (console ? !memcmp(n->mac, p->mac, sizeof n->mac) :
           !memcmp(n->account, p->account, sizeof n->account));
}

void vidaa_load_names(SavedConsoleInfo *entries, size_t count) {
    int d = private_dir(vidaa_data_dir(), false);
    if (d < 0) return;
    LocalName names[2*VIDAA_MAX_CONSOLES];
    int n = read_names(d, names);
    close(d);
    if (n < 0) return;
    for (size_t i = 0; i < count; ++i) {
        SavedConsoleInfo *e = &entries[i];
        e->console_alias[0] = e->user_alias[0] = 0;
        for (int j = 0; j < n; ++j) {
            bool console = names[j].console;
            if (matches_name(&names[j], &e->pair, console))
                strcpy(console ? e->console_alias : e->user_alias, names[j].alias);
        }
    }
}

bool vidaa_save_name(const Pair *pair, bool console, const char *alias) {
    if (!pair || !alias || strlen(alias) >= NAME_BYTES) return false;
    LocalName entry = {.console = console};
    if (console) memcpy(entry.mac, pair->mac, sizeof entry.mac);
    else memcpy(entry.account, pair->account, sizeof entry.account);
    strcpy(entry.alias, alias);
    if (!valid_name(entry.alias)) return false;
    int d = private_dir(vidaa_data_dir(), *alias != 0);
    if (d < 0) return !*alias && errno == ENOENT;
    LocalName names[2*VIDAA_MAX_CONSOLES];
    int count = read_names(d, names);
    if (count < 0) { close(d); return false; }
    /* For conflicting legacy names the last record wins on read. Collapse
     * those records only when this account is explicitly renamed or cleared. */
    int kept = 0;
    for (int i = 0; i < count; ++i)
        if (!matches_name(&names[i], pair, console)) names[kept++] = names[i];
    if (*alias) {
        if (kept == 2*VIDAA_MAX_CONSOLES) { close(d); return false; }
        names[kept++] = entry;
    } else if (kept == count) { close(d); return true; }
    count = kept;
    if (!count) {
        bool ok = !unlinkat(d, NAMES_RECORD, 0);
        if (ok) (void)fsync(d);
        close(d);
        return ok;
    }
    return write_preference(d, NAMES_RECORD, names, count*sizeof *names);
}

/* A bounded, non-identifying breadcrumb for loss of the LAN connection.
 * The owner has to have opted in to diagnostics before the caller writes it. */
static int checkpoint_file(bool create) {
    const char *path = getenv("HOTARU_DATA_DIR");
    if (!path) path = active_path;
    if (!path) return -1;
    int dir = private_dir(path, false);
    if (dir < 0) return -1;
    int mode = O_RDWR | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW;
    int fd = openat(dir, "diagnostic.v1", mode | (create ? O_CREAT : 0), 0600);
    close(dir);
    if (fd < 0) return -1;
    struct stat s;
    if (fstat(fd, &s) || !S_ISREG(s.st_mode) || s.st_uid != geteuid() ||
        s.st_nlink != 1 || (s.st_mode & 0777) != 0600 || s.st_size > 1) {
        close(fd);
        return -1;
    }
    return fd;
}

void vidaa_diag_mark(DiagnosticCheckpoint event) {
    if ((unsigned)event > CHECKPOINT_EXIT) return;
    int fd = checkpoint_file(true);
    if (fd < 0) return;
    uint8_t byte = (uint8_t)event;
    if (pwrite(fd, &byte, 1, 0) != 1) {
        close(fd);
        return;
    }
    close(fd);
}

DiagnosticCheckpoint vidaa_diag_take(void) {
    int fd = checkpoint_file(false);
    uint8_t byte = 0;
    if (fd < 0) return CHECKPOINT_NONE;
    if (pread(fd, &byte, 1, 0) != 1 || byte > CHECKPOINT_EXIT) byte = 0;
    uint8_t zero = 0;
    if (pwrite(fd, &zero, 1, 0) != 1) byte = 0;
    close(fd);
    return (DiagnosticCheckpoint)byte;
}
