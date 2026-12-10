#!/usr/bin/env bash
# UI regression test: re-render every tab with the headless simulator and compare
# each against a committed golden image (pixel-exact — the renderer is bit-exact
# deterministic). Fails if the UI changed unexpectedly.
#
#   firmware/sim/test.sh            run the tests
#   firmware/sim/test.sh --update   accept the current render as the new golden
#
# Exit status: 0 = all tabs match (or updated), 1 = a tab regressed / golden missing.
#
# WHAT THIS DOES NOT COVER. The simulator links ui8.c against LVGL and renders to
# a buffer. Everything BELOW LVGL is absent: the Arduino_GFX object graph (bus /
# Arduino_AXS15231B / Arduino_Canvas), flush_cb, rounder_cb, setRotation, the
# draw buffer. All seven tabs passing here says nothing about whether the panel
# will light up. That was learned the hard way — a change that passed every test
# and measured 10x faster blacked out the screen on a device in daily use. The
# scale is production hardware. Do not ship a driver-level change on the
# strength of a green run here.
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
GOLDEN="$HERE/golden"
TABS=(scale log growth weights today tare more)
THRESH=0                      # allowed differing pixels per tab (renderer is deterministic)

TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT

# Not an image test: wlog_compact() collapses each past day of the weigh-in log
# to its median, in place, with no undo, and the simulator cannot reach it (it
# does not link app8.cpp). It lives in its own header so this can compile the
# REAL function rather than a copy of it.
# Not an image test either: the language picker chooses the FORMAT STRING at
# runtime, so a translation with the wrong %-conversions reads past the end of
# the varargs on a device with a baby on it. Nothing else can see that -- the
# compiler has no literal to check, and a golden only covers strings it renders.
echo "== translation format check =="
python3 "$HERE/check_fmt.py" "$HERE/../src/ui8_i18n.h" || exit 1

echo "== wlog_compact unit test =="
cc -Wall -Wextra -I"$HERE/../src" -o "$TMP/test_wlog" "$HERE/test_wlog.c"
"$TMP/test_wlog" || exit 1

# Also not an image test: the Growth tab's Days / Weeks / Months buckets are
# built by parsing a weigh-in's stored date key -- "Fri, Jul 10 26" -- back
# into a date, because the record holds no epoch. A golden cannot tell a
# correct bucket from a wrong one; both are a line on a chart.
echo "== daykey unit test =="
cc -Wall -Wextra -I"$HERE/../src" -o "$TMP/test_daykey" "$HERE/test_daykey.c"
"$TMP/test_daykey" || exit 1

# Nor is the growth record. It is the only copy of any weight older than the
# last forty weigh-ins -- the Growth tab's twenty weeks and twelve months are
# read straight out of it -- and a golden cannot tell a correct day from a
# wrong one. Ordering, replacing a day, and dropping the oldest when the year
# is full are checked here.
# Nor is the 注音 keyboard. A golden proves the 37 keys are drawn; it cannot
# prove that ㄋㄧㄠㄅㄨ finds 尿布, and the syllable packing in zhuyin.h has to
# agree with the one tools/gen_zhuyin.py used to build the tables or every
# lookup silently returns the wrong character.
echo "== zhuyin unit test =="
cc -Wall -Wextra -I"$HERE/../src" -o "$TMP/test_zhuyin" "$HERE/test_zhuyin.c"
"$TMP/test_zhuyin" || exit 1

echo "== dayhist unit test =="
cc -Wall -Wextra -I"$HERE/../src" -o "$TMP/test_dayhist" "$HERE/test_dayhist.c"
"$TMP/test_dayhist" || exit 1

# Not an image test either: this queue replays weigh-ins into the baby's
# permanent Hatch chart with nobody watching, so losing a row or inventing one
# both happen silently. Same reason it lives in a header: compile the real thing.
echo "== cloudq unit test =="
cc -Wall -Wextra -I"$HERE/../src" -o "$TMP/test_cloudq" "$HERE/test_cloudq.c"
"$TMP/test_cloudq" || exit 1

# The weighing estimator and the plausibility band (firmware/test/): what the
# scale records. It asserts, among other things, that "settled" never describes
# a load that changed more than a second ago -- a promise the UI makes to the
# person pressing Record, and one that was broken for five seconds at a time
# until it was tested per moment rather than per run.
echo "== weighing estimator + plausibility band =="
if ! WEIGH_OUT="$(bash "$HERE/../test/run.sh" 2>&1)"; then
  printf '%s\n' "$WEIGH_OUT"; exit 1
fi
printf '%s\n' "$WEIGH_OUT" | tail -1

# The public-export tooling only exists in the development repo (it is held back
# from the public snapshot), so in a public clone this is skipped, not failed.
EXPORT_TEST="$HERE/../../tools/test_export_public.sh"
if [ -x "$EXPORT_TEST" ]; then
  # Not `"$EXPORT_TEST" | tail -1 || exit 1`: without pipefail that tests TAIL's
  # status, which is always 0, and a failing export test would pass the gate.
  if ! EXPORT_OUT="$("$EXPORT_TEST" 2>&1)"; then
    printf '%s\n' "$EXPORT_OUT"; exit 1
  fi
  printf '%s\n' "$EXPORT_OUT" | tail -1
fi

echo "== rendering current UI =="
bash "$HERE/render.sh" "$TMP" >/dev/null
for t in "${TABS[@]}"; do
  [ -s "$TMP/$t.png" ] || { echo "FAIL: simulator produced no $t.png"; exit 1; }
done
# The Scale tab has two layouts, both selectable on More; "scale" is Rail, the
# default. Render Checklist as well, as "scale_checklist", so neither can regress
# unnoticed.
UI8_LAYOUT=checklist bash "$HERE/render.sh" "$TMP/checklist" >/dev/null
[ -s "$TMP/checklist/scale.png" ] || { echo "FAIL: simulator produced no checklist scale.png"; exit 1; }
cp "$TMP/checklist/scale.png" "$TMP/scale_checklist.png"
TABS+=(scale_checklist)
# The toast is the one widget that carries translated text, and no tab snapshot
# shows it (it is hidden unless something raises it). It shipped hardcoded to
# Montserrat and drew every Chinese message as a bar of tofu boxes across the
# bottom of the screen. Render it in Chinese so that cannot come back.
UI8_LANG=zh UI8_TOAST=1 bash "$HERE/render.sh" "$TMP/toast" >/dev/null
[ -s "$TMP/toast/scale.png" ] || { echo "FAIL: simulator produced no toast scale.png"; exit 1; }
cp "$TMP/toast/scale.png" "$TMP/toast_zh.png"
TABS+=(toast_zh)
# ...and the LONGEST string the toast ever carries ("3268 g is not a swaddle -
# put it alone on the pad"), which is where it would overflow if it ever does.
UI8_LANG=zh UI8_TOAST=2 bash "$HERE/render.sh" "$TMP/toast2" >/dev/null
[ -s "$TMP/toast2/scale.png" ] || { echo "FAIL: simulator produced no long toast scale.png"; exit 1; }
cp "$TMP/toast2/scale.png" "$TMP/toast_zh_long.png"
TABS+=(toast_zh_long)
# EVERY tab in Chinese. zh-TW is the language this scale actually runs in, and
# until now not one tab was pinned in it -- the English goldens cannot see a
# label pinned to a font with no CJK glyphs in it (the sleep timer drew
# "睡眠中 0:42" as three tofu boxes for as long as the timer has existed),
# nor a translated string too wide for the box it sits in. The zh render pass
# produces all seven tabs anyway, so this costs one render and seven compares.
UI8_LANG=zh bash "$HERE/render.sh" "$TMP/zh" >/dev/null
for t in scale log growth weights today tare more; do
  [ -s "$TMP/zh/$t.png" ] || { echo "FAIL: simulator produced no zh $t.png"; exit 1; }
  cp "$TMP/zh/$t.png" "$TMP/${t}_zh.png"
  TABS+=("${t}_zh")
done

# A rebuild (language / tab / Scale-layout picker) deletes every widget and
# builds new ones at their build-time defaults. The app is supposed to re-push
# its state afterwards; while its change-guards still held the pre-rebuild
# values it did not, and the Scale tab sat there reading "connecting to
# scale..." and "-- g" with a baby on the pad. Pin that post-rebuild, nothing-
# re-pushed render so the defaults it falls back to cannot drift unnoticed.
#
# NOTE ON WHAT THIS CANNOT DO: the guards that caused that bug live in
# app8.cpp, which the simulator does not link (it pulls in Arduino, BLE and
# WiFi). A rebuild-then-re-push-everything comparison was tried here first and
# dropped: three separately injected regressions all passed it, because
# seed_live() re-pushes every value and build_*() reassigns every pointer, so
# it could not fail. uiGuardsReset() in app8.cpp is the actual fix.
UI8_REBUILD=bare bash "$HERE/render.sh" "$TMP/rebuilt" >/dev/null
[ -s "$TMP/rebuilt/scale.png" ] || { echo "FAIL: simulator produced no rebuilt scale.png"; exit 1; }
cp "$TMP/rebuilt/scale.png" "$TMP/scale_rebuilt.png"
TABS+=(scale_rebuilt)
# Each layout has its own build-time defaults; pin Checklist's as well.
UI8_LAYOUT=checklist UI8_REBUILD=bare bash "$HERE/render.sh" "$TMP/rebuilt_cl" >/dev/null
[ -s "$TMP/rebuilt_cl/scale.png" ] || { echo "FAIL: simulator produced no rebuilt checklist scale.png"; exit 1; }
cp "$TMP/rebuilt_cl/scale.png" "$TMP/scale_checklist_rebuilt.png"
TABS+=(scale_checklist_rebuilt)

# The scale picker. A brand-new device cannot weigh anything until someone has
# chosen a scale on this sheet, so it is the one screen every owner must get
# through -- and the only place a BLE address is discoverable without a
# computer. Three states: mid-scan with nothing yet (what a first boot shows
# longest), results listed, the empty result that means "is it awake?", and the
# same empty result on a live link, where it means nothing of the sort.
for n in 1 2 3 4; do
  case $n in 1) nm=scan_scanning;; 2) nm=scan_found;; 3) nm=scan_none;; *) nm=scan_linked;; esac
  UI8_SCAN=$n bash "$HERE/render.sh" "$TMP/sc$n" >/dev/null
  [ -s "$TMP/sc$n/scale.png" ] || { echo "FAIL: simulator produced no $nm"; exit 1; }
  cp "$TMP/sc$n/scale.png" "$TMP/$nm.png"
  TABS+=("$nm")
done
# ...and the found state in Chinese: the rows carry a device name and a MAC side
# by side, which is where a CJK label and a monospace-ish address fight for width.
UI8_LANG=zh UI8_SCAN=2 bash "$HERE/render.sh" "$TMP/sczh" >/dev/null
[ -s "$TMP/sczh/scale.png" ] || { echo "FAIL: simulator produced no scan_found_zh"; exit 1; }
cp "$TMP/sczh/scale.png" "$TMP/scan_found_zh.png"
TABS+=(scan_found_zh)

# The unusual-reading confirmation, in both languages. It is a modal that only
# ever appears with a baby in your other hand, so what matters is that Cancel
# is the big obvious target and that both weights are legible -- and the CJK
# run is where the wrapped hint line is longest.
for L in en zh; do
  [ "$L" = en ] && nm=rec_confirm || nm=rec_confirm_zh
  UI8_LANG=$L UI8_RECCONF=1 bash "$HERE/render.sh" "$TMP/rc$L" >/dev/null
  [ -s "$TMP/rc$L/scale.png" ] || { echo "FAIL: simulator produced no $nm"; exit 1; }
  cp "$TMP/rc$L/scale.png" "$TMP/$nm.png"
  TABS+=("$nm")
done

# Renaming a tare item: the Latin keypad, the 注音 one mid-word, and the
# Chinese UI (which opens on 注音). Three frames rather than one because the
# sheet's whole arithmetic is tight -- a 44 px head, a 44 px candidate strip
# and four 50 px keypad rows is exactly 320 px -- and because the frame that
# proves the input method is the one where the strip offers 尿布 FIRST, ahead
# of every character that merely starts with ㄋ.
for v in abc zy zh; do
  case $v in
    abc) env_lang=en; env_rn=1;  nm=rename ;;
    zy)  env_lang=en; env_rn=zy; nm=rename_zy ;;
    zh)  env_lang=zh; env_rn=1;  nm=rename_zh ;;
  esac
  UI8_LANG=$env_lang UI8_RENAME=$env_rn bash "$HERE/render.sh" "$TMP/rn$v" >/dev/null
  [ -s "$TMP/rn$v/scale.png" ] || { echo "FAIL: simulator produced no $nm"; exit 1; }
  cp "$TMP/rn$v/scale.png" "$TMP/$nm.png"
  TABS+=("$nm")
done

# The Growth tab's other three ranges (Live is the default, pinned as "growth").
# The parse and the bucketing have a unit test above, but arithmetic being right
# says nothing about 40 points fitting in 156 px, a two-point month drawing as a
# line rather than a dot, or the caption clearing the chart -- which is what
# these pin. The seeded log is 40 consecutive days, the most the device holds.
for m in days weeks months; do
  UI8_GROWTH=$m bash "$HERE/render.sh" "$TMP/gr$m" >/dev/null
  [ -s "$TMP/gr$m/growth.png" ] || { echo "FAIL: simulator produced no growth_$m"; exit 1; }
  cp "$TMP/gr$m/growth.png" "$TMP/growth_$m.png"
  TABS+=("growth_$m")
done
# A log that does not yet span two months -- which is every device for its
# first few weeks. One bucket used to draw an empty chart under a caption that
# named the value it had not drawn.
UI8_GROWTH=onebucket bash "$HERE/render.sh" "$TMP/gr1" >/dev/null
[ -s "$TMP/gr1/growth.png" ] || { echo "FAIL: simulator produced no growth_onebucket"; exit 1; }
cp "$TMP/gr1/growth.png" "$TMP/growth_onebucket.png"
TABS+=(growth_onebucket)
# Live on a panel that booted a minute ago: one sample, empty pad. This is
# what the tab shows most of the time, and it is the state that used to draw
# a single "0h" tick under a caption promising twenty hours.
UI8_GROWTH=live_fresh bash "$HERE/render.sh" "$TMP/grfresh" >/dev/null
[ -s "$TMP/grfresh/growth.png" ] || { echo "FAIL: simulator produced no growth_live_fresh"; exit 1; }
cp "$TMP/grfresh/growth.png" "$TMP/growth_live_fresh.png"
TABS+=(growth_live_fresh)
# The windows. Each recorded range reaches a fixed distance back from the
# newest reading -- 20 weeks, 12 months -- rather than however far the log
# happens to go. The 40-day log above spans six weeks and two months, so it
# never reaches either cap; these seed the same 40 rows a week apart (40 weeks)
# and ten days apart (thirteen months) so both do. The caption names the bucket
# count, so the picture pins it.
for w in win_weeks win_months; do
  UI8_GROWTH=$w bash "$HERE/render.sh" "$TMP/$w" >/dev/null
  [ -s "$TMP/$w/growth.png" ] || { echo "FAIL: simulator produced no growth_$w"; exit 1; }
  cp "$TMP/$w/growth.png" "$TMP/growth_$w.png"
  TABS+=("growth_$w")
done
# ...and one in Chinese, where all four pills carry CJK labels and the caption
# mixes a translated unit with two weights ("2 個月   3611 g 到 4451 g").
UI8_LANG=zh UI8_GROWTH=months bash "$HERE/render.sh" "$TMP/grzh" >/dev/null
[ -s "$TMP/grzh/growth.png" ] || { echo "FAIL: simulator produced no growth_months_zh"; exit 1; }
cp "$TMP/grzh/growth.png" "$TMP/growth_months_zh.png"
TABS+=(growth_months_zh)
# Not a golden of its own: leaving Live for Days and coming straight back must
# land on the SAME pixels as never having left. The chart's points are
# overwritten by each range, so the live trace survives only in a ring buffer
# in ui8.c -- and when that stops being restored the tab is just empty for a
# minute and a half, which is exactly the kind of thing nobody files.
echo "== growth: Live survives a round trip through Days =="
UI8_GROWTH=roundtrip bash "$HERE/render.sh" "$TMP/grrt" >/dev/null
# Pixels, not bytes: ImageMagick stamps its PNGs, so two identical renders are
# never byte-identical. Same -metric AE the golden comparison below uses.
rtdiff="$(compare -metric AE "$TMP/grrt/growth.png" "$TMP/growth.png" null: 2>&1 || true)"
if [ "$rtdiff" != "0" ]; then
  echo "FAIL: the live trace did not come back from Days unchanged ($rtdiff px)"; exit 1
fi
# Also not a golden: the range is stored in NVS, and app8.cpp applies it BEFORE
# ui8_build, so build_growth()'s own first render has to honour it. If that
# ordering slips the tab opens on Live and snaps to the stored range a moment
# later on the first weigh-in replay -- visible, and invisible to every golden
# here, since each of those taps the pill after the UI is up.
echo "== growth: the stored range is honoured before the UI is built =="
UI8_GROWTH=restore bash "$HERE/render.sh" "$TMP/grrs" >/dev/null
rsdiff="$(compare -metric AE "$TMP/grrs/growth.png" "$TMP/growth_months.png" null: 2>&1 || true)"
if [ "$rsdiff" != "0" ]; then
  echo "FAIL: a range restored before ui8_build did not render as Months ($rsdiff px)"; exit 1
fi

# The setup sheets. Between them they are the whole reason anyone but the author
# can own one of these: the network, the broker and the baby's birth weight were
# compile-time #defines. Each is a full-screen modal with no tab bar to escape
# to, so each gets pinned -- including the keyboard, where LVGL's stock layout
# would silently go back to 37 px keys if the custom maps were ever dropped.
# 4 is the cached list: reopening the picker paints last scan's rows at once
# and refreshes under them, so the caption -- not the list -- is what says a
# scan is running. Pinned because the easy regression is blanking the sheet.
for n in 1 2 3 4; do
  case $n in 1) nm=wifi_scanning;; 2) nm=wifi_found;; 3) nm=wifi_none;; *) nm=wifi_cached;; esac
  UI8_WIFI=$n bash "$HERE/render.sh" "$TMP/wf$n" >/dev/null
  [ -s "$TMP/wf$n/scale.png" ] || { echo "FAIL: simulator produced no $nm"; exit 1; }
  cp "$TMP/wf$n/scale.png" "$TMP/$nm.png"
  TABS+=("$nm")
done
# zh too for each form: the titles are translated, one of them through a %s
# ("Password for %s"), and a CJK caption is wider than its English original in
# every row that has a value sitting opposite it.
for v in "UI8_KB=1:kb_pass" "UI8_MQTT=1:mqtt_form" "UI8_BABY=1:baby_form"; do
  env="${v%%:*}"; nm="${v##*:}"
  env $env bash "$HERE/render.sh" "$TMP/$nm" >/dev/null
  [ -s "$TMP/$nm/scale.png" ] || { echo "FAIL: simulator produced no $nm"; exit 1; }
  cp "$TMP/$nm/scale.png" "$TMP/$nm.png"
  TABS+=("$nm")
  env $env UI8_LANG=zh bash "$HERE/render.sh" "$TMP/${nm}_zh" >/dev/null
  [ -s "$TMP/${nm}_zh/scale.png" ] || { echo "FAIL: simulator produced no ${nm}_zh"; exit 1; }
  cp "$TMP/${nm}_zh/scale.png" "$TMP/${nm}_zh.png"
  TABS+=("${nm}_zh")
done
# More is now four setup rows longer than it was and runs well past the bottom
# of the screen, so its lower half -- units, brightness, screen timeout, the
# connectivity line -- is invisible to the unscrolled golden above.
UI8_SCROLL=260 bash "$HERE/render.sh" "$TMP/morescroll" >/dev/null
[ -s "$TMP/morescroll/more.png" ] || { echo "FAIL: simulator produced no scrolled more.png"; exit 1; }
cp "$TMP/morescroll/more.png" "$TMP/more_scrolled.png"
TABS+=(more_scrolled)

# The boot splash. It covers the screen before any state exists and is the one
# screen a user cannot avoid seeing, so it gets a golden too -- three, since
# it moves: the frame the backlight comes up on, the frame held through the
# WiFi join (the one seen longest), and the READY frame with the ring closed
# and the pulse at a fixed phase. See UI8_SPLASH in sim_main.c.
UI8_SPLASH=1 bash "$HERE/render.sh" "$TMP/splash" >/dev/null
[ -s "$TMP/splash/scale.png" ] || { echo "FAIL: simulator produced no splash scale.png"; exit 1; }
cp "$TMP/splash/scale.png" "$TMP/splash.png"
TABS+=(splash)
UI8_SPLASH=4 bash "$HERE/render.sh" "$TMP/splash_wifi" >/dev/null
[ -s "$TMP/splash_wifi/scale.png" ] || { echo "FAIL: simulator produced no splash_wifi scale.png"; exit 1; }
cp "$TMP/splash_wifi/scale.png" "$TMP/splash_wifi.png"
TABS+=(splash_wifi)
UI8_SPLASH=6 bash "$HERE/render.sh" "$TMP/splash_ready" >/dev/null
[ -s "$TMP/splash_ready/scale.png" ] || { echo "FAIL: simulator produced no splash_ready scale.png"; exit 1; }
cp "$TMP/splash_ready/scale.png" "$TMP/splash_ready.png"
TABS+=(splash_ready)
# ...and READY as a cold boot ACTUALLY reaches it. setup() no longer blocks on
# the WiFi join, so the association is still in flight at hand-over and that row
# stays live-but-unticked. This is the frame the panel really shows; the all-
# ticked one above is the rare boot where the join happened to land in time.
UI8_SPLASH=7 bash "$HERE/render.sh" "$TMP/splash_join" >/dev/null
[ -s "$TMP/splash_join/scale.png" ] || { echo "FAIL: simulator produced no splash_ready_joining scale.png"; exit 1; }
cp "$TMP/splash_join/scale.png" "$TMP/splash_ready_joining.png"
TABS+=(splash_ready_joining)

if [ "${1:-}" = "--update" ]; then
  mkdir -p "$GOLDEN"
  for t in "${TABS[@]}"; do cp "$TMP/$t.png" "$GOLDEN/$t.png"; done
  echo "updated goldens in $GOLDEN"
  exit 0
fi

echo "== comparing against goldens =="
fail=0
for t in "${TABS[@]}"; do
  if [ ! -f "$GOLDEN/$t.png" ]; then
    echo "FAIL $t: no golden (run: firmware/sim/test.sh --update)"; fail=1; continue
  fi
  # -metric AE = absolute count of differing pixels; null: discards the diff image.
  diff="$(compare -metric AE "$GOLDEN/$t.png" "$TMP/$t.png" null: 2>&1 || true)"
  diff="${diff%%.*}"; [ -n "$diff" ] || diff=0
  if [ "$diff" -gt "$THRESH" ]; then
    echo "FAIL $t: $diff px differ from golden (>$THRESH)"; fail=1
  else
    echo "PASS $t ($diff px)"
  fi
done

[ "$fail" -eq 0 ] && echo "== all tabs match golden ==" || echo "== UI REGRESSION — review, then --update if intended =="
exit $fail
