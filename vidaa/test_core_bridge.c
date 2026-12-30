/* Exercise the actual new core, persistent stores and C ABI without contacting a console. */
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE
#endif
#include "core_bridge.h"
#include "hotaru.h"
#include <assert.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdatomic.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static atomic_uint completions;
static void paired(const Pair *pair, void *token) {
    assert(!pair && token == &completions);
    atomic_fetch_add(&completions, 1);
}

static void check_imported_ps5(const Pair *pair) {
    CoreConsoleEntry consoles[2];
    CoreUserEntry users[2];
    assert(core_list_consoles(NULL, consoles, 2) == 1 && !consoles[0].ps4);
    assert(!memcmp(&consoles[0].pair, pair, sizeof *pair));
    assert(core_list_users(NULL, users, 2) == 1 && !users[0].signed_in);
    assert(!memcmp(users[0].account, pair->account, sizeof users[0].account));
    assert(!core_has_psn_session(NULL) && !core_wan_ready(NULL, pair->account, pair->mac));
}

/* Each child starts with fresh settings and core state, sharing only the files. */
enum UpgradeStep { REFUSE_WRITE, IMPORT_HT06, SAVE_HT07, REOPEN_HT07 };
static void upgrade_launch(const char *dir, const uint8_t old[91], enum UpgradeStep step) {
    pid_t pid = fork();
    assert(pid >= 0);
    if (!pid) {
        assert(!setenv("HOTARU_DATA_DIR", dir, 1) && core_init());
        Profile p;
        assert(vidaa_load(&p) && !vidaa_storage_error() && p.paired && p.english);
        assert(!memcmp(p.pair.ip, old + 6, 16) && !memcmp(p.pair.account, old + 22, 8));
        assert(!memcmp(p.pair.registration, old + 30, 16) && !memcmp(p.pair.key, old + 46, 16));
        assert(!memcmp(p.pair.mac, old + 62, 6) && !memcmp(p.log_ip, old + 75, 16));
        assert(quality_height(p.quality) == 1080 && quality_fps(p.quality) == 30 && quality_mbps(p.quality) == 50);
        assert(p.quality.smoothing == QUALITY_AUTO && p.quality.codec == STREAM_HDR && p.legacy_buffer);
        assert(p.rumble_off && !p.touch_off && vidaa_load_route() == ROUTE_LAN_ONLY);
        assert(p.stats_corner == (step == REOPEN_HT07 ? STATS_BOTTOM_LEFT : STATS_OFF));
        const char *path = vidaa_data_dir();
        assert(path && !strcmp(path, dir));
        core_set_data_dir(path);
        if (step == REFUSE_WRITE) {
            /* The old profile is readable but the new store cannot commit. */
            struct rlimit limit = {0, 0};
            assert(signal(SIGXFSZ, SIG_IGN) != SIG_ERR && !setrlimit(RLIMIT_FSIZE, &limit));
            assert(!core_migrate_pair(path, &p.pair));
            CoreUserEntry user;
            CoreConsoleEntry console;
            assert(!core_list_users(NULL, &user, 1) && !core_list_consoles(NULL, &console, 1));
            _exit(0);
        }
        if (step != IMPORT_HT06) check_imported_ps5(&p.pair);
        assert(core_migrate_pair(path, &p.pair));
        check_imported_ps5(&p.pair);
        if (step == SAVE_HT07) {
            p.stats_corner = STATS_BOTTOM_LEFT;
            assert(vidaa_save(&p));
        }
        _exit(0);
    }
    int status;
    assert(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && !WEXITSTATUS(status));
}

static void check_stable_upgrade(void) {
    /* Stable 0.1.10 wire offsets, independent of today's Pair and VideoQuality. */
    uint8_t old[91] = {'H','T','0','6', 1, 1, [22] = 8,7,6,5,4,3,2,1,
                      [62] = 2,12,34,56,78,90, [68] = 1,1,11,6,2,1,1};
    memcpy(old + 6, "10.20.30.40", sizeof "10.20.30.40");
    memcpy(old + 30, "0123456789abcdef", 16);
    for (unsigned i = 0; i < 16; ++i) old[46 + i] = (uint8_t)(0xa0 + i);
    memcpy(old + 75, "192.168.123.123", 16);
    uint8_t updated[92];
    memcpy(updated, old, 75);
    updated[3] = '7';
    updated[75] = STATS_BOTTOM_LEFT;
    memcpy(updated + 76, old + 75, 16);

    char dir[] = "/tmp/hotaru-upgrade-XXXXXX";
    assert(mkdtemp(dir) && !chmod(dir, 0700));
    int d = open(dir, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
    assert(d >= 0);
    int fd = openat(d, "hotaru.v1", O_CREAT | O_EXCL | O_WRONLY, 0600);
    assert(fd >= 0 && write(fd, old, sizeof old) == (ssize_t)sizeof old && !close(fd));
    for (enum UpgradeStep step = REFUSE_WRITE; step <= REOPEN_HT07; ++step) {
        upgrade_launch(dir, old, step);
        const uint8_t *expected = step < SAVE_HT07 ? old : updated;
        size_t size = step < SAVE_HT07 ? sizeof old : sizeof updated;
        uint8_t actual[93];
        fd = openat(d, "hotaru.v1", O_RDONLY | O_NOFOLLOW);
        assert(fd >= 0 && read(fd, actual, sizeof actual) == (ssize_t)size && !close(fd));
        assert(!memcmp(actual, expected, size));
    }
    assert(!unlinkat(d, "core/users.bin", 0) && !unlinkat(d, "core/consoles.bin", 0));
    assert(!unlinkat(d, "core", AT_REMOVEDIR) && !unlinkat(d, "hotaru.v1", 0));
    assert(!close(d) && !rmdir(dir));
}

/* Append a HU01 fixture to the local-only test profile. The fake credential
 * exercises storage and route selection without initiating a PSN request. */
static void add_saved_sign_in(const char *path, const uint8_t account[8]) {
    int fd = open(path, O_WRONLY);
    assert(fd >= 0 && lseek(fd, -4, SEEK_END) > 0);
    const uint8_t count[] = {1, 0, 0, 0};
    const uint8_t row[] = {4,0,0,0,'T','e','s','t', 4,0,0,0,'F','a','k','e',
                           0,0,0,0,0,0,0,0,0,0,0,0,0};
    assert(write(fd, count, sizeof count) == (ssize_t)sizeof count);
    assert(write(fd, account, 8) == 8);
    assert(write(fd, row, sizeof row) == (ssize_t)sizeof row);
    assert(close(fd) == 0);
}

static void check_persistent_stores(void) {
    char tmpl[] = "/tmp/hotaru-store-test-XXXXXX";
    char *dir = mkdtemp(tmpl);
    assert(dir && chmod(dir, 0700) == 0);
    Pair p = {.ip = "10.20.30.40", .mac = {0x01, 0x23, 0x45, 0x67, 0x89, 0xab},
              .account = {1, 2, 3, 4, 5, 6, 7, 8}};
    memset(p.registration, 'R', sizeof p.registration);
    memset(p.key, 0x5a, sizeof p.key);

    CoreUserEntry users[4];
    CoreConsoleEntry listed[4] = {0};
    assert(!core_list_users(dir, users, 4) && !core_list_consoles(dir, listed, 4));

    /* HC01 with a named PS4 and no pairings. Import must preserve its
     * generation, address and name when adding the second user's keys. */
    const uint8_t hc01[] = {
        'H','C','0','1', 1,0,0,0, 0xaa,0xbb,0xcc,0xdd,0xee,0xff,
        2,4, 11,0,0,0,'B','e','d','r','o','o','m',' ','P','S','4',
        1, 11,0,0,0,'1','0','.','2','0','.','3','0','.','4','1', 0,0,0,0
    };
    char path[256];
    uint8_t acc2[8] = {9,8,7,6,5,4,3,2};
    assert(core_save_home_user(dir, acc2, "Player 2"));
    snprintf(path, sizeof path, "%s/core/consoles.bin", dir);
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0600);
    assert(fd >= 0 && write(fd, hc01, sizeof hc01) == (ssize_t)sizeof hc01 && !close(fd));
    assert(core_migrate_pair(dir, &p) && core_migrate_pair(dir, &p));
    assert(core_list_consoles(dir, listed, 4) == 1 && !listed[0].ps4);
    CoreConsoleEntry ps4 = {.pair = {.ip = "10.20.30.41", .mac = {0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff}}};
    memcpy(ps4.pair.account, acc2, sizeof acc2);
    memset(ps4.pair.registration, 'P', sizeof ps4.pair.registration);
    memset(ps4.pair.key, 0x42, sizeof ps4.pair.key);
    assert(core_migrate_pair(dir, &ps4.pair));
    assert(core_psn_qr_poll(NULL) == CORE_QR_IDLE);
    assert(core_list_users(dir, users, 4) == 2);
    assert(core_list_consoles(dir, listed, 4) == 2);
    assert(!listed[0].ps4 && listed[1].ps4 && !strcmp(listed[1].name, "Bedroom PS4"));
    assert(!*listed[0].user && !strcmp(listed[1].user, "Player 2"));
    /* A second user on the PS5 shares that console, not its keys. Removing
     * that pairing keeps the first profile and the same user's PS4 intact. */
    CoreConsoleEntry sibling = listed[0];
    memcpy(sibling.pair.account, acc2, sizeof acc2);
    ++sibling.pair.key[0];
    assert(core_migrate_pair(dir, &sibling.pair));
    uint8_t header[8];
    fd = open(path, O_RDONLY);
    assert(fd >= 0 && read(fd, header, sizeof header) == (ssize_t)sizeof header && !close(fd));
    assert(!memcmp(header, "HC01\2\0\0\0", sizeof header));
    assert(core_list_consoles(dir, listed, 4) == 3);
    assert(!listed[2].ps4 && !strcmp(listed[2].user, "Player 2"));
    assert(!memcmp(&listed[2].pair, &sibling.pair, sizeof p));
    assert(core_remove_console(dir, acc2, p.mac));
    assert(core_list_consoles(dir, listed, 4) == 2);
    assert(!memcmp(&listed[0].pair, &p, sizeof p) && !memcmp(&listed[1].pair, &ps4.pair, sizeof p));
    core_set_data_dir(dir);
    Pair updated = ps4.pair;
    strcpy(updated.ip, "10.20.30.42");
    memset(updated.key, 0, sizeof updated.key);
    assert(!core_update_console_address(&updated, false));
    assert(core_update_console_address(&updated, true));
    assert(core_list_consoles(dir, listed, 4) == 2);
    assert(!strcmp(listed[1].pair.ip, updated.ip) && !strcmp(listed[1].name, "Bedroom PS4"));
    assert(!memcmp(listed[1].pair.key, ps4.pair.key, sizeof updated.key));
    assert(core_remove_console(dir, ps4.pair.account, ps4.pair.mac));
    assert(core_list_consoles(dir, listed, 4) == 1 && !listed[0].ps4);

    struct stat st;
    snprintf(path, sizeof path, "%s/core", dir);
    assert(stat(path, &st) == 0 && (st.st_mode & 0777) == 0700);
    snprintf(path, sizeof path, "%s/core/consoles.bin", dir);
    assert(stat(path, &st) == 0 && (st.st_mode & 0777) == 0600);
    snprintf(path, sizeof path, "%s/core/users.bin", dir);
    assert(stat(path, &st) == 0 && (st.st_mode & 0777) == 0600);

    CoreCallbacks cb = {.paired = paired};
    assert(!core_wan_ready(dir, p.account, p.mac));
    assert(core_start_wan(&p, 720, 60, 10, STREAM_AVC, &cb, &completions) != WAIT);
    assert(!core_has_psn_session(dir));
    add_saved_sign_in(path, p.account);
    assert(core_has_psn_session(NULL) && core_wan_ready(NULL, p.account, p.mac));
    assert(!core_wan_ready(NULL, acc2, p.mac));
    assert(core_list_consoles(NULL, listed, 4) == 1 && !strcmp(listed[0].user, "Test"));
    assert(core_sign_out_all(NULL) && core_sign_out_all(NULL));
    assert(!core_has_psn_session(NULL) && !core_wan_ready(NULL, p.account, p.mac));
    assert(core_list_users(NULL, users, 4) == 2);
    assert(core_list_consoles(NULL, listed, 4) == 1 && !*listed[0].user);
    assert(!memcmp(listed[0].pair.key, p.key, sizeof p.key));

    /* A rejected pairing must not register the candidate as a local player. */
    Pair candidate = p;
    candidate.account[0] = 50;
    unsigned before = completions;
    assert(core_pair_start(&candidate, 100000000, &cb, &completions));
    for (unsigned n = 0; n < 1000 && completions == before; ++n) usleep(1000);
    assert(completions == before + 1);
    core_stop();
    assert(core_list_users(NULL, users, 4) == 2);
    core_set_data_dir(NULL);

    /* Corrupt file is reported and never overwritten by migration. */
    snprintf(path, sizeof path, "%s/core/consoles.bin", dir);
    fd = open(path, O_WRONLY | O_TRUNC);
    assert(fd >= 0 && write(fd, "BAD!", 4) == 4 && close(fd) == 0);
    assert(!core_list_consoles(dir, listed, 4));
    assert(!core_migrate_pair(dir, &p));
    char check[8] = {0};
    fd = open(path, O_RDONLY);
    assert(fd >= 0 && read(fd, check, 4) == 4 && close(fd) == 0);
    assert(!memcmp(check, "BAD!", 4));

    /* Symlink is refused. */
    assert(unlink(path) == 0);
    assert(symlink("missing.bin", path) == 0);
    assert(!core_list_consoles(dir, listed, 4) && !core_migrate_pair(dir, &p));
    assert(!lstat(path, &st) && S_ISLNK(st.st_mode));
    assert(unlink(path) == 0);

    /* Clean up temp dir. */
    snprintf(path, sizeof path, "%s/core/users.bin", dir);
    unlink(path);
    snprintf(path, sizeof path, "%s/core", dir);
    rmdir(path);
    rmdir(dir);
}

int main(void) {
    alarm(20);
    check_stable_upgrade();
    assert(core_init());
    Pair invalid = {0};
    CoreCallbacks cb = {.paired = paired};
    assert(!core_wake(&invalid));
    assert(core_start(&invalid, 720, 60, 10, STREAM_AVC, &cb, &completions) != WAIT);
    assert(core_rest_start(&invalid, &cb, &completions) != WAIT);
    for (unsigned i = 0; i < 2; ++i) {
        /* Missing account and host are rejected locally inside the real API. */
        assert(core_pair_start(&invalid, 12345, &cb, &completions));
        for (unsigned n = 0; n < 1000 && completions != i+1; ++n) usleep(1000);
        assert(completions == i+1);
        core_stop();
    }
    assert(!core_request_idr() && !core_rest());
    assert(!core_seat_add(0, true, NULL) && !core_seat_add(1, true, NULL));
    assert(!core_seat_remove(0) && !core_seat_remove(1));
    assert(core_seat_count() == 0);
    assert(!core_go_home());
    core_video_presented();
    core_video_rejected(0xffff, -1);
    assert(!core_stats().available);
    check_persistent_stores();
    puts("PASS: Chiaki-ng Core startup, 0.1.10 HT06 upgrade, persistent stores, corruption checks and C ABI");
    return 0;
}
