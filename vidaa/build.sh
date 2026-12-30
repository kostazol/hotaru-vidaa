#!/usr/bin/env bash
# vidaa/build.sh - build the real backend only. Run deps.sh first.
set -euo pipefail
cd "$(dirname "$0")/.."
export LC_ALL=C.UTF-8 SOURCE_DATE_EPOCH=1704067200
out=out/vidaa
source vidaa/check_inputs.sh
mkdir -p "$out"
python3 -B vidaa/resources.py
bash vidaa/core-link.sh
# shellcheck source=/dev/null
source "$work/env.sh"
boost="$work/boost"
if [[ ! -f $boost/usr/include/boost/shared_ptr.hpp ]]; then
    pkg="$work/downloads/libboost1.83-dev_1.83.0-2.1ubuntu3.3_amd64.deb"
    if [[ ! -f $pkg ]]; then
        curl -q --proto '=https' --proto-redir '=https' -fsSL --retry 3 \
            "https://archive.ubuntu.com/ubuntu/pool/main/b/boost1.83/$(basename "$pkg")" -o "$pkg"
    fi
    echo "f91181c40f856b875bc7b809bb7a52d5dea1ff2260bd335f5ed971a61c1189c5  $pkg" | sha256sum -c -
    dpkg-deb -x "$pkg" "$boost"
fi
mkdir -p "$deps/licenses"
cp vidaa/boost-license.txt "$deps/licenses/boost.txt"
flags=(-Wall -Wextra -Werror -O2 -ffunction-sections -fdata-sections -fvisibility=hidden -fno-ident
       -fstack-protector-strong -D_FORTIFY_SOURCE=2 -ffile-prefix-map="$work"=. -ffile-prefix-map="$PWD"=.)
# Only upstream's feeder sees the SDL compatibility header.
"$CC" -std=c11 "${flags[@]}" -Ividaa/compat -c src/media/feeder.c -o "$out/feeder.o"
"$CC" -std=c11 "${flags[@]}" -c src/vendor/qrcodegen.c -o "$out/qrcodegen.o"
"$CC" -std=c11 "${flags[@]}" -c src/input/haptic.c -o "$out/haptic.o"
"$CC" -std=c11 "${flags[@]}" -c src/input/dstrigger.c -o "$out/dstrigger.o"
objects=("$out/feeder.o" "$out/qrcodegen.o" "$out/haptic.o" "$out/dstrigger.o")
for src in vidaa/{main,panel,display,model,draw,diagnostics,lanlog,settings,pad,dualsense,search,remote,media,software,hotaru_queue,http,lookup,phone,psn}.c; do
    obj="$out/$(basename "$src" .c).o"
    "$CC" -std=gnu11 "$src" -c -o "$obj" "${flags[@]}" -I"$out" -include "$out/version.h" -isystem "$deps/include"
    objects+=("$obj")
done
"$CXX" -std=c++14 -fno-sized-deallocation -isystem "$boost/usr/include" "${flags[@]}" \
    -c vidaa/lifecycle.cpp -o "$out/lifecycle.o"
libs=(libcurl.a libjson-c.a libopus.a libssl.a libcrypto.a libavcodec.a libavutil.a)
"$CXX" "${objects[@]}" "$out/lifecycle.o" -Wl,--build-id=none,--gc-sections,-z,relro,-z,now \
    -Wl,-rpath,'$ORIGIN' -L"$out" -lhotaru-core -o "$out/hotaru" \
    "${libs[@]/#/$deps/lib/}" -lpthread -ldl -lrt -lm
"${CROSS_COMPILE}strip" "$out/libhotaru-core.so"
# Inspect symbols before stripping. The executable must import Core and must
# not silently acquire a static legacy session implementation.
"$READELF" -d "$out/hotaru" | grep -F 'Shared library: [libhotaru-core.so]'
# The bridge is private to this executable. Test helpers and retired entry
# points must not become part of the production ABI.
"$READELF" --dyn-syms -W "$out/hotaru" "$out/libhotaru-core.so" | awk '
    $8 ~ /^core_/ {
        if ($7 == "UND") used[$8] = 1
        else exported[$8] = 1
    }
    END {
        for (s in exported) if (!(s in used)) {
            print "Unused Core export:", s
            failed = 1
        }
        exit failed
    }'
if "$READELF" -Ws "$out/hotaru" "$out/libhotaru-core.so" | grep -E ' chiaki_(session|regist|takion|stream_connection)_'; then
    echo 'Unexpected legacy Remote Play implementation' >&2
    exit 1
fi
"${CROSS_COMPILE}strip" "$out/hotaru"
"$READELF" -h "$out/hotaru" | grep 'hard-float ABI'
"$READELF" -l "$out/hotaru" | grep '/lib/ld-linux-armhf.so.3'
"$READELF" -d "$out/hotaru" | grep NEEDED
"$READELF" -V "$out/hotaru" | grep -Eo '(GLIBCXX|CXXABI|GLIBC)_[0-9.]+' | sort -Vu | tail -10
if grep -aFq -e "$work" -e "$PWD" "$out/hotaru"; then echo 'Private build path in ELF' >&2; exit 1; fi
if [[ -n ${QEMU_ARM:-} ]]; then
    "$QEMU_ARM" -L "$SYSROOT/usr/arm-linux-gnueabihf" "$out/hotaru" --version
fi
sha256sum "$out/hotaru"
sha256sum "$out/libhotaru-core.so"
