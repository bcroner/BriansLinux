#!/bin/sh
# SPDX-License-Identifier: Apache-2.0 OR GPL-3.0-only
# Runs a real Wayland session with Weston's headless backend. Exit status 77 = skipped.
set -eu
session=$1
command -v weston >/dev/null || { echo "weston isn't installed, skipping"; exit 77; }
d=$(mktemp -d); trap 'rm -rf "$d"' EXIT
mkdir -m 700 "$d/rt"
cat > "$d/conf" <<X
Compositor=/no/such/compositor
Compositor=$(command -v weston) --backend=headless-backend.so --idle-time=0
Daemon=/no/such/daemon
Daemon=/bin/sh -c 'env > $d/env; exec sleep 1000'
X
XDG_RUNTIME_DIR=$d/rt "$session" --config "$d/conf" > "$d/out" 2>&1 & pid=$!
i=0; until [ -s "$d/env" ]; do
    i=$((i + 1)); [ $i -lt 300 ] || { cat "$d/out"; echo "[FAIL] session didn't come up"; kill $pid; exit 1; }; sleep 0.1
done
grep -q '^WAYLAND_DISPLAY=wayland-' "$d/env"
grep -q '^XDG_SESSION_TYPE=wayland$' "$d/env"
grep -q 'daemon isn.t installed, skipping' "$d/out"
kill $pid; wait $pid
[ -z "$(pgrep -f "$d/env" || true)" ] || { echo "[FAIL] a daemon outlived the session"; exit 1; }
echo "[PASS] brians-session runs a Wayland session on $(weston --version)"
