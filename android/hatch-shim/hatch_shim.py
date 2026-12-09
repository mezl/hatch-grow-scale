#!/usr/bin/env python3
"""hatch-shim — a local, offline replacement for the legacy Hatch Baby cloud
(data.hatchbaby.com) that the Hatch Grow Android app talks to.

Point the app's `api_url` at this server (see ../patch-apk.sh) and it runs fully
local: login, member/baby data, activity logging, and weigh-in history — stored in
a local SQLite DB and optionally bridged to Home Assistant (the ESP scale's backend)
over MQTT + the HA REST API.

Pure Python stdlib — no pip installs, so it runs anywhere (incl. the HA host):
    python3 hatch_shim.py --config config.json

Reverse-engineered API contract: see ../../docs/API.md. Response envelope is
{"errorCode","message","payload","status","sync"}; all writes are HTTP POST; entity
JSON keys match the app's dao field names; dates are "yyyy-MM-dd HH:mm:ss".
"""
import argparse
import json
import os
import re
import sqlite3
import sys
import threading
import time
import urllib.request
import urllib.error
from datetime import datetime, timezone
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
try:
    from zoneinfo import ZoneInfo
except ImportError:  # very old python
    ZoneInfo = None

# ----------------------------------------------------------------------------- config
DEFAULTS = {
    "listen_host": "0.0.0.0",
    "listen_port": 8080,
    "db_path": "hatch_shim.db",
    "tz": "UTC",               # stamp record times in this zone (e.g. America/Los_Angeles)
    # accepted login (the app must send these). Any password if accept_any_login.
    "accept_email": "you@example.com",
    "accept_password": "changeme",
    "accept_any_login": True,
    "member": {"id": 900001, "email": "you@example.com", "firstName": "Parent",
               "lastName": "", "timezone": "UTC", "defaultUnitOfMeasure": "KG", "active": True},
    "baby": {"id": 900002, "name": "Baby", "gender": "Unknown",
             "birthDate": "2026-01-01", "dueDate": "2026-01-01",
             "birthWeight": 3200.0, "birthLength": 50.0},
    # Home Assistant bridge (optional; leave ha_url empty to run standalone)
    "ha_url": "",
    "ha_token": "",
    "mirror_to_ha": True,      # POST app-logged activities into HA (MQTT via HA REST)
    "poll_ha_weight": True,    # pull ESP/scale weigh-ins from HA into the app
    "ha_weight_entity": "sensor.hatch_grow_scale_recorded_weight",
    "ha_poll_seconds": 30,
}

CFG = dict(DEFAULTS)
DATE_FMT = "%Y-%m-%d %H:%M:%S"

# entity -> the key the app expects in a refresh/fetch payload
FETCH_KEYS = {
    "weight": "weights", "feeding": "feedings", "diaper": "diapers",
    "sleep": "sleeps", "pumping": "pumpings", "note": "notes", "length": "lengths",
}

# ----------------------------------------------------------------------------- storage
_db_lock = threading.Lock()
_db = None
_id_seq = 900_000_000  # server ids for app-created records, kept clear of real ids


def db():
    global _db
    if _db is None:
        _db = sqlite3.connect(CFG["db_path"], check_same_thread=False)
        _db.execute("""CREATE TABLE IF NOT EXISTS records(
            entity TEXT, id INTEGER, baby_id INTEGER, member_id INTEGER,
            deleted INTEGER DEFAULT 0, update_ms INTEGER, data TEXT,
            PRIMARY KEY(entity, id))""")
        _db.commit()
    return _db


def next_id():
    global _id_seq
    with _db_lock:
        _id_seq += 1
        return _id_seq


def store(entity, rec):
    """Insert/replace a record; returns the record with server id + timestamps set."""
    rec = dict(rec)
    if not rec.get("id"):
        rec["id"] = next_id()
    now = now_str()
    rec.setdefault("createDate", now)
    rec["updateDate"] = now
    rec.setdefault("deleted", False)
    baby_id = rec.get("babyId") or CFG["baby"]["id"]
    with _db_lock:
        db().execute(
            "INSERT OR REPLACE INTO records(entity,id,baby_id,member_id,deleted,update_ms,data)"
            " VALUES(?,?,?,?,?,?,?)",
            (entity, int(rec["id"]), int(baby_id), int(rec.get("memberId") or CFG["member"]["id"]),
             1 if rec.get("deleted") else 0, int(time.time() * 1000), json.dumps(rec)))
        db().commit()
    return rec


def mark_deleted(entity, rid):
    with _db_lock:
        cur = db().execute("SELECT data FROM records WHERE entity=? AND id=?", (entity, int(rid)))
        row = cur.fetchone()
        rec = json.loads(row[0]) if row else {"id": int(rid)}
        rec["deleted"] = True
        rec["updateDate"] = now_str()
        db().execute(
            "INSERT OR REPLACE INTO records(entity,id,baby_id,member_id,deleted,update_ms,data)"
            " VALUES(?,?,?,?,?,?,?)",
            (entity, int(rid), rec.get("babyId") or CFG["baby"]["id"],
             rec.get("memberId") or CFG["member"]["id"], 1, int(time.time() * 1000), json.dumps(rec)))
        db().commit()
    return rec


def fetch_since(entity, baby_id, since_ms):
    with _db_lock:
        cur = db().execute(
            "SELECT data FROM records WHERE entity=? AND update_ms>=? ORDER BY update_ms",
            (entity, int(since_ms)))
        return [json.loads(r[0]) for r in cur.fetchall()]


# ----------------------------------------------------------------------------- helpers
def _tz():
    if ZoneInfo:
        try:
            return ZoneInfo(CFG.get("tz", "UTC"))
        except Exception:
            pass
    return timezone.utc


def now_str():
    return datetime.now(_tz()).strftime(DATE_FMT)


def envelope(payload=None, status="success", error=0, msg=None):
    # NB: the app's HBApiResponse.errorCode is a primitive int -> must not be null.
    return {"errorCode": error, "message": msg, "payload": payload, "status": status, "sync": None}


_UOM = {"kg": "metric", "metric": "metric", "lb": "imperial", "imperial": "imperial"}


def member_payload():
    """A Member object exactly as the app's dao/Member expects (payload of the login/
    member responses). defaultUnitOfMeasure MUST be a model.UnitOfMeasure name
    (metric|imperial); babies must be present; dates in 'yyyy-MM-dd HH:mm:ss'."""
    m = dict(CFG["member"])
    b = dict(CFG["baby"])
    m["defaultUnitOfMeasure"] = _UOM.get(str(m.get("defaultUnitOfMeasure", "")).lower(), "metric")
    b["memberId"] = m["id"]
    for k in ("birthDate", "dueDate"):
        if b.get(k) and len(str(b[k])) <= 10:
            b[k] = str(b[k]) + " 00:00:00"
    m["babies"] = [b]
    return m


def fetch_payload(baby_id, since_ms):
    """A refresh/fetch payload: member + all entity record lists since `since_ms`."""
    payload = {"member": member_payload()}
    for ent, key in FETCH_KEYS.items():
        payload[key] = fetch_since(ent, baby_id, since_ms)
    return payload


# ----------------------------------------------------------------------------- HA bridge
def ha_headers():
    return {"Authorization": "Bearer " + CFG["ha_token"], "Content-Type": "application/json"}


def ha_post(path, body):
    if not CFG.get("ha_url"):
        return None
    try:
        req = urllib.request.Request(CFG["ha_url"].rstrip("/") + path,
                                     data=json.dumps(body).encode(), headers=ha_headers(), method="POST")
        with urllib.request.urlopen(req, timeout=6) as r:
            return r.read()
    except Exception as e:  # best-effort mirror; never break the app on HA hiccups
        log("HA post %s failed: %s" % (path, e))
        return None


def ha_get(path):
    if not CFG.get("ha_url"):
        return None
    try:
        req = urllib.request.Request(CFG["ha_url"].rstrip("/") + path, headers=ha_headers())
        with urllib.request.urlopen(req, timeout=6) as r:
            return json.loads(r.read())
    except Exception as e:
        log("HA get %s failed: %s" % (path, e))
        return None


def mirror_activity_to_ha(entity, rec):
    """Publish an app-logged activity into HA using the same hatch_grow/* topics the ESP uses."""
    if not (CFG.get("mirror_to_ha") and CFG.get("ha_url")):
        return
    detail = {
        "feeding": rec.get("feedingType") or rec.get("feedingMethod") or "feed",
        "diaper": rec.get("diaperType") or "diaper",
        "sleep": ("%s min" % (int(rec.get("durationInSeconds", 0)) // 60)),
        "pumping": rec.get("side") or "pump",
        "note": rec.get("details") or "note",
        "weight": "%.0f g" % float(rec.get("weight", 0)),
    }.get(entity, entity)
    topic_map = {"feeding": "feed", "diaper": "diaper", "sleep": "sleep", "pumping": "pump", "note": "note"}
    if entity in topic_map:
        t = topic_map[entity]
        ha_post("/api/services/mqtt/publish",
                {"topic": "hatch_grow/activity/%s" % t, "payload": now_iso(), "retain": True})
        ha_post("/api/services/mqtt/publish",
                {"topic": "hatch_grow/activity/%s/attr" % t,
                 "payload": json.dumps({"detail": detail, "source": "app"}), "retain": True})
    elif entity == "weight":
        ha_post("/api/services/mqtt/publish",
                {"topic": "hatch_grow/recorded", "payload": str(int(float(rec.get("weight", 0)))), "retain": True})


def now_iso():
    return datetime.now(_tz()).replace(microsecond=0).isoformat()   # ISO-8601 with tz offset


_last_ha_weight = {"state": None}


def poll_ha_weight_loop():
    """Pull ESP/scale weigh-ins from HA into the app's weight history."""
    if not (CFG.get("poll_ha_weight") and CFG.get("ha_url")):
        return
    while True:
        try:
            st = ha_get("/api/states/" + CFG["ha_weight_entity"])
            if st and st.get("state") not in (None, "unknown", "unavailable", _last_ha_weight["state"]):
                grams = float(st["state"])
                _last_ha_weight["state"] = st["state"]
                store("weight", {"weight": grams, "rawWeight": grams, "category": "Grow",
                                 "manualEntry": False, "measurementTime": now_str(),
                                 "babyId": CFG["baby"]["id"], "memberId": CFG["member"]["id"],
                                 "uniqueKey": "HA-%d" % int(time.time())})
                log("ingested HA weigh-in: %.0f g" % grams)
        except Exception as e:
            log("weight poll error: %s" % e)
        time.sleep(max(5, int(CFG.get("ha_poll_seconds", 30))))


# ----------------------------------------------------------------------------- HTTP
def log(msg):
    print("[%s] %s" % (datetime.now().strftime("%H:%M:%S"), msg), flush=True)


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def _send(self, obj, code=200):
        body = json.dumps(obj).encode()
        self.send_response(code)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def _read_body(self):
        n = int(self.headers.get("Content-Length", 0) or 0)
        raw = self.rfile.read(n) if n else b""
        try:
            return json.loads(raw) if raw else {}
        except Exception:
            return {"_raw": raw.decode("utf-8", "replace")}

    def log_message(self, *a):
        pass  # we do our own logging

    def do_GET(self):
        self.route("GET", {})

    def do_POST(self):
        body = self._read_body()
        self.route("POST", body)

    # --------------------------------------------------------------- router
    def route(self, method, body):
        path = self.path.split("?")[0]
        log("%s %s%s" % (method, path, "" if method == "GET" else "  " + json.dumps(body)[:200]))

        # ---- auth ----
        if path == "/public/v1/login":
            email = (body or {}).get("email", "")
            pw = (body or {}).get("password", "")
            ok = CFG.get("accept_any_login") or (email == CFG["accept_email"] and pw == CFG["accept_password"])
            if not ok:
                return self._send(envelope(status="failure", error=1001, msg="Invalid login"))
            token = "local-%d" % int(time.time())
            # MemberResponse: payload IS the Member; token is a top-level field.
            resp = envelope(payload=member_payload())
            resp["token"] = token
            return self._send(resp)
        if path == "/public/v2/emailTaken":
            return self._send(envelope(payload=True))
        if path == "/public/v1/resetPassword":
            return self._send(envelope(payload=True))

        # ---- member / sync ----
        if path == "/service/app/refresh/v1/extendedMemberData":
            return self._send(envelope(payload={"member": member_payload()}))
        m = re.match(r"^/service/app/refresh/v3/fetch/(\d+)/(\d+)$", path)
        if m:
            return self._send(envelope(payload=fetch_payload(int(m.group(1)), int(m.group(2)))))
        if path.startswith("/service/app/pagedRefresh/"):
            return self._send(envelope(payload=fetch_payload(CFG["baby"]["id"], 0)))
        if path.startswith("/service/app/scales/"):
            # FetchScalesRequest expects HBApiResponse<List<Scale>>: payload is a LIST.
            # Returning a registered Scale (suid = the ESP clone's serial) makes the app
            # treat the ESP clone as an already-paired scale -> live BLE weighing, no onboarding.
            scales = []
            if CFG.get("scale_suid"):
                scales = [{"id": 990001, "memberId": CFG["member"]["id"], "suid": CFG["scale_suid"],
                           "createDate": now_str(), "updateDate": now_str()}]
            return self._send(envelope(payload=scales))

        # ---- stubs the app pings but that aren't essential (before entity CRUD) ----
        if any(s in path for s in ("/metrics", "/preferences", "/push", "/poll", "/advice",
                                   "/alert", "/stats", "/invitation", "/sharedBaby", "/photo",
                                   "/member/", "/growuser", "/grow/", "/benjirun")):
            return self._send(envelope(payload={} if method == "GET" else None))

        # ---- entity create / update / delete ----
        m = re.match(r"^/service/app/(\w+)/v\d+/(create|update)$", path)
        if m:
            entity = m.group(1)
            rec = store(entity, body or {})
            mirror_activity_to_ha(entity, rec)
            log("stored %s id=%s" % (entity, rec["id"]))
            return self._send(envelope(payload=rec))
        m = re.match(r"^/service/app/(\w+)/v\d+/delete/(\d+)$", path)
        if m:
            entity, rid = m.group(1), int(m.group(2))
            rec = mark_deleted(entity, rid)
            return self._send(envelope(payload=rec))

        if path == "/" or path == "/health":
            return self._send({"ok": True, "service": "hatch-shim", "records_since_boot": _id_seq - 900_000_000})

        # ---- unknown: log loudly + return empty success so the app doesn't crash ----
        log("UNHANDLED %s %s -> returning empty success (add a route if the app needs it)" % (method, path))
        return self._send(envelope(payload={}))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--config", default="config.json")
    ap.add_argument("--port", type=int)
    args = ap.parse_args()
    if os.path.exists(args.config):
        with open(args.config) as f:
            CFG.update(json.load(f))
    else:
        log("no config at %s — using built-in defaults (edit config.json for real use)" % args.config)
    if args.port:
        CFG["listen_port"] = args.port
    db()
    if CFG.get("ha_url") and CFG.get("poll_ha_weight"):
        threading.Thread(target=poll_ha_weight_loop, daemon=True).start()
    srv = ThreadingHTTPServer((CFG["listen_host"], CFG["listen_port"]), Handler)
    log("hatch-shim listening on http://%s:%d  (db=%s, ha=%s)" % (
        CFG["listen_host"], CFG["listen_port"], CFG["db_path"], CFG["ha_url"] or "off"))
    log("point the patched APK's api_url here, then open the app.")
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
