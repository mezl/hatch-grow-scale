# Hatch Grow — BLE protocol (reverse-engineered)

From `com.hatchbaby.ble.Scale` + `com.hatchbaby.weightlib` (app v2.2.4). The scale
streams **raw load-cell ADC ints** over BLE; the *client* does tare + calibration +
baby-detection + stabilization to produce grams (that's why the cloud shows clean grams).

## GATT
**Scale service:** `02230000-5efd-47eb-9c1a-de53f7a2b232` (base `…-5efd-47eb-9c1a-de53f7a2b232`)

| Characteristic | UUID | Use |
|---|---|---|
| **ADC** | `02230001-5efd-47eb-9c1a-de53f7a2b232` | **notify** — raw load-cell stream (ints) |
| **CALIBRATION** | `02230002-5efd-47eb-9c1a-de53f7a2b232` | **read** — per-device calibration points |
| **RX_BINARY** | `02230005-5efd-47eb-9c1a-de53f7a2b232` | notify — binary/command channel |
| **ADVERTISING_DATA** | `02230007-5efd-47eb-9c1a-de53f7a2b232` | read |
| Battery | `00002a19-…` (svc `0000180f`) | standard BLE battery level |
| Advertising svc | `02260001-5efd-47eb-9c1a-de53f7a2b232` | 2nd service |
| DFU | svc `00001530-1212-efde-1523-785feabcd123`, ctrl `…1531` | Nordic DFU (ignore) |

Advertised (scan match) UUID also seen: `258EAFA5-E914-47DA-95CA-C5AB0DC85B11`.

⚠️ **Bonding:** decompile shows `GATT_INSUF_AUTHORIZATION` — reading/subscribing likely
needs a **bonded (encrypted) link**. The ESP32 must pair, and only one central can be
connected (disconnect the phone app).

## Weight pipeline (`weightlib`)
1. Read **CALIBRATION** → decode points (`CalibrationProtocol` / `decodeCalibrationPoint`,
   5 bytes/point) → `calculateSlopeAndYIntercept` → **linear `grams = slope·adc + intercept`**.
   (Fallback: `StandardCalibrations.STANDARD_CALS`.)
2. Subscribe **ADC** → stream of raw ints (`AdcTuple`).
3. **Tare** the empty pad (baseline ADC); `convertTareToGrams`.
4. **Baby on/off detection** via `getBabyDetectionThreshold()` (grams) → back-converted to ADC.
5. **Stabilization** — wait until the signal range (`stats.rangeUp/rangeDown`) is within
   tolerance (`SignalProcessor` state machine), then emit the stable weight.
6. Bounds checks: negativeWeight / weightUnderMinimum / weightOverMaximum.

### TODO (confirm empirically from live capture)
- Exact **ADC notification byte layout** (int width/endianness, samples per packet).
- **CALIBRATION byte layout** (point count, encoding) → real slope/intercept.
- `STANDARD_CALS` constants + baby-detection threshold + stabilization tolerances.

The `firmware/` BLE scanner/logger dumps these live so the numbers can be pinned.

## Live scan result (2026-07-08, ESP32-S3 firmware/)
- Advertises as **`Hatch Baby Grow`**, address **`c7:84:05:9c:5d:98`** (type=random),
  RSSI ~-62. Manufacturer data `34044763` (4 bytes). **No service UUIDs advertised** →
  the `0223…` service is found only after connecting (discover services post-connect).
- Next firmware step: connect to the random address, discover GATT, read `CALIBRATION`
  (02230002), subscribe to `ADC` (02230001), and dump raw bytes — this also reveals
  whether bonding/encryption is required (`GATT_INSUF_AUTHORIZATION`).

## Connect + dump result (2026-07-08) — DECODED
- **No bonding required** — connect + read CAL + subscribe ADC works with no pairing.
- Scale service `02230000` characteristics:
  `01` ADC (R,**N**) · `02` CALIBRATION (R) · `03` write · `04` write ·
  `05` RX_BINARY (R,W,N) · `06` (R,N) · `07` ADVERTISING (R,N).
- **CALIBRATION** (`02230002`, 26 bytes): `02 14 00 03 38 71 64 00 10 1C D6 C8 00 20 38 7B 00 …`
  → byte[0]=point count, then 5-byte points at offset `i*5+1` (`decodeCalibrationPoint`),
  fed to `calculateSlopeAndYIntercept` → linear `grams = slope·adc + intercept`.
- **ADC** (`02230001`, notify): **4 bytes = [b0,b1,b2] 24-bit little-endian raw ADC + [b3] sequence counter.**
  Empty-pad baseline ≈ `0x03BA4C` (~244,000). Low byte is load-cell noise.
- TODO next: (1) decode CALIBRATION points → slope/intercept per `weightlib`; (2) tare +
  baby-detect + stabilize (`SignalProcessor`); (3) validate with a known weight; (4) LVGL UI + HA push.
