#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
work=${HOTARU_CORE_WORK:-/tmp/hotaru-core-vidaa}
sha=$(git rev-parse :chiaki-ng-core)
build="$work/build-$sha"
source_dir="$work/src-$sha"
source "$(cat out/vidaa-deps/work-dir)/env.sh"
export ZIG_GLOBAL_CACHE_DIR="$work/global-cache" ZIG_LOCAL_CACHE_DIR="$work/local-cache"
for unit in buttons fec network recovery identity; do
    "$work/bin/zig-c++" -std=c++23 -O2 -I"$source_dir" -isystem "$source_dir/include" \
        -isystem "$source_dir/src/lib" -isystem "$build/generated" \
        -isystem "$source_dir/src/lib/jerasure/include" -isystem "$source_dir/src/lib/gf-complete/include" \
        "vidaa/test_core_$unit.cpp" -Wl,--start-group "$build"/liblibchiaking*.a \
        out/vidaa-deps/lib/libcurl.a out/vidaa-deps/lib/libssl.a out/vidaa-deps/lib/libcrypto.a \
        -Wl,--end-group -lpthread -ldl -lrt -lm -o "$work/$unit-test"
    "${QEMU_ARM:-qemu-arm}" -L "$SYSROOT/usr/arm-linux-gnueabihf" "$work/$unit-test"
done
