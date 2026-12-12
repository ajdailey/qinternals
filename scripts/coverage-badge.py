#!/usr/bin/env python3
"""Writes a coverage badge SVG from an OpenCppCoverage Cobertura report.

usage: coverage-badge.py <coverage.svg> <coverage.xml>

The value is covered / instrumented lines, each source line counted once
however many classes list it, rounded down to one decimal so the badge never
overstates the report. The SVG follows the shields.io flat style: gray label,
colored value, 20 px high, Verdana 11 px. Prints the percentage.
"""

import math
import sys
import xml.etree.ElementTree as ET

# Verdana 11 px advance widths (em width x 11) of the characters a badge
# shows.
DIGIT = 6.996
WIDTHS = {
    ".": 4.004, "%": 11.858, "a": 6.611, "c": 5.731, "e": 6.556, "g": 6.853,
    "o": 6.677, "r": 4.697, "v": 6.512,
}
# Lower bound in percent, then color; shields.io's named colors.
COLORS = [
    (90, "#4c1"), (80, "#97ca00"), (70, "#a4a61d"), (60, "#dfb317"),
    (50, "#fe7d37"), (0, "#e05d44"),
]


def line_percent(path):
    # (file, line) -> covered.
    lines = {}
    for cls in ET.parse(path).getroot().iter("class"):
        name = cls.get("filename", "")
        for line in cls.iter("line"):
            key = (name, int(line.get("number")))
            lines[key] = lines.get(key, False) or int(line.get("hits")) > 0
    if not lines:
        raise SystemExit(f"{path}: no instrumented lines")
    return (1000 * sum(lines.values()) // len(lines)) / 10


def text_width(text):
    # shields.io truncates, then rounds an even width up to odd.
    total = 0.0
    for ch in text:
        total += WIDTHS.get(ch, DIGIT)
    width = math.floor(total)
    return width + 1 if width % 2 == 0 else width


def svg(label, value, color):
    lw = text_width(label) + 10
    vw = text_width(value) + 10
    w = lw + vw
    # Coordinates at 10x under scale(.1), as shields.io places them.
    lx = (lw * 5) + 10
    vx = (lw + vw / 2) * 10 - 10
    ll = (lw - 10) * 10
    vl = (vw - 10) * 10

    def text(x, length, t):
        return (
            '<g transform="scale(.1)"><g aria-hidden="true" fill="#010101">'
            f'<text x="{x:g}" y="150" fill-opacity=".8" filter="url(#blur)" textLength="{length}">{t}</text>'
            f'<text x="{x:g}" y="150" fill-opacity=".3" textLength="{length}">{t}</text></g>'
            f'<text x="{x:g}" y="140" textLength="{length}">{t}</text></g>'
        )

    return (
        f'<svg xmlns="http://www.w3.org/2000/svg" width="{w}" height="20" role="img" aria-label="{label}: {value}">'
        f"<title>{label}: {value}</title>"
        '<filter id="blur"><feGaussianBlur stdDeviation="16"/></filter>'
        '<linearGradient id="s" x2="0" y2="100%"><stop offset="0" stop-color="#bbb" stop-opacity=".1"/>'
        '<stop offset="1" stop-opacity=".1"/></linearGradient>'
        f'<clipPath id="r"><rect width="{w}" height="20" rx="3"/></clipPath>'
        f'<g clip-path="url(#r)"><rect width="{lw}" height="20" fill="#555"/>'
        f'<rect x="{lw}" width="{vw}" height="20" fill="{color}"/>'
        f'<rect width="{w}" height="20" fill="url(#s)"/></g>'
        '<g fill="#fff" text-anchor="middle" font-family="Verdana,Geneva,DejaVu Sans,sans-serif" '
        'text-rendering="geometricPrecision" font-size="110">'
        f"{text(lx, ll, label)}{text(vx, vl, value)}</g></svg>\n"
    )


def main():
    if len(sys.argv) != 3:
        raise SystemExit(__doc__.strip().splitlines()[2])
    percent = line_percent(sys.argv[2])
    color = COLORS[-1][1]
    for bound, c in COLORS:
        if percent >= bound:
            color = c
            break
    value = f"{percent:.1f}%"
    with open(sys.argv[1], "w", encoding="ascii", newline="\n") as out:
        out.write(svg("coverage", value, color))
    print(value)


if __name__ == "__main__":
    main()
