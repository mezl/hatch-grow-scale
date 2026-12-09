# Hatch Baby (Grow) App — Feature Inventory

Reverse-engineered from the decompiled APK **Hatch+Grow 2.2.4** (`com.hatchbaby`).
This catalogs everything the official app does, so we know what a self-hosted
replacement (HA integration + ESP32 bridge) would need to cover. See also
[`API.md`](API.md) (cloud endpoints) and [`BLE_PROTOCOL.md`](BLE_PROTOCOL.md) (scale BLE).

> Source: `~/software/ha-hatch_grow_scale/Hatch+Grow_2.2.4_APKPure/sources/com/hatchbaby/`

---

## 1. What the app is

A **baby-tracking app** built around the **Hatch Baby Grow** smart changing-pad
scale ("SCP" = Smart Changing Pad). It logs feeds, diapers, sleep, pumping, growth
(weight/length), notes, and photos for one or more babies; syncs everything to the
Hatch cloud; shares a baby across multiple caregivers; and drives the Grow scale
over Bluetooth for live/automatic weighing.

---

## 2. Feature areas

### Baby profiles
- Multiple babies per account (`AddBabyActivity`, `MyBabyFragment`, `BabyInfoActivity`).
- Per baby: name, **gender** (Unknown / Male / Female), **birth date**, **due date**,
  **birth weight**, **birth length**.
- Edit / delete baby; switch active baby.

### Activity tracking (the core log)
Each entry is timestamped, editable, deletable, soft-deleted + cloud-synced, and
attributed to the caregiver (`memberId`) who logged it.

- **Feedings** (`FeedingsFragment`, `FeedingEntryActivity`) — nursing (Left / Right /
  Both side), bottle, breastmilk vs formula, amount (metric/imperial), duration per
  side, running timers, and **weigh-feed-weigh** intake via the scale (start/end weight).
- **Diapers** (`DiapersFragment`) — **Wet / Dirty / Both**, time, notes.
- **Sleep** (`SleepsFragment`) — start/end, duration, notes; running sleep timer.
- **Pumping** (`PumpingsFragment`) — amount, side, duration, time.
- **Notes** (`NotesFragment`) — free-text dated notes.
- **Weight** (`WeightsFragment`) — from the scale or manual; raw + calibrated grams/lb/kg.
- **Length** (`LengthsFragment`) — manual, metric/imperial input.
- **Photos** (`PhotosFragment`, `PhotoDate`) — dated baby photos, original + cropped,
  cloud upload/download.

### Growth charts & stats
- Graph screens for **Weight, Length, Feedings, Diapers, Sleep** (`*GraphActivity`).
- **Percentile curves** — bundled WHO/growth percentile database (`PercentileDataBase`)
  to plot baby vs population percentiles.
- **Stats** (`StatsFragment`, `Stats` entity) — averages: amount/feeding, minutes/feeding,
  time/feeding, #feedings/day, #diapers/day, #sleeps/day, minutes of sleep.

### Dashboard & schedule
- **Dashboard** (`DashboardFragment`, `PagerDashboardFragment`) — at-a-glance recent activity.
- **Daily schedule** (`DailyScheduleFragment`) — timeline of the day's entries.
- **Running timers** dialog (`HBRunningTimersDialog`) — live feeding/sleep timers.

### Grow smart scale (Bluetooth) — see [`BLE_PROTOCOL.md`](BLE_PROTOCOL.md)
- **Pairing / onboarding wizard** (`SCPRegistrationStep1–6`, `GrowOnboardingActivity`,
  `FirstGrowRegistrationActivity`) and **reconnection** flow.
- **Device list / management** (`ScalesActivity`, `SCPListActivity`) — multiple scales,
  register/unregister to the cloud + baby.
- **Live weighing** (`ScaleActivity`) — real-time ADC → grams, **tare/zero**,
  **stable-weight detection**, unit display (kg/lb).
- **Passive weighing / passive tare** — background auto-weigh + multi-sample tare.
- **Weigh-feed-weigh** — capture start & end weight around a feed to compute intake
  (`FeedingStartWeight`, `Feeding.startWeight/endWeight`).
- **Calibration** — read/verify factory calibration (`CalibrationProtocol`).
- **Battery level**, **device info** (model/serial/firmware/hardware).
- **Firmware update** — Nordic **DFU** / bootloader unlock (`StartBootloaderCustomRadioOperation`),
  **recovery mode** detection (`GrowDFU`).
- Scale command set (text over BLE): `GT` get-time · `ST` set-time · `GX` get-name ·
  `SX` set-name · `GF` get-factory · `SF` set-factory · `GBK`/`SBK` bootloader-key.
  Responses: `OK`, `E01`–`E06`, `E50`, `Unknown`.

### Accounts & caregiver sharing
- **Sign up / log in / log out** (`LandingActivity`, `LogInFragment`, `EntryActivity`).
- **Forgot password** / **change password** (`ForgotPasswordActivity`, `ChangePasswordActivity`).
- **My account** (`MyAccountActivity`) — profile, email, timezone, default unit of measure.
- **Members** — the account holder + linked caregivers (`Member`).
- **Share a baby** (`ShareFragment`) via **email invitations** (`Invitation`: invitee email,
  status, inviting member) → **SharedBaby** (grantor ↔ receiver) so multiple caregivers
  log to the same baby.

### Notifications, alerts & advice
- **Push notifications** registration (`push/`, `PushPreferences`).
- **Notifications center** (`NotificationsActivity`).
- **Alerts** (`Alert`: type, time, linked feeding key) — e.g. feeding/care reminders.
- **Advice** (`AdviceContentProvider`, `AdviceDialogFragment`) — tips with title, text,
  image, support link, valid-from/until window.
- **In-app tips** (`InAppTipDialogFragment`).

### Camera / photos / slideshow
- **Camera** capture (`CameraActivity`), **photo gallery** & **slideshow**
  (`SlideshowActivity`, `SlideshowGalleryActivity`).
- **Remote** screen (`RemoteFragment`) — companion device control surface.

### Settings & data
- **Settings** (`SettingsFragment`) — units (kg/lb), preferences (`preferences` API),
  about (`AboutActivity`).
- **Offline-first local DB** — GreenDAO SQLite with **ContentProviders** per entity,
  soft-delete (`deleted`) + `createDate`/`updateDate` for conflict-free sync.
- **Cloud sync** — incremental refresh (`refresh v3 fetch/{memberId}/{since}`),
  paged refresh, polling; **CSV export** support (`CsvBean`).

---

## 3. Data model (entities & fields)

Every record carries `id`, `createDate`, `updateDate`, `memberId`, a soft-delete flag,
and (server id) `rhbId` for sync.

| Entity | Key fields |
|---|---|
| **Baby** | name, gender, birthDate, dueDate, birthWeight, birthLength, memberId |
| **Feeding** | startTime, endTime, durationInSeconds, durationLeft/Right, feedingType, feedingMethod, feedingSource, feedingCategory, amount, rawAmount, **startWeight/endWeight**, scpFeedingKey, manualEntry, babyId |
| **Diaper** | diaperDate, diaperType (Wet/Dirty/Both), details, babyId |
| **Sleep** | startTime, endTime, durationInSeconds, details, babyId |
| **Pumping** | startTime, durationInSeconds, amount, side, details |
| **Note** | noteDate, details |
| **Length** | measurementDate, length, details, babyId |
| **Weight** | measurementTime, weight, rawWeight, category, uniqueKey, manualEntry, babyId |
| **Photo** | photoDate, original/cut keys, upload/download URLs, status, babyId, takerId |
| **Member** | email, firstName, timezone, defaultUnitOfMeasure, active, babies[] |
| **Invitation** | inviteeEmail, status, inviteDate, baby, extendingMember |
| **SharedBaby** | baby, grantorMember(email/name/id), receivingMember(email/name/id), shareDate |
| **Advice** | adviceCode, title, text, imageUrl, supportLink, validFrom, validUntil, baby |
| **Alert** | alertType, alertTime, scpFeedingKey, baby |
| **Stats** | avg amount/feeding, minutes/feeding, time/feeding, #feedings, #diapers, #sleeps, minutes of sleep, baby |

**Enums**
- `DiaperType`: Wet, Dirty, Both
- `FeedingType` (nursing side): Left, Right, Both, Bottle
- `Gender`: Unknown, Male, Female
- `UnitOfMeasure`: Unknown, KG, LB
- `EntryType` (sync record kinds): Feeding, Weight, Length, Diaper, Sleep, Note, Alert,
  Stats, Photo, SharedBaby, Invitation, Scale, Refresh, Pumping, ExtendedMemberData, Advice, Poll

---

## 4. Cloud API surface

Base host `data.hatchbaby.com`. Auth: `POST /public/v1/login` → token in
`X-HatchBaby-Auth`. Full detail in [`API.md`](API.md).

- **Auth**: `POST /public/v1/login`, `POST /public/v1/resetPassword`,
  `PUT /service/app/member/v1/password/update`, member create.
- **Sync**: `GET /service/app/refresh/v3/fetch/{memberId}/{since}`, extended member data,
  paged refresh, poll.
- **Baby**: create / update / delete.
- **Log entries** (each create / update / delete): feeding (`v3`), diaper, sleep,
  pumping, note, weight (`v2`), length.
- **Photos**: request upload URL + confirm upload.
- **Sharing**: invitation create/update, sharedBaby delete.
- **Scale**: fetch scales, register / unregister.
- **Preferences**: create-or-update.
- **Advice / Alerts / Stats**: fetch.
- **Metrics**: analytics event create.
- **Push**: device token registration.

---

## 5. Coverage vs. this project

The ESP app (`esp-appv8`) is a self-contained baby tracker on the 480×320
touchscreen, backed by Home Assistant as the DB/UI. See
[`ESP_APP_UI.md`](ESP_APP_UI.md) for the on-device screens and the MQTT→HA topic map.

| App feature | This repo |
|---|---|
| Weight → cloud/HA | ✅ cloud integration + ESP32 BLE bridge |
| Live weighing, tare | ✅ ESP app (Scale tab) |
| **Stable-weight detection** | ✅ ESP app (±3 g / 1.2 s → `✓ stable`) |
| **Weigh-feed-weigh intake** | ✅ ESP app (Scale tab flow → `hatch_grow/intake`) |
| **Feeding** (L/R/Both/Bottle) | ✅ ESP app (Log tab) → HA |
| **Diaper** (Wet/Dirty/Both) | ✅ ESP app (Log tab) → HA |
| **Sleep** (timer + duration) | ✅ ESP app (Log tab) → HA |
| **Pumping** (L/R) | ✅ ESP app (Log tab) → HA |
| **Notes** (presets) | ✅ ESP app (Log tab) → HA |
| **Growth trend chart** | ✅ ESP app (Growth tab) + HA history |
| **Daily counts / dashboard / running timer** | ✅ ESP app (Today tab) |
| **Units** (g / kg / lb) | ✅ ESP app (More tab) |
| **Battery + device info** (model/fw) | ✅ ESP app (More tab, read over BLE) |
| Concurrent phone + ESP (virtual-scale relay) | ✅ ESP app dual-role — see [`RELAY_FINDINGS.md`](RELAY_FINDINGS.md) |
| Free-text notes (keyboard) | ⚠️ presets only (no full on-screen keyboard yet) |
| Length (manual entry) | ⚠️ not yet on-device (HA/app) |
| Multiple babies / caregiver select | ⚠️ single active baby on-device |
| Growth **percentile** curves (WHO DB) | ❌ large bundled dataset — HA charts raw weight |
| Feeding/diaper/… **history browsing/edit** | ❌ use HA (backend DB keeps the log) |
| Caregiver **email** sharing / invitations / account mgmt | ❌ cloud/app concern |
| Photos / camera / slideshow | ❌ no camera on this hardware |
| Firmware **DFU** update | ❌ separate effort (risky on the live relay) |

Legend: ✅ done on-device · ⚠️ partial / planned · ❌ out of scope for this hardware.

*Extracted 2026-07-09 from Hatch+Grow 2.2.4; coverage updated as the ESP app was
built out. Enum/field names verified against source.*
