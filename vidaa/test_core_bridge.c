/* Exercise the actual new core and the C ABI without contacting a console. */
#include "core_bridge.h"
#include <assert.h>
#include <stdio.h>
#include <stdatomic.h>
#include <unistd.h>

static atomic_uint completions;
static void paired(const Pair *pair, void *token) {
    assert(!pair && token == &completions);
    atomic_fetch_add(&completions, 1);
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
    core_video_presented();
    core_video_rejected(-1);
    assert(!core_stats().available);
    puts("PASS: Chiaki-ng Core startup, actual input validation, asynchronous pairing cleanup and C ABI");
    return 0;
}
