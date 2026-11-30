#!/usr/bin/env python3
"""Compile the pixel art in icons.txt to C arrays. Uses the standard library only."""

import argparse
from pathlib import Path
import re
import sys


class SourceError(ValueError):
    pass


def parse(text):
    """Return (colors, images). colors maps a character to an (r, g, b) tuple and
    images is a list of (name, width, height, rows)."""
    colors, images, names = {}, [], set()
    pending = None
    for number, line in enumerate(text.splitlines(), 1):
        def fail(message):
            raise SourceError(f"line {number}: {message}")

        if pending:
            name, width, height, rows = pending
            if len(line) != width:
                fail(f"{name}: row has {len(line)} columns, expected {width}")
            unknown = sorted(set(line) - set(colors) - {"."})
            if unknown:
                fail(f"{name}: undefined color {unknown[0]!r}")
            rows.append(line)
            if len(rows) == height:
                images.append(pending)
                pending = None
            continue
        if not line.strip() or line.startswith("#"):
            continue
        words = line.split()
        if words[0] == "color" and len(words) == 5:
            key, values = words[1], words[2:]
            if len(key) != 1 or key == "." or key in colors:
                fail("a color needs a new single character other than '.'")
            if not all(v.isdigit() and int(v) <= 255 for v in values):
                fail("color channels are 0..255")
            colors[key] = tuple(int(v) for v in values)
        elif words[0] == "image" and len(words) == 4:
            name = words[1]
            if not re.fullmatch(r"[a-z][a-z0-9_]*", name) or name in names:
                fail("an image needs a new lower case name")
            if not all(v.isdigit() and 1 <= int(v) <= 64 for v in words[2:]):
                fail("image sides are 1..64")
            names.add(name)
            pending = (name, int(words[2]), int(words[3]), [])
        else:
            fail("expected a color or image line")
    if pending:
        raise SourceError(f"{pending[0]}: file ends after {len(pending[3])} rows")
    if not images:
        raise SourceError("no images")
    return colors, images


def render(colors, images):
    index = {".": 0}
    palette = [0]
    for key, (r, g, b) in colors.items():
        index[key] = len(palette)
        palette.append(0xFF000000 | b << 16 | g << 8 | r)
    out = ["/* Generated from icons.txt by generate_icons.py. */",
           "#ifndef HADEED_ICONS_H", "#define HADEED_ICONS_H", "",
           "struct pixel_icon { unsigned char width, height; const unsigned char *pixel; };", "",
           "/* ABGR; entry 0 is transparent. */",
           "static const unsigned int icon_palette[%d] = {" % len(palette),
           "    " + ", ".join("0x%08xU" % value for value in palette), "};"]
    for name, width, height, rows in images:
        out += ["", "static const unsigned char icon_%s_pixels[%d] = {" % (name, width * height)]
        out += ["    " + ",".join(str(index[c]) for c in row) + "," for row in rows]
        out += ["};", "static const struct pixel_icon icon_%s = {%d, %d, icon_%s_pixels};"
                % (name, width, height, name)]
    out += ["", "#endif", ""]
    return "\n".join(out)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    try:
        header = render(*parse(args.source.read_text(encoding="ascii")))
    except (SourceError, UnicodeError) as error:
        print(f"{args.source}: {error}", file=sys.stderr)
        return 1
    args.output.write_text(header, encoding="ascii")
    return 0


if __name__ == "__main__":
    sys.exit(main())
