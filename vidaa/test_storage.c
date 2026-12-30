/* Exercise independent launches without ever using the TV's real directories. */
#define _GNU_SOURCE
static char external[160], local[160];
#define VIDAA_DATA_EXTERNAL external
#define VIDAA_DATA_LOCAL local
#include "settings.c"
#include <assert.h>
#include <sys/resource.h>
#include <sys/wait.h>

static const Profile fixture = {
    .english = true, .paired = true, .stats_corner = STATS_BOTTOM_RIGHT,
    .pair = {.ip = "10.1.2.3", .mac = {1,2,3,4,5,6}, .registration = {17}, .key = {42}, .account = {9}}
};

static void launch(bool paired, const Profile *change) {
    pid_t pid = fork();
    assert(pid >= 0);
    if (!pid) {
        Profile current;
        assert(vidaa_load(&current) && !vidaa_storage_error());
        assert(current.paired == paired);
        Pair empty = {0};
        assert(!memcmp(&current.pair, paired ? &fixture.pair : &empty, sizeof empty));
        if (paired) {
            assert(current.english && current.stats_corner == STATS_BOTTOM_RIGHT);
            assert(current.quality.codec == STREAM_AVC && quality_delay(current.quality) == 60);
        } else assert(current.stats_corner == STATS_OFF);
        if (change) assert(vidaa_save(change) && !vidaa_storage_error());
        _exit(0);
    }
    int status;
    assert(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && !WEXITSTATUS(status));
}

static void check_file(const char *path, bool paired) {
    int d = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
    struct stat s;
    assert(d >= 0 && !fstat(d, &s) && s.st_uid == geteuid() && (s.st_mode & 0777) == 0700);
    int fd = openat(d, RECORD, O_RDONLY | O_NOFOLLOW);
    assert(fd >= 0 && !fstat(fd, &s) && (s.st_mode & 0777) == 0600 && s.st_uid == geteuid());
    Record r;
    assert(s.st_size == 92 && read(fd, &r, sizeof r) == sizeof r);
    assert(!memcmp(r.magic, "HT07", 4) && r.paired == paired && r.english);
    Pair zero = {0};
    assert(!memcmp(&r.pair, paired ? &fixture.pair : &zero, sizeof zero));
    assert(!close(fd) && !close(d));
}

static void remove_profile(const char *path) {
    int d = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
    assert(d >= 0 && !unlinkat(d, RECORD, 0) && !close(d) && !rmdir(path));
}

static void put_bytes(int d, const unsigned char *data, size_t size) {
    int fd = openat(d, RECORD, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0600);
    assert(fd >= 0 && write(fd, data, size) == (ssize_t)size && !close(fd));
}

static void check_bytes(int d, const unsigned char *data, size_t size) {
    unsigned char saved[93];
    int fd = openat(d, RECORD, O_RDONLY | O_NOFOLLOW);
    assert(fd >= 0 && read(fd, saved, sizeof saved) == (ssize_t)size && !close(fd));
    assert(!memcmp(saved, data, size));
}

static void check_short_write(const Profile *p) {
    pid_t pid = fork();
    assert(pid >= 0);
    if (!pid) {
        /* Permit only the old 68-byte prefix of the temporary HT07 file. */
        struct rlimit limit = {68, 68};
        assert(!setrlimit(RLIMIT_FSIZE, &limit));
        assert(!vidaa_save(p) && vidaa_storage_error() == EIO);
        _exit(0);
    }
    int status;
    assert(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && !WEXITSTATUS(status));
}

static void check_saved(int d, const Profile *p) {
    unsigned char expected[92] = "HT07\1\1";
    memcpy(expected + 6, &fixture.pair, 62);
    memcpy(expected + 68, &p->quality, 5);
    expected[73] = p->legacy_buffer;
    expected[74] = p->rumble_off | (p->touch_off << 1);
    expected[75] = p->stats_corner;
    memcpy(expected + 76, p->log_ip, strlen(p->log_ip));
    assert(vidaa_save(p));
    check_bytes(d, expected, sizeof expected);
    Profile next;
    assert(vidaa_load(&next) && next.english && next.paired && !memcmp(&next.pair, &fixture.pair, 62));
    assert(!memcmp(&next.quality, &p->quality, 5) && !strcmp(next.log_ip, p->log_ip));
    assert(next.legacy_buffer == p->legacy_buffer);
    assert(next.stats_corner == p->stats_corner && next.touch_off == p->touch_off &&
           next.rumble_off == p->rumble_off);
}

static void formats(const char *path) {
    /* Literal wire offsets ensure that changes to C structs cannot move old fields. */
    assert(!mkdir(path, 0700));
    int d = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
    assert(d >= 0);
    unsigned char data[93] = "HT01\1\1";
    memcpy(data + 6, &fixture.pair, 62);
    Profile p;
    assert(vidaa_load(&p) && !p.paired && p.stats_corner == STATS_OFF && p.quality.smoothing == QUALITY_AUTO &&
           p.quality.codec == STREAM_HEVC);
    assert(quality_height(p.quality) == 720 && quality_fps(p.quality) == 60 && quality_mbps(p.quality) == 10);
    assert(faccessat(d, RECORD, F_OK, 0) < 0 && errno == ENOENT);
    put_bytes(d, data, 68);
    assert(vidaa_load(&p) && p.english && p.paired && !memcmp(&p.pair, &fixture.pair, 62));
    p.pair.ip[0] = 0;
    assert(!vidaa_save(&p) && vidaa_storage_error() == EINVAL);
    check_bytes(d, data, 68);
    assert(vidaa_load(&p) && !memcmp(&p.pair, &fixture.pair, 62));
    assert(!p.touch_off && !p.rumble_off);
    assert(!p.log_ip[0] && p.quality.codec == STREAM_HEVC && quality_mbps(p.quality) == 10);
    assert(p.quality.smoothing == QUALITY_AUTO && p.stats_corner == STATS_OFF);
    check_short_write(&p);
    check_bytes(d, data, 68);
    check_saved(d, &p);
    const unsigned rates[] = {10,15,20,2,4,6,8,12,25,30,40,50};
    const char address[16] = "192.168.123.123";
    memcpy(data, "HT02", 4);
    data[68] = 1;
    data[69] = 1;
    data[71] = 2;
    memcpy(data + 72, address, sizeof address);
    for (unsigned i = 0; i < 7; ++i) {
        data[70] = i;
        put_bytes(d, data, 88);
        assert(vidaa_load(&p) && p.english && p.paired && !memcmp(&p.pair, &fixture.pair, 62));
        assert(quality_height(p.quality) == 1080 && quality_fps(p.quality) == 30);
        assert(quality_delay(p.quality) == 0 && quality_mbps(p.quality) == rates[i]);
        assert(p.quality.codec == STREAM_HEVC && !strcmp(p.log_ip, address));
        assert(!p.touch_off && !p.rumble_off);
        check_saved(d, &p);
    }
    data[70] = 7; /* An index added in HT03 must not validate a corrupt HT02. */
    put_bytes(d, data, 88);
    assert(!vidaa_load(&p) && !p.paired && vidaa_storage_error() == EBADMSG);
    memcpy(data, "HT03", 4);
    put_bytes(d, data, 88);
    assert(!vidaa_load(&p) && vidaa_storage_error() == EBADMSG);
    memcpy(data + 73, address, sizeof address);
    data[72] = STREAM_HDR + 1;
    put_bytes(d, data, 89);
    assert(!vidaa_load(&p) && vidaa_storage_error() == EBADMSG);
    data[72] = STREAM_HEVC;
    put_bytes(d, data, 89);
    assert(vidaa_load(&p) && p.quality.codec == STREAM_HEVC && quality_mbps(p.quality) == 12);
    assert(!p.legacy_buffer && !strcmp(p.log_ip, address));
    assert(!p.touch_off && !p.rumble_off);
    check_saved(d, &p);
    data[71] = 0;
    data[72] = STREAM_AVC;
    put_bytes(d, data, 89);
    assert(vidaa_load(&p) && p.quality.smoothing == QUALITY_AUTO && p.quality.codec == STREAM_HEVC);
    check_bytes(d, data, 89); /* Loading alone must leave the previous version intact. */
    check_saved(d, &p);
    data[72] = STREAM_HEVC;
    data[71] = 3;
    put_bytes(d, data, 89);
    assert(!vidaa_load(&p) && vidaa_storage_error() == EBADMSG);
    memcpy(data, "HT04", 4);
    data[73] = 1;
    memcpy(data + 74, address, sizeof address);
    put_bytes(d, data, 90);
    assert(vidaa_load(&p) && p.legacy_buffer && quality_delay(p.quality) == 150);
    assert(!p.touch_off && !p.rumble_off);
    assert(p.quality.codec == STREAM_HEVC && !strcmp(p.log_ip, address));
    check_saved(d, &p);
    unsigned char options[91];
    memcpy(options, data, 74);
    memcpy(options, "HT05", 4);
    memcpy(options + 75, address, sizeof address);
    for (unsigned flags = 1; flags <= 3; ++flags) {
        options[74] = flags;
        put_bytes(d, options, 91);
        assert(vidaa_load(&p) && p.rumble_off == !!(flags & 1) && p.touch_off == !!(flags & 2));
        assert(p.legacy_buffer && quality_delay(p.quality) == 150 && p.quality.codec == STREAM_HEVC);
        assert(!strcmp(p.log_ip, address) && p.english && p.paired && !memcmp(&p.pair, &fixture.pair, 62));
        assert(p.stats_corner == STATS_OFF);
        check_saved(d, &p);
    }
    put_bytes(d, options, 90);
    assert(!vidaa_load(&p) && vidaa_storage_error() == EBADMSG);
    options[74] = 4;
    put_bytes(d, options, 91);
    assert(!vidaa_load(&p) && vidaa_storage_error() == EBADMSG);
    options[74] = 3;
    options[72] = STREAM_HDR;
    for (unsigned smoothing = 0; smoothing < QUALITY_AUTO; ++smoothing) {
        options[71] = smoothing;
        put_bytes(d, options, 91);
        assert(vidaa_load(&p) && p.quality.smoothing == (smoothing ? smoothing : QUALITY_AUTO));
        assert(p.quality.codec == STREAM_HDR && p.stats_corner == STATS_OFF);
        check_saved(d, &p);
    }
    options[71] = QUALITY_AUTO;
    put_bytes(d, options, 91);
    assert(!vidaa_load(&p) && vidaa_storage_error() == EBADMSG);
    memcpy(options, "HT06", 4);
    put_bytes(d, options, 91);
    assert(vidaa_load(&p) && p.quality.smoothing == QUALITY_AUTO && p.quality.codec == STREAM_HDR);
    assert(p.rumble_off && p.touch_off && p.stats_corner == STATS_OFF && !strcmp(p.log_ip, address));
    check_saved(d, &p);
    options[71] = 0;
    put_bytes(d, options, 91);
    assert(!vidaa_load(&p) && vidaa_storage_error() == EBADMSG);
    data[73] = 2;
    put_bytes(d, data, 90);
    assert(!vidaa_load(&p) && vidaa_storage_error() == EBADMSG);
    data[73] = 0;
    data[71] = 4;
    put_bytes(d, data, 89);
    assert(!vidaa_load(&p) && vidaa_storage_error() == EBADMSG);
    put_bytes(d, data, 90);
    assert(vidaa_load(&p) && !p.legacy_buffer && quality_delay(p.quality) == 200);
    p.quality.smoothing = 5;
    assert(vidaa_save(&p) && vidaa_load(&p) && quality_delay(p.quality) == 100);
    p.quality.smoothing = 6;
    assert(vidaa_save(&p) && vidaa_load(&p) && p.quality.smoothing == QUALITY_AUTO);
    p.quality.smoothing = 7;
    assert(!vidaa_save(&p) && vidaa_storage_error() == EINVAL);
    p.quality.smoothing = 2;
    for (unsigned i = 7; i < sizeof rates / sizeof rates[0]; ++i) {
        p.quality.bitrate = i;
        p.quality.codec = STREAM_HDR;
        assert(vidaa_save(&p) && vidaa_load(&p));
        assert(quality_mbps(p.quality) == rates[i] && p.quality.codec == STREAM_HDR);
        assert(!strcmp(p.log_ip, address) && p.english && p.paired && !memcmp(&p.pair, &fixture.pair, 62));
    }
    p.quality.codec = STREAM_HDR + 1;
    assert(!vidaa_save(&p) && vidaa_storage_error() == EINVAL);
    assert(vidaa_load(&p) && p.quality.codec == STREAM_HDR && !strcmp(p.log_ip, address));
    p = fixture;
    p.quality.codec = STREAM_HEVC;
    assert(vidaa_save(&p) && vidaa_load(&p) && p.quality.codec == STREAM_HEVC && !p.log_ip[0]);
    p.legacy_buffer = 2;
    assert(!vidaa_save(&p) && vidaa_storage_error() == EINVAL);
    p.legacy_buffer = 1;
    assert(vidaa_save(&p) && vidaa_load(&p) && p.legacy_buffer && !p.log_ip[0]);
    p.legacy_buffer = 0;
    memcpy(p.log_ip, address, sizeof address);
    for (unsigned corner = STATS_OFF; corner < STATS_COUNT; ++corner) {
        p.stats_corner = corner;
        for (unsigned smoothing = 0; smoothing <= QUALITY_AUTO; ++smoothing) {
            p.quality.smoothing = smoothing;
            check_saved(d, &p);
        }
    }
    p.stats_corner = STATS_COUNT;
    assert(!vidaa_save(&p) && vidaa_storage_error() == EINVAL);
    assert(vidaa_load(&p) && p.stats_corner == STATS_BOTTOM_RIGHT && p.paired &&
           !memcmp(&p.pair, &fixture.pair, 62));
    memcpy(data, "HT07", 4);
    data[74] = 3;
    data[75] = STATS_TOP_LEFT;
    memcpy(data + 76, address, sizeof address);
    put_bytes(d, data, 92);
    assert(vidaa_load(&p) && p.stats_corner == STATS_TOP_LEFT && p.touch_off && p.rumble_off);
    put_bytes(d, data, 91);
    assert(!vidaa_load(&p) && vidaa_storage_error() == EBADMSG);
    put_bytes(d, data, 93);
    assert(!vidaa_load(&p) && vidaa_storage_error() == EBADMSG);
    data[75] = STATS_COUNT;
    put_bytes(d, data, 92);
    assert(!vidaa_load(&p) && !p.paired && vidaa_storage_error() == EBADMSG);
    data[75] = STATS_OFF;
    data[74] = 4;
    put_bytes(d, data, 92);
    assert(!vidaa_load(&p) && vidaa_storage_error() == EBADMSG);
    data[74] = 0;
    data[91] = '1';
    put_bytes(d, data, 92);
    assert(!vidaa_load(&p) && vidaa_storage_error() == EBADMSG);
    assert(!close(d));
    remove_profile(path);
}

static void legacy_names(void) {
    SavedConsoleInfo list[3] = {{.pair = fixture.pair}, {.pair = fixture.pair}, {.pair = fixture.pair}};
    ++list[1].pair.mac[5];
    ++list[2].pair.account[0];
    LocalName old[3] = {
        {.mac = {1,2,3,4,5,6}, .account = {9}, .alias = "First"},
        {.mac = {1,2,3,4,5,7}, .account = {9}, .alias = "Second"},
        {.mac = {1,2,3,4,5,6}, .console = 1, .alias = "Home"}
    };
    int d = private_dir(external, false);
    assert(d >= 0 && write_preference(d, NAMES_RECORD, old, sizeof old));
    vidaa_load_names(list, 3);
    assert(!strcmp(list[0].user_alias, "Second") && !strcmp(list[1].user_alias, "Second"));
    assert(!*list[2].user_alias && !*list[1].console_alias && !strcmp(list[2].console_alias, "Home"));
    assert(vidaa_save_name(&list[0].pair, false, "New"));
    vidaa_load_names(list, 3);
    assert(!strcmp(list[1].user_alias, "New"));
    assert(vidaa_save_name(&list[1].pair, false, ""));
    vidaa_load_names(list, 3);
    assert(!*list[0].user_alias && !*list[1].user_alias && !strcmp(list[0].console_alias, "Home"));
    assert(vidaa_save_name(&list[0].pair, true, ""));
}

int main(void) {
    char tmp[] = "/tmp/hotaru-storage-XXXXXX";
    assert(mkdtemp(tmp) && !unsetenv("HOTARU_DATA_DIR"));
    snprintf(external, sizeof external, "%s/%s-data", tmp, VIDAA_PACKAGE);
    snprintf(local, sizeof local, "%s/data", tmp);
    formats(external);
    Profile empty = {.english = true}, current;
    launch(false, &fixture);
    launch(true, NULL);
    check_file(external, true);
    legacy_names();
    assert(access(local, F_OK) < 0 && errno == ENOENT);
    assert(!chmod(external, 0755));
    assert(!vidaa_load(&current) && vidaa_storage_error() == EACCES);
    assert(!vidaa_save(&empty) && vidaa_storage_error() == EACCES);
    assert(!chmod(external, 0700));
    assert(access(local, F_OK) < 0 && errno == ENOENT);

    /* A moved directory must not make Forget succeed against an empty fallback. */
    assert(vidaa_load(&current) && current.paired);
    char moved[160];
    snprintf(moved, sizeof moved, "%s/old", tmp);
    assert(!rename(external, moved) && !symlink(moved, external));
    assert(!vidaa_save(&empty) && vidaa_storage_error());
    assert(access(local, F_OK) < 0 && errno == ENOENT);
    check_file(moved, true);
    assert(!unlink(external) && !rename(moved, external));
    launch(true, &empty);
    launch(false, NULL);
    check_file(external, false);
    remove_profile(external);

    /* The fallback remains authoritative if the preferred directory becomes
     * available after a reboot, including when it exists but is still empty. */
    assert(!symlink(tmp, external));
    launch(false, &fixture);
    check_file(local, true);
    assert(!unlink(external) && !mkdir(external, 0700));
    launch(true, &empty);
    launch(false, NULL);
    check_file(local, false);
    assert(!rmdir(external));

    /* Two pre-existing records are ambiguous. Do not revive a stale pair or
     * report Forget successful while a second record would survive. */
    assert(!setenv("HOTARU_DATA_DIR", external, 1));
    assert(vidaa_save(&fixture) && !unsetenv("HOTARU_DATA_DIR"));
    assert(!vidaa_load(&current) && !current.paired && vidaa_storage_error() == EEXIST);
    assert(!vidaa_save(&empty) && vidaa_storage_error() == EEXIST);
    check_file(external, true);
    check_file(local, false);
    remove_profile(external);
    remove_profile(local);

    /* A supplied location is exclusive. Only the leaf may be created. */
    char custom[160], nested[200];
    snprintf(custom, sizeof custom, "%s/private", tmp);
    snprintf(nested, sizeof nested, "%s/missing", custom);
    assert(!setenv("HOTARU_DATA_DIR", nested, 1));
    assert(!vidaa_save(&fixture) && vidaa_storage_error() == ENOENT);
    assert(!symlink(tmp, custom));
    assert(!vidaa_load(&current) && !vidaa_save(&fixture) && vidaa_storage_error());
    assert(!unlink(custom) && !setenv("HOTARU_DATA_DIR", custom, 1));
    assert(vidaa_save(&fixture) && !vidaa_storage_error());
    launch(true, NULL);
    check_file(custom, true);
    assert(!chmod(custom, 0755));
    assert(!vidaa_load(&current) && vidaa_storage_error() == EACCES && !current.paired);
    assert(!vidaa_save(&empty) && vidaa_storage_error() == EACCES);
    assert(!chmod(custom, 0700) && vidaa_load(&current) && current.paired && !vidaa_storage_error());
    vidaa_diag_mark(CHECKPOINT_FOCUS);
    assert(vidaa_diag_take() == CHECKPOINT_FOCUS && vidaa_diag_take() == CHECKPOINT_NONE);
    char checkpoint[200];
    snprintf(checkpoint, sizeof checkpoint, "%s/diagnostic.v1", custom);
    assert(!unlink(checkpoint));
    remove_profile(custom);
    assert(!rmdir(tmp));
    puts("PASS: HT01-07 profiles, defaults, overlay corners, rollback, controllers, codecs, pairing, fallback, forget and private diagnostic checkpoint");
    return 0;
}
