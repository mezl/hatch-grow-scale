#!/usr/bin/env python3
"""Non-ASCII characters used by the UI translations.

Only QUOTED string literals are scanned. Scanning the whole header would also
pull punctuation out of the comments — an em dash did exactly that, and npx then
read the leading character as a command-line flag.
"""
import pathlib
import re
import sys

lits = []
for arg in sys.argv[1:]:
    txt = pathlib.Path(arg).read_text(encoding="utf-8")
    lits += re.findall(r'"((?:[^"\\]|\\.)*)"', txt)
cjk = sorted({c for lit in lits for c in lit if ord(c) > 0x7F})
# Printable ASCII has to be listed explicitly: passing -r 0x20-0x7F alongside
# --symbols produced a CJK-only font (108 glyphs), so digits and letters boxed out.
ascii_printable = [chr(c) for c in range(0x20, 0x7F)]
print("".join(ascii_printable + cjk), end="")
