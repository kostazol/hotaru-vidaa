#!/usr/bin/env bash
# vidaa/test.sh - Linux behaviour tests and ARM validation. No real console or TV interaction.
set -euo pipefail
cd "$(dirname "$0")/.."
ulimit -c 0
source vidaa/check_inputs.sh
out=out/vidaa
tests=$(mktemp -d "$work/check.XXXXXXXX")
common=(-O2 -Wall -Wextra -Werror)
compile_queue_test() {
    local compiler=$1 suffix=$2
    "$compiler" -std=c11 "${common[@]}" -pthread -Ividaa/compat -c src/media/feeder.c -o "$tests/feeder$suffix.o"
    "$compiler" -std=c11 "${common[@]}" -pthread vidaa/test_hotaru_queue.c vidaa/hotaru_queue.c \
        "$tests/feeder$suffix.o" -o "$tests/queue$suffix"
}
compile_queue_test cc ""
cc -std=c11 "${common[@]}" -I"$out" vidaa/test_model.c vidaa/model.c vidaa/diagnostics.c vidaa/settings.c -o "$tests/model"
cc -std=c11 "${common[@]}" -I"$out" -DHOTARU_LAYOUT_TEST vidaa/test_draw.c vidaa/draw.c vidaa/diagnostics.c src/vendor/qrcodegen.c -o "$tests/draw"
for unit in panel panel_edid media annexb display pad phone storage pacer; do
    cc -std=c11 "${common[@]}" -isystem "$deps/include" "vidaa/test_$unit.c" -ldl -o "$tests/$unit"
done
cc -std=c11 "${common[@]}" -pthread vidaa/test_dualsense.c src/input/dstrigger.c -ldl -o "$tests/dualsense"
c++ -std=c++17 "${common[@]}" -pthread vidaa/test_rx.cpp -o "$tests/rx"
c++ -std=c++14 "${common[@]}" -isystem "$work/boost/usr/include" vidaa/test_lifecycle.cpp -ldl -o "$tests/lifecycle"
for unit in lookup psn lanlog; do
    cc -std=c11 "${common[@]}" -I"$out" -isystem "$deps/include" "vidaa/test_$unit.c" -o "$tests/$unit" \
        -l:libcurl.so.4 -l:libjson-c.so.5 -lcrypto
done
for unit in rx queue model storage display panel panel_edid media annexb pacer pad dualsense lifecycle lookup phone psn lanlog; do "$tests/$unit"; done
"$tests/draw" dump
python3 -B - <<'PY'
from pathlib import Path
from PIL import Image
for p in Path("out/vidaa").glob("*.bgra"):
    h = int(p.stem.split("-")[-1])
    Image.frombytes("RGBA", (h*16//9, h), p.read_bytes(), "raw", "BGRA").save(p.with_suffix(".png"))
PY
python3 -B -m unittest discover -s vidaa -p 'test_*.py'
# shellcheck source=/dev/null
source "$work/env.sh"
qemu=("${QEMU_ARM:-qemu-arm}" -L "$SYSROOT/usr/arm-linux-gnueabihf")
read -r -a libs < "$deps/link.txt"
# Run the 0.1.10 profile upgrade against the real settings reader and Core.
"$CC" -std=gnu11 "${common[@]}" vidaa/test_core_bridge.c vidaa/settings.c -L"$out" -lhotaru-core \
    -Wl,-rpath,"$PWD/$out" -o "$tests/core-arm"
compile_queue_test "$CC" -arm
"$CC" -std=gnu11 "${common[@]}" -isystem "$deps/include" \
    vidaa/test_remote.c vidaa/settings.c vidaa/hotaru_queue.c vidaa/dualsense.c \
    src/input/haptic.c src/input/dstrigger.c "$tests/feeder-arm.o" \
    -o "$tests/session-arm" "$deps/lib/libopus.a" -lpthread -ldl -lm
"$CC" -std=c11 "${common[@]}" -I"$out" vidaa/test_model.c vidaa/model.c vidaa/diagnostics.c vidaa/settings.c -o "$tests/model-arm"
"$CC" -std=gnu11 "${common[@]}" -isystem "$deps/include" vidaa/test_software.c vidaa/software.c \
    -o "$tests/software-arm" "${libs[@]//@STAGING@/$deps}"
"$CXX" -std=c++17 "${common[@]}" -pthread vidaa/test_rx.cpp -o "$tests/rx-arm"
"$CXX" -std=c++14 "${common[@]}" -isystem "$work/boost/usr/include" vidaa/test_lifecycle.cpp -ldl -o "$tests/lifecycle-arm"
for unit in panel panel_edid media annexb display pad phone storage pacer; do
    "$CC" -std=c11 "${common[@]}" -isystem "$deps/include" "vidaa/test_$unit.c" -ldl -o "$tests/$unit-arm"
done
"$CC" -std=c11 "${common[@]}" -pthread vidaa/test_dualsense.c src/input/dstrigger.c -ldl -o "$tests/dualsense-arm"
for unit in lookup psn lanlog; do
    "$CC" -std=c11 "${common[@]}" -I"$out" -isystem "$deps/include" "vidaa/test_$unit.c" -o "$tests/$unit-arm" \
        "${libs[@]//@STAGING@/$deps}"
done
# qemu -L redirects open("/") into its sysroot but creates /tmp fixtures on
# the host. Invoke the target loader explicitly so openat walks the same tree.
lib="$SYSROOT/usr/arm-linux-gnueabihf/lib"
for unit in model storage core; do
    "${QEMU_ARM:-qemu-arm}" -L / "$lib/ld-linux-armhf.so.3" --library-path "$lib" "$tests/$unit-arm"
done
for unit in rx queue display panel panel_edid media annexb pacer software pad dualsense lifecycle session lookup phone psn lanlog; do "${qemu[@]}" "$tests/$unit-arm"; done
"${qemu[@]}" "$out/hotaru" --version
rc=0
"${qemu[@]}" "$out/hotaru" || rc=$?
[[ $rc == 10 ]] || { echo "Expected no TV runtime, got $rc"; exit 1; }
echo "PASS: ARM executable handles missing AppManager"
