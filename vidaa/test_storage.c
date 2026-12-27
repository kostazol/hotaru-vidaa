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

int main(void) {
    char tmp[] = "/tmp/hotaru-storage-XXXXXX";
    assert(mkdtemp(tmp) && !unsetenv("HOTARU_DATA_DIR"));
    snprintf(external, sizeof external, "%s/%s-data", tmp, VIDAA_PACKAGE);
    snprintf(local, sizeof local, "%s/data", tmp);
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
    remove_profile(custom);
    assert(!rmdir(tmp));
    puts("PASS: private pairing across processes, fallback, forget, permissions and symlinks");
    return 0;
}
