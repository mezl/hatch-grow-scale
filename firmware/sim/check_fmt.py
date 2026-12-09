#!/usr/bin/env python3
"""Every translation must take the SAME printf arguments as its English twin.

app8.cpp and ui8.c do `snprintf(buf, n, ui8_tr(ID), x, y)` -- the format string
is chosen at runtime by the language picker, so a translation with one `%d` too
many reads past the end of the varargs on a device with a baby on it. The
compiler cannot see it (the format is not a literal) and the simulator will not
either unless that exact string happens to be rendered. So check the table
directly: same conversions, same order, in both languages.
"""
import re, sys, pathlib

SRC = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else "../src/ui8_i18n.h")
text = SRC.read_text(encoding="utf-8").replace("\\\n", " ")   # drop line continuations

STR  = r'"(?:[^"\\]|\\.)*"'
ENTRY = re.compile(r"X\(\s*([A-Z_0-9]+)\s*,\s*(" + STR + r")\s*,\s*(" + STR + r")\s*\)")
# a printf conversion, keeping the length modifier: %lu and %u are not the same
SPEC = re.compile(r"%[-+ #0']*[0-9*]*(?:\.[0-9*]+)?((?:hh|h|ll|l|z|j|t|L)?[diouxXeEfgGaAcsp%])")

def specs(lit):
    return [m for m in SPEC.findall(lit[1:-1]) if m != "%"]

bad = n = 0
for sid, en, zh in ENTRY.findall(text):
    n += 1
    a, b = specs(en), specs(zh)
    if a != b:
        print("FAIL %-14s en=%-12s zh=%-12s  %s / %s" % (sid, a, b, en, zh))
        bad += 1
if n < 100:
    print("FAIL: only %d entries parsed from %s -- the regex stopped matching" % (n, SRC))
    bad += 1
print("format check: %d strings, %d mismatched" % (n, bad))
sys.exit(1 if bad else 0)
