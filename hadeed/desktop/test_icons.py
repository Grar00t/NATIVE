#!/usr/bin/env python3
"""The icon compiler accepts the checked-in art and refuses malformed sources."""

from pathlib import Path
import sys

sys.dont_write_bytecode = True

from generate_icons import SourceError, parse, render  # noqa: E402

colors, images = parse(Path(__file__).with_name("icons.txt").read_text(encoding="ascii"))
sizes = {name: (width, height) for name, width, height, _ in images}
for icon in ("anvil", "memory", "close"):
    assert sizes[icon + "16"] == (16, 16) and sizes[icon + "32"] == (32, 32), icon
assert sizes["cursor"] == (16, 24)
# desktop/check.py finds the pointer by its dark edge and light fill.
cursor = next(rows for name, _, _, rows in images if name == "cursor")
assert colors[cursor[10][1]] == (10, 20, 32) and colors[cursor[7][3]] == (247, 251, 255)

header = render(*parse("color K 1 2 3\nimage dot 2 1\nK.\n"))
assert "0xff030201U" in header and "{2, 1, icon_dot_pixels}" in header and "1,0," in header

BAD = [
    "",
    "color K 1 2 3\n",
    "color K 1 2 3\nimage a 2 2\nKK\n",
    "color K 1 2 3\nimage a 2 1\nK\n",
    "color K 1 2 3\nimage a 2 1\nKKK\n",
    "color K 1 2 3\nimage a 1 1\nZ\n",
    "color K 1 2 256\nimage a 1 1\nK\n",
    "color . 1 2 3\nimage a 1 1\n.\n",
    "color K 1 2 3\ncolor K 1 2 3\nimage a 1 1\nK\n",
    "image a 0 1\n",
    "image a 65 1\n",
    "image A 1 1\n.\n",
    "image a 1 1\n.\nimage a 1 1\n.\n",
    "paint a\n",
]
for source in BAD:
    try:
        parse(source)
    except SourceError:
        continue
    raise SystemExit(f"accepted malformed source: {source!r}")
print(f"ICON_SOURCE_TEST=PASS images={len(images)} rejected={len(BAD)}")
