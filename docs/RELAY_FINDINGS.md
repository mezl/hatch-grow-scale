# BLE "virtual scale" relay — findings (experimental)

Goal: let the **phone app AND the ESP (LCD + HA) work at the same time**, despite the
Hatch Grow scale allowing only one BLE connection. Approach: ESP32 is **dual-role** —
central to the real scale + peripheral cloning it for the phone, relaying GATT both ways.

```
  Phone app ──BLE──▶ ESP32 (clone "Hatch Baby Grow") ──BLE──▶ real scale
                          │
                          ├─▶ LCD (taps ADC)
                          └─▶ HA / MQTT
```

Firmware: `firmware/src/main.cpp` (relay build). Debug LCD view + WiFi log/OTA included.

## What WORKS ✅
- ESP links to the real scale, reads its identity (`model=Grow, serial=C784059C5D98,
  fw=0.11.135`), calibration (26 B), advertising-data, and streams ADC live.
- ESP clones the full GATT (scale svc `02230000` + all chars, DFU `00001530`, device-info
  `180a`, battery `180f`) and advertises as **"Hatch Baby Grow"** — **the phone app finds it**.
- **The phone has connected** to the clone, and the app's real command was relayed through:
  `phone→TX(02230004) "GT01"` → `scale→RX(02230005)` data came back and was forwarded.
- ESP simultaneously shows weight on the LCD and publishes to HA over MQTT.
- `srv->start()` **must** be called before the client connects (else `ble_gatts_start`
  aborts with rc=15 EBUSY once a connection is active). This was the crash that made it
  look like a "zombie" link.

## What does NOT work ❌ (the wall)
1. **Connection is inconsistent** — sometimes connects, often won't, sometimes flaps
   (connect→~11 s→drop→retry). Not reproducible across identical configs.
2. **Bonding cycle**: with default security the phone *bonds* to the clone (Public addr
   `14:c1:…:da:19`), leaving a stale OS bond that breaks the *next* connect until manually
   "Forget"-ed. With `setSecurityAuth(false,false,false)` the phone won't connect at all.
   (The real scale uses a **Random** address and **no bonding** — the mismatch matters.)
3. **MAC spoofing backfired**: setting the clone to the scale's exact random addr
   (`c7:84:…`) made it *undiscoverable* — the phone still had the real scale cached at that
   address → collision. Reverted.
4. **The app's handshake never completes even when connected** — see below.

## The app handshake (decoded from `com/hatchbaby/ble/Scale.java`)
- App writes text commands to **TX = `02230004`**, waits for a UTF-8 reply on
  **RX_BINARY = `02230005`**; success = the reply string **`"OK"`** (`isSuccess()` /
  `subscribeToRxChannel` at line ~755; errors are `"E01"`…).
- Commands: `GT`/GET_TIME, `ST`/SET_TIME, `GX`/GET_NAME, `GF`/GET_FACTORY (each expects `OK`).
- "Ready" needs: services discovered, state CONNECTED, name valid (≠ "GrowDFU"), >3 services.
- **Observed:** app wrote `GT01`→TX(004); scale replied on RX(005) with `C4 10 00 00` + a
  binary data dump — **never the `"OK"` (`4F 4B`) the app blocks on** → app spins "connecting"
  forever, then cancels.

## The key open question
Does the real scale send `"OK"` on RX that the **relay is dropping** (RX packets lost during
the fast dump / notify timing), or does `GET_TIME` legitimately not return `"OK"` and the app
is stalling for another reason (can't parse the relayed time)? Resolving this needs the
**actual BLE packets** — the phone's **btsnoop HCI log** (root required on the Pixel), or a
BLE sniffer between phone and ESP.

## To pick this up later
1. Capture **btsnoop** (root) or a sniffer to see whether the *real* scale sends `"OK"` after
   `GT01`, and confirm the relay forwards every RX packet without loss/reorder.
2. Prevent the phone from bonding (match the real scale) **without** blocking the connection —
   the current all-or-nothing security config is the problem.
3. Consider re-implementing the command/`OK` protocol in the relay (answer `OK` locally +
   proxy data) rather than pure passthrough, if passthrough timing is the issue.
4. Tune MTU + notification pacing so the RX data dump isn't truncated across the relay.

## Debug tooling (all still in the firmware)
- **LCD debug view** — live weight, `f####` frame counter, `Sc:/Ph#` state, last `cmd`/`rsp`,
  rolling event log.
- **WiFi log + commands** `nc hatch-grow.local 2323` (`reboot`, `wlogshow`, …). There is
  no separate control port: the `2324` channel this once described was replaced by
  quieting BLE inside `ArduinoOTA.onStart()`.
- **Remote flash** `tools/remote-flash.sh` (no cable). See [BLE_PROTOCOL.md](BLE_PROTOCOL.md).

## Reliable fallback (works today)
The non-relay build = ESP as a plain BLE bridge → LCD + HA weight (Tare/Record). It just
can't run concurrently with the phone app (the scale's single-link limit — the whole reason
the relay was attempted).
