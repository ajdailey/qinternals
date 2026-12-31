#!/usr/bin/env bash
# Renders the committed icons: assets/icons/app/qinternals.ico (16 to 256 px) from qinternals.svg,
# qinternals-light.ico (48 to 144 px) for About under Light,
# assets/icons/ui/rendered/<name>-<theme>.ico for each UI icon, one per theme ink (light
# #303030, dark #e6e6e6), and assets/icons/handle/rendered/<type>-<theme>.ico for each handle type
# in its hue per theme (the table below), all at 16 to 48 px (100% to 300% of 16 px). Fails when a
# handle hue has under 3:1 contrast against its theme's list background (light #ffffff, dark
# #2b2b2b). Needs ImageMagick 6 (convert) and rsvg-convert (librsvg2-bin); the build reads the
# committed .ico files and needs neither.
set -euo pipefail
cd "$(dirname "$0")/.."
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

# pngs <svg> <size>...: $work/<size>.png for each size.
pngs() {
    local svg=$1
    shift
    for size in "$@"; do
        # -strip and the excluded chunks keep dates and tool names out of the PNG.
        convert -background none -density 384 "$svg" -resize "${size}x${size}" \
            -strip -define png:exclude-chunks=date,time,tEXt,zTXt,iTXt "PNG32:$work/$size.png"
    done
}

# app_pngs <svg> <size>...: as pngs, drawn by librsvg. ImageMagick's own SVG renderer drops the app
# icon's ring without an error.
app_pngs() {
    local svg=$1
    shift
    for size in "$@"; do
        rsvg-convert -w "$size" -h "$size" "$svg" |
            convert - -strip -define png:exclude-chunks=date,time,tEXt,zTXt,iTXt \
                "PNG32:$work/$size.png"
    done
}

# pack <out.ico> <size>...: the PNGs of pngs as one PNG-compressed icon entry per size (ImageMagick
# 6 stores sizes under 256 px as BMPs).
pack() {
    python3 - "$work" "$@" <<'PY'
import struct, sys
work, out, sizes = sys.argv[1], sys.argv[2], [int(s) for s in sys.argv[3:]]
images = [open(f"{work}/{s}.png", "rb").read() for s in sizes]
offset = 6 + 16 * len(images)
data = struct.pack("<HHH", 0, 1, len(images))
for size, png in zip(sizes, images):
    data += struct.pack("<BBBBHHII", size % 256, size % 256, 0, 0, 1, 32, len(png), offset)
    offset += len(png)
open(out, "wb").write(data + b"".join(images))
PY
}

app=(16 20 24 32 40 48 64 96 128 256)
app_pngs assets/icons/app/qinternals.svg "${app[@]}"
(cd "$work" && convert "${app[@]/%/.png}" ICO:-) > assets/icons/app/qinternals.ico
# About's light-theme variant, 48 logical px at 100% to 300%.
about=(48 60 72 96 120 144)
app_pngs assets/icons/app/qinternals-light.svg "${about[@]}"
pack assets/icons/app/qinternals-light.ico "${about[@]}"

ui=assets/icons/ui
mkdir -p "$ui/rendered"
for svg in "$ui"/*.svg; do
    name=$(basename "$svg" .svg)
    for theme in light:#303030 dark:#e6e6e6; do
        sed "s/currentColor/${theme#*:}/g" "$svg" > "$work/inked.svg"
        pngs "$work/inked.svg" 16 20 24 28 32 40 48
        pack "$ui/rendered/$name-${theme%%:*}.ico" 16 20 24 28 32 40 48
    done
done

# <type> <light hue> <dark hue>: one hue per handle type, so color is never the only cue (each
# shape differs too).
handle=assets/icons/handle
hues="file #9a6700 #e3b341
directory #b35900 #f0883e
key #0969da #58a6ff
process #cf222e #ff7b72
thread #bf3989 #f778ba
event #1a7f37 #3fb950
mutant #8250df #bc8cff
section #0a7a7a #2fc4c4
token #5f7a00 #a5c400
alpc-port #00739e #40c4f0
other #6e7781 #a0a8b0"
python3 - "$hues" <<'PY'
import sys
def luminance(hex_color):
    def channel(c):
        c = int(c, 16) / 255
        return c / 12.92 if c <= 0.04045 else ((c + 0.055) / 1.055) ** 2.4
    r, g, b = (channel(hex_color[i:i + 2]) for i in (1, 3, 5))
    return 0.2126 * r + 0.7152 * g + 0.0722 * b
def contrast(a, b):
    high, low = sorted((luminance(a), luminance(b)), reverse=True)
    return (high + 0.05) / (low + 0.05)
for line in sys.argv[1].splitlines():
    name, light, dark = line.split()
    for hue, background in ((light, "#ffffff"), (dark, "#2b2b2b")):
        if contrast(hue, background) < 3:
            sys.exit(f"{name}: {hue} on {background} is under 3:1")
PY
mkdir -p "$handle/rendered"
while read -r name light dark; do
    for theme in "light:$light" "dark:$dark"; do
        sed "s/currentColor/${theme#*:}/g" "$handle/$name.svg" > "$work/inked.svg"
        pngs "$work/inked.svg" 16 20 24 28 32 40 48
        pack "$handle/rendered/$name-${theme%%:*}.ico" 16 20 24 28 32 40 48
    done
done <<< "$hues"
