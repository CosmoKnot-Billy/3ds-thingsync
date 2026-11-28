#!/usr/bin/env python3
"""Turns web/index.html into src/core/webpage.c (the page built into the app)."""
import sys
src, dst = sys.argv[1], sys.argv[2]
data = open(src, "rb").read()
with open(dst, "w") as f:
    f.write("/* Generated from web/index.html by tools/embed.py. Don't edit. */\n")
    f.write('#include "webpage.h"\n\nconst char WEB_PAGE[] =\n')
    for i in range(0, len(data), 64):
        chunk = data[i:i + 64]
        f.write('    "' + "".join("\\%03o" % b if b < 32 or b > 126 or b in (34, 92, 63) else chr(b) for b in chunk) + '"\n')
    f.write(";\nconst unsigned long WEB_PAGE_LEN = %d;\n" % len(data))
