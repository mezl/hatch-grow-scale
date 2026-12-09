#!/usr/bin/env python3
"""Repair weigh-ins that were uploaded to Hatch with a UTC measurementTime.

The Hatch API's naive "yyyy-MM-dd HH:mm:ss" fields are LOCAL time, not UTC (see
docs/API.md). Firmware before the fix sent UTC, which filed every record a full
UTC offset into the future — 7 h during PDT. This shifts them back.

Selection is EMPIRICAL, never assumed: a record is only touched when its own
measurementTime runs ahead of the server-stamped createDate by very near the UTC
offset for that date. A record written correctly (by the phone app, or by fixed
firmware) has a delta of a few seconds and is left alone, so the script is safe
to re-run and safe to point at an account with mixed history.

    tools/hatch_fix_timezone.py                 # dry run, prints what it would do
    tools/hatch_fix_timezone.py --apply
    tools/hatch_fix_timezone.py --tz Europe/Berlin --apply

Credentials come from firmware/include/secrets.h (gitignored).
"""
import argparse
import datetime
import json
import pathlib
import re
import sys
import time
import urllib.error
import urllib.request
from zoneinfo import ZoneInfo

BASE = "https://data.hatchbaby.com"
FMT = "%Y-%m-%d %H:%M:%S"
HERE = pathlib.Path(__file__).resolve().parent
SECRETS = HERE / ".." / "firmware" / "include" / "secrets.h"


def secret(text, key, quoted=True):
    pat = r'#define\s+%s\s+"([^"]*)"' if quoted else r"#define\s+%s\s+(\d+)"
    m = re.search(pat % key, text)
    if not m:
        sys.exit("%s not found in %s" % (key, SECRETS))
    return m.group(1)


def request(path, data=None, tok=None):
    h = {"Content-Type": "application/json"}
    if tok:
        h["X-HatchBaby-Auth"] = tok
    req = urllib.request.Request(BASE + path, data, h)
    return json.loads(urllib.request.urlopen(req, timeout=30).read())


class Client:
    def __init__(self, email, password):
        self.cred = {"email": email, "password": password}
        self.tok = None

    def login(self):
        # /public/v1/login rate-limits harder than the data endpoints.
        for attempt in range(8):
            try:
                self.tok = request("/public/v1/login", json.dumps(self.cred).encode())["token"]
                return self.tok
            except urllib.error.HTTPError as e:
                if e.code != 429:
                    raise
                print("  login rate-limited, waiting 60 s (%d/8)" % (attempt + 1), flush=True)
                time.sleep(60)
        sys.exit("login still rate-limited")

    def get(self, path):
        return request(path, tok=self.tok or self.login())

    def post(self, path, body):
        for attempt in range(6):
            try:
                r = request(path, json.dumps(body).encode(), tok=self.tok or self.login())
                time.sleep(0.4)             # ~100 writes in a bulk run; do not hammer
                return r
            except urllib.error.HTTPError as e:
                if e.code in (401, 403):
                    self.login(); continue
                if e.code != 429:
                    raise
                wait = 15 * (attempt + 1)
                print("    429, backing off %ds" % wait, flush=True)
                time.sleep(wait)
        sys.exit("write still rate-limited: " + path)


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--apply", action="store_true", help="write the corrections (default: dry run)")
    ap.add_argument("--tz", default="America/Los_Angeles", help="the account's timezone")
    ap.add_argument("--tol", type=float, default=0.2,
                    help="hours of slack when matching the offset (default 0.2)")
    a = ap.parse_args()

    txt = SECRETS.read_text()
    cli = Client(secret(txt, "HATCH_EMAIL"), secret(txt, "HATCH_PASS"))
    baby = secret(txt, "HATCH_BABY_ID", quoted=False)
    zone = ZoneInfo(a.tz)

    records = cli.get("/service/app/refresh/v3/fetch/%s/0" % baby)["payload"]["weights"]
    todo = []
    for x in records:
        if x.get("deleted"):
            continue
        try:
            meas = datetime.datetime.strptime(x["measurementTime"], FMT)
            created = datetime.datetime.strptime(x["createDate"], FMT)
        except (KeyError, TypeError, ValueError):
            continue
        # What the offset WAS on that date, so a run spanning a DST change is right.
        want = -meas.replace(tzinfo=datetime.timezone.utc).astimezone(zone).utcoffset().total_seconds()
        if abs((meas - created).total_seconds() - want) > a.tol * 3600:
            continue                        # already local, or not ours
        fixed = meas.replace(tzinfo=datetime.timezone.utc).astimezone(zone).replace(tzinfo=None)
        todo.append((x, fixed.strftime(FMT)))

    print("%d of %d live records need correcting (apply=%s)"
          % (len(todo), sum(1 for x in records if not x.get("deleted")), a.apply))
    for x, new in todo[:5]:
        print("   id=%-9s %6.0f g   %s -> %s" % (x["id"], x["weight"], x["measurementTime"], new))
    if len(todo) > 5:
        print("   ... %d more" % (len(todo) - 5))
    if not todo or not a.apply:
        return

    ok = bad = 0
    for x, new in todo:
        body = {k: v for k, v in x.items() if v is not None}
        body["measurementTime"] = new
        body["babyId"] = x["babysId"]       # create uses babyId; the fetch returns babysId
        r = cli.post("/service/app/weight/v2/update", body)
        if r.get("status") == "success":
            ok += 1
        else:
            bad += 1
            print("   FAIL id=%s: %s" % (x["id"], json.dumps(r)[:160]))
    print("updated ok=%d fail=%d" % (ok, bad))


if __name__ == "__main__":
    main()
