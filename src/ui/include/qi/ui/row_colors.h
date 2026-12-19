#pragma once

#include <windows.h>

#include "qi/snapshot/arranged_rows.h"
#include "qi/snapshot/column_layout.h"
#include "qi/snapshot/highlight.h"
#include "qi/ui/theme.h"

namespace qi::ui {

[[nodiscard]] COLORREF ToColorRef(snapshot::Rgb color) noexcept;
[[nodiscard]] snapshot::Rgb ToRgb(COLORREF color) noexcept;

// What one cell of the process list is drawn in.
struct CellColors {
  COLORREF text = 0;
  COLORREF fill = 0;

  friend bool operator==(const CellColors&, const CellColors&) = default;
};

// The colors of `row`'s cells: its category's fill, else the list's. The text is the palette's, or
// black or white where that has a contrast under snapshot::kTextContrast on the fill; an ancestor
// of the filter's matches takes the palette's dim color, moved as far as that contrast needs
// (snapshot::DimmedText).
[[nodiscard]] CellColors RowColors(const snapshot::ArrangedRow& row, const Palette& palette,
                                   const snapshot::HighlightPalette& highlights);
// `row`'s colors in `column`: heatmap shading, from the list's color to the palette's `heat` by the
// square root of the fraction, so a share of a few percent shows, replaces the row's fill where the
// fraction is above 0.
[[nodiscard]] CellColors ShadedColors(const snapshot::ArrangedRow& row,
                                      snapshot::ProcessColumn column, const Palette& palette,
                                      const CellColors& row_colors);

// A cell filled with `fill`: the palette's text, or black or white where that has a contrast under
// snapshot::kTextContrast on it, as RowColors gives it.
[[nodiscard]] CellColors ColorsOver(COLORREF fill, const Palette& palette) noexcept;

// Fills `rect` with `color`. Makes no GDI object.
void FillSolid(HDC dc, const RECT& rect, COLORREF color) noexcept;

}  // namespace qi::ui
