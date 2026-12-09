#!/usr/bin/env python3
"""Generate firmware/src/zhuyin_dict.h -- the Bopomofo (注音) input dictionary.

    tools/gen_zhuyin.py                 # download data if needed, write the header
    tools/gen_zhuyin.py --glyphs        # print the characters the font must carry
    tools/gen_zhuyin.py --data-dir DIR  # use an existing copy of the chewing CSVs

WHAT IT PRODUCES.  Two tables, both sorted so the firmware can binary-search
them by syllable and then walk forward through the candidates in frequency
order:

  ZY_CHARS    one entry per (character, reading)  -- the fallback: any syllable
              can always be committed one character at a time.
  ZY_P2       two-syllable words                  -- what makes the keyboard
              usable: ㄋㄧㄠ ㄅㄨ offers 尿布 before it offers 尿.

The word table is the expensive one, so it is stored the narrow way: the rows
are grouped by first syllable and ZY_P2_START indexes those groups, so the
first syllable costs nothing per row; the two characters are indices into
ZY_CPS (the 5401-character set) rather than pooled UTF-8. Six bytes a word,
49k words. The flat {syllables, text} form this started as cost 14, and 2.5x
is the difference between carrying every word in the dictionary and having to
pick a frequency cut that happens to drop 包巾.

Three-syllable words are NOT carried: they would be another 110 KB of flash to
spell names that are typed once each, and the two-character fallback already
reaches every one of them.

THE CHARACTER SET IS BIG5 LEVEL 1 (5401 常用國字), not the top N by corpus
frequency.  That was the first attempt and it fails on exactly this device's
vocabulary: in a general corpus 巾 and 襪 are rare, so a 3000-character
frequency cut cannot type 包巾 or 襪子 -- two of the four things this keyboard
exists to name.  A standard character set has no such holes, and Python's own
big5 codec enumerates it offline, so nothing has to be downloaded to know what
the set is.

Every character the dictionary can produce must also be in the font, or the
name renders as a blank box.  --glyphs is what tools/gen_cjk_font.sh asks for,
so the two can never disagree: one set, one source.

DATA.  Readings and frequencies come from libchewing's dictionary
(https://codeberg.org/chewing/libchewing-data, dict/chewing/{word,tsi}.csv),
Copyright (c) 2025 libchewing Core Team, LGPL-2.1-or-later.  The generated
header is a derived work of that data and carries the same notice; the rest of
this repository is MIT.  The CSVs are cached outside the tree (~/.cache) rather
than committed -- tsi.csv alone is 5 MB.

TONES ARE IGNORED.  The on-screen keypad has 37 symbol keys and no tone key:
four more keys would not fit at the 44 px minimum this device holds every
control to, and on a four-word vocabulary the frequency ordering settles it
anyway.  Readings are therefore stripped of ˊˇˋ˙ and deduplicated.
"""
import argparse
import codecs
import csv
import os
import pathlib
import sys
import urllib.request

BASE = "https://codeberg.org/chewing/libchewing-data/raw/branch/main/dict/chewing"
FILES = ("word.csv", "tsi.csv")

# 21 initials, 3 medials, 13 finals -- the whole of Bopomofo, U+3105..U+3129.
INITIALS = "ㄅㄆㄇㄈㄉㄊㄋㄌㄍㄎㄏㄐㄑㄒㄓㄔㄕㄖㄗㄘㄙ"
MEDIALS = "ㄧㄨㄩ"
FINALS = "ㄚㄛㄜㄝㄞㄟㄠㄡㄢㄣㄤㄥㄦ"
TONES = "ˉˊˇˋ˙"

# Keep a word if the corpus saw it this often. 10 is chosen from the bottom of
# this device's own vocabulary, not from a round number: 包巾 -- the thing the
# third tare slot is called out of the box -- has a frequency of exactly 10.
MIN_PHRASE_FREQ = 10


def big5_level1():
    """The 5401 常用國字, straight out of the big5 codec -- no download."""
    out = []
    for hi in range(0xA4, 0xC7):
        for lo in list(range(0x40, 0x7F)) + list(range(0xA1, 0xFF)):
            try:
                ch = bytes([hi, lo]).decode("big5")
            except Exception:
                continue
            if len(ch) == 1 and 0x4E00 <= ord(ch) <= 0x9FFF:
                out.append(ch)
    return list(dict.fromkeys(out))


def syl_code(syl):
    """Pack one toneless syllable into 1..1287.  0 means 'not a syllable'."""
    i = m = f = 0
    rest = syl
    if rest and rest[0] in INITIALS:
        i = INITIALS.index(rest[0]) + 1
        rest = rest[1:]
    if rest and rest[0] in MEDIALS:
        m = MEDIALS.index(rest[0]) + 1
        rest = rest[1:]
    if rest and rest[0] in FINALS:
        f = FINALS.index(rest[0]) + 1
        rest = rest[1:]
    if rest or (i == 0 and m == 0 and f == 0):
        return 0                      # a tone mark left over, or nothing at all
    return i * 4 * 14 + m * 14 + f


def strip_tone(reading):
    return "".join(c for c in reading if c not in TONES)


def fetch(data_dir):
    data_dir.mkdir(parents=True, exist_ok=True)
    for name in FILES:
        p = data_dir / name
        if p.exists() and p.stat().st_size > 0:
            continue
        url = f"{BASE}/{name}"
        print(f"fetching {url}", file=sys.stderr)
        with urllib.request.urlopen(url, timeout=180) as r, open(p, "wb") as f:
            f.write(r.read())
    return [data_dir / n for n in FILES]


def read_csv(path):
    with open(path, encoding="utf-8") as f:
        for row in csv.reader(f):
            if row and not row[0].startswith("#") and len(row) >= 3:
                yield row


def build(data_dir):
    word_csv, tsi_csv = fetch(data_dir)
    allowed = set(big5_level1())

    # Frequencies live in tsi.csv (word.csv ships them as 0 since 2025).
    freq = {}
    phrases = []
    for text, f, reading in read_csv(tsi_csv):
        try:
            n = int(f)
        except ValueError:
            continue
        if len(text) == 1:
            freq[(text, strip_tone(reading))] = max(freq.get((text, strip_tone(reading)), 0), n)
            continue
        if len(text) != 2 or n < MIN_PHRASE_FREQ or not set(text) <= allowed:
            continue
        syls = [syl_code(s) for s in strip_tone(reading).split(" ") if s]
        if len(syls) != 2 or not all(syls):
            continue
        phrases.append((n, text, syls))

    # Readings come from word.csv: it is the per-character table, and it has
    # readings for characters the phrase file never spells out on its own.
    chars = {}
    for text, _f, reading in read_csv(word_csv):
        if len(text) != 1 or text not in allowed:
            continue
        s = syl_code(strip_tone(reading))
        if not s:
            continue
        key = (s, text)
        chars[key] = max(chars.get(key, 0), freq.get((text, strip_tone(reading)), 0))

    # char table: by syllable, then most-used first within the syllable
    char_rows = sorted(((s, ord(c), n) for (s, c), n in chars.items()),
                       key=lambda r: (r[0], -r[2], r[1]))
    # word table: grouped by first syllable, most-used first inside the group
    seen = set()
    uniq = []
    for n, text, syls in sorted(phrases, key=lambda p: (p[2][0], -p[0], p[1])):
        if (text, syls[0], syls[1]) in seen:
            continue
        seen.add((text, syls[0], syls[1]))
        uniq.append((n, text, syls))
    return char_rows, uniq, sorted(allowed)


def emit(char_rows, phrases, charset, out):
    idx = {c: i for i, c in enumerate(charset)}
    nsyl_codes = 22 * 4 * 14                      # the whole packed syllable space

    groups = {}
    for _n, text, syls in phrases:                # already ordered within a group
        groups.setdefault(syls[0], []).append((syls[1], idx[text[0]], idx[text[1]]))

    w = []
    w.append("// GENERATED by tools/gen_zhuyin.py -- do not edit.\n")
    w.append("//\n")
    w.append("// Bopomofo input dictionary over the 5401 characters of Big5 level 1:\n")
    w.append("// %d (character, reading) pairs and %d two-syllable words.\n"
             % (len(char_rows), len(phrases)))
    w.append("//\n")
    w.append("// ZY_CHARS is sorted by syllable, then most-used first, so a lookup is a\n")
    w.append("// binary search and a walk. The words are grouped by FIRST syllable --\n")
    w.append("// ZY_P2_START[s] .. ZY_P2_START[s+1] is the group -- so no row has to\n")
    w.append("// store it, and each row names its two characters by index into ZY_CPS\n")
    w.append("// rather than spelling them out. Six bytes a word; inside a group the\n")
    w.append("// rows are already in frequency order.\n")
    w.append("//\n")
    w.append("// Readings and frequencies derive from libchewing's dictionary,\n")
    w.append("// Copyright (c) 2025 libchewing Core Team, LGPL-2.1-or-later\n")
    w.append("// (https://codeberg.org/chewing/libchewing-data). This file is a derived\n")
    w.append("// work of that data and carries the same licence; the rest of this\n")
    w.append("// repository is MIT.\n")
    w.append("#pragma once\n#include <stdint.h>\n\n")

    w.append("// every character the keyboard can produce, in codepoint order\n")
    w.append("static const uint16_t ZY_CPS[] = {\n")
    for i in range(0, len(charset), 12):
        w.append("  " + " ".join("0x%04X," % ord(c) for c in charset[i:i + 12]) + "\n")
    w.append("};\n")
    w.append("#define ZY_NCPS ((int)(sizeof(ZY_CPS)/sizeof(ZY_CPS[0])))\n\n")

    w.append("typedef struct { uint16_t syl; uint16_t cp; } ZyChar;\n")
    w.append("static const ZyChar ZY_CHARS[] = {\n")
    for i in range(0, len(char_rows), 8):
        w.append("  " + " ".join("{%4d,0x%04X}," % (s_, cp) for s_, cp, _ in char_rows[i:i + 8]) + "\n")
    w.append("};\n")
    w.append("#define ZY_NCHARS ((int)(sizeof(ZY_CHARS)/sizeof(ZY_CHARS[0])))\n\n")

    w.append("// one two-syllable word: its SECOND syllable, and its two characters as\n")
    w.append("// indices into ZY_CPS. The first syllable is the group it sits in.\n")
    w.append("typedef struct { uint16_t syl1, c0, c1; } ZyP2;\n")
    w.append("static const ZyP2 ZY_P2[] = {\n")
    rows = []
    starts = [0] * (nsyl_codes + 1)
    for code in range(nsyl_codes):
        starts[code] = len(rows)
        rows.extend(groups.get(code, []))
    starts[nsyl_codes] = len(rows)
    for i in range(0, len(rows), 6):
        w.append("  " + " ".join("{%4d,%4d,%4d}," % r for r in rows[i:i + 6]) + "\n")
    w.append("};\n")
    w.append("#define ZY_NP2 ((int)(sizeof(ZY_P2)/sizeof(ZY_P2[0])))\n\n")

    w.append("// ZY_P2_START[syl] .. ZY_P2_START[syl+1] are the words starting with it\n")
    w.append("static const uint32_t ZY_P2_START[] = {\n")
    for i in range(0, len(starts), 12):
        w.append("  " + " ".join("%d," % v for v in starts[i:i + 12]) + "\n")
    w.append("};\n")
    w.append("#define ZY_NSYL_CODES %d\n" % nsyl_codes)
    out.write_text("".join(w), encoding="utf-8")
    return len(rows)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--data-dir", default=os.path.expanduser("~/.cache/ha-hatch-grow-scale/chewing"))
    ap.add_argument("--glyphs", action="store_true",
                    help="print the characters the font must carry, and exit")
    ap.add_argument("-o", "--out", default=None)
    a = ap.parse_args()

    here = pathlib.Path(__file__).resolve().parent
    out = pathlib.Path(a.out) if a.out else here.parent / "firmware/src/zhuyin_dict.h"

    if a.glyphs:
        # The keypad's own 37 symbols are part of the set: they are drawn with
        # the same font as everything else on the sheet.
        sys.stdout.write("".join(big5_level1()) + INITIALS + MEDIALS + FINALS)
        return

    char_rows, phrases, charset = build(pathlib.Path(a.data_dir))
    nrows = emit(char_rows, phrases, charset, out)
    print("%s: %d readings over %d characters, %d two-syllable words (%d KB of tables)"
          % (out.name, len(char_rows), len(charset), nrows,
             (len(char_rows) * 4 + nrows * 6 + len(charset) * 2 + (22 * 4 * 14 + 1) * 4) // 1024),
          file=sys.stderr)


if __name__ == "__main__":
    main()
