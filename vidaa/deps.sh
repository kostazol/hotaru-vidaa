#!/usr/bin/env bash
# vidaa/deps.sh - isolated Linux x86_64 -> ARMv7hf build, for Ubuntu 24.04 or WSL Ubuntu.
# Run with: bash vidaa/deps.sh. The C libraries come from deps.lock.
# Only unpack build tools into a private work tree. No host package installation or root.
set -euo pipefail
umask 077
export LC_ALL=C SOURCE_DATE_EPOCH=1704067200 PYTHONDONTWRITEBYTECODE=1
root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd -P)
python3 -B "$root/vidaa/hotaru.py" check
state=$root/vidaa/deps_state.py
key=$(python3 -B "$state" key)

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
export CC="$bin/$target-gcc" CXX="$bin/$target-g++" AR="$bin/$target-ar" READELF="$bin/$target-readelf"
export SYSROOT="$sdk" CROSS_COMPILE="$bin/$target-"
EOF
# shellcheck source=/dev/null
source "$work/env.sh"
cmake --version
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
# Core already provides the pairing, transport and FEC implementations.
library curl curl-8.24.0 -DBUILD_STATIC_LIBS=ON -DBUILD_CURL_EXE=OFF -DHTTP_ONLY=ON \
    -DENABLE_WEBSOCKETS=ON -DOPENSSL_ROOT_DIR="$stage" -DOPENSSL_USE_STATIC_LIBS=TRUE \
    -DCURL_ZLIB=OFF -DCURL_BROTLI=OFF -DCURL_ZSTD=OFF -DUSE_NGHTTP2=OFF -DUSE_LIBIDN2=OFF \
    -DCURL_USE_OPENSSL=ON -DENABLE_THREADED_RESOLVER=ON -DCURL_USE_LIBUV=OFF \
    -DCURL_USE_LIBPSL=OFF -DCURL_USE_LIBSSH2=OFF -DCURL_USE_LIBSSH=OFF -DCURL_USE_GSSAPI=OFF \
    -DENABLE_ARES=OFF -DCURL_DISABLE_LDAP=ON -DCURL_USE_PKGCONFIG=OFF \
    -DCURL_CA_BUNDLE=/etc/ssl/certs/ca-certificates.crt -DCURL_CA_PATH=/etc/ssl/certs -DCURL_CA_FALLBACK=ON \
    -DBUILD_LIBCURL_DOCS=OFF -DBUILD_MISC_DOCS=OFF -DENABLE_CURL_MANUAL=OFF -DPICKY_COMPILER=OFF
archives=(libcurl.a libjson-c.a libopus.a libssl.a libcrypto.a libavcodec.a libavutil.a)
system_libs=(-lpthread -ldl -lrt -lm)
{ printf '@STAGING@/lib/%s ' "${archives[@]}"; echo "${system_libs[*]}"; } > "$stage/link.txt"
cp src/curl-8.24.0/COPYING "$stage/licenses/curl.txt"
cp src/openssl-3.5.10/LICENSE.txt "$stage/licenses/openssl.txt"
cp src/ffmpeg-8.1.4/COPYING.LGPLv2.1 "$stage/licenses/ffmpeg.txt"
cp downloads/cacert-2026-12-03.pem "$stage/include/vidaa-ca.pem"
cp src/opus-1.4/COPYING "$stage/licenses/opus.txt"
cp src/json-c-json-c-0.17-20230812/COPYING "$stage/licenses/json-c.txt"

# Link the same C dependencies as the TV client and exercise their public APIs offline.
cat > link.c <<'EOF'
#include <curl/curl.h>
#include <opus/opus.h>
#include <json-c/json.h>
#include <libavcodec/avcodec.h>
#include <stdio.h>
#include <string.h>

int main(void) {
    const curl_version_info_data *info = curl_version_info(CURLVERSION_NOW);
    if (!info || !(info->features & CURL_VERSION_SSL)) return 1;
    const char *required[] = {"http", "https", "ws", "wss"};
    for (size_t i = 0; i < sizeof(required) / sizeof(*required); ++i) {
        const char *const *p = info->protocols;
        while (*p && strcmp(*p, required[i])) ++p;
        if (!*p) return 2;
    }
    if (!avcodec_find_decoder(AV_CODEC_ID_H264)) return 3;
    printf("ARMHF curl %s, %s, json-c %s, H.264\n", info->version, opus_get_version_string(), json_c_version());
    return 0;
}
EOF
read -r -a link < "$stage/link.txt"
args=("${link[@]//@STAGING@/$stage}")
"$CC" -std=gnu11 -O2 -Wall -Wextra -Werror -I"$stage/include" link.c "${args[@]}" -s -Wl,--build-id=none -o link
"$READELF" -h link | grep 'hard-float ABI'
"$READELF" -l link | grep '/lib/ld-linux-armhf.so.3'
"$READELF" -d link | grep NEEDED
if "$READELF" -d link | grep NEEDED | grep -Ev '\[(lib(c|m|dl|rt|pthread|gcc_s)|ld-linux-armhf)\.so\.[0-9]+\]'; then
    echo "Unexpected shared library" >&2; exit 1
fi
latest=$("$READELF" -V link | grep -Eo 'GLIBC_[0-9.]+' | sort -Vu | tail -1)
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
