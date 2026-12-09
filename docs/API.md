# Hatch Baby (Grow) legacy cloud API — reverse-engineered reference

Extracted from the **Hatch Grow** Android app v2.2.4 (jadx decompile) and verified live
2026‑07‑08. This is the *legacy* `hatchbaby.com` platform (the Grow scale + original
Hatch Baby app), **separate** from the newer Hatch Sleep/Rest cloud that the
`ha_hatch` / `hatch-rest-api` projects target.

## Base
- **Base URL:** `https://data.hatchbaby.com`  (app string resource `api_url`)
- **Auth header:** `X-HatchBaby-Auth: <token>`
- **Envelope:** every response is `{"errorCode","message","payload","status","sync"}`;
  `status` is `"success"` / `"failure"`.
- App internal DB name: `redhenbaby-db` (Hatch's internal codename was "redhen").

## Auth
| Action | Method | Path | Body |
|---|---|---|---|
| Login | POST | `/public/v1/login` | `{"email","password"}` → `payload.token` |
| Email taken | GET | `/public/v2/emailTaken` | |
| Reset password | POST | `/public/v1/resetPassword` | |

Verified: a bad login returns HTTP 200 `{"errorCode":"1001","status":"failure"}`.

## Data fetch (read)
| Purpose | Method | Path |
|---|---|---|
| **All member data** (member + babies + prefs) | GET | `/service/app/refresh/v1/extendedMemberData` |
| Incremental since timestamp | GET | `/service/app/refresh/v3/fetch/<babyId>/<sinceEpochMs>` |
| Paged refresh | GET | `/service/app/pagedRefresh/v1/fetch/<a>/<b>/<c>` |
| Scales | GET | `/service/app/scales/v1` |

`extendedMemberData` returns `payload.member.babies[]`. Weigh-in records are pulled
via the refresh/fetch endpoints (**confirmed** — see below; earlier said TBD — run `tools/hatch_probe.py`
with real creds to dump it). Verified: the endpoint returns HTTP 403 unauthenticated
(exists + gated).

## Write endpoints
- Weight: `/service/app/weight/v2/create` · `/update` · `/delete/{id}`
- Feeding `feeding/v3`, Diaper `diaper/v1`, Length `length/v1`, Sleep `sleep/v1`,
  Pumping `pumping/v1`, Note `note/v1`, Baby `baby/v1`, Member `member/v1`.

**Verified live 2026-07-09** (ESP firmware round-trip): create → HTTP 200 → delete → 200.
- **All writes are HTTP `POST`** (Volley method `1`), including create/update/**delete**.
  Delete = `POST /service/app/<entity>/…/delete/<serverId>` with an empty body.
- The request body is the **gson-serialized entity** — there are no `@SerializedName`
  annotations, so **JSON keys == the Java field names** from `dao/<Entity>.java`. gson
  omits null fields. All `Date` fields use the format **`yyyy-MM-dd HH:mm:ss`** (`HBConfig.sDateTimeFormat`).
- A weigh-in create body (what the ESP sends): `weight`(g, double), `rawWeight`, `measurementTime`,
  `createDate`, `updateDate`, `category:"Grow"`, `manualEntry:false`, `deleted:false`,
  `uniqueKey`(client-generated), `babyId`, `memberId`. Response `payload.id` (server id) is
  used for a later delete.
- `memberId` comes from `extendedMemberData` → `payload.member.id` (a 7-digit integer).
- Entity field lists (for feeding/diaper/sleep/pumping/note) are in `dao/*.java`; key
  categorical constants: FeedingType `Left/Right/Both/Bottle`, method `Nursing/Bottle`,
  source `Breastmilk/Formula`, category `Grow/SCP/Timed/Manual`; DiaperType `Wet/Dirty/Both`;
  Pumping side `Left/Right/Both` (pumping & note are member-level: no `babyId`).

## Notes for the HA integration
- Poll `extendedMemberData` (and/or `refresh/v3/fetch`) on an interval (default 30 min —
  a baby scale updates a few times/day).
- Percentiles are computed **client-side** in the app from a bundled `percentiles.db`
  (WHO/CDC L‑M‑S tables), not returned by the API — HA can just expose raw weight and,
  optionally, replicate the percentile calc later.
- Token lifetime unknown; re-login on any 401/403.


## Confirmed weight record (verified 2026-07-08)
`GET /service/app/refresh/v3/fetch/<babyId>/0` → `payload.weights[]`, each:
```json
{"babysId":900002,"category":"Grow","createDate":"2026-07-08 17:28:07",
 "deleted":false,"forced":false,"id":10000001,"manualEntry":false,
 "measurementTime":"2026-07-08 17:23:07","weight":400.0}
```
- `weight` is in **grams**. Latest = max by `measurementTime`. Skip `deleted:true`.
- Login token is at the **top level** of the login response (`d["token"]`), not in `payload`.

## Dates are LOCAL time, not UTC (verified 2026-10-04)
Every `yyyy-MM-dd HH:mm:ss` field is the member's **local wall clock**. There is no
offset in the format and no timezone field anywhere in the entity, so this is the
only reading that works — and the server says so itself: a create sends
`measurementTime == createDate == updateDate`, and the response comes back with
`createDate` **overwritten by the server's own clock in Pacific time**:

```
sent      measurementTime = createDate = "2026-10-04 18:23:37"   (UTC)
returned  measurementTime                "2026-10-04 18:23:37"
          createDate                     "2026-10-04 11:23:38"   <- server, local
```

Sending UTC therefore files every record 7 h (PDT) in the future: an 11:06 AM
weigh-in showed up in the app as 6:06 PM. The firmware now formats with
`localtime_r`, which follows the TZ that `configTzTime()` sets, so DST is handled.
Like the official app, this assumes the device and the account share a timezone.

- `/weight/v2/update` takes the **whole entity** (the record as fetched, plus
  `babyId`) and preserves `createDate`, so it is safe for correcting a timestamp.
- The write endpoints rate-limit at roughly a couple of calls per second and
  answer HTTP 429; `tools/hatch_fix_timezone.py` backs off and retries.
- `uniqueKey` is accepted on create but is **not** returned by the fetch, so it
  cannot be used to identify which client wrote a record. The usable fingerprint
  for a UTC-stamped record is `measurementTime - createDate ~= the UTC offset`.

## A weigh-in is never lost to a failed sync (2026-11-24)

The panel used to hand the cloud a single volatile slot — `g_cloudGrams` plus a
`g_cloudPending` flag. `cloudTask` tried `hatchWeightCreate()` **once**, and on
failure wrote `CLOUD_FAIL` and forgot the number. So a weigh-in taken while the
radio was down never reached Hatch, and a reboot took it with it. On a panel
whose link drops for minutes at a time that is not an edge case.

Weigh-ins now go into a **persisted queue** (`firmware/src/cloudq.h`, `CQ_MAX`
32, NVS keys `cloudq`/`cloudqn`) and stay there until the server accepts them:

- `recordNow()` → `cqEnqueue()` writes to flash **before** anything is attempted.
- `cloudTask` drains oldest-first, retrying 15 s → 5 min with exponential
  backoff, and immediately on a reconnect (`onWifiConnected()` sets `g_cqKick`).
- A replay posts the record's **own** `measurementTime`, not the time it finally
  got through, so an outage does not move a weigh-in in the chart.
- `uniqueKey` is now **derived** from `(ts, grams)` by `cq_key()` instead of
  `esp_random()`. That matters precisely because of retries: if a POST landed and
  only the response was lost, a random key would make the retry a *second*
  weigh-in. With a derived key both attempts carry the same one.
- The toast for a queued record says "saved - will sync when online", not
  "cloud sync failed" — nothing was lost, so saying so was a lie that invited
  someone to re-weigh a baby.
- Log port: `cqshow` lists what is owed (with each record's derived key),
  `cqsync` forces a drain, `cqclear` discards the queue (loudly, and nothing on
  the panel can reach it).

Home Assistant never had this problem: `wlogPublishHA()` republishes the whole
retained log once per MQTT reconnect (`app8.cpp:2532`), so HA reconciles itself.
Hatch had no such path, and that is the hole this closes.
