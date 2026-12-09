#!/usr/bin/env python3
"""Backfill the scale's growth record from the Hatch cloud.

The scale's growth record (dayhist.h -- one weight a day, 400 days, NVS
`dhist`) is derived from the on-device weigh-in log, and the log is 40 rows.
So the record can only ever start the day the log's oldest surviving row was
weighed. The Hatch cloud, though, has every weigh-in the app ever saw --
including the weeks before this scale existed.

This reads the cloud's whole history, takes each day's MEDIAN (the same
statistic wlog_compact() and dhSyncFromLog() settle on, so backfilled days and
recorded days are the same kind of number), and prints `dhput` lines for the
scale's log port:

    python3 tools/hatch_backfill.py                 # just look
    python3 tools/hatch_backfill.py --send          # write them to the scale

Days the scale already has are skipped by default: its own weigh-ins are what
the Weights tab shows, and dhSyncFromLog() would overwrite an imported value
with the log's one anyway. --overwrite takes the cloud's value instead.

Credentials come from firmware/include/secrets.h (HATCH_EMAIL / HATCH_PASS) or
from $HATCH_EMAIL / $HATCH_PASSWORD. Nothing is ever printed.
"""
from __future__ import annotations

import argparse
import collections
import json
import os
import re
import socket
import statistics
import sys
import time
import urllib.request

BASE = "https://data.hatchbaby.com"
SECRETS = os.path.join(os.path.dirname(__file__), "..", "firmware", "include", "secrets.h")
UA = "okhttp/4.9.0"


def _secret(name: str) -> str | None:
    try:
        txt = open(SECRETS).read()
    except OSError:
        return None
    m = re.search(r'#define\s+%s\s+"([^"]*)"' % name, txt)
    return m.group(1) if m else None


def _req(method: str, path: str, body=None, token: str | None = None):
    data = json.dumps(body).encode() if body is not None else None
    r = urllib.request.Request(BASE + path, data=data, method=method)
    r.add_header("Content-Type", "application/json")
    r.add_header("User-Agent", UA)
    if token:
        r.add_header("X-HatchBaby-Auth", token)
    with urllib.request.urlopen(r, timeout=30) as resp:
        return resp.status, json.loads(resp.read())


def cloud_days() -> dict[str, int]:
    """{'YYYY-MM-DD': grams} -- each day's median of the non-deleted weigh-ins."""
    email = os.environ.get("HATCH_EMAIL") or _secret("HATCH_EMAIL") or _secret("HATCH_USER")
    pw = os.environ.get("HATCH_PASSWORD") or _secret("HATCH_PASS") or _secret("HATCH_PASSWORD")
    if not email or not pw:
        sys.exit("no Hatch credentials: set HATCH_EMAIL/HATCH_PASSWORD or put them in secrets.h")

    _, d = _req("POST", "/public/v1/login", body={"email": email, "password": pw})
    # The token is top level, NOT under payload -- payload is the member record.
    token = d.get("token") or (d.get("payload") or {}).get("token")
    if not token:
        sys.exit("login failed: %s" % d.get("message"))

    _, d = _req("GET", "/service/app/refresh/v1/extendedMemberData", token=token)
    p = d.get("payload") or {}
    babies = (p.get("member") or p).get("babies") or []
    if not babies:
        sys.exit("no babies on this account")

    by_day: dict[str, list[float]] = collections.defaultdict(list)
    for b in babies:
        # since=0 is the whole history; weigh-ins are not in extendedMemberData.
        _, d2 = _req("GET", "/service/app/refresh/v3/fetch/%s/0" % b.get("id"), token=token)
        for rec in (d2.get("payload") or {}).get("weights") or []:
            if rec.get("deleted"):
                continue
            t, w = rec.get("measurementTime"), rec.get("weight")
            if t and w:
                by_day[t[:10]].append(float(w))
    return {k: round(statistics.median(sorted(v))) for k, v in sorted(by_day.items())}


def log_cmd(host: str, cmds: list[str], settle: float = 3.0) -> str:
    s = socket.create_connection((host, 2323), timeout=10)
    s.settimeout(settle)
    out = b""

    def drain(sec: float):
        nonlocal out
        end = time.time() + sec
        while time.time() < end:
            try:
                b = s.recv(8192)
            except socket.timeout:
                break
            if not b:
                break
            out += b

    drain(1.5)          # the banner, and anything the panel was mid-way through logging
    out = b""
    for c in cmds:
        s.sendall(c.encode() + b"\n")
        drain(settle)
        time.sleep(0.2)
    s.close()
    return out.decode(errors="replace")


def device_days(host: str) -> dict[str, int]:
    """What the scale already holds, read back from `dhshow`."""
    text = log_cmd(host, ["dhshow"])
    out: dict[str, int] = {}
    for ln in text.splitlines():
        m = re.match(r"\s+(\d{4}-\d{2}-\d{2})\s+(\d+)\s*$", ln)
        if m:
            out[m.group(1)] = int(m.group(2))
    return out


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--host", default=os.environ.get("HIL_HOST", "hatch-grow.local"),
                    help="the scale's address (mDNS is flaky; an IP is safer)")
    ap.add_argument("--send", action="store_true", help="write the days to the scale")
    ap.add_argument("--overwrite", action="store_true",
                    help="also re-send days the scale already has")
    ap.add_argument("--per-line", type=int, default=9,
                    help="date/gram pairs per dhput (the log port reads one line at a time)")
    a = ap.parse_args()

    cloud = cloud_days()
    print("cloud: %d days, %s -> %s" % (len(cloud), min(cloud), max(cloud)), file=sys.stderr)

    have = device_days(a.host)
    print("scale: %d days%s" % (len(have),
          (", %s -> %s" % (min(have), max(have))) if have else ""), file=sys.stderr)

    todo = {k: v for k, v in cloud.items() if a.overwrite or k not in have}
    if not todo:
        print("nothing to add", file=sys.stderr)
        return
    pairs = ["%s %d" % (k, todo[k]) for k in sorted(todo)]
    lines = ["dhput " + " ".join(pairs[i:i + a.per_line])
             for i in range(0, len(pairs), a.per_line)]

    if not a.send:
        print("\n".join(lines))
        print("\n%d day(s) would be written; re-run with --send" % len(todo), file=sys.stderr)
        return

    out = log_cmd(a.host, lines)
    print(out)
    for ln in out.splitlines():
        if "rejected" in ln and " 0 rejected" not in ln:
            sys.exit("some pairs were rejected -- see above")


if __name__ == "__main__":
    main()
