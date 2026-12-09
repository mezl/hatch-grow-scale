#!/usr/bin/env bash
# One-command remote OTA flash for the Hatch Grow ESP32 (no USB cable).
# Targets the LCD app (esp-appv8) by default. The app runs ArduinoOTA whenever
# WiFi is up; on flash-start the firmware quiets BLE and pins the screen/WiFi so
# the WiFi/BLE-coexistence radio isn't fighting the transfer (see app8 on_ota*).
# This script just pushes over espota, with retries for the weak-link case.
#
# Usage:  tools/remote-flash.sh [esp-host] [env]
#           esp-host  default hatch-grow.local
#           env       default esp-appv8-ota   (use esp-app-ota / ota for other builds)
# Live logs:  nc <esp-host> 2323
#
# The radio no longer follows the screen -- the device stays associated whether or
# not the backlight is on -- so there is no "wake it first" step any more. If it is
# unreachable, that is a real link problem: check it answers http://<host>/w.
set -euo pipefail
ESP="${1:-hatch-grow.local}"
ENVN="${2:-esp-appv8-ota}"
ATTEMPTS="${REMOTE_FLASH_ATTEMPTS:-3}"
PIO="$HOME/.platformio/penv/bin/pio"
DIR="$(cd "$(dirname "$0")/../firmware" && pwd)"

echo "→ target [$ESP] env [$ENVN]"
# Reachability, two ways. ICMP alone is not the test: this panel has answered
# HTTP perfectly while dropping every ping, and a ping-only gate then refuses to
# flash a device that is right there. Either answer is good enough.
if ! ping -c1 -W1 "$ESP" >/dev/null 2>&1 && ! curl -fs -m 5 "http://$ESP/w" >/dev/null 2>&1; then
  echo "✗ $ESP answers neither ping nor http://$ESP/w — it is off the network."
  exit 1
fi

ok=0
for a in $(seq 1 "$ATTEMPTS"); do
  echo "→ flashing over WiFi (attempt $a/$ATTEMPTS)…"
  # --upload-port, not platformio.ini's: that one says hatch-grow.local, and when
  # mDNS is not resolving (it often is not) espota dies with "Host Not Found"
  # while the device sits there answering on its IP. $ESP is whatever was asked
  # for, so passing an IP in actually flashes that IP.
  if "$PIO" run -d "$DIR" -e "$ENVN" --target upload --upload-port "$ESP"; then ok=1; break; fi
  # A failed transfer is not a no-op on the device: ArduinoOTA answers a dead
  # upload with "[ota] error 3 -> restart", so the panel REBOOTS, and it needs
  # ~110 s to boot and re-associate. The old 15 s wait meant every retry after
  # the first failed on the reachability gate instead of actually retrying.
  echo "  attempt $a failed; the device likely rebooted — waiting for it to come back…"
  for i in $(seq 1 60); do
    sleep 4
    curl -fs -m 4 "http://$ESP/w" >/dev/null 2>&1 && { echo "  back after ~$((i * 4))s"; break; }
  done
  sleep 5
done

if [ "$ok" = 1 ]; then
  echo "✓ flashed; ESP rebooting"
else
  echo "✗ OTA failed after $ATTEMPTS attempts. Fall back to USB: pio run -e esp-appv8 -t upload"
  exit 1
fi
