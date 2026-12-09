#!/usr/bin/env python3
"""Fail if a generated LVGL font is missing characters that were asked for.

lv_font_conv silently omits any symbol the source typeface lacks and still
exits 0, so a missing glyph only shows up as a tofu box on the device. This
reads the generated cmap back and compares it against the requested set.

Note on SPARSE cmaps: `.range_length` there is only a bounding hint (the
generated files carry range_length = 65261), NOT a dense run. The characters
actually present are range_start + each entry of the unicode_list. Reading
range_length as dense makes every check pass, which is worse than no check.
"""
import re
import sys
import pathlib

font, wanted = pathlib.Path(sys.argv[1]), sys.argv[2]
src = font.read_text()

lists = {name: [int(v, 0) for v in re.findall(r"0x[0-9a-fA-F]+|\b\d+\b", body)]
         for name, body in re.findall(r"(unicode_list_\d+)\[\]\s*=\s*\{(.*?)\};", src, re.S)}

block = re.search(r"cmaps\[\]\s*=\s*\{(.*?)\n\};", src, re.S)
if not block:
    sys.exit("  ERROR: %s has no cmaps[] table to verify" % font.name)

have = set()
for entry in re.findall(r"\{(.*?)\}", block.group(1), re.S):
    m = re.search(r"\.range_start\s*=\s*(\d+)", entry)
    n = re.search(r"\.range_length\s*=\s*(\d+)", entry)
    if not m or not n:
        continue
    start, length = int(m.group(1)), int(n.group(1))
    ul = re.search(r"\.unicode_list\s*=\s*(unicode_list_\d+)", entry)
    if ul and ul.group(1) in lists:
        have.update(start + off for off in lists[ul.group(1)])
    else:
        have.update(range(start, start + length))

# Only non-ASCII is this font's job. Printable ASCII is served by the
# .fallback chain to lv_font_montserrat_*, which is why English renders fine
# from a cmap that contains no Latin at all.
missing = sorted({c for c in wanted if ord(c) > 0x7F and ord(c) not in have}, key=ord)
if missing:
    print("  ERROR: %s is missing %d requested glyph(s):" % (font.name, len(missing)))
    for c in missing:
        print("    U+%04X  %s" % (ord(c), c))
    print("  The typeface has no glyph for these. Either use an ASCII equivalent in")
    print("  the string (the English strings already use '+/-', '-', '...'), or set")
    print("  TTF= to a face that covers them.")
    sys.exit(1)
