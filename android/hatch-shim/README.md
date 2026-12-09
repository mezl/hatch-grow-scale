# hatch-shim

A local, offline replacement for the legacy Hatch Baby cloud
(`data.hatchbaby.com`), backed by Home Assistant. Pure Python **stdlib** — no pip
installs. See [`../README.md`](../README.md) for the whole picture and the APK patch.

## Run as a Home Assistant add-on (recommended)

This folder *is* a local HA add-on. Copy it to `/addons/hatch-shim/` on the HA host,
then Settings → Add-ons → Local add-ons → **Hatch Shim** → Install → Start. It
listens on `:8080` and reaches HA via the Supervisor proxy (no token needed); the
DB lives on `/data`. Options (baby id/name, timezone, entity to ingest, etc.) are in
the add-on **Configuration** tab.

Files: `config.yaml` (manifest), `build.yaml` (base images), `Dockerfile`, `run.sh`
(renders options → `/data/config.json` → runs the shim), `hatch_shim.py`.

## Run standalone (any Linux/Python 3.9+ host)

```bash
cp config.example.json config.json     # edit baby/member, tz, ha_url + ha_token
python3 hatch_shim.py --config config.json
```

`config.json` is gitignored (it holds your HA token). For standalone HA access,
create a long-lived token in HA (profile → Security) and put it in `ha_url`/`ha_token`.

### systemd (standalone)

```ini
# /etc/systemd/system/hatch-shim.service
[Unit]
Description=hatch-shim
After=network-online.target
[Service]
WorkingDirectory=/opt/hatch-shim
ExecStart=/usr/bin/python3 /opt/hatch-shim/hatch_shim.py --config /opt/hatch-shim/config.json
Restart=on-failure
[Install]
WantedBy=multi-user.target
```

## What it implements

Response envelope `{"errorCode","message","payload","status","sync"}`; all writes
are HTTP POST; entity JSON keys match the app's dao field names; dates
`yyyy-MM-dd HH:mm:ss` (stamped in the configured `tz`). See [`../../docs/API.md`](../../docs/API.md).

| Endpoint | Behavior |
|---|---|
| `POST /public/v1/login` | returns a token (+ member); accepts any login by default |
| `GET /service/app/refresh/v1/extendedMemberData` | member + baby |
| `GET /service/app/refresh/v3/fetch/{baby}/{since}` | weights + activities since `since` |
| `POST /service/app/{entity}/v*/create\|update` | store record, echo with server id, mirror to HA |
| `POST /service/app/{entity}/v*/delete/{id}` | soft-delete |
| metrics / preferences / push / advice / alert / stats / scales | stubbed OK/empty |
| anything else | logged as `UNHANDLED`, returns empty success |

Entities: weight, feeding, diaper, sleep, pumping, note, length.

**HA bridge** (optional, on by default): each app-logged activity is published to
`hatch_grow/activity/*` (the same entities the ESP uses); ESP/scale weigh-ins in HA
(`ha_weight_entity`) are polled and ingested into the app's weight history.

## Iterating with the real app

The shim logs **every** request. When you open the patched app, watch the log:
`UNHANDLED <method> <path>` lines show endpoints the app needs that aren't mapped —
add a branch in `Handler.route()` for each. This is the intended dev loop.
