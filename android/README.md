# Local HA-only Hatch app (patched APK + hatch-shim)

Run the **real Hatch Grow Android app** fully local — no `data.hatchbaby.com` — by
redirecting its one cloud URL to **hatch-shim**, a small local server backed by
Home Assistant (the same HA that the ESP scale bridge publishes to).

```
   Hatch Grow APK  ──http──▶  hatch-shim  ──▶  Home Assistant  ◀──MQTT──  ESP scale
   (api_url patched)          (HA add-on)      (backend DB)               bridge
```

- App logs a feed/diaper/sleep/weight → shim stores it (SQLite) **and** mirrors it
  into HA (`hatch_grow/activity/*`, same entities the ESP uses).
- ESP/scale weigh-ins in HA are **ingested** back into the app's weight history.
- Everything stays on your LAN. The real Hatch cloud is never contacted.

Two pieces: **`hatch-shim/`** (the server) and **`patch-apk.sh`** (redirect + sign
the APK). Neither the built APK nor any real token is committed.

---

## 1. Run hatch-shim on the Home Assistant server (recommended)

`hatch-shim/` is a self-contained **local HA add-on** (stdlib Python only — no pip).
Your HA has Supervisor, so:

1. Copy the folder onto the HA host at `/addons/hatch-shim/` (via the *Samba share*
   or *Advanced SSH & Web Terminal* add-on). e.g. from this repo:
   ```bash
   scp -r android/hatch-shim  root@<HA-IP>:/addons/hatch-shim   # SSH add-on on :22
   # or drop it in \\<HA-IP>\addons\hatch-shim via Samba
   ```
2. HA → **Settings → Add-ons → Add-on Store → ⋮ → Check for updates**, then open
   **Local add-ons → Hatch Shim → Install**.
3. Set options (baby name/id, timezone, etc.) and **Start**. It listens on
   `http://<HA-IP>:8080` and talks to HA through the Supervisor proxy (no token
   needed). The SQLite DB persists on the add-on's `/data` volume.

> Prefer not to use add-ons? See `hatch-shim/README.md` for standalone
> (`python3 hatch_shim.py --config config.json`) and systemd/Docker options.

## 2. Build the patched APK (point it at the shim)

```bash
android/patch-apk.sh  http://<HA-IP>:8080
# -> android/build/Hatch-Grow-local.apk   (debug-signed, cleartext allowed)
```

What it does: decode with apktool → set the `api_url` string resource to your shim
→ add a network-security-config permitting cleartext (targetSdk 34 blocks it) →
rebuild → zipalign → sign with the Android debug key.

## 3. Install on the phone

```bash
adb uninstall com.hatchbaby         # remove the Play-Store app (signature differs)
adb install -r android/build/Hatch-Grow-local.apk
```

Open the app, log in with anything (the shim accepts any login by default), and it
loads your local baby + data. Watch the shim log (add-on **Log** tab) — it prints
every request, including `UNHANDLED …` for any endpoint the app hits that isn't
mapped yet, which is exactly what to add next.

---

## Status & limitations

- **Validated:** shim API flow (login → member → create/fetch/delete) and the HA
  bridge both ways (app-logged diaper → HA; ESP weigh-in → app). APK decode →
  redirect → rebuild → sign → `apksigner verify` all pass.
- **Not yet validated on-device:** the app has onboarding/registration/BLE-pairing
  flows and sync semantics that may call endpoints or expect response fields the
  shim doesn't produce yet. The shim logs unknown routes and returns empty-success
  so the app shouldn't hard-crash, but expect a round or two of "open app → read
  shim log → add/adjust a route." (Requires the phone, which is yours to drive.)
- BLE scale pairing **inside this app** isn't needed — the ESP already bridges the
  scale to HA, and the shim feeds those weigh-ins to the app.
