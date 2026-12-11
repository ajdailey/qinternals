// Planted: a switch over an enum without a default misses an enumerator. /we4062 makes the
// warning an error.

namespace qi::planted {

enum class Shape : unsigned char { kCircle, kSquare, kTriangle };

int Corners(Shape shape) {
  switch (shape) {
    case Shape::kCircle:
      return 0;
    case Shape::kSquare:
      return 4;
  }
  return -1;
}

}  // namespace qi::planted
