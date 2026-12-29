#!/usr/bin/env bash
# Build a separate C++23 Remote Play engine for ARMv7 using a glibc 2.28 target.
set -euo pipefail
cd "$(dirname "$0")/.."
root=$PWD
work=${HOTARU_CORE_WORK:-/tmp/hotaru-core-vidaa}
mkdir -p "$work"
work=$(realpath "$work")
exec 8> "$work/build.lock"
flock -n 8 || { echo 'Core build already running' >&2; exit 1; }
zig_version=0.17.1
zig_sha=3581863e3cbcfd0fce0efc682ce7e9e93da96668a977791d356a26d2a7e9b17a
zig_archive=zig-x86_64-linux-$zig_version.tar.xz
if [[ ! -s $work/$zig_archive ]]; then
    curl --proto '=https' --proto-redir '=https' -fsSL --retry 3 \
        "https://ziglang.org/download/$zig_version/$zig_archive" -o "$work/$zig_archive.tmp"
    mv "$work/$zig_archive.tmp" "$work/$zig_archive"
fi
echo "$zig_sha  $work/$zig_archive" | sha256sum -c
zig="$work/${zig_archive%.tar.xz}/zig"
[[ -x $zig ]] || tar -xJf "$work/$zig_archive" -C "$work"
export ZIG_GLOBAL_CACHE_DIR="$work/global-cache" ZIG_LOCAL_CACHE_DIR="$work/local-cache"

sha=$(git rev-parse :chiaki-ng-core)
[[ $(git -C chiaki-ng-core rev-parse HEAD) == "$sha" ]] || { echo 'Core checkout differs from the gitlink' >&2; exit 1; }
# Archive the indexed commit, so local submodule edits cannot affect the build.
source_dir="$work/src-$sha"
if [[ ! -d $source_dir ]]; then
    mkdir "$source_dir"
    git -C chiaki-ng-core archive "$sha" | tar -xf - -C "$source_dir"
fi
patchset=$(cd "$root/vidaa/patches/core" && sha256sum *.patch | sha256sum | cut -d' ' -f1)
if [[ ! -f $source_dir/.vidaa-patches ]]; then
    for patchfile in "$root"/vidaa/patches/core/*.patch; do
        patch --batch --forward -p1 -d "$source_dir" < "$patchfile"
    done
    printf '%s\n' "$patchset" > "$source_dir/.vidaa-patches"
elif [[ $(cat "$source_dir/.vidaa-patches") != "$patchset" ]]; then
    echo 'Core patch set changed; use a new HOTARU_CORE_WORK directory.' >&2
    exit 1
fi
deps=$(realpath out/vidaa-deps)
[[ -s $deps/lib/libcrypto.a && -s $deps/lib/libcurl.a ]] || { echo 'Run vidaa/deps.sh for C dependencies first' >&2; exit 1; }
source "$(cat "$deps/work-dir")/env.sh"
old_cc=$CC
unset CC CXX
qemu=${QEMU_ARM:-qemu-arm}
mkdir -p "$work/empty-pkgconfig"
export PKG_CONFIG_LIBDIR="$work/empty-pkgconfig"
unset PKG_CONFIG_PATH
cat > "$work/curl-protocols.c" <<'EOF'
#include <curl/curl.h>
#include <stdio.h>
int main(void) {
    const curl_version_info_data *v = curl_version_info(CURLVERSION_NOW);
    puts(v->version);
    for (const char *const *p = v->protocols; *p; ++p) puts(*p);
    return 0;
}
EOF
"$old_cc" -I"$deps/include" "$work/curl-protocols.c" -o "$work/curl-protocols" \
    "$deps/lib/libcurl.a" "$deps/lib/libssl.a" "$deps/lib/libcrypto.a" -lpthread -ldl -lrt -lm
"$qemu" -L "$SYSROOT/usr/arm-linux-gnueabihf" "$work/curl-protocols" > "$work/curl-info"
for protocol in http https ws wss; do grep -qx "$protocol" "$work/curl-info"; done
mkdir -p "$work/bin"
cat > "$work/bin/curl-config" <<EOF
#!/bin/sh
case "\$1" in
  --version) echo "libcurl \$(head -1 '$work/curl-info')";;
  --protocols) tail -n +2 '$work/curl-info' | tr '[:lower:]' '[:upper:]';;
  --feature) printf 'WS\\nWSS\\n';; # CMake 3.28 classifies these as features.
  *) exit 1;;
esac
EOF
chmod +x "$work/bin/curl-config"
for tool in cc c++; do
    cat > "$work/bin/zig-$tool" <<EOF
#!/bin/sh
exec "$zig" $tool -target arm-linux-gnueabihf.2.28 -mcpu=cortex_a7 "\$@"
EOF
    chmod +x "$work/bin/zig-$tool"
done
cat > "$work/toolchain.cmake" <<EOF
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR armv7l)
set(CMAKE_C_COMPILER "$work/bin/zig-cc")
set(CMAKE_CXX_COMPILER "$work/bin/zig-c++")
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_C_FLAGS_INIT "-fvisibility=hidden -ffunction-sections -fdata-sections")
set(CMAKE_CXX_FLAGS_INIT "-fvisibility=hidden -ffunction-sections -fdata-sections")
set(CMAKE_FIND_ROOT_PATH "$deps")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
EOF
# The C libraries were built against the same ABI. Do not select host libraries.
build="$work/build-$sha"
cmake -S "$source_dir" -B "$build" -DCMAKE_TOOLCHAIN_FILE="$work/toolchain.cmake" \
    -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF -DLIBCHIAKING_COMMIT="${sha:0:12}" \
    -DLIBCHIAKING_CLOUD=OFF -DLIBCHIAKING_KAKUSAN=OFF -DLIBCHIAKING_MINIUPNPC=OFF \
    -DLIBCHIAKING_LIBDATACHANNEL=OFF -DLIBCHIAKING_MEDIA_OPUS=OFF \
    -DLIBCHIAKING_CRYPTO_OPENSSL=ON -DLIBCHIAKING_CURL=ON \
    -DOPENSSL_ROOT_DIR="$deps" -DOPENSSL_USE_STATIC_LIBS=TRUE \
    -DOPENSSL_INCLUDE_DIR="$deps/include" -DOPENSSL_CRYPTO_LIBRARY="$deps/lib/libcrypto.a" \
    -DOPENSSL_SSL_LIBRARY="$deps/lib/libssl.a" -DCURL_INCLUDE_DIR="$deps/include" \
    -DCURL_LIBRARY="$deps/lib/libcurl.a" -DCURL_NO_CURL_CMAKE=ON \
    -DCURL_CONFIG_EXECUTABLE="$work/bin/curl-config"
cmake --build "$build" --target libchiaking_chiaki_ng -j "${CORE_JOBS:-4}"
printf '%s\n' "$build" > "$work/core-build-dir"
