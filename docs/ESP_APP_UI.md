# Hatch Grow — ESP LCD App UI

The on-device UI for the `esp-appv8` firmware (Arduino 2.x + LVGL 8 + the proven
NimBLE-1.x dual-role relay). It runs on the JC3248W535 (480×320 landscape,
AXS15231B, I2C touch) and is a **self-contained baby tracker** backed by Home
Assistant — it covers the on-device-appropriate subset of the official Hatch app
(see [`APP_FEATURES.md`](APP_FEATURES.md) §5 for the full coverage map).

The screenshots below are **not mockups** — they are rendered by the headless
simulator (`firmware/sim`) from the exact same UI code the firmware compiles
(`firmware/src/ui8.c`), so they always match the device. See
[Simulator & regression tests](#simulator--regression-tests).

## Layout

A persistent **top bar** (on every tab) shows four status icons on the left and
the live weight on the right, so the current reading is always visible. Icons are
white when active, muted teal when not:

| Icon | Meaning |
|------|---------|
| ⬇ | Real scale linked (ESP → scale BLE central) |
| 📶 | WiFi connected |
| ᛒ | Clone peripheral advertising (a phone can connect) |
| ☎ | A phone is connected to the clone |

Below the bar is a seven-tab bottom **tabview**: **Scale** (default) · **Log** ·
**Growth** · **Weights** · **Today** · **Tare** · **More**. Any tab can be hidden
from *More → General → Tabs to show*.

## Tabs

### Scale  (default) — weighing

![Scale tab](img/tab-scale.png)

The big number is **what Record will save** — the motion-tolerant settled
estimate, not the instantaneous reading — captioned `✓ will record` in green once
it is stable, `– will record` in grey until then. The raw **live** reading sits
under the rule, so the number about to be saved and the number the pad reads
right now are both on screen. Three actions:

- **Tare** — zero the scale against the current ADC baseline.
- **Record** — log the weigh-in (HA, the growth record, and the Hatch cloud).
- **Weigh-Feed-Weigh** — the APK's intake flow: tap once to capture the start
  weight, feed, tap **End feed** to capture the end weight; the difference is the
  **intake**, logged to HA (`hatch_grow/intake`) and counted as a feed.

This is **Rail**, the default layout: **Record** is a tall button up the
right-hand side — where a thumb already is when the other hand is on the baby —
with Weigh-Feed-Weigh under it, and Tare in the card's bottom-left, diagonally
opposite. The chips along the bottom are the **tare items** (see the Tare tab):
each selected item's stored weight is subtracted from the recorded weight, so a
baby weighed in a diaper and clothes still records bare weight.

#### Checklist — the other Scale layout

![Scale tab, Checklist layout](img/scale-checklist.png)

*More → General → Scale layout* switches between **Rail** (above) and
**Checklist**: the same tab with the tare items as a 2×2 grid of ticked chips on
the right, and Record and Weigh-Feed-Weigh as a row along the bottom. Both
layouts are rendered by the test suite, so neither can regress unnoticed.

### Log — activity tracking

![Log tab](img/tab-log.png)

One-tap logging for the core activities, each published to HA with a toast
confirmation:

- **Feeding** — Left / Right / Both / Bottle
- **Diaper** — Wet / Dirty / Wet + Dirty
- **Sleep / Pump** — Start/Stop sleep toggle with a running timer (logs duration
  on stop), Pump L / Pump R
- **Note** — Fussy / Happy / Meds / Temp presets

### Growth — trend

![Growth tab](img/tab-growth.png)

Four ranges. **Live** is the last 20 hours on the pad: forty half-hour buckets,
each holding the *heaviest* reading in that half hour — the question it answers is
"was anything weighed in this half hour, and how much", which a baby being lifted
off mid-bucket must not answer with the empty pad. It is a scale trace, not
growth.

![Growth tab, Months](img/growth-months.png)

**Days**, **Weeks** and **Months** are growth: they read the **growth record**, a
separate store of **one weight per day** (that day's median weigh-in, 400 days, in
its own NVS blob). The 40-row weigh-in log rolls over in a few weeks; the growth
record does not, so Months still reaches back a year after the log that produced
it is gone. It can also be [filled from the Hatch
cloud](#the-growth-record) for the days that pre-date the device.

### Weights — recorded-weigh-in log

![Weights tab](img/tab-weights.png)

A **scrollable, date-grouped list of recorded weigh-ins** — weight on the left,
time on the right, mirroring the Hatch app's Weight screen. Each **Record** press
prepends an entry (newest on top, under a "Today" header) and scrolls the list to
it. The list holds the last 40 records (NVS, reconciled from HA's retained
`weightlog` on boot); weights re-format when the unit (g/kg/lb) changes.
Timestamps are local wall-clock (device TZ = Pacific); the cloud/HA writes remain
UTC.

### Today — dashboard

![Today tab](img/tab-today.png)

Daily count tiles (feeds / diapers / sleeps), the running sleep timer, and the
last-activity summary. (Counts are per session since boot; HA keeps the
timestamped history for true daily stats.)

### Tare — what the baby is wearing

![Tare tab](img/tab-tare.png)

Four stored item weights — **Diaper**, **Clothes**, **Swaddle**, **Mittens** out
of the box. Put the item alone on the pad and press **Weigh**; its weight is
stored in NVS and the checkbox decides whether it is subtracted. The header shows
the raw pad reading and the total being subtracted, so the two numbers can always
be reconciled. A **Weigh** that reads implausibly for that item is refused rather
than stored.

#### Renaming an item

![Renaming an item with the 注音 keyboard](img/rename-zhuyin.png)

Tap a name — on the Tare tab, or from *More → General → Tare item names* — and the
rename sheet comes up with two keypads: **ABC**, and **注音** for a Chinese name.
The name is what the Tare tab, the Scale tab's chips and every toast about that
item then call it, in either UI language; an **empty** field puts the item back on
its built-in, translated name, which is also what gets stored, so a device renamed
under the Chinese UI does not show Chinese after switching to English.

The 注音 keypad is the **大千 layout** — the one on every phone sold in Taiwan,
`ㄆ` under `q`, `ㄇ` under `a`, `ㄈ` under `z` — not the order the symbols are
recited in. Rows 2–4 are the phone's, key for key — 30 of the 37 symbols under
the finger that already knows them. Row 1 is the phone's row **without its four
tone keys**: this input method matches **toneless**, so `ˇ ˋ ˊ ˙` would be four
dead keys in the best positions on the pad. Its seven symbols pack to the left in
the phone's order (`ㄦ`, which the phone draws in the corner of `ㄢ`, gets a cell
of its own), and OK / ABC / backspace sit together at the right end, tinted, with
**backspace in the corner** — where the phone keeps it and where the ABC keypad
has its own. ABC is the middle one deliberately: a thumb that slips off backspace
switches keypad rather than committing a half-typed name.

It is a real input method, not a list of preset names:

| | |
|---|---|
| Characters | the **5401 of Big5 level 1** (常用國字) |
| Words | **47,872** two-syllable words, offered ahead of single characters — `ㄋㄧㄠㄅㄨ` gives **尿布** first |
| Fallback | any syllable can always be committed one character at a time, so a word the dictionary has never seen (安撫巾) is still typeable |
| Flash | ~780 KB: 440 KB of font at 16 px, 322 KB of tables |

The dictionary is generated by [`tools/gen_zhuyin.py`](../tools/gen_zhuyin.py) from
libchewing's readings and frequencies (LGPL-2.1-or-later; the generated header
carries the notice). The **font is generated from the same character set** — a
character the keyboard can type but the font cannot draw would be a blank box in
the baby's clothing list, so `tools/gen_cjk_font.sh` asks the dictionary generator
what glyphs it needs rather than keeping its own list.

Why a whole character set rather than the top N by corpus frequency: a 3000-character
frequency cut cannot type **包巾** or **襪子** — in a general corpus 巾 and 襪 are
rare, and two of the four things this keyboard exists to name need them.

### More — settings & device

![More tab](img/tab-more.png)

Two pages. **Setup** holds the things that are set once — Wi-Fi network, paired
scale (with a BLE **scan/picker**), MQTT broker, and the baby's birth date and
birth weight. **General** holds the everyday ones — **Units** (g / kg / lb / lb-oz
/ oz, persisted to NVS), **LCD brightness**, **Screen timeout** (1–30 min or
Never — the screen only; the radio stays up), **Language** (English / 繁體中文),
**Tabs to show**, **Scale layout**, plus scale **battery %**, **device info** read
over BLE, and a connectivity summary.

## When a weigh-in looks wrong

![Unusual reading](img/rec-confirm.png)

The firmware knows what the baby can plausibly weigh today — birth weight, age in
days, and the last **trusted** weigh-in as an anchor (see
[`DYNAMIC_WEIGHING.md`](DYNAMIC_WEIGHING.md)); the band is published retained to
`hatch_grow/weight_settled/attr` as `band_lo` / `band_hi`. Pressing **Record** on
a reading outside that band puts up this sheet instead of recording and
explaining afterwards in a toast that is gone by the time anyone looks at the
Growth tab.

It does not refuse the reading — a scale that quietly drops data it disagrees with
is worse than one that records a number you can delete. **Cancel** is the filled
bottom button because leaving is the safe answer here; **Record anyway**
re-reads the estimator rather than saving a number from a few seconds ago.

The band is **disabled** when no birth weight is configured or before NTP has set
the clock — then nothing asks.

### The growth record

The growth record is reachable on the log port (`nc <esp-ip> 2323`):

| Command | Does |
|---|---|
| `dhshow` | print the whole record, oldest first — the output is itself a valid `dhput` line, so it is the backup |
| `dhput 2026-09-14 3417 2026-09-15 3380 …` | import date/gram pairs; a date already in the record is replaced, a malformed pair is rejected and counted |
| `dhdel 2026-05-01` | drop one day |

A bad day that was already saved takes **both** halves: `wlogdel <i>` removes the
row from the weigh-in log, and `dhdel <date>` removes the day from the growth
record — deleting a day's only log row otherwise strands its value forever,
because the boot-time re-derive only recomputes days the log still holds.

`tools/hatch_backfill.py` fills the record from the Hatch cloud for the days that
pre-date the device. It takes each day's **median**, matching what the firmware's
own compaction does, and skips days the device already holds (`--overwrite` takes
the cloud's value instead). Without `--send` it only prints what it would write:

```bash
python3 tools/hatch_backfill.py --host hatch-grow.local        # dry run: what would be sent
python3 tools/hatch_backfill.py --host hatch-grow.local --send
```

## Data flow to Home Assistant

**HA is the local, "Hatch-like" backend** — every weigh-in and activity is synced
there via MQTT auto-discovery, so HA holds the full record (DB + web UI). Weights
*also* go to the real Hatch cloud (below); activities stay local to HA. All weights
are canonical **grams**; units are a display-only choice on-device.

| Topic | HA entity | Notes |
|-------|-----------|-------|
| `hatch_grow/weight` | `sensor…_weight` (g) | live |
| `hatch_grow/recorded` (ret.) | `sensor…_recorded_weight` (g) | Record button |
| `hatch_grow/weightlog` (ret.) | `sensor…_weight_log` (count + `entries` attr) | **full weigh-in log** as retained JSON `{"n","entries":[{g,d,t}]}`; the broker keeps it so the ESP **reconciles from HA on boot** (adopts it if more complete than local NVS) — no cloud needed |
| `hatch_grow/intake` (ret.) | `sensor…_feed_intake` (g) | weigh-feed-weigh |
| `hatch_grow/battery` (ret.) | `sensor…_scale_battery` (%) | from scale BLE |
| `hatch_grow/activity/{feed,diaper,sleep,pump,note}` + `/attr` (ret.) | `sensor…_last_{feed,…}` | **timestamp** sensor per type (event time), JSON attr `{detail}` — a per-activity log |
| `hatch_grow/log` + `/log/attr` (ret.) | `sensor…_last_activity` | overall rollup: `{type,detail,ts}` |
| `hatch_grow/count/{feed,diaper,sleep}` (ret.) | `sensor…_{feeds,diapers,sleeps}_today` | daily counts |
| `hatch_grow/phone` | `binary_sensor…_phone_connected` | |
| `hatch_grow/status` | availability (`online`/`offline` LWT) | |

Each activity tap publishes a fresh ISO-8601 timestamp to its per-type sensor, so
HA's recorder keeps a full timestamped history you can list/chart per activity —
the local equivalent of the Hatch app's per-activity logs.

### Hatch cloud sync

Pressing **Record** also writes the weigh-in to the **Hatch cloud**
(`data.hatchbaby.com`) so it appears in the official app, exactly as the scale
itself would. The device authenticates with the creds in `secrets.h`
(`HATCH_EMAIL`/`HATCH_PASS`), fetches its `memberId` once, then
`POST /service/app/weight/v2/create` with an NTP-stamped body (grams, `category:"Grow"`,
a client `uniqueKey`, `babyId`/`memberId`). See [`API.md`](API.md) for the schema.

Debug: `nc hatch-grow.local 2323` then type `synctest` — the device does a full
**create + delete** round-trip against the cloud and logs each step, proving the
path without leaving a record in the account.

## Simulator & regression tests

The UI layout lives in a **hardware-free** module, `firmware/src/ui8.{c,h}` (zero
Arduino/BLE/WiFi deps). Both the firmware **and** a headless PC simulator compile
it, so a preview can never drift from the device.

```
firmware/src/ui8.c        # shared UI (compiled into firmware AND sim)
firmware/sim/sim_main.c   # headless harness: renders each tab to a framebuffer
firmware/sim/lv_conf.h    # host LVGL config (mirrors firmware/lvconf8, host tick)
firmware/sim/render.sh    # build sim + render PNGs  ->  firmware/sim/out/
firmware/sim/test.sh      # golden-image regression test
firmware/sim/golden/      # committed reference render of each tab
```

The simulator builds `ui8.c` against the **same LVGL 8.4.0 source** PlatformIO
downloaded and renders to an in-memory RGB framebuffer — no display, X server, or
ESP required (just `gcc` + ImageMagick). The render is **bit-exact deterministic**.

### Preview the UI

```bash
firmware/sim/render.sh          # -> firmware/sim/out/{scale,log,growth,today,more}.png  (+ @2x)
```

### Run the regression test

```bash
firmware/sim/test.sh            # re-render + pixel-compare against firmware/sim/golden/
```

It renders every tab — in both languages, plus the Rail layout, each Growth
range, the sheets and the boot splash — and compares pixel-exact against the
committed goldens,
failing if the UI changed unexpectedly. After an **intended** UI change, refresh
the goldens and the doc images:

```bash
firmware/sim/test.sh --update   # accept current render as the new golden
for n in scale log growth weights today tare more; do
  cp firmware/sim/out/${n}@2x.png docs/img/tab-${n}.png
done
# the three docs images that are not a plain tab render come from the goldens
for g in scale_checklist:scale-checklist growth_months:growth-months rec_confirm:rec-confirm \
         rename_zy:rename-zhuyin rename:rename-abc; do
  convert firmware/sim/golden/${g%%:*}.png -filter point -resize 200% docs/img/${g##*:}.png
done
# README.zh-TW.md shows the Traditional Chinese UI, from the _zh goldens
for g in scale_zh:scale log_zh:log growth_zh:growth growth_months_zh:growth-months \
         weights_zh:weights today_zh:today tare_zh:tare more_zh:more \
         rec_confirm_zh:rec-confirm rename_zh:rename-zhuyin; do
  convert firmware/sim/golden/${g%%:*}.png -filter point -resize 200% docs/img/zh/${g##*:}.png
done
```

> Run `firmware/sim/test.sh` before every commit that touches `ui8.c`. A non-zero
> exit means a tab regressed — review the diff, then `--update` only if intended.

## Build & flash the firmware

```bash
cd firmware
pio run -e esp-appv8 -t upload      # USB /dev/ttyACM0
nc hatch-grow.local 2323            # runtime log (or: cat /dev/ttyACM0)
```
