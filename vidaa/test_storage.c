/* Exercise independent launches without ever using the TV's real directories. */
#define _GNU_SOURCE
static char external[160], local[160];
#define VIDAA_DATA_EXTERNAL external
#define VIDAA_DATA_LOCAL local
#include "settings.c"
#include <assert.h>
#include <sys/wait.h>

static const Profile fixture = {
    .english = true, .paired = true,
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
        if (paired) assert(current.english);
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
    assert(s.st_size == sizeof r && read(fd, &r, sizeof r) == sizeof r);
    assert(!memcmp(r.magic, "HT01", 4) && r.paired == paired && r.english);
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

static void formats(const char *path) {
    /* Literal wire offsets ensure that changes to C structs cannot move old fields. */
    assert(!mkdir(path, 0700));
    int d = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
    assert(d >= 0);
    unsigned char data[91] = "HT01\1\1";
    memcpy(data + 6, &fixture.pair, 62);
    Profile p;
    put_bytes(d, data, 68);
    assert(vidaa_load(&p) && p.english && p.paired && !memcmp(&p.pair, &fixture.pair, 62));
    assert(!p.touch_off && !p.rumble_off);
    assert(!p.log_ip[0] && p.quality.codec == STREAM_AVC && quality_mbps(p.quality) == 10);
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
        assert(p.quality.codec == STREAM_AVC && !strcmp(p.log_ip, address));
        assert(!p.touch_off && !p.rumble_off);
        assert(vidaa_save(&p));
        int fd = openat(d, RECORD, O_RDONLY | O_NOFOLLOW);
        unsigned char encoded[91];
        assert(fd >= 0 && read(fd, encoded, sizeof encoded) == 88 && !close(fd));
        assert(!memcmp(encoded, data, 88));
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
    assert(!p.quality.stock_buffer && !strcmp(p.log_ip, address));
    assert(!p.touch_off && !p.rumble_off);
    assert(vidaa_save(&p));
    unsigned char saved[91];
    int fd = openat(d, RECORD, O_RDONLY | O_NOFOLLOW);
    assert(fd >= 0 && read(fd, saved, sizeof saved) == 89 && !close(fd) && !memcmp(saved, data, 89));
    data[71] = 3;
    put_bytes(d, data, 89);
    assert(!vidaa_load(&p) && vidaa_storage_error() == EBADMSG);
    memcpy(data, "HT04", 4);
    data[73] = 1;
    memcpy(data + 74, address, sizeof address);
    put_bytes(d, data, 90);
    assert(vidaa_load(&p) && p.quality.stock_buffer && quality_delay(p.quality) == 150);
    assert(!p.touch_off && !p.rumble_off);
    assert(p.quality.codec == STREAM_HEVC && !strcmp(p.log_ip, address));
    assert(vidaa_save(&p));
    fd = openat(d, RECORD, O_RDONLY | O_NOFOLLOW);
    assert(fd >= 0 && read(fd, saved, sizeof saved) == 90 && !close(fd) && !memcmp(saved, data, 90));
    unsigned char options[91];
    memcpy(options, data, 74);
    memcpy(options, "HT05", 4);
    memcpy(options + 75, address, sizeof address);
    for (unsigned flags = 1; flags <= 3; ++flags) {
        options[74] = flags;
        p.rumble_off = flags & 1;
        p.touch_off = flags & 2;
        assert(vidaa_save(&p));
        fd = openat(d, RECORD, O_RDONLY | O_NOFOLLOW);
        assert(fd >= 0 && read(fd, saved, sizeof saved) == 91 && !close(fd) && !memcmp(saved, options, 91));
        assert(vidaa_load(&p) && p.rumble_off == !!(flags & 1) && p.touch_off == !!(flags & 2));
        assert(p.quality.stock_buffer && quality_delay(p.quality) == 150 && p.quality.codec == STREAM_HEVC);
        assert(!strcmp(p.log_ip, address) && p.english && p.paired && !memcmp(&p.pair, &fixture.pair, 62));
    }
    p.touch_off = p.rumble_off = false;
    assert(vidaa_save(&p));
    fd = openat(d, RECORD, O_RDONLY | O_NOFOLLOW);
    assert(fd >= 0 && read(fd, saved, sizeof saved) == 90 && !close(fd) && !memcmp(saved, data, 90));
    put_bytes(d, options, 90);
    assert(!vidaa_load(&p) && vidaa_storage_error() == EBADMSG);
    options[74] = 4;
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
    assert(vidaa_load(&p) && !p.quality.stock_buffer && quality_delay(p.quality) == 200);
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
    p.quality = (VideoQuality){.stock_buffer=1};
    assert(vidaa_save(&p) && vidaa_load(&p) && p.quality.stock_buffer && !p.log_ip[0]);
    p.quality.stock_buffer = 0;
    p.quality.bitrate = 7;
    assert(vidaa_save(&p));
    fd = openat(d, RECORD, O_RDONLY | O_NOFOLLOW);
    assert(fd >= 0 && read(fd, saved, sizeof saved) == 89 && !close(fd) && !memcmp(saved, "HT03", 4));
    p.quality.bitrate = 6;
    assert(vidaa_save(&p));
    fd = openat(d, RECORD, O_RDONLY | O_NOFOLLOW);
    assert(fd >= 0 && read(fd, saved, sizeof saved) == 88 && !close(fd) && !memcmp(saved, "HT02", 4));
    assert(!close(d));
    remove_profile(path);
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
    puts("PASS: HT01-06 profiles, rollback, controllers, codecs, pairing, fallback, forget and private diagnostic checkpoint");
    return 0;
}
