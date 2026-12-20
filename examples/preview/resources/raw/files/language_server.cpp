// Select clangd in the status bar to configure the language server.
// This example runs entirely in the editor. No project or headers are needed.

struct Point {
  double x;
  double y;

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
  Point origin{3, 4};
  auto target = translate(origin, 2, 1);
  // Press F8 to inspect this typo, then change it to squaredLength.
  auto distance = target.squaredLenght();
  return distance > 25 ? 0 : 1;
}
