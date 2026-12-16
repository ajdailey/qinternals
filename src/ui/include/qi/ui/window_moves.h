#pragma once

#include <windows.h>

#include <vector>

namespace qi::ui {

// New places for child windows of one parent, set in one step (DeferWindowPos), so the parent's
// visible region is worked out once. The z-order and the activation stay.
class WindowMoves {
 public:
  // `child` goes to `place`, in its parent's client coordinates.
  void Add(HWND child, const RECT& place) { moves_.push_back({.child = child, .place = place}); }
  // Moves the windows added, leaving out one that is null or gone. When Windows cannot move them in
  // one step, moves each by itself.
  void Apply() const;

 private:
  struct Move {
    HWND child = nullptr;
    RECT place{};
  };
  [[nodiscard]] bool ApplyTogether() const;

  std::vector<Move> moves_;
};

}  // namespace qi::ui
