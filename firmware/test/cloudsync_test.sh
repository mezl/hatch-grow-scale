#!/usr/bin/env bash
# Cloud-sync end-to-end test — needs the device on the network (not the host-only
# suite in run.sh).
#
#   firmware/test/cloudsync_test.sh [host]        default hatch-grow.local
#
# Drives the firmware's own 'synctest' command over the log port: it creates a
# weigh-in in the Hatch cloud and deletes it again, so it proves the whole path
# (TLS -> login -> member lookup -> create -> delete) without leaving a record
# behind.
#
# It also asserts a FREE-HEAP FLOOR, which is the test that matters. Cloud sync
# broke once because the LVGL heap was raised 64 -> 112 KB as a static array,
# leaving 29 KB free with a 19 KB largest block — far too little for a TLS
# handshake. The symptom was "login http -1", a bare connect error that looks
# nothing like memory pressure and took a device measurement to explain. A
# functional check alone would have gone on passing right up until the margin
# ran out, so the margin itself is asserted here.
set -uo pipefail

HOST="${1:-hatch-grow.local}"
MIN_FREE=60000          # bytes; failing state measured 29,556 / working 139,792
MIN_BLOCK=40000         # largest contiguous block; failing 19,444 / working 81,908
LOG="$(mktemp)"
trap 'rm -f "$LOG"' EXIT

fail=0
say() { printf '%s\n' "$*"; }
chk() { if [ "$1" = ok ]; then say "  PASS  $2"; else say "  FAIL  $2"; fail=1; fi; }

say "== cloud sync: $HOST =="
# The link to the scale is lossy (see docs/POWER_AND_STABILITY.md — weak 2.4 GHz
# at its location, OTA fails about 1 in 4). A single ping drops often enough that
# it once had me declaring a healthy device bricked; retry before believing it.
reachable=0
for _ in 1 2 3 4 5 6; do
  if ping -c1 -W2 "$HOST" >/dev/null 2>&1; then reachable=1; break; fi
  sleep 2
done
if [ "$reachable" = 0 ]; then
  say "  FAIL  device unreachable after 6 tries — cannot test"
  exit 1
fi

# Attach, fire synctest, then hold the socket while it runs (TLS on this link is
# not fast). nc does not exit on stdin EOF, so timeout bounds it; `|| true` keeps
# that expected non-zero from tripping pipefail.
# A cold token means THREE TLS handshakes (login, member, create) before the
# create result appears, and each is slow on this link — 26 s truncated the log
# mid-run and read as a failure, and so did 45 s once the link degraded. The
# record WAS created and deleted both times; only the log window was short. When
# this fails, check the Hatch account before believing the sync is broken.
{ sleep 2; echo "synctest"; sleep 90; } | timeout -k 3 97 nc "$HOST" 2323 > "$LOG" 2>&1 || true

grep -q "cloud synctest queued" "$LOG" && chk ok "synctest accepted" || chk no "synctest accepted"
# Login only happens when the cached token is empty, so a run that reuses a good
# token legitimately shows no login line — what must hold is that an authenticated
# request got through.
grep -qE "\[cloud\] (login ok|member=[0-9]+)" "$LOG" || grep -q "created id=" "$LOG" \
  && chk ok "TLS + authenticated request" || chk no "TLS + authenticated request"
# id=0 means the server declined it: 200 with no record. Demand a real id.
grep -qE "\[cloud\] weight [0-9-]+ g created id=[1-9][0-9]*" "$LOG" \
  && chk ok "weigh-in created (real id)" || chk no "weigh-in created (real id)"
grep -qE "\[cloud\] weight delete id=[0-9]+ http 200" "$LOG" \
  && chk ok "test weigh-in cleaned up" || chk no "test weigh-in cleaned up"

# Heap headroom at the moment of the TLS request — the regression guard.
read -r free block < <(grep -oE "heap free=[0-9]+ largest=[0-9]+" "$LOG" | head -1 \
                       | grep -oE "[0-9]+" | tr '\n' ' ')
if [ -n "${free:-}" ]; then
  say "  ---   heap at TLS time: free=${free} largest=${block}"
  [ "$free"  -ge "$MIN_FREE"  ] && chk ok "free heap >= ${MIN_FREE}"     || chk no "free heap >= ${MIN_FREE} (got ${free})"
  [ "$block" -ge "$MIN_BLOCK" ] && chk ok "largest block >= ${MIN_BLOCK}" || chk no "largest block >= ${MIN_BLOCK} (got ${block})"
else
  chk no "heap reading present in the log"
fi

say ""
[ "$fail" = 0 ] && say "cloud sync OK" || { say "CLOUD SYNC FAILED"; sed -n '1,40p' "$LOG"; }
exit "$fail"
