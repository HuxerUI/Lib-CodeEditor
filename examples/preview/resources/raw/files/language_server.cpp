// Select clangd in the status bar to configure the language server.
// This example runs entirely in the editor. No project or headers are needed.

struct Point {
  double x;
  double y;

  /// Returns the squared distance from the origin without a square root.
  double squaredLength() const {
    return x * x + y * y;
  }
};

Point translate(Point point, double dx, double dy) {
  return {point.x + dx, point.y + dy};
}

Point translate(Point point, Point offset) {
  return translate(point, offset.x, offset.y);
}

int main() {
  // Rest the caret on origin to highlight its uses.
  Point origin{3, 4};
  // Look for inferred types and parameter names from clangd.
  auto target = translate(origin, 2, 1);
  // Press F8, type "squ", then use Ctrl+Space to complete squaredLength.
  auto distance = target.squaredLenght();
  // Press F8 again and use Ctrl+. to insert the missing semicolon.
  return distance > 25 ? 0 : 1
}
