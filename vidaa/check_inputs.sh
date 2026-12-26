#!/usr/bin/env bash
# Source from the fork root. Hold a shared lock while compiling against this dependency set.
deps=out/vidaa-deps
python3 -B vidaa/hotaru.py check
[[ -f $deps/.build.lock ]] || { echo "Run bash vidaa/deps.sh first" >&2; exit 1; }
exec 9< "$deps/.build.lock"
flock -sn 9 || { echo "Dependencies are being updated" >&2; exit 1; }
LANPAD_DEPS_OUT="$PWD/$deps" python3 -B vidaa/deps_state.py check
work=$(cat "$deps/work-dir")
[[ -O "$work" && ! -L "$work" && $(stat -c %a "$work") == 700 ]] || {
    echo "Missing private build directory. Run bash vidaa/deps.sh" >&2; exit 1
}
