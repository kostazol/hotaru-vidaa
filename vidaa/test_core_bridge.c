/* Exercise the actual new core, persistent stores and C ABI without contacting a console. */
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE
#endif
#include "core_bridge.h"
#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdatomic.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static atomic_uint completions;
static void paired(const Pair *pair, void *token) {
    assert(!pair && token == &completions);
    atomic_fetch_add(&completions, 1);
}

static void check_persistent_stores(void) {
    char tmpl[] = "/tmp/hotaru-store-test-XXXXXX";
    char *dir = mkdtemp(tmpl);
    assert(dir && chmod(dir, 0700) == 0);
    Pair p = {.ip = "10.20.30.40", .mac = {0x01, 0x23, 0x45, 0x67, 0x89, 0xab},
              .account = {1, 2, 3, 4, 5, 6, 7, 8}};
    memset(p.registration, 'R', sizeof p.registration);
    memset(p.key, 0x5a, sizeof p.key);

    /* Empty store starts clean. */
    CoreStoreInfo info = core_store_info(dir);
    assert(info.available && !info.corrupt && !info.users && !info.consoles && !info.pairings);

    /* Migration is idempotent and creates owner-only dir/files. */
    assert(core_migrate_pair(dir, &p));
    assert(core_migrate_pair(dir, &p));
    info = core_store_info(dir);
    assert(info.available && !info.corrupt && info.users == 1 && info.consoles == 1 && info.pairings == 1);

    /* Multi-console and multi-user: add a PS4 under a second PSN account. */
    CoreConsoleEntry ps4 = {.ps4 = true, .name = "Bedroom PS4",
        .pair = {.ip = "10.20.30.41", .mac = {0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff},
                 .account = {9, 8, 7, 6, 5, 4, 3, 2}}};
    memset(ps4.pair.registration, 'P', sizeof ps4.pair.registration);
    memset(ps4.pair.key, 0x42, sizeof ps4.pair.key);
    assert(core_save_console(dir, &ps4));
    /* Saving again with empty name must preserve existing console name. */
    CoreConsoleEntry ps4_update = ps4;
    ps4_update.name[0] = 0;
    assert(core_save_console(dir, &ps4_update));
    assert(core_psn_qr_poll(NULL) == CORE_QR_IDLE);
    uint8_t acc2[8] = {9,8,7,6,5,4,3,2};
    assert(core_save_home_user(dir, acc2, "Player 2"));
    CoreUserEntry users[4];
    assert(core_list_users(dir, users, 4) >= 2);
    CoreConsoleEntry listed[4] = {0};
    assert(core_list_consoles(dir, listed, 4) == 2);
    assert(!listed[0].ps4 && listed[1].ps4 && !strcmp(listed[1].name, "Bedroom PS4"));
    assert(core_remove_console(dir, ps4.pair.account, ps4.pair.mac));
    assert(core_list_consoles(dir, listed, 4) == 1 && !listed[0].ps4);

    char path[256];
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

    /* Corrupt file is reported and never overwritten by migration. */
    snprintf(path, sizeof path, "%s/core/consoles.bin", dir);
    int fd = open(path, O_WRONLY | O_TRUNC);
    assert(fd >= 0 && write(fd, "BAD!", 4) == 4 && close(fd) == 0);
    info = core_store_info(dir);
    assert(!info.available && info.corrupt);
    assert(!core_migrate_pair(dir, &p));
    char check[8] = {0};
    fd = open(path, O_RDONLY);
    assert(fd >= 0 && read(fd, check, 4) == 4 && close(fd) == 0);
    assert(!memcmp(check, "BAD!", 4));

    /* Symlink is refused. */
    assert(unlink(path) == 0);
    assert(symlink("/etc/passwd", path) == 0);
    info = core_store_info(dir);
    assert(!info.available && info.corrupt);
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
    core_video_presented();
    core_video_rejected(-1);
    assert(!core_stats().available);
    check_persistent_stores();
    puts("PASS: Chiaki-ng Core startup, persistent stores, migration, corruption checks and C ABI");
    return 0;
}
