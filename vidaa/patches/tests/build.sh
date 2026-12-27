#!/usr/bin/env bash
# Usage: bash build.sh PATCHED_CHIAKI_TREE OUTPUT CC INCLUDES... LIBRARIES...
# Run OUTPUT natively or under qemu. No console or network connection is used.
set -euo pipefail
src=$1/lib/src
out=$2
cc=$3
shift 3
here=$(dirname "$0")

# Exercise the real session thread with the initial network request stubbed.
# This function is static, so --wrap cannot interpose it. Fail on source drift.
awk '
  /^static ChiakiErrorCode session_thread_request_session\(.*\)$/ {
    print
    print "{ return CHIAKI_ERR_SUCCESS; }"
    inside = 1
    count++
    next
  }
  inside && /^}$/ { inside = 0; next }
  !inside { print }
  END { if (inside || count != 1) exit 1 }
' "$src/session.c" > "$out-session.c"

wrap=()
for symbol in chiaki_ctrl_start chiaki_ctrl_join chiaki_ctrl_set_login_pin \
              chiaki_takion_connect chiaki_takion_close chiaki_takion_send_message_data \
              chiaki_takion_send_congestion chiaki_congestion_control_start \
              chiaki_frame_processor_flush stream_connection_send_corrupt_frame; do
    wrap+=("-Wl,--wrap=$symbol")
done
"$cc" -std=gnu11 -O2 -pthread -I"$src" "$out-session.c" "$here/test_session.c" \
    "$here/test_media.c" "${wrap[@]}" -o "$out" "$@"
