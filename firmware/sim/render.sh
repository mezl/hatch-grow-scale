#!/usr/bin/env bash
# Build the headless LVGL UI simulator and render each tab to a PNG.
# Renders the REAL firmware UI (firmware/src/ui8.c) against the SAME LVGL 8.4.0
# source PlatformIO downloaded, so the preview matches the device.
#
#   usage: firmware/sim/render.sh [outdir]   (default outdir: firmware/sim/out)
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
FW="$(cd "$HERE/.." && pwd)"
OUT="${1:-$HERE/out}"
# LVGL comes from PlatformIO's package cache, which is not in version control.
#
# It MUST be 8.x. ui8.c and this harness use the v8 driver API (lv_disp_drv_t,
# lv_indev_drv_t), and the goldens were rendered by 8.4. The cache can also hold
# LVGL 9 -- the esp-app env pulls ^9.1 -- and "esp-app" sorts before
# "esp-appv8", so picking the first copy found compiles against the wrong major
# and fails on types that v9 removed. So the version is read, not guessed from
# the directory name.
#
# Order: $LVGL_DIR, then any cached 8.x copy, then fetch esp-appv8's. `pkg
# install`, not `run`: a build needs include/secrets.h, which a fresh clone does
# not have, so "build first" is a dead end for a newcomer.
lvgl_major(){
  grep -hoE 'LVGL_VERSION_MAJOR[[:space:]]+[0-9]+' "$1/lvgl.h" "$1/lv_version.h" 2>/dev/null \
    | awk '{print $2; exit}'
}
find_lvgl8(){
  local d
  for d in "$FW/.pio/libdeps/esp-appv8/lvgl" "$FW"/.pio/libdeps/*/lvgl; do
    [ -f "$d/lvgl.h" ] && [ "$(lvgl_major "$d")" = "8" ] && { echo "$d"; return 0; }
  done
  return 1
}

if [ -n "${LVGL_DIR:-}" ]; then
  LVGL="$LVGL_DIR"
  m="$(lvgl_major "$LVGL")"
  [ "$m" = "8" ] || { echo "LVGL_DIR=$LVGL is LVGL ${m:-?}, this simulator needs 8.x"; exit 1; }
else
  LVGL="$(find_lvgl8 || true)"
fi

mkdir -p "$OUT"

if [ -z "$LVGL" ] && command -v pio >/dev/null 2>&1; then
  echo "LVGL 8 source not present; fetching it (no build, no secrets.h needed)…"
  ( cd "$FW" && pio pkg install -e esp-appv8 ) || true
  LVGL="$(find_lvgl8 || true)"
fi

if [ -z "$LVGL" ] || [ ! -f "$LVGL/lvgl.h" ]; then
  echo "LVGL 8 source not found."
  echo "Fetch it with:   cd $FW && pio pkg install -e esp-appv8"
  echo "or point at an existing 8.x copy:   LVGL_DIR=/path/to/lvgl $0"
  exit 1
fi

echo "compiling sim (LVGL $(grep -oP 'MINOR \K[0-9]+' "$LVGL/lvgl.h" | head -1) source)…"
# Compile the sim harness + the shared UI + all of LVGL's C sources.
# -I sim   -> host lv_conf.h ;  -I LVGL -> lvgl.h ;  -I src -> ui8.h
# UI8_LANG=zh renders the translations instead of English.
# Mirror the shipped image: CJK fonts are built in. Set UI8_NO_CJK=1 to preview
# the English-only variant that platformio.ini can also be switched to.
CJKFLAG=""; CJKSRC="$FW/src/lv_font_cjk_16.c $FW/src/lv_font_cjk_20.c"
if [ -n "${UI8_NO_CJK:-}" ]; then CJKFLAG="-DUI8_NO_CJK"; CJKSRC=""; fi

gcc -O1 -w $CJKFLAG \
  -DLV_CONF_INCLUDE_SIMPLE \
  -I "$HERE" -I "$LVGL" -I "$FW/src" \
  "$HERE/sim_main.c" "$FW/src/ui8.c" "$FW/src/ui8_i18n.c" $CJKSRC \
  $(find "$LVGL/src" -name '*.c') \
  -lm -o "$OUT/ui_sim"

echo "rendering…"
"$OUT/ui_sim" "$OUT"

# PPM -> PNG. Native 480x320 is the canonical, deterministic output used for the
# golden snapshot tests; a 2x point-scaled copy (@2x) is for docs/at-a-glance.
for name in scale log growth weights today tare more; do
  convert "$OUT/$name.ppm" "$OUT/$name.png"                       # native 480x320
  convert "$OUT/$name.png" -filter point -resize 200% "$OUT/${name}@2x.png"
  rm -f "$OUT/$name.ppm"
done
echo "PNGs in $OUT :"
ls -1 "$OUT"/*.png
