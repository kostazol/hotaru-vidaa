#!/usr/bin/env bash
# vidaa/deps.sh - isolated Linux x86_64 -> ARMv7hf build, for Ubuntu 24.04 or WSL Ubuntu.
# Run with: bash vidaa/deps.sh. Requires git submodules as described in check_source below.
# Only unpack build tools into a private work tree. No host package installation or root.
set -euo pipefail
umask 077
export LC_ALL=C SOURCE_DATE_EPOCH=1704067200 PYTHONDONTWRITEBYTECODE=1
root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd -P)
python3 -B "$root/vidaa/hotaru.py" check
state=$root/vidaa/deps_state.py
key=$(python3 -B "$state" key)

# Build a source snapshot from the gitlinks, so local experiments never change the static libraries.
# git -c core.autocrlf=false submodule update --init --depth 1 -- chiaki-ng
# git -C chiaki-ng -c core.autocrlf=false submodule update --init --depth 1 -- \
#     third-party/nanopb third-party/jerasure third-party/gf-complete
submodules=(nanopb jerasure gf-complete)
chiaki=$root/chiaki-ng
sha=$(git -C "$root" rev-parse :chiaki-ng)
check_source() {
    [[ $(git -C "$1" rev-parse HEAD) == "$2" ]] || {
        echo "Expected $1 at $2. Initialize the submodules first." >&2; exit 1;
    }
}
check_source "$chiaki" "$sha"
declare -A revisions
for name in "${submodules[@]}"; do
    revisions[$name]=$(git -C "$chiaki" rev-parse "$sha:third-party/$name")
    check_source "$chiaki/third-party/$name" "${revisions[$name]}"
done

out=${HOTARU_DEPS_OUT:-$root/out/vidaa-deps}
[[ $out == /* ]] || { echo "HOTARU_DEPS_OUT must be absolute" >&2; exit 1; }
mkdir -p "$out"
exec 9> "$out/.build.lock"
flock -n 9 || { echo "Output is in use" >&2; exit 1; }
if [[ -n ${HOTARU_WORK:-} ]]; then
    work=$HOTARU_WORK
elif [[ -s $out/work-dir ]]; then
    read -r work < "$out/work-dir"
else
    work=$(mktemp -d /tmp/hotaru-deps.XXXXXXXX)
fi
[[ $work =~ ^/[a-zA-Z0-9._/-]+$ && $work != */../* && $work != */.. ]] || {
    echo "Use an absolute HOTARU_WORK without special characters" >&2; exit 1
}
# Accept a cache root, a legacy workspace or the versioned work-dir written below.
if [[ $work =~ /sets/[a-f0-9]{64}$ ]]; then work=${work%/sets/*}; fi
mkdir -p "$work"
[[ -O $work && ! -L $work && $(stat -c %a "$work") == 700 ]] || { echo "Need private work directory" >&2; exit 1; }
exec 8> "$work/build.lock"
flock -n 8 || { echo "Build already running" >&2; exit 1; }
# Only verified downloads are shared. Changed inputs get a clean sysroot, patch and build tree.
mkdir -p "$work/downloads" "$work/sets/$key"
work=$work/sets/$key
echo "Build directory: $work"
cd "$work"
[[ -L downloads ]] || ln -s ../../downloads downloads
mkdir -p tools

download() {
    local sum=$1 url=$2 path=downloads/${2##*/}
    if [[ ! -s $path ]]; then
        echo "Fetching ${url##*/}"
        curl -q --proto '=https' --proto-redir '=https' --retry 3 --retry-all-errors --connect-timeout 15 --max-time 180 \
            -fsSL "$url" -o "$path.tmp"
        echo "$sum  $path.tmp" | sha256sum --quiet -c -
        mv "$path.tmp" "$path"
    else
        echo "$sum  $path" | sha256sum --quiet -c -
    fi
}
export -f download
# The inner shell receives the hash and URL as positional arguments from xargs.
# shellcheck disable=SC2016
grep -E '^[a-f0-9].*\.deb$' "$root/vidaa/deps.lock" | xargs -P 8 -n 2 bash -euc 'download "$1" "$2"' fetch
while read -r sum url; do
    if [[ $url == *.deb && ! -f tools/$sum ]]; then
        dpkg-deb -x "downloads/${url##*/}" tools
        touch "tools/$sum"
    fi
done < "$root/vidaa/deps.lock"
sdk=$work/tools
bin=$sdk/usr/bin
target=arm-linux-gnueabihf
for tool in gcc g++ cpp; do
    cat > "$bin/$target-$tool" <<EOF
#!/bin/sh
exec "$bin/$target-$tool-8" --sysroot="$sdk" "\$@"
EOF
    chmod +x "$bin/$target-$tool"
done
cat > "$work/env.sh" <<EOF
export PATH="$bin:\$PATH"
export LD_LIBRARY_PATH="$sdk/usr/lib/x86_64-linux-gnu"
export PYTHONPATH="$sdk/usr/lib/python3/dist-packages"
export CC="$bin/$target-gcc" CXX="$bin/$target-g++" AR="$bin/$target-ar" READELF="$bin/$target-readelf"
export SYSROOT="$sdk" CROSS_COMPILE="$bin/$target-"
EOF
# shellcheck source=/dev/null
source "$work/env.sh"
cmake --version
protoc --version
pkg-config --version
"$CC" --version
printf 'int main(void){return 0;}\n' | "$CC" -x c - -o test-arm
file test-arm

# shellcheck disable=SC2016
grep -E '^[a-f0-9].*\.tar.gz$' "$root/vidaa/deps.lock" | xargs -P 5 -n 2 bash -euc 'download "$1" "$2"' fetch
grep -E '^[a-f0-9].*\.pem$' "$root/vidaa/deps.lock" | xargs -n 2 bash -euc 'download "$1" "$2"' fetch
grep -E '^[a-f0-9].*\.tar.xz$' "$root/vidaa/deps.lock" | xargs -n 2 bash -euc 'download "$1" "$2"' fetch
jobs=${JOBS:-$(nproc)}
stage=$work/stage
mkdir -p src build "$stage"/{include,lib,licenses}
while read -r sum url; do
    if [[ ( $url == *.tar.gz || $url == *.tar.xz ) && ! -f src/$sum ]]; then
        tar -xf "downloads/${url##*/}" -C src
        touch "src/$sum"
    fi
done < "$root/vidaa/deps.lock"
export PKG_CONFIG_LIBDIR=$stage/lib/pkgconfig
unset PKG_CONFIG_PATH PKG_CONFIG_SYSROOT_DIR
export CFLAGS="-O2 -fPIC -ffile-prefix-map=$work=. -ffunction-sections -fdata-sections"
export CXXFLAGS="$CFLAGS"
# Offline H.264 fallback. No file/network demuxers, encoders or external codecs.
if [[ ! -s $stage/lib/libavcodec.a || ! -s $stage/lib/libavutil.a || ! -e build/ffmpeg/staged ]]; then
    mkdir -p build/ffmpeg
    (
        cd build/ffmpeg
        unset CC CXX AR CFLAGS CXXFLAGS
        ../../src/ffmpeg-8.1.4/configure --prefix=/usr --enable-cross-compile --target-os=linux \
            --arch=arm --cpu=cortex-a7 --cross-prefix="$target-" --enable-pic --enable-static \
            --disable-shared --disable-debug --disable-doc --disable-programs --disable-autodetect \
            --disable-network --disable-avformat --disable-avdevice --disable-avfilter --disable-swscale \
            --disable-swresample --disable-everything --enable-decoder=h264 --enable-pthreads \
            --extra-cflags='-O2 -ffunction-sections -fdata-sections -mfpu=neon-vfpv4'
        make -j"$jobs" install-libs install-headers DESTDIR="$PWD/pkg"
        cp -R pkg/usr/include/libav{codec,util} "$stage/include/"
        cp pkg/usr/lib/libav{codec,util}.a "$stage/lib/"
        touch staged
    )
fi
if [[ ! -f build/openssl-static/staged || ! -s $stage/lib/libcrypto.a || ! -s $stage/lib/libssl.a ]]; then
    echo "Building OpenSSL"
    mkdir -p build/openssl-static
    (
        cd build/openssl-static
        unset CC CXX AR READELF CROSS_COMPILE
        # OpenSSL records compiler flags and engine paths. Use stable target names and DESTDIR.
        export CFLAGS="-O2 -fPIC -ffunction-sections -fdata-sections"
        perl ../../src/openssl-3.5.10/Configure linux-armv4 --cross-compile-prefix="$target-" \
            --prefix=/usr --libdir=lib --openssldir=/etc/ssl no-shared no-module no-async no-tests no-docs
        make -j"$jobs" build_libs
        make DESTDIR="$PWD/pkg" install_dev
        cp -R pkg/usr/include/openssl "$stage/include/"
        cp pkg/usr/lib/lib{ssl,crypto}.a "$stage/lib/"
        touch staged
    )
fi
if [[ ! -s $stage/lib/libopus.a ]]; then
    echo "Building Opus"
    mkdir -p build/opus
    (
        cd build/opus
        "$work/src/opus-1.4/configure" --host="$target" --prefix="$stage" --libdir="$stage/lib" \
            --enable-static --disable-shared --with-pic --disable-doc --disable-extra-programs
        make -j"$jobs"
        make install
    )
fi
cmake_args=(
    -DCMAKE_BUILD_TYPE=Release -DCMAKE_SYSTEM_NAME=Linux -DCMAKE_SYSTEM_PROCESSOR=arm
    -DCMAKE_INSTALL_PREFIX="$stage" -DCMAKE_INSTALL_LIBDIR=lib -DCMAKE_POSITION_INDEPENDENT_CODE=ON
    -DCMAKE_FIND_ROOT_PATH="$stage;$sdk/usr/$target" -DCMAKE_PREFIX_PATH="$stage"
    -DCMAKE_FIND_ROOT_PATH_MODE_PROGRAM=NEVER -DCMAKE_FIND_ROOT_PATH_MODE_LIBRARY=ONLY
    -DCMAKE_FIND_ROOT_PATH_MODE_INCLUDE=ONLY -DCMAKE_FIND_ROOT_PATH_MODE_PACKAGE=ONLY
    -DBUILD_SHARED_LIBS=OFF -DBUILD_TESTING=OFF
)
library() {
    local name=$1 source=$2
    shift 2
    if [[ ! -s $stage/lib/lib$name.a ]]; then
        echo "Building $name"
        cmake -B "build/$name" -S "src/$source" "${cmake_args[@]}" "$@"
        cmake --build "build/$name" -j "$jobs"
        cmake --install "build/$name"
    fi
}
library json-c json-c-json-c-0.17-20230812 -DBUILD_STATIC_LIBS=ON -DBUILD_APPS=OFF -DDISABLE_WERROR=ON
library miniupnpc miniupnp-miniupnpc_2_2_7/miniupnpc -DUPNPC_BUILD_STATIC=ON -DUPNPC_BUILD_SHARED=OFF \
    -DUPNPC_BUILD_TESTS=OFF -DUPNPC_BUILD_SAMPLE=OFF
library event libevent-2.1.12-stable -DEVENT__LIBRARY_TYPE=STATIC -DEVENT__DISABLE_OPENSSL=ON \
    -DEVENT__DISABLE_MBEDTLS=ON -DEVENT__DISABLE_TESTS=ON -DEVENT__DISABLE_REGRESS=ON \
    -DEVENT__DISABLE_SAMPLES=ON -DEVENT__DISABLE_BENCHMARK=ON
source_dir="$work/src/chiaki-$sha"
if [[ ! -e $source_dir/.ready ]]; then
    echo "Preparing chiaki-ng $sha"
    mkdir -p "$source_dir/third-party"
    git -C "$chiaki" archive "$sha" CMakeLists.txt COPYING cmake lib third-party/CMakeLists.txt | tar -xf - -C "$source_dir"
    # Apply to the private archive, never to the user's submodule checkout.
    for patch in "$root"/vidaa/patches/chiaki/*.patch; do
        echo "Applying ${patch##*/}"
        git -C "$source_dir" apply -p1 --whitespace=error "$patch"
    done
    # Build the HTTPS client from a pinned release in the private source snapshot.
    cp -R "$work/src/curl-8.24.0" "$source_dir/third-party/curl"
    for name in "${submodules[@]}"; do
        mkdir -p "$source_dir/third-party/$name"
        git -C "$chiaki/third-party/$name" archive "${revisions[$name]}" | tar -xf - -C "$source_dir/third-party/$name"
    done
    # pthread_clockjoin_np requires glibc >= 2.31. On 2.28 use the same interval on CLOCK_REALTIME.
    python3 - "$source_dir/lib/src/thread.c" <<'PY'
from pathlib import Path
import sys
path = Path(sys.argv[1])
text = path.read_text()
old = """set_timeout(&timeout, timeout_ms);
\tint r = pthread_clockjoin_np(thread->thread, retval, CLOCK_MONOTONIC, &timeout);"""
new = """clock_gettime(CLOCK_REALTIME, &timeout);
\ttimeout.tv_sec += timeout_ms / 1000;
\ttimeout.tv_nsec += (timeout_ms % 1000) * 1000000;
\tif (timeout.tv_nsec >= 1000000000) {
\t\ttimeout.tv_nsec -= 1000000000;
\t\ttimeout.tv_sec++;
\t}
\tint r = pthread_timedjoin_np(thread->thread, retval, &timeout);"""
if text.count(old) != 1:
    raise SystemExit("Review timed join compatibility for this chiaki-ng revision")
path.write_text(text.replace(old, new))
PY
    touch "$source_dir/.ready"
fi
build=$work/build/chiaki-$sha
export NANOPB_PB2_TEMP_DIR=$work/build
cmake -S "$source_dir" -B "$build" "${cmake_args[@]}" \
    -DPROTOC="$bin/protoc" -DPKG_CONFIG_EXECUTABLE="$bin/pkg-config" \
    -DOPENSSL_ROOT_DIR="$stage" -DOPENSSL_USE_STATIC_LIBS=TRUE \
    -DOPENSSL_INCLUDE_DIR="$stage/include" -DOPENSSL_CRYPTO_LIBRARY="$stage/lib/libcrypto.a" \
    -DOPENSSL_SSL_LIBRARY="$stage/lib/libssl.a" \
    -DOpus_INCLUDE_DIRS="$stage/include" -DOpus_LIBRARIES="$stage/lib/libopus.a" \
    -DCHIAKI_ENABLE_GUI=OFF -DCHIAKI_ENABLE_CLI=OFF -DCHIAKI_ENABLE_TESTS=OFF \
    -DCHIAKI_ENABLE_SETSU=OFF -DCHIAKI_ENABLE_STEAMDECK_NATIVE=OFF -DCHIAKI_ENABLE_STEAM_SHORTCUT=OFF \
    -DCHIAKI_ENABLE_FFMPEG_DECODER=OFF -DCHIAKI_ENABLE_PI_DECODER=OFF -DCHIAKI_ENABLE_SPEEX=OFF \
    -DCHIAKI_LIB_ENABLE_OPUS=ON -DCHIAKI_USE_SYSTEM_JERASURE=OFF -DCHIAKI_USE_SYSTEM_NANOPB=OFF \
    -DCHIAKI_USE_SYSTEM_CURL=OFF -Dnanopb_BUILD_GENERATOR=OFF \
    -DCURL_ZLIB=OFF -DCURL_BROTLI=OFF -DCURL_ZSTD=OFF -DUSE_NGHTTP2=OFF -DUSE_LIBIDN2=OFF \
    -DCURL_USE_OPENSSL=ON -DENABLE_THREADED_RESOLVER=ON -DCURL_USE_LIBUV=OFF \
    -DCURL_USE_LIBPSL=OFF -DCURL_USE_LIBSSH2=OFF -DCURL_USE_LIBSSH=OFF -DCURL_USE_GSSAPI=OFF \
    -DENABLE_ARES=OFF -DCURL_DISABLE_LDAP=ON -DCURL_USE_PKGCONFIG=OFF \
    -DCURL_CA_BUNDLE=/etc/ssl/certs/ca-certificates.crt -DCURL_CA_PATH=/etc/ssl/certs -DCURL_CA_FALLBACK=ON \
    -DBUILD_LIBCURL_DOCS=OFF -DBUILD_MISC_DOCS=OFF -DENABLE_CURL_MANUAL=OFF -DPICKY_COMPILER=OFF
cp -R "$source_dir/lib/include/chiaki" "$stage/include/"
cp "$build/lib/include/chiaki/config.h" "$stage/include/chiaki/"
cp -R "$source_dir/third-party/curl/include/curl" "$stage/include/"
cmake --build "$build" -j "$jobs" --target chiaki-lib
archives=(libchiaki.a libcurl.a libjerasure.a libgf_complete.a libprotobuf-nanopb.a)
for name in "${archives[@]}"; do
    archive=$(find "$build" -type f -name "$name" -print -quit)
    cp "$archive" "$stage/lib/$name"
done
archives+=(libjson-c.a libminiupnpc.a libevent.a libopus.a libssl.a libcrypto.a libavcodec.a libavutil.a)
system_libs=(-lpthread -ldl -lrt -lm)
{ printf '@STAGING@/lib/%s ' "${archives[@]}"; echo "${system_libs[*]}"; } > "$stage/link.txt"
cp "$source_dir/COPYING" "$stage/licenses/chiaki-ng.txt"
cp "$source_dir/third-party/curl/COPYING" "$stage/licenses/curl.txt"
cp "$source_dir/third-party/nanopb/LICENSE.txt" "$stage/licenses/nanopb.txt"
for name in gf-complete jerasure; do
    cp "$source_dir/third-party/$name/COPYING" "$stage/licenses/$name.txt"
done
cp src/openssl-3.5.10/LICENSE.txt "$stage/licenses/openssl.txt"
cp src/ffmpeg-8.1.4/COPYING.LGPLv2.1 "$stage/licenses/ffmpeg.txt"
cp downloads/cacert-2026-12-03.pem "$stage/include/vidaa-ca.pem"
cp src/opus-1.4/COPYING "$stage/licenses/opus.txt"
cp src/json-c-json-c-0.17-20230812/COPYING "$stage/licenses/json-c.txt"
cp src/miniupnp-miniupnpc_2_2_7/miniupnpc/LICENSE "$stage/licenses/miniupnpc.txt"
cp src/libevent-2.1.12-stable/LICENSE "$stage/licenses/libevent.txt"

# Test both the exact link line and the entire libchiaki archive. No access to a console.
cat > link.c <<'EOF'
/* link.c - exercise library startup and the client's low resolution profile. */
#include <chiaki/discovery.h>
#include <chiaki/opusdecoder.h>
#include <chiaki/regist.h>
#include <chiaki/session.h>
#include <chiaki/thread.h>
#include <stdio.h>

static void *wait_for_gate(void *gate) {
    if (chiaki_mutex_lock(gate) || chiaki_mutex_unlock(gate)) return NULL;
    return gate;
}

static int check_timed_join(void) {
    ChiakiThread thread;
    ChiakiMutex gate;
    void *result = NULL;
    if (chiaki_mutex_init(&gate, false) || chiaki_mutex_lock(&gate)) return 1;
    if (chiaki_thread_create(&thread, wait_for_gate, &gate)) return 1;
    if (chiaki_thread_timedjoin(&thread, NULL, 5) != CHIAKI_ERR_TIMEOUT) return 1;
    if (chiaki_mutex_unlock(&gate) || chiaki_thread_timedjoin(&thread, &result, 5000)) return 1;
    return result != &gate || chiaki_mutex_fini(&gate) != CHIAKI_ERR_SUCCESS;
}

int main(void) {
    void *volatile symbols[] = {(void *)chiaki_regist_start, (void *)chiaki_session_start,
                               (void *)chiaki_discovery_wakeup, (void *)chiaki_opus_decoder_init};
    ChiakiConnectVideoProfile profile = {0};
    if (!symbols[0] || chiaki_lib_init() != CHIAKI_ERR_SUCCESS) return 1;
    if (check_timed_join()) return 2;
    puts("Timed join timeout and completion OK");
    chiaki_connect_video_profile_preset(&profile, CHIAKI_VIDEO_RESOLUTION_PRESET_720p, CHIAKI_VIDEO_FPS_PRESET_60);
    printf("libchiaki ARMHF %ux%u %u fps\n", profile.width, profile.height, profile.max_fps);
    return !(profile.width == 1280 && profile.height == 720 && profile.max_fps == 60);
}
EOF
read -r -a link < "$stage/link.txt"
args=("${link[@]//@STAGING@/$stage}")
"$CC" -std=gnu11 -O2 -Wall -Wextra -Werror -I"$stage/include" link.c "${args[@]}" -s -Wl,--build-id=none -o link
"$CC" -std=gnu11 -O2 -I"$stage/include" link.c -Wl,--whole-archive "${args[0]}" -Wl,--no-whole-archive \
    "${args[@]:1}" -s -Wl,--build-id=none -o link-whole
"$READELF" -h link-whole | grep 'hard-float ABI'
"$READELF" -l link-whole | grep '/lib/ld-linux-armhf.so.3'
"$READELF" -d link-whole | grep NEEDED
if "$READELF" -d link-whole | grep NEEDED | grep -Ev '\[(lib(c|m|dl|rt|pthread|gcc_s)|ld-linux-armhf)\.so\.[0-9]+\]'; then
    echo "Unexpected shared library" >&2; exit 1
fi
latest=$("$READELF" -V link-whole | grep -Eo 'GLIBC_[0-9.]+' | sort -Vu | tail -1)
echo "Newest glibc symbol: $latest"
[[ $(printf '%s\n' "$latest" GLIBC_2.28 | sort -V | tail -1) == GLIBC_2.28 ]]
if [[ -n ${QEMU_ARM:-} ]]; then
    timeout 30 "$QEMU_ARM" -L "$sdk/usr/$target" ./link
fi
if grep -aFl "$work" "${archives[@]/#/$stage/lib/}"; then
    echo "Build path leaked into a target archive" >&2; exit 1
fi
if [[ -s $out/work-dir && $(<"$out/work-dir") == "$work" ]] && python3 -B "$state" check 2>/dev/null; then
    echo "Verified $out"
    exit 0
fi
snapshot=$(mktemp -d "$out/.stage.XXXXXXXX")
mkdir -p "$snapshot/lib"
rsync -r "$stage/include/" "$snapshot/include/"
rsync -r "$stage/licenses/" "$snapshot/licenses/"
for name in "${archives[@]}"; do
    cp "$stage/lib/$name" "$snapshot/lib/"
done
cp "$stage/link.txt" "$snapshot/"
printf '%s\n' "$work" > "$snapshot/work-dir"
python3 -B "$state" publish "$key" "$snapshot"
echo "Staged $out"
