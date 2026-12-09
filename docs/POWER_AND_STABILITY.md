# Weight Stability, Display & Power Management (esp-appv8)

Firmware work on the on-device app (`firmware/src/app8.cpp` + `ui8.{c,h}`, env
`esp-appv8`) covering weight smoothing, a persisted LCD brightness control, a
low-energy idle/wake cycle, a stabilized tare, and WiFi-follows-screen power
gating. All measured on-device (JC3248W535, hatch-grow.local).

Commits: `426d3f9` (Kalman + brightness/idle/wake), `7b3c633` (deferred tare),
`0576be2` (WiFi-follows-screen).

---

## 1. Kalman weight filter

The raw load-cell ADC was jittery and drifty. A 1-D Kalman filter (`kalmanAdc()`)
smooths it **in ADC units, before tare/slope**, so tare stays exact. `curGrams()`
and both tare paths read the filtered value `s_adc_f`.

- Constant-value model: `predict P += Q; K = P/(P+R); x += K·(z−x); P·=(1−K)`.
- Tuning (`KF_Q=6`, `KF_R=4000`): smooth at rest, still responsive.
- **Adaptive gain:** an innovation larger than `KF_JUMP` (~30 g) inflates the
  covariance so a real load change (baby on/off) snaps through instead of lagging.

The filter runs once per BLE ADC sample in `loop()`; everything downstream (UI,
MQTT→HA, chart, WFW, HTTP `/w`) sees the smoothed weight.

## 2. LCD brightness — slider + persistence

A **Brightness** slider on the **More** tab (`ui8.c`, `on_brightness` callback)
maps **10–100 %** to the backlight PWM (ledc ch7). Applied live while dragging;
**persisted to NVS** (`Preferences`, namespace `hatch`, key `bright`) with a **1 s
debounce** so a drag doesn't hammer the flash. Restored and shown on the slider at
boot, so the setting **survives an unplug**. Min 10 % ⇒ never fully dark when "on".

## 3. Low-energy idle-off + wake

After **1 min with no touch** the backlight turns off (`lv_disp_get_inactive_time`);
BLE/MQTT streaming keeps running. It turns back on when:
- a **touch** occurs (resets LVGL's activity timer), or
- the weight changes by **≥ 500 g** ("pressed hard enough" / baby placed).

On wake the backlight returns to the saved brightness and the idle timer is reset
(`lv_disp_trig_activity`). Verified on-device: `[lcd] idle 60s -> screen off … still
streaming`.

> Note: the screen sits on the weighing pad, so **pressing the screen registers as
> ~5 kg on the load cell** — a firm press trips the weight-wake too (harmless).

## 4. Deferred / stabilized tare

`on_tare()` used to latch the instantaneous value, which caught a mid-transient
reading — so the scale drifted off 0 right after taring. Now tare is **deferred**:
it sets a pending flag ("taring – hold still…") and zeros on the next **stable**
reading (reuses the ±3 g-for-1.2 s stable detector), with a **4 s fallback** if it
never fully settles. Guards against taring with no scale connected. Result reads 0
and holds.

## 5. WiFi follows the screen (off by default since 2026-09-21)

WiFi is ~2/3 of the average draw, so the radio *could* be gated on the screen
state. **It no longer is, and there is no longer a setting for it.** This board is
permanently USB powered, so the saving buys nothing, and what it cost was real —
the device dropped off the network minutes after anyone stopped touching it,
taking OTA, the log port and Home Assistant with it. When the UI wedged (see the
LVGL heap note below) the screen never woke, so WiFi never came back and the fix
could not be pushed at all.

The default was flipped first and the old behaviour left behind a **"Keep WiFi on
when screen off"** checkbox on More. That checkbox is gone too, with the shutdown
path (`wifiShutDown()` / `wifiBringUp()` and the `wifikeep2` key): a control whose
wrong position makes the scale unreachable is not worth having on a device someone
has to walk over to. **The radio is up from boot to reboot.** Power stays low via
WiFi modem sleep, which BLE coexistence forces on regardless; the screen still
sleeps as before. Only ever *enable* modem sleep — disabling it while BLE is up
aborts coexistence init.

### Why OTA kept failing, and what the ping numbers did NOT mean (2026-11-24)

Twenty-two OTA attempts died between 0% and 34%, every one of them logging
`[ota] error 3 -> restart`. The cause was not the radio. It was this, in the
Arduino core:

```
ArduinoOTA.cpp:23   , _ota_timeout(1000)
ArduinoOTA.cpp:280  size_t waited = _ota_timeout;
ArduinoOTA.cpp:299  _error_callback(OTA_RECEIVE_ERROR);   // -> "[ota] error 3"
```

If the next chunk is more than **one second** late, the device aborts and
restarts. espota's protocol makes that a losing bet: it sends 1024 bytes and
waits for an ack before sending the next, so this image costs **2659 sequential
round trips**, about ten minutes at the rate this link sustains — ten minutes
without a single gap over a second. `ArduinoOTA.setTimeout(20000)` in
`wifiOtaSetup()` is the fix, and it costs nothing when the link is healthy.

**A correction, recorded because the wrong version of it was written down here
first.** Pinging the panel from a desktop showed a 53 ms floor against the
gateway's 2.2 ms, and that was read as proof of modem sleep keeping the station
asleep between beacons. It was not. Measured again over a **wired** path to the
same panel across the same AP, the floor was **5 ms with zero loss** — a station
in deep modem sleep cannot answer in 5 ms. Most of that 53 ms floor and most of
the 10-25% loss were the measuring desktop's **own** WiFi leg, not the panel's.

What is true: the AP-to-panel leg is genuinely lossy and varies minute to
minute, and the desktop's leg added about 15 points of loss on top. What is not
true: that the panel sleeps through its traffic, or that disabling modem sleep
was the fix. Three host-side mitigations were tried against the real stalls and
**none** moved the number — 16 KB application chunks made it worse, a 536-byte
MSS quartered throughput, and `rto_min 50ms` changed nothing measurable.

The lesson worth keeping: the answer came from attaching to the panel's own log
port (2323) and reading what the device said about itself, which took minutes.
Inferring it from ping statistics took hours and produced a wrong conclusion
confident enough to get written into this file.

`[hb]` now carries `rssi=`, `ch=` and `ap=` so the radio's own numbers are on
the record next time. `ap=` matters as much as `rssi=`: `wifiReconnect()` pins
the cached BSSID and only drops it after three *failed* tries, so a panel glued
to a distant mesh node looks exactly like one with a bad antenna.

A battery build would want the gating described below; it would have to bring the
code back, which is why the shape of it is kept here:

- **Awake** → WiFi up, streaming to HA.
- **Idle** → 5 s after the screen sleeps (grace to flush any record/cloud write),
  `wifiShutDown()` does a **clean MQTT disconnect** then `WiFi.mode(WIFI_OFF)`.
  Clean disconnect ⇒ **no LWT** ⇒ HA keeps showing the last weight instead of going
  *unavailable*.
- **Wake** → `wifiBringUp()` reconnects with the **cached BSSID + channel** (skips
  the channel scan). `onWifiConnected()` re-arms servers/OTA/NTP/MQTT on each connect;
  system time persists across WiFi-off, so cloud timestamps still work.

BLE stays on the whole time as the wake source. A connected log client keeps WiFi
up (for maintenance/OTA). Network services in `loop()` are gated on `g_wifiOn`.

Design decision (confirmed with the user): **no live weight in HA while the screen
is off** — HA holds the last value; the fresh weight lands within a few seconds of
waking. The local LCD weight is always instant (BLE never sleeps).

---

## Measurements (on-device)

| Metric | Value |
|---|---|
| LCD weight on wake | **instant** (BLE never sleeps) |
| **WiFi wake reconnect** | **~2.5 s** (`up=2472ms`, cached-BSSID fast-connect) → MQTT reconnects, weight to HA |
| WiFi **cold/boot** connect | ~10–15 s (full scan + DHCP; slow because the link is weak) |
| Idle-off | fires at 60 s, streaming continues |

## Battery — two 18650 (also feeding the scale, replacing 3×AA)

- Pack: 2 × ~3000 mAh @ 3.7 V ≈ **22 Wh**; ~17–19 Wh usable after conversion/cutoff.
- **Always-on WiFi:** avg ~0.8–1.0 W → **~1 day** (~15–24 h).
- **WiFi-follows-screen (removed; a battery build would have to put it back):** idle
  would drop to the **BLE floor ~0.3–0.4 W** → **~1.5–2.5 days**. Worth it on a
  battery; on USB it only makes the device unreachable, which is why it is gone.
- The scale's own draw (continuously BLE-streamed) is minor (~0.05–0.1 W).
- Deeper (not done): light-sleep the ESP between BLE events — but that risks the
  weight-wake, so BLE-on is the practical floor.

## Known constraints

- **Weak 2.4 GHz link (ch 6)** at the scale's location is the real bottleneck: it's
  why the cold connect is 10–15 s *and* why OTA is flaky (~1 in 4). The cached-BSSID
  wake (~2.5 s) mitigates it; a closer AP / cleaner channel would fix both. Optional
  firmware win: static-IP fast-connect (~0.5–1 s) if `hatch-grow.local` is a reservation.
- **DTR/RTS pulse-reset** leaves the AXS15231B touch controller glitching (phantom
  touches → screen never idles). A clean **USB-flash or power-on reset** is fine.

## Build / flash

```
pio run -e esp-appv8 -t upload      # USB /dev/ttyACM0 — ~20 s, RELIABLE (preferred)
pio run -e esp-appv8-ota -t upload  # OTA hatch-grow.local — ~3 min, FLAKY on this link
```
UI can be previewed without hardware: `firmware/sim/render.sh` renders each tab
(including the brightness slider) to a PNG.

> **USB gotcha:** the ESP32-S3 native-USB CDC port (`/dev/ttyACM0`) drops after a
> reset and a *software* reboot won't bring it back — physically re-plug USB to
> re-enumerate.

## The link watchdog (added after "must power cycle to get WiFi back")

For a long time the scale's habit of vanishing from the network was put down to
weak 2.4 GHz at the changing table. Some of it was. Most of it was a bug.

`g_wifiOn` means *"we intend the radio to be up"*, and only `wifiShutDown()` ever
cleared it. Nothing watched for the state that actually happens: `g_wifiOn` true
while the **association is gone** — AP reboot, AP channel change, or beacon loss
under BLE coexistence. In that state:

- `wifiBringUp()` starts with `if (g_wifiOn) return;`, so it did nothing;
- `wifiShutDown()` only runs with the screen off *and* `!keepAlive`, and
  `g_wifiKeep` defaults true, so it never ran either.

`WiFi.begin()` was therefore never called again and the device stayed off the
network until someone unplugged it. The clock went wrong for the same reason:
`configTzTime()` is called from `onWifiConnected()`, so no reconnect meant no
NTP resync and the wall clock free-ran.

The watchdog in `loop()` now notices `g_wifiOn && !WL_CONNECTED` and escalates:

| after | action |
|---|---|
| 15 s | nothing — let the core's own auto-reconnect try first |
| +20 s | `WiFi.reconnect()` |
| +20 s | `WiFi.disconnect(true)` + `WiFi.begin()` with the cached BSSID/channel |
| +20 s, 3rd try on | drop the cache, full `WIFI_OFF`/`WIFI_STA` cycle, full scan |
| 10 min | `ESP.restart()`, but only while the screen is asleep |

Dropping the cached BSSID matters on its own: `WiFi.begin(ssid, pass, chan,
bssid)` targets one AP on one channel, so if that AP moved or went away it could
never succeed, and without the fallback it would have retried forever.

`WiFi.setAutoReconnect(true)` is now set explicitly rather than relied on.

### Testing it

`wifikill` on the log port powers the radio **off** and disables auto-reconnect,
reproducing a stack that cannot come back by itself. Only the watchdog can
recover from it.

A plain `WiFi.disconnect()` is not a useful test: the core's auto-reconnect
restores it in about 12 s, which is the easy case and was never the bug. Measured
with the radio powered off: offline at 21:22:17, **back on its own at 21:23:06,
51 s, no power cycle** — matching the ladder above (15 s grace, a failed
`reconnect()`, then teardown and `begin()`).

A `[clock] skew` line in the log reports the wall clock against the monotonic
one, so clock drift is measured rather than guessed, and `[ntp] clock synced`
marks every correction.

## Crash forensics and auto recovery

A panic already reboots by itself (`CONFIG_ESP_SYSTEM_PANIC_PRINT_REBOOT=y`), so
anything that needed someone to walk over and unplug the scale was a **hang**,
not a crash. Nothing was watching for one: the task watchdog is enabled (5 s,
panics) but subscribes only CPU0's idle task, and the Arduino loop runs on CPU1.

### What the next failure will tell us

Nothing recorded a reset reason before, so the first such hang was undiagnosable
after the fact. Now, at boot:

```
[boot] reset: TASK WATCHDOG (hang) | previous run 176s, heap was 128508, state wifi scale lcd-on
[boot] ** ABNORMAL RESET #1 ** TASK WATCHDOG (hang)
```

The previous run's uptime, free heap and coarse state live in `RTC_NOINIT`
memory, which survives a panic reboot and a software restart but not a power
cycle — exactly the right lifetime, and no flash wear. A count of abnormal
resets goes to NVS (only on an abnormal one, so wear stays negligible) and is
published retained to `hatch_grow/last_reset`, `/crash_count` and
`/prev_uptime_s`, so a crash shows up in HA instead of being noticed when the
scale is already dead. `crash` on the log port prints it on demand;
`crashclear` forgets it.

### The watchdog, and why it is 60 s and armed late

`hang` on the log port wedges the loop on purpose. Measured: wedged at 19:25:28,
watchdog fired, device back by 19:25:53 — about 25 s, unattended, and the next
boot reported `TASK WATCHDOG (hang)`.

Two things had to be tuned, both found on hardware:

- **20 s was too short.** The watchdog fired about 34 s into the first run after
  *every* OTA, because the loop genuinely blocks that long in the post-boot
  burst — the first MQTT connect republishes the whole 40-record weigh-in log
  synchronously over a link with 200–1300 ms RTT. That also incremented the
  crash counter on every flash, making it useless. Now 60 s.
- **Arming in `setup()` was wrong.** Even at 60 s, the right fix is not to race
  the boot burst at all: the watchdog now arms 90 s after boot, once the device
  has settled. A watchdog that reboot-loops is strictly worse than the hang it
  exists to catch.

`esp_task_wdt_delete(NULL)` also runs for the duration of an OTA. A stall there
is safe regardless — the half-written image is on the inactive partition and the
old one boots.

`[slow] loop blocked Nms (wifi=.. mqtt=.. ota=.. cloud=..)` logs any iteration
over 3 s, so the next time something blocks we learn what rather than guessing.

### Heap floor

If the largest contiguous block stays under 25 KB for 60 s *and* the screen is
asleep with no cloud write or OTA in flight, the device restarts. The watchdog
would eventually catch the resulting wedge, but rebooting cleanly while nobody
is using the scale beats panicking mid-weigh-in.

### The panel's radio is the bottleneck, not the network (2026-11-24, later)

Twenty-four OTA attempts had failed. The question "why does the scale keep
dropping off WiFi" had two answers and I only owned the first one.

**Measure the neighbours.** The decisive number is not the panel's packet loss,
it is the panel's loss *next to another device on the same AP over the same
path*. From a wired host (wired to the gateway, so the measuring host contributes no air
leg of its own):

| device | loss | min/avg/max RTT |
|---|---|---|
| panel `.54` | 23.3% | 87 / 1178 / 3088 ms |
| another ESP `.141` | 0% | 2.5 / 40 / 128 ms |
| another ESP `.209` | 0% | 18 / 80 / 396 ms |

Same AP, same subnet, same measuring host, same minute. That single table
retires every network-side hypothesis — AP, channel, Minimum RSSI, 802.11r,
router configuration — without touching the router at all. Whatever is wrong is
on this panel's side of the air.

**A cold boot does not fix it.** A full power cycle re-associates from scratch,
with no cached BSSID and a fresh scan: 23.3% loss, avg 1178 ms. The
`g_netCached` fast-reconnect path was not the problem.

**Not all the dropouts were self-inflicted.** The looping `flash.sh` made this
much worse — a failed OTA logs `[ota] error 3 -> restart` and reboots, and six
tries over five hours is a reboot every few minutes on a scale in daily use. But
after that loop was killed, a gated watcher that made *no* attempt at all
recorded the panel at `0/10 reachable` for 25 consecutive minutes
(20:14 → 20:39). Nothing was touching it. The panel disappears for half-hour
stretches on its own. Both things were true, and blaming only the loop hid the
real fault.

**`WiFi.setSleep(true)` is unconditional, including during an OTA.** It is
deliberate — turning modem sleep off while BLE is up aborts coexistence init —
and it explains the latency shape (min 87 ms, avg 1178 ms, `pipe 7`: the radio
naps between beacons and the AP queues for it). It does **not** explain 23%
loss or 25-minute absences; loss that heavy is RF, not scheduling.

The useful consequence: `ArduinoOTA.onStart()` already quiets BLE, so at that
moment the coexistence objection no longer holds and `WiFi.setSleep(false)`
becomes legal for the duration of the flash. That is the next fix to try. It is
NOT verifiable in the simulator and the HIL suite is stale, so it does not go on
the device on a hunch — the last person to assume "turning sleep off is probably
fine" broke coexistence init.

**`wifikill` is fault injection and can strand the panel.** It powers the radio
down *and* clears auto-reconnect, by design, so only the link watchdog recovers
it. The watchdog's last resort is:

```c
if (down > WIFI_DEAD_MS && !g_lcdOn && !g_cloudPending) { ESP.restart(); }
```

`!g_lcdOn` is a precondition, and the idle sleep that clears `g_lcdOn` is itself
skipped when the screen is set to Never (`g_idleMin == 31`). With the screen
pinned on, the ten-minute self-rescue **never fires** and the panel sits off the
network until somebody unplugs it. It did: 25 minutes of polling found nothing,
and the whole `the Wi-Fi subnet` had no device answering on 2323 or 3232. Reading
the recovery path was not enough; I read past the `!g_lcdOn`. Do not send
`wifikill` to the panel in the house unless you are willing to walk over to it.

**Before any power cycle, clear the pad.** Boot tare zeroes against whatever is
sitting on it.

**Host-side tuning is exhausted.** 16 KB chunks (`espota-big.py`) desync the
per-read ack and measure *worse* than stock (peak 0–3% vs 26–34%);
`TCP_MAXSEG 536` roughly quartered throughput; `rto_min 50ms` changed nothing
measurable; `--timeout` 30 s → 120 s removed the premature kills but not the
failures. Stock `espota.py` with 1024 B chunks remains the best configuration.
