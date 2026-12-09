#!/usr/bin/env bash
# Generate the CJK font for the Chinese UI, containing EXACTLY the glyphs the
# translations use — scraped straight out of firmware/src/ui8_i18n.h, so the font
# cannot drift from the strings. Add a translated string, re-run this, done.
#
#   tools/gen_cjk_font.sh            # writes firmware/src/lv_font_cjk_{16,20}.c
#   TTF=/path/to/font.ttf tools/gen_cjk_font.sh
#
# Why not LVGL's bundled lv_font_simsun_16_cjk: it is a 1414-glyph SIMPLIFIED
# subset — wrong script for zh-TW — and ~700 KB of flash for coverage we cannot
# verify. This subset is a few tens of KB from a face that has the glyphs.
#
# Note lv_font_conv cannot read .ttc collections ("Unsupported OpenType
# signature ttcf"), which rules out the Noto Sans CJK bundles on this machine.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
SRC="$HERE/../firmware/src"
TTF="${TTF:-/usr/share/fonts/truetype/droid/DroidSansFallbackFull.ttf}"
[ -f "$TTF" ] || { echo "no CJK TTF found; set TTF=<path to a .ttf/.otf>"; exit 1; }

# Every source file, not just the table: a translated literal added elsewhere
# (the language endonyms were exactly that) would otherwise lose its glyphs.
SYMBOLS="$(python3 "$HERE/_scrape_glyphs.py" "$SRC/ui8_i18n.h" "$SRC/ui8.c" "$SRC/app8.cpp")"

# The 注音 keyboard can type any of the 5401 characters of Big5 level 1, and a
# character the keyboard can produce but the font cannot draw is a blank box in
# the name of a tare item -- so the font's set and the dictionary's set come
# from the SAME generator and cannot disagree.
#
# SIZE 16 ONLY. Those 5401 glyphs are ~440 KB at 16 px; at 20 px they would be
# another ~680 KB for text that is never set in 20 px type -- item names, the
# rename field and the candidate strip are all f16(). The 20 px face stays the
# scraped UI subset. If a name ever has to be drawn larger, this is the line
# that has to change, not the dictionary.
IME="$(python3 "$HERE/gen_zhuyin.py" --glyphs)"
echo "font:   $TTF"
echo "glyphs: $(python3 -c "import sys;print(len(sys.argv[1]))" "$SYMBOLS") distinct non-ASCII in the UI"
echo "        + $(python3 -c "import sys;print(len(sys.argv[1]))" "$IME") the 注音 keyboard can type (16 px only)"

for SZ in 16 20; do
  OUT="$SRC/lv_font_cjk_${SZ}.c"
  if [ "$SZ" = 16 ]; then
    WANT="$(python3 -c "import sys;print(''.join(dict.fromkeys(sys.argv[1]+sys.argv[2])))" "$SYMBOLS" "$IME")"
  else
    WANT="$SYMBOLS"
  fi
  npx --yes lv_font_conv@1.5.2 \
    --font "$TTF" --size "$SZ" --bpp 4 --format lvgl --no-compress \
    -r 0x20-0x7F "--symbols=$WANT" \
    --lv-include lvgl.h -o "$OUT"
  # LVGL's symbol glyphs (LV_SYMBOL_*) live in the Montserrat faces and are not
  # in any CJK typeface, so chain a fallback rather than lose the topbar icons.
  python3 - "$OUT" "$SZ" <<'PYEOF'
import pathlib, sys
f, sz = pathlib.Path(sys.argv[1]), sys.argv[2]
s = f.read_text()
if ".fallback" not in s:
    s = s.replace("    .dsc = &font_dsc  ",
                  "    .fallback = &lv_font_montserrat_%s,   /* LV_SYMBOL_* glyphs */\n    .dsc = &font_dsc  " % sz, 1)
    f.write_text(s)
PYEOF
  # lv_font_conv DROPS any requested character the typeface does not have, and
  # exits 0. That is how "連接磅秤中…" and "%d ± %d g" shipped as tofu boxes for
  # months: DroidSansFallbackFull has no U+2026 and no U+00B1, and nothing said
  # so. Verify the cmap against what we asked for and fail if anything is gone.
  python3 "$HERE/_check_glyphs.py" "$OUT" "$WANT"
  echo "  $(basename "$OUT")  $(wc -c < "$OUT") bytes of C"
done
