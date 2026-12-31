#!/bin/sh
# SPDX-License-Identifier: Apache-2.0 OR GPL-3.0-only
# Runs brians-init as an ordinary supervisor and pushes real processes through it.
set -eu
init=$1 ctl=$2
d=$(mktemp -d); u=$d/units; mkdir "$u"
trap 'kill "$pid" 2>/dev/null || true; rm -rf "$d"' EXIT
fail() { echo "[FAIL] $1"; cat "$d/out"; exit 1; }
c() { "$ctl" --run-dir "$d/run" "$@"; }
is() { c status | grep -q "^$1 $2 " || { c status; fail "$1 should be $2"; }; }
wait_for() { # unit state
    i=0
    until c status 2>/dev/null | grep -q "^$1 $2 "; do
        i=$((i + 1)); [ $i -lt 100 ] || { c status; fail "$1 never became $2"; }; sleep 0.1
    done
}
unit() { cat > "$u/$1.unit"; }
unit first <<X
Type=oneshot
Exec=/bin/sh -c 'sleep 0.3; echo first >> $d/order'
X
unit second <<X
After=first
Exec=/bin/sh -c 'echo second >> $d/order; exec sleep 1000'
X
unit ready <<X
Type=notify
Requires=second
Exec=/bin/sh -c 'sleep 0.2; eval "echo READY=1 >&\$NOTIFY_FD"; exec sleep 1000'
X
unit never-ready <<X
Type=notify
StartTimeout=1
Exec=/bin/sleep 1000
X
unit broken <<X
Type=oneshot
Exec=/bin/false
X
unit needs-broken <<X
Requires=broken
Exec=/bin/sleep 1000
X
unit missing-exec <<X
Exec=/no/such/program
X
unit crasher <<X
Restart=on-failure
Exec=/bin/sh -c 'echo x >> $d/crashes; exit 3'
X
unit conditional <<X
ConditionPathExists=/no/such/file
Exec=/bin/sleep 1000
X
unit stubborn <<X
StopTimeout=1
Exec=/bin/sh -c 'trap "" TERM; touch $d/stubborn; while :; do sleep 0.1; done'
X
unit orphans <<X
Type=oneshot
Exec=/bin/sh -c '(sleep 0.2 &) ; exit 0'
X
printf 'Exec=relative\n' > "$u/invalid.unit"

"$init" --supervise "$u" --run-dir "$d/run" > "$d/out" 2>&1 & pid=$!
wait_for ready up
wait_for never-ready failed
wait_for crasher failed
[ "$(cat "$d/order")" = "$(printf 'first\nsecond')" ] || fail "start order"
is first 'done'; is second up; is broken failed; is needs-broken skipped
is missing-exec failed; is conditional skipped
[ "$(wc -l < "$d/crashes")" -eq 5 ] || fail "restart limit"
grep -q 'ignoring unit: invalid' "$d/out" || fail "invalid unit not reported"

# a killed service without Restart= stays down, and can be started again
kill -9 "$(c status | sed -n 's/^second up pid=\([0-9]*\).*/\1/p')"
wait_for second failed
c start second; wait_for second up
old=$(c status | grep '^second'); c restart second; sleep 0.5; is second up
[ "$old" != "$(c status | grep '^second')" ] || fail "restart kept the old process"
c stop second; wait_for second stopped
c start nonsense 2>/dev/null && fail "started a unit that doesn't exist"

# no zombies are left behind
# shellcheck disable=SC2009 # pgrep has no portable way to match a state
ps -o stat= --ppid "$pid" | grep -q Z && fail "zombies"

while [ ! -e "$d/stubborn" ]; do sleep 0.1; done
kill -TERM "$pid"
i=0; while kill -0 "$pid" 2>/dev/null; do i=$((i + 1)); [ $i -lt 80 ] || fail "didn't shut down"; sleep 0.1; done
wait "$pid" || fail "exit status"
grep -q 'stubborn ignored SIGTERM' "$d/out" || fail "stubborn service not killed"
pgrep -f "$d/stubborn" >/dev/null && fail "a service survived"
echo "[PASS] brians-init supervises real processes"
