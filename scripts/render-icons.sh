#!/usr/bin/env bash
# Renders the committed icons: assets/icons/app/qinternals.ico (16 to 256 px) from qinternals.svg,
# qinternals-light.ico (48 to 144 px) for About under Light, and
# assets/icons/ui/rendered/<name>-<theme>.ico for each UI icon, one per theme ink (light
# #303030, dark #e6e6e6) at 16 to 48 px (100% to 300% of 16 px). Needs ImageMagick 6 (convert);
# the build reads the committed .ico files and needs neither.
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
pngs assets/icons/app/qinternals.svg "${app[@]}"
(cd "$work" && convert "${app[@]/%/.png}" ICO:-) > assets/icons/app/qinternals.ico
# About's light-theme variant, 48 logical px at 100% to 300%.
about=(48 60 72 96 120 144)
pngs assets/icons/app/qinternals-light.svg "${about[@]}"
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
