#!/usr/bin/env python3
"""Standalone probe for the (legacy) Hatch Baby cloud API used by the Hatch Grow scale.

Reverse-engineered from the Hatch Grow Android app (v2.2.4):
  base URL   : https://data.hatchbaby.com   (app string resource `api_url`)
  login      : POST /public/v1/login  {email, password}  -> payload.token
  auth header: X-HatchBaby-Auth: <token>
  bulk fetch : GET /service/app/refresh/v1/extendedMemberData -> member + babies
  since fetch: GET /service/app/refresh/v3/fetch/<babyId>/<sinceEpochMs>

Purpose: confirm auth works and DUMP the JSON so we can see exactly where the
weigh-in records live (fields, units) before finalizing the HA sensor parsing.

Usage:
    HATCH_EMAIL=you@example.com HATCH_PASSWORD='secret' python3 hatch_probe.py
    # optional: --raw dumps full JSON to ./hatch_dump.json

Nothing here is committed with credentials — they come from env vars only.
"""
from __future__ import annotations
import json, os, sys, urllib.request, urllib.error

BASE = "https://data.hatchbaby.com"
AUTH_HEADER = "X-HatchBaby-Auth"
UA = "hatch-grow-ha-probe/0.1"


def _req(method, path, token=None, body=None):
    url = BASE + path
    data = json.dumps(body).encode() if body is not None else None
    headers = {"Content-Type": "application/json", "User-Agent": UA}
    if token:
        headers[AUTH_HEADER] = token
    req = urllib.request.Request(url, data=data, headers=headers, method=method)
    try:
        with urllib.request.urlopen(req, timeout=25) as r:
            return r.status, json.loads(r.read().decode())
    except urllib.error.HTTPError as e:
        return e.code, json.loads(e.read().decode() or "{}")


def login(email, password):
    st, d = _req("POST", "/public/v1/login", body={"email": email, "password": password})
    if st != 200 or d.get("status") == "failure":
        raise SystemExit(f"login failed (HTTP {st}): {d.get('message')}")
    payload = d.get("payload") or {}
    token = payload.get("token") or d.get("token")
    if not token:
        raise SystemExit(f"no token in login response; keys={list(payload)}")
    return token, payload


def walk_find(obj, keyparts, path=""):
    """Yield (json-path, value) for keys containing any of keyparts (case-insensitive)."""
    if isinstance(obj, dict):
        for k, v in obj.items():
            p = f"{path}.{k}"
            if any(kp in k.lower() for kp in keyparts) and not isinstance(v, (dict, list)):
                yield p, v
            yield from walk_find(v, keyparts, p)
    elif isinstance(obj, list):
        for i, v in enumerate(obj[:3]):  # sample first few
            yield from walk_find(v, keyparts, f"{path}[{i}]")


def main():
    email = os.environ.get("HATCH_EMAIL")
    password = os.environ.get("HATCH_PASSWORD")
    if not email or not password:
        raise SystemExit("set HATCH_EMAIL and HATCH_PASSWORD env vars")

    print("→ logging in…")
    token, member = login(email, password)
    print(f"  ✓ token acquired ({token[:8]}…)  member id={member.get('id')} "
          f"name={member.get('firstName')} units={member.get('defaultUnitOfMeasure')}")

    print("→ GET extendedMemberData…")
    st, d = _req("GET", "/service/app/refresh/v1/extendedMemberData", token=token)
    print(f"  HTTP {st}, status={d.get('status')}")
    payload = d.get("payload") or {}
    m = payload.get("member") or {}
    babies = m.get("babies") or payload.get("babies") or []
    print(f"  babies: {[(b.get('id'), b.get('firstName')) for b in babies]}")

    print("\n→ scanning for WEIGHT-related fields (grams/ounces/pounds/weight/percentile):")
    hits = list(walk_find(payload, ["weight", "gram", "ounce", "pound", "percentile", "scale"]))
    if hits:
        for p, v in hits[:40]:
            print(f"     {p} = {v}")
    else:
        print("     (none in extendedMemberData — weights likely come from the /fetch endpoint)")
        if babies:
            bid = babies[0].get("id")
            print(f"\n→ trying since-fetch for baby {bid} (all history)…")
            st2, d2 = _req("GET", f"/service/app/refresh/v3/fetch/{bid}/0", token=token)
            print(f"  HTTP {st2}, status={d2.get('status')}")
            for p, v in list(walk_find(d2.get('payload') or d2, ["weight", "gram", "ounce", "pound", "percentile"]))[:40]:
                print(f"     {p} = {v}")
            if "--raw" in sys.argv:
                json.dump(d2, open("hatch_fetch_dump.json", "w"), indent=1)
                print("  full fetch JSON -> hatch_fetch_dump.json")

    if "--raw" in sys.argv:
        json.dump(d, open("hatch_dump.json", "w"), indent=1)
        print("\nfull extendedMemberData JSON -> hatch_dump.json (inspect for the weight list)")
    print("\nDone. Share the weight-field paths above (or the *_dump.json) so the sensor can map them exactly.")


if __name__ == "__main__":
    main()
