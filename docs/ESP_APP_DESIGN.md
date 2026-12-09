# ESP-LCD App Port — Design

**Goal:** port the Hatch Baby (Grow) phone app onto the **JC3248W535** ESP32-S3 LCD as a
**full, touch-driven app** — a standalone changing-station terminal that talks BLE to the
Grow scale, syncs with the Hatch cloud, and mirrors to Home Assistant.

Scope decision: **full app clone**, **on-device touch** (see [`APP_FEATURES.md`](APP_FEATURES.md)
for the feature source-of-truth this port targets).

> This is the north-star design. It is deliberately staged so each milestone is usable on its
> own and the risky foundation is proven first. Implementation goes on a dedicated branch
> (`esp-app`), leaving `master` and `relay-experiment` intact.

---

## 1. Hardware & the hard constraints

| | |
|---|---|
| SoC | ESP32-S3-N16R8 — dual-core 240 MHz, **16 MB flash, 8 MB PSRAM** |
| Display | AXS15231B, **320×480** (used **landscape 480×320**), QSPI |
| Touch | AXS15231B capacitive, **I²C** |
| Radios | WiFi + BLE (coexistence needs modem-sleep ON) |

**The gating constraint:** touch returned all-zeros under the current **GFX 1.4.9 / Arduino-2.x**
(`espressif32@6.9.0`) stack. On-device touch requires migrating to **Arduino-3.x
(arduino-esp32 3.x)** with a touch driver that works for this panel. That migration is
Milestone 0 and everything depends on it.

---

## 2. Two foundational decisions

### 2.1 UI framework → **LVGL 9** (not raw Arduino_GFX)
A full app = tab bar, scrolling lists, entry dialogs, an on-screen keyboard, and growth
**charts**. Hand-drawing that on Arduino_GFX (today's approach) doesn't scale. **LVGL**
gives us `tabview`, `list`, `chart`, `keyboard`, `msgbox`, `roller`/`spinbox` (perfect for
the app's amount/duration pickers), theming, and touch event routing for free.

- LVGL draw buffer(s) live in **PSRAM** (ample: a full 480×320×2 framebuffer is ~300 KB of 8 MB).
- AXS15231B + LVGL is a solved combination on this exact board (Guition JC3248W535 LVGL
  demos exist) — use a proven flush callback (QSPI) + I²C touch read callback.
- Arduino_GFX can still back LVGL's flush, or use the panel's esp_lcd driver directly.

### 2.2 Data model → mirror the app's **offline-first sync**
The phone app is GreenDAO (local SQLite) + incremental cloud refresh. We replicate that shape:

- **Local cache** in flash (LittleFS or a small embedded KV/SQLite) holding recent entries per
  entity, plus `createDate/updateDate/deleted` for conflict-free merge — same fields as the app.
- **Cloud** is source of truth; device does **incremental pull** and **optimistic push**.
- **Auth token** + prefs in **NVS**.

---

## 3. System architecture

```
                 ┌──────────────────────── ESP32-S3 (JC3248W535) ───────────────────────┐
                 │                                                                       │
  Grow scale ──BLE──►  BLE task (NimBLE)  ──► weight/tare/intake ──►                     │
                 │                                             ┌──────────────┐          │
  Hatch cloud ─HTTPS─► Sync task (core 0) ◄──► local cache ◄──►│  App state    │◄──► LVGL │──► 480×320 touch UI
  data.hatchbaby.com   (pull refresh v3,        (LittleFS)     │  (RAM/PSRAM) │     UI    │
                 │      push CRUD)                              └──────────────┘   task   │
  Home Assistant ◄─MQTT─ HA mirror (weight, events, entities)   (core 1)               │
                 │                                                                       │
  Dev laptop  ◄─WiFi──  OTA + log/ctrl (retain remote-flash.sh, ports 2323/2324)         │
                 └───────────────────────────────────────────────────────────────────────┘
```

Task layout (FreeRTOS):
- **UI task** (core 1): runs `lv_timer_handler()`; LVGL is **not thread-safe** → all UI
  mutations funnel through a queue/`lv_async_call`.
- **Sync task** (core 0): WiFi + HTTPS cloud client (login, refresh, CRUD), NTP time.
- **BLE task**: NimBLE central to the scale (reuse today's `connectScale`/ADC tap/calibration).
- **MQTT**: HA mirror (keep the existing discovery + weight/stable topics).
- Coexistence: keep WiFi modem-sleep ON; guard heap; OTA path deinits BLE (already solved).

---

## 4. Screen / navigation map (LVGL)

Landscape **480×320**, persistent left or bottom **tab bar**; each tab is an LVGL screen;
entry actions open modal `msgbox`/dialogs mirroring the app's pickers.

- **Dashboard** — baby selector (top), "time since last" cards (feed/diaper/sleep), quick-add
  buttons, running timers. (mirrors `DashboardFragment` / `DailyScheduleFragment`)
- **Scale** — big live weight, **Tare**, **Record→cloud+HA**, **Weigh-feed-weigh** wizard
  (weigh → feed → weigh → intake auto-logged as a feeding). (`ScaleActivity`, `FeedingStartWeight`)
- **Log** — segmented: **Feeding / Diaper / Sleep / Pumping / Note** create+edit+delete with
  the app's dialogs: amount (metric/imperial), duration, side, diaper Wet/Dirty/Both, timers.
- **Growth** — **Weight / Length** lists + **LVGL chart** with **WHO percentile** overlay
  (bundle the percentile table in flash), plus **Stats** (averages). (`*GraphActivity`, `Stats`)
- **Baby / More** — baby profile (name, DOB, gender, birth stats), **caregivers/sharing**
  (view members, pending invitations), **notifications/advice** list, **settings** (units,
  account, WiFi, OTA/about).
- **Login** — email/password via LVGL on-screen keyboard → cloud auth → token in NVS.

**Deferred / stubbed (documented, not built first):** Photos, camera, slideshow (no camera
on-device; thumbnails are heavy) and *creating* invitations (view-only first).

---

## 5. Feature mapping (app → ESP)

| App feature | ESP plan | Notes |
|---|---|---|
| Live weighing, tare, stable-detect | **Full** | reuse today's BLE + calibration (`SLOPE`) |
| Record weight → cloud + HA | **Full** | `weight v2 create`; MQTT already done |
| Weigh-feed-weigh intake | **Full** | start/end weight → `feeding v3 create` |
| Feeding / Diaper / Sleep / Pumping / Note CRUD | **Full** | LVGL dialogs + cloud CRUD (see `API.md`) |
| Dashboard / "time since" / timers | **Full** | from local cache + NTP |
| Weight/Length growth charts | **Full** | LVGL `chart` + bundled percentile curves |
| Stats (averages) | **Full** | `stats fetch` or compute from cache |
| Multiple babies + baby profile | **Full** | baby selector; profile edit |
| Caregiver sharing / invitations | **Simplified** | view members + pending; create-invite deferred |
| Notifications / advice | **Simplified** | list view; no push receiver initially |
| Login / account / units | **Full** | on-screen keyboard; NVS |
| Sync (offline-first, incremental) | **Full** | `refresh v3 fetch/{memberId}/{since}` + merge |
| Photos / camera / slideshow | **Deferred** | no camera; revisit as thumbnail viewer |
| Firmware DFU of the *scale* | **Deferred** | out of scope for the app UI |

---

## 6. Cloud client (see [`API.md`](API.md))

- **Auth:** `POST /public/v1/login` → token; send as `X-HatchBaby-Auth`. Persist in NVS;
  re-login on 401. (Root CA for `data.hatchbaby.com` bundled; use `WiFiClientSecure`.)
- **Pull:** `GET /service/app/refresh/v3/fetch/{memberId}/{since}` → apply to local cache by
  `updateDate`, honoring `deleted`.
- **Push:** create/edit/delete per entity (`feeding v3`, `diaper v1`, `sleep v1`, `pumping v1`,
  `note v1`, `weight v2`, `length v1`, `baby v1`, `photo` upload, `invitation`, `preferences`).
- **Time:** NTP at boot; all entries timestamped locally in the member's timezone.

---

## 7. Memory & performance budget

- LVGL draw buffer(s): partial (e.g. 480×40 ×2 double) or full framebuffer in **PSRAM**.
- Local cache + percentile table + fonts + TLS buffers: comfortably within 16 MB flash / 8 MB PSRAM.
- Watch: TLS handshake heap spikes vs BLE — stagger sync so a cloud call isn't mid BLE connect;
  keep `num_ctx`/BLE MTU modest; one HTTPS request in flight at a time.

---

## 8. Milestones (each independently useful)

- **M0 — Foundation (the gate):** migrate to Arduino-3.x, bring up **LVGL + AXS15231B display
  + I²C touch**; touch-calibrated "hello world" with a button that responds. Keep a fallback
  branch at the working 1.4.9 build. *Do not proceed until touch is solid.*
- **M1 — App shell:** tabview, theme, on-screen keyboard, **Login → cloud token** in NVS,
  baby selector. Retain OTA + WiFi log (ports 2323/2324) through the new stack.
- **M2 — Sync + Dashboard:** incremental pull → local cache; Dashboard "time since last" +
  recent activity; baby switching.
- **M3 — Scale:** live-weight screen, Tare, **Record→cloud+HA**, weigh-feed-weigh wizard.
- **M4 — Logging:** Feeding / Diaper / Sleep / Pumping / Note create-edit-delete → cloud,
  with the app's amount/duration/type dialogs and running timers.
- **M5 — Growth & stats:** Weight/Length lists + LVGL charts + percentile overlay + Stats.
- **M6 — Polish:** caregivers/sharing view, notifications/advice list, settings/units, HA
  mirror parity, robustness (offline queue, token refresh, reconnect).
- **Deferred:** photos/camera/slideshow, create-invitation, push receiver.

---

## 9. Risks & open questions

1. **Touch-driver migration (highest risk).** AXS15231B touch + Arduino-3.x/LVGL must work on
   *this* board. Mitigation: prove on a throwaway sketch first (M0), keep the 1.4.9 build as
   fallback, and pin exact lib versions once green.
2. **BLE + WiFi/TLS + LVGL contention** on memory/CPU. Mitigation: one HTTPS at a time, LVGL on
   its own core, BLE deinit during OTA (already handled).
3. **Cloud auth longevity / rate limits** — token lifetime, 401 handling, refresh cadence.
4. **Keeping remote-dev alive** through the stack change (OTA, log/ctrl ports) — validate in M1.
5. **Local storage engine** — LittleFS + JSON vs a tiny embedded DB. Start LittleFS+JSON; revisit
   if query needs grow.

---

## 10. Branch & build plan

- New branch **`esp-app`** off `master`; new PlatformIO env `esp-app` (Arduino-3.x platform,
  LVGL, lv_conf, AXS15231B driver, NimBLE-Arduino 2.x, WiFiClientSecure, ArduinoJson).
- Keep `relay-experiment` and the working 1.4.9 `jc3248w535`/`ota` envs untouched as fallbacks.
- Reuse from today's firmware: BLE scale read + calibration, MQTT/HA discovery, OTA + WiFi log,
  `tools/remote-flash.sh`.

*Design v1 — 2026-07-09. Targets the feature set in `APP_FEATURES.md`; endpoints in `API.md`.*
