#include "qi/ui/row_colors.h"

#include <windows.h>

#include <cmath>

namespace qi::ui {
namespace {

using snapshot::ProcessColumn;
using snapshot::Rgb;

constexpr unsigned kRedShift = 16;
constexpr unsigned kGreenShift = 8;
constexpr Rgb kChannel = 0xFF;

// The text color of `cell` over its fill: its own, or black or white where that one has too little
// contrast.
[[nodiscard]] COLORREF Readable(const CellColors& cell) noexcept {
  constexpr COLORREF kBlack = RGB(0, 0, 0);
  constexpr COLORREF kWhite = RGB(0xFF, 0xFF, 0xFF);
  const auto contrast = [fill = ToRgb(cell.fill)](COLORREF text) {
    return snapshot::Contrast(ToRgb(text), fill);
  };
  if (contrast(cell.text) >= snapshot::kTextContrast) {
    return cell.text;
  }
  return contrast(kBlack) >= contrast(kWhite) ? kBlack : kWhite;
}

// The text color of a dimmed row over `fill`.
[[nodiscard]] COLORREF Dimmed(const Palette& palette, COLORREF fill) noexcept {
  return ToColorRef(snapshot::DimmedText({.text = ToRgb(palette.dim), .fill = ToRgb(fill)}));
}

[[nodiscard]] float FractionOf(const snapshot::HeatFractions& heat, ProcessColumn column) {
  switch (column) {
    case ProcessColumn::kCpu:
      return heat.cpu;
    case ProcessColumn::kPrivateBytes:
      return heat.private_bytes;
    case ProcessColumn::kWorkingSet:
      return heat.working_set;
    case ProcessColumn::kIo:
      return heat.io;
    case ProcessColumn::kMemoryPercent:
      return heat.memory_percent;
    case ProcessColumn::kNetwork:
      return heat.network;
    case ProcessColumn::kDisk:
      return heat.disk;
    default:
      return 0;
  }
}

// The list's color moved `share` of the way to the palette's `heat`.
[[nodiscard]] COLORREF HeatColor(const Palette& palette, double share) {
  const COLORREF from = palette.field;
  const COLORREF to = palette.heat;
  const auto channel = [share](BYTE a, BYTE b) {
    return static_cast<BYTE>(std::lround(a + ((static_cast<double>(b) - a) * share)));
  };
  return RGB(channel(GetRValue(from), GetRValue(to)), channel(GetGValue(from), GetGValue(to)),
             channel(GetBValue(from), GetBValue(to)));
}

}  // namespace

COLORREF ToColorRef(Rgb color) noexcept {
  return RGB((color >> kRedShift) & kChannel, (color >> kGreenShift) & kChannel, color & kChannel);
}

Rgb ToRgb(COLORREF color) noexcept {
  return (Rgb{GetRValue(color)} << kRedShift) | (Rgb{GetGValue(color)} << kGreenShift) |
         Rgb{GetBValue(color)};
}

CellColors ColorsOver(COLORREF fill, const Palette& palette) noexcept {
  return {.text = Readable({.text = palette.text, .fill = fill}), .fill = fill};
}

void FillSolid(HDC dc, const RECT& rect, COLORREF color) noexcept {
  const COLORREF before = SetDCBrushColor(dc, color);
  static_cast<void>(FillRect(dc, &rect, static_cast<HBRUSH>(GetStockObject(DC_BRUSH))));
  static_cast<void>(SetDCBrushColor(dc, before));
}

CellColors RowColors(const snapshot::ArrangedRow& row, const Palette& palette,
                     const snapshot::HighlightPalette& highlights) {
  const COLORREF fill = row.highlight == snapshot::HighlightCategory::kNone
                            ? palette.field
                            : ToColorRef(highlights.color(row.highlight, palette.dark));
  return {
      .text = row.dimmed ? Dimmed(palette, fill) : Readable({.text = palette.text, .fill = fill}),
      .fill = fill};
}

CellColors ShadedColors(const snapshot::ArrangedRow& row, ProcessColumn column,
                        const Palette& palette, const CellColors& row_colors) {
  const float fraction = FractionOf(row.heat, column);
  if (fraction <= 0) {
    return row_colors;
  }
  const COLORREF fill = HeatColor(palette, std::sqrt(fraction));
  return {
      .text = row.dimmed ? Dimmed(palette, fill) : Readable({.text = palette.text, .fill = fill}),
      .fill = fill};
}

}  // namespace qi::ui
