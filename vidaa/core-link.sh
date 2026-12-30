#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
root=$PWD
work=${HOTARU_CORE_WORK:-/tmp/hotaru-core-vidaa}
work=$(realpath "$work")
sha=$(git rev-parse :chiaki-ng-core)
build="$work/build-$sha"
source_dir="$work/src-$sha"
patchset=$(cd "$root/vidaa/patches/core" && sha256sum *.patch | sha256sum | cut -d' ' -f1)
[[ -f $source_dir/.vidaa-patches && $(cat "$source_dir/.vidaa-patches") == "$patchset" ]] || {
    echo 'Rebuild Core with the current VIDAA patches before linking.' >&2
    exit 1
}
export ZIG_GLOBAL_CACHE_DIR="$work/global-cache" ZIG_LOCAL_CACHE_DIR="$work/local-cache"
mkdir -p out/vidaa
"$work/bin/zig-c++" -std=c++23 -O2 -fPIC -fvisibility=hidden -ffunction-sections -fdata-sections \
    -ffile-prefix-map="$root"=. -ffile-prefix-map="$work"=. \
    -Ividaa -isystem "$source_dir/include" -isystem "$build/generated" \
    -c vidaa/core_bridge.cpp -o out/vidaa/core_bridge.o
if [[ ${CORE_COMPILE_ONLY:-0} == 1 ]]; then exit 0; fi
[[ $(cat "$work/core-build-dir") == "$build" ]] || { echo 'Build the pinned core first' >&2; exit 1; }
cat > "$work/core-exports.map" <<'EOF'
{
  global: core_init; core_set_data_dir; core_set_ps4; core_store_info; core_migrate_pair;
          core_list_consoles; core_save_console; core_remove_console; core_update_console_address;
          core_list_users; core_save_home_user; core_sign_out_all; core_has_psn_session;
          core_psn_qr_start; core_psn_qr_poll; core_psn_qr_cancel;
          core_pair_start; core_wake; core_start; core_start_wan; core_wan_ready;
          core_nat_type; core_rest_start; core_input; core_input_seat; core_go_home;
          core_seat_add; core_seat_remove; core_seat_pin; core_seat_count;
          core_pin; core_request_idr; core_video_presented; core_video_rejected; core_rest;
          core_connecting; core_stats; core_stop;
  local: *;
};
EOF
archives=("$build"/liblibchiaking*.a)
"$work/bin/zig-c++" -shared -fPIC -O2 -Wl,--gc-sections,--build-id=none,-z,defs,-z,relro,-z,now \
    -Wl,-Bsymbolic,-soname,libhotaru-core.so,--version-script,"$work/core-exports.map" \
    out/vidaa/core_bridge.o -Wl,--start-group "${archives[@]}" \
    out/vidaa-deps/lib/libcurl.a out/vidaa-deps/lib/libssl.a out/vidaa-deps/lib/libcrypto.a \
    -Wl,--end-group -lpthread -ldl -lrt -lm -o "$work/libhotaru-core.so"
source "$(cat out/vidaa-deps/work-dir)/env.sh"
"${CROSS_COMPILE}strip" "$work/libhotaru-core.so"
cp "$work/libhotaru-core.so" out/vidaa/libhotaru-core.so
readelf -d out/vidaa/libhotaru-core.so | grep NEEDED
readelf -V out/vidaa/libhotaru-core.so | grep -Eo 'GLIBC_[0-9.]+' | sort -Vu | tail -5
{
    printf 'Chiaki-ng Core %s\n\n' "$sha"
    cat "$source_dir/LICENSE" "$source_dir/src/lib/README.md"
    for notice in boost/LICENSE_1_0.txt glaze/LICENSE magic_enum/LICENSE rigtorp/LICENSE \
        simdutf/LICENSE-MIT simdutf/LICENSE-APACHE nanopb/LICENSE.txt gf-complete/License.txt jerasure/License.txt; do
        printf '\n---- %s ----\n' "$notice"
        cat "$source_dir/src/lib/$notice"
    done
    printf '\n---- picohttpparser license ----\n'
    sed -n '1,/^ \*\//p' "$source_dir/src/lib/picohttpparser/picohttpparser.h"
    for notice in LICENSE lib/libcxx/LICENSE.TXT lib/libcxxabi/LICENSE.TXT lib/libunwind/LICENSE.TXT; do
        printf '\n---- Zig distribution %s ----\n' "$notice"
        cat "$work/zig-x86_64-linux-0.17.1/$notice"
    done
} > out/vidaa/core-notices.txt
