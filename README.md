# Hatch Grow Scale

Weigh a squirming baby on the Hatch Baby Grow — on a touchscreen beside the pad,
and in Home Assistant.

**English** · [繁體中文](README.zh-TW.md)

Get your baby's **weight** from the **Hatch Baby Grow** smart changing pad + scale into
Home Assistant — two independent ways, plus a standalone touchscreen and a BLE "virtual
scale" relay.

> ⚠️ **Reverse-engineered.** Targets the **Hatch Baby Grow** smart changing pad
> (model HBG1600). Old cloud API still live as of 2026‑11. Unrelated to the Hatch
> **Rest/Restore** integrations (different cloud). Not affiliated with Hatch Baby, Inc.

## The screen

Every shot below is **rendered by the headless simulator from the firmware's own UI
code** (`firmware/src/ui8.c`) and pixel-checked against a committed golden on every
commit — so it is what the panel shows, not a mockup. Walkthrough:
[`docs/ESP_APP_UI.md`](docs/ESP_APP_UI.md).

| | |
|---|---|
| ![Scale tab](docs/img/tab-scale.png)<br>**Scale** — the big number is what **Record** will save (the motion-tolerant estimate); Record runs up the side, where a thumb already is, tare items along the bottom | ![Scale tab, Checklist layout](docs/img/scale-checklist.png)<br>**Checklist** — the other Scale layout, selectable on More: tare items as a 2×2 grid on the right |
| ![Log tab](docs/img/tab-log.png)<br>**Log** — one tap per feed / diaper / sleep / pump / note, each straight to HA | ![Growth tab, Live](docs/img/tab-growth.png)<br>**Growth · Live** — the last 20 hours on the pad, forty half-hour buckets |
| ![Growth tab, Months](docs/img/growth-months.png)<br>**Growth · Months** — from the growth record: one weight per day, 400 days | ![Weights tab](docs/img/tab-weights.png)<br>**Weights** — the weigh-in log, date-grouped, reconciled from HA on boot |
| ![Today tab](docs/img/tab-today.png)<br>**Today** — counts and the running sleep timer | ![Tare tab](docs/img/tab-tare.png)<br>**Tare** — stored diaper / clothes / swaddle / mittens weights |
| ![More tab](docs/img/tab-more.png)<br>**More** — Wi-Fi, scale, broker and baby, all set on the device | ![Unusual reading sheet](docs/img/rec-confirm.png)<br>**Unusual reading** — a weigh-in outside the plausible band asks before it saves |
| ![Renaming a tare item](docs/img/rename-zhuyin.png)<br>**Rename** — 注音 keyboard in the 大千 layout; ㄋㄧㄠㄅㄨ offers 尿布 | ![Renaming with the ABC keypad](docs/img/rename-abc.png)<br>**Rename · ABC** — the Latin keypad, same sheet |

There are **two paths** — use either or both:

| | A. Cloud integration | B. ESP32 BLE bridge |
|---|---|---|
| Where the data comes from | `data.hatchbaby.com` (needs the phone app to have synced) | the scale **directly over BLE** (no app) |
| Lives in | `custom_components/hatch_grow/` | `firmware/` (JC3248W535 ESP32‑S3) |
| HA entity | `sensor.<baby>_weight` | `sensor.hatch_grow_scale_ble_weight` + Tare/Record buttons |
| Extras | history/percentiles | 3.5" touch LCD, tare, growth record, record→cloud, virtual-scale relay |

---

## A. Cloud integration (`custom_components/hatch_grow`)
Logs into your Hatch Grow account and polls every 30 min → **`sensor.<baby>_weight`**
(kg, `device_class: weight`). Reverse-engineered from the app — see [`docs/API.md`](docs/API.md).

| | |
|---|---|
| Base URL | `https://data.hatchbaby.com` |
| Login | `POST /public/v1/login` → token (top-level `token`) |
| Auth header | `X-HatchBaby-Auth: <token>` |
| Weigh-ins | `GET /service/app/refresh/v3/fetch/<babyId>/0` → `payload.weights[].weight` (grams) |

**Install:** copy `custom_components/hatch_grow/` into HA `config/custom_components/`
(or add via HACS), restart, then **Settings → Devices & Services → Add Integration →
"Hatch Grow"** → enter your app email + password.

**Probe the API** (creds via env only, never committed):
```bash
HATCH_EMAIL=you@example.com HATCH_PASSWORD='secret' python3 tools/hatch_probe.py --raw
```

*Caveat:* the Grow talks to the phone over **Bluetooth**, and the app is what uploads to
the cloud — so this path only sees new weigh-ins when the app has synced. For a truly
app-free setup, use path **B**.

---

## B. ESP32 BLE bridge + touchscreen (`firmware/`)
A **Guition JC3248W535** (ESP32‑S3, 3.5" 320×480 AXS15231B QSPI LCD + touch) that talks
to the scale **directly over BLE** — no phone app — shows live weight on an app-style
LCD, and publishes to HA over MQTT.

**BLE protocol** (fully reverse-engineered, see [`docs/BLE_PROTOCOL.md`](docs/BLE_PROTOCOL.md)):
the scale streams raw 24‑bit load-cell ADC; the client does tare + calibration. No bonding.
```
weight_g = (adc − tare) × 0.00855      # Hatch standard slope; per-unit 2-point calibratable
```

**What the firmware does**
- Connects to the scale, auto-tares the empty pad, computes stable weight (±1 g).
- **Weighs a baby who won't hold still** — a moving baby's load cell reads
  `W + (W/g)·a(t)`, so it never "settles"; the firmware averages it out instead
  (tapered means over motion-adaptive windows, cut at real load steps) and
  reports its own error bar. ±3 g on a squirming baby, ±17 g mid-kicking-fit,
  against ~1 kg for a naive snapshot. A birth-weight/age **plausibility band**
  then rejects what the baby *cannot* weigh (a hand on the pad, a half-lift), and
  tracks the baby's growth so it stays honest months later —
  see [`docs/DYNAMIC_WEIGHING.md`](docs/DYNAMIC_WEIGHING.md).
- **Asks before it saves an implausible weigh-in** instead of recording it and
  saying so in a toast that is gone by the time you look at the chart.
- **Seven-tab touch UI** in English or 繁體中文 (Scale / Log / Growth / Weights /
  Today / Tare / More), ported from the Hatch APK's look — see
  [`docs/ESP_APP_UI.md`](docs/ESP_APP_UI.md).
- **Set up on the device**, not in the toolchain: Wi-Fi picker, BLE scale picker,
  MQTT broker (with mDNS discovery), birth weight and date are all on-screen
  sheets backed by NVS.
- **Growth record** — one weight per day for 400 days in its own NVS store, so the
  Months chart outlives the 40-row weigh-in log that fed it; `tools/hatch_backfill.py`
  fills in the days that pre-date the device from the Hatch cloud.
- **Tare items** — stored diaper / clothes / swaddle / mittens weights, subtracted
  from a weigh-in so a dressed baby still records bare weight. **Renameable on the
  device**, with ABC and a 注音 keyboard — the 注音 keyboard is described in the
  [繁體中文 README](README.zh-TW.md#注音鍵盤).
- **Wi-Fi + MQTT auto-discovery** → HA gets a *Hatch Grow Scale (BLE)* device:
  `Weight`, `Settled weight` (the motion-tolerant estimate + quality attributes),
  `Last recorded`, `Stable`, the weigh-in log, per-activity timestamps, and
  **Tare** + **Record weight** buttons.
- **Record** → publishes to HA **and** POSTs a weigh-in to the Hatch cloud (`weight/v2/create`).
- **Virtual-scale relay (PoC):** dual-role BLE — clones the scale's GATT so the **phone
  app and the ESP work at the same time** (ESP is the sole real link, relaying to the app).

**Build / flash (first time, USB):**
```bash
cd firmware && ~/.platformio/penv/bin/pio run -e esp-appv8 -t upload
```
Secrets (Wi-Fi, MQTT, Hatch creds, OTA password) live in **gitignored**
`firmware/include/secrets.h` — copy `secrets.h.example` and fill it in. The host
side of an OTA needs the same OTA password, and `platformio.ini` reads it from the
environment rather than holding a copy:

```bash
export HATCH_OTA_PASS='<the same value as OTA_PASSWORD in secrets.h>'
```

### Remote development (OTA over Wi-Fi — no cable)
Once bootstrapped over USB, the board never needs the data cable again — just power + Wi-Fi.

| Capability | How |
|---|---|
| **Flash over Wi-Fi** | `tools/remote-flash.sh [esp-host] [env]` (default `hatch-grow.local`, `esp-appv8-ota`) |
| **Live serial logs + commands** | `nc <esp-ip> 2323`, then e.g. `reboot`, `wlogshow`, `calshow` |

`remote-flash.sh` pushes the image with `espota`. There is no separate flash mode to
enter: `ArduinoOTA.onStart()` quiets BLE (frees the scale link, stops advertising) and
pins the screen and Wi-Fi up for the duration, so the dance is automatic.

> **Why BLE is quieted.** Wi-Fi and BLE share one radio. Modem sleep stays **on** —
> turning it off while BLE is up aborts coexistence init — so the transfer competes
> with both BLE traffic and the radio's naps between beacons.

> **On a weak link this still fails, and a failure costs a reboot.** `ArduinoOTA`'s
> receive timeout ends a transfer that stalls, the error handler restarts the board, and
> `espota` moves the whole 2.7 MB in lock-step 1024-byte chunks — roughly 2,600 round
> trips that each have to land. Measured on a panel at 23% packet loss with multi-second
> latency spikes, no amount of retrying got past 34%; on a healthy link it takes about a
> minute. Check the link before flashing rather than retrying into it: every failed
> attempt reboots a device that may be in use, and a reboot re-zeroes the scale against
> whatever is sitting on the pad. See
> [`docs/POWER_AND_STABILITY.md`](docs/POWER_AND_STABILITY.md).

---

## Hardware

Parts list, and a printable stand for the touchscreen (one STL, oriented for
printing): [`hardware/`](hardware/README.md).

![The display stand, front and back](hardware/enclosure/enclosure.png)

## Status
- [x] Cloud integration: auth + fetch + `sensor.<baby>_weight` (kg).
- [x] ESP32: BLE read, 2-point calibration, app-style landscape **touch** UI.
- [x] Motion-tolerant weighing + plausibility band; implausible weigh-ins ask first.
- [x] Wi-Fi + MQTT → HA (weights, weigh-in log, activities, Tare/Record buttons);
      Record → Hatch cloud.
- [x] On-device setup (Wi-Fi / scale / broker / baby) — no toolchain needed after
      the first USB flash.
- [x] Growth record (one weight per day, 400 days) + cloud backfill.
- [x] Remote OTA + TCP log/control (no cable); headless UI simulator + golden tests.
- [~] Virtual-scale BLE relay — links + mirrors identity; phone-app end-to-end pending.
- [ ] Percentile sensor; HACS release.

## License
[MIT](LICENSE) · reverse-engineering for personal interoperability. Not affiliated with Hatch Baby, Inc.
