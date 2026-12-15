#include "core/foundation.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace huxerui::codeeditor {

bool TextPosition::operator<(const TextPosition& other) const {
  if (line != other.line) return line < other.line;
  return column < other.column;
}

bool TextPosition::operator<=(const TextPosition& other) const {
  return !(other < *this);
}

bool TextPosition::operator==(const TextPosition& other) const {
  return line == other.line && column == other.column;
}

bool TextPosition::operator!=(const TextPosition& other) const {
  return !(*this == other);
}

TextPosition TextPosition::withLineDelta(std::int64_t delta) const {
  TextPosition result = *this;
  if (delta >= 0) {
    result.line += static_cast<std::size_t>(delta);
    return result;
  }
  const std::size_t amount = static_cast<std::size_t>(-delta);
  result.line = result.line > amount ? result.line - amount : 0;
  return result;
}

std::string TextPosition::dump() const {
  return "TextPosition {line = " + std::to_string(line) + ", column = " + std::to_string(column) + "}";
}

bool TextRange::operator==(const TextRange& other) const {
  return start == other.start && end == other.end;
}

bool TextRange::contains(const TextPosition& pos) const {
  return !(pos < start) && (pos < end || pos == end);
}

bool TextRange::isCollapsed() const {
  return start == end;
}

bool TextRange::overlaps(const TextRange& other) const {
  const TextRange lhs = normalized();
  const TextRange rhs = other.normalized();

  if (lhs.isCollapsed() && rhs.isCollapsed()) {
    return lhs.start == rhs.start;
  }
  if (lhs.isCollapsed()) {
    return rhs.start <= lhs.start && lhs.start < rhs.end;
  }
  if (rhs.isCollapsed()) {
    return lhs.start <= rhs.start && rhs.start < lhs.end;
  }
  return lhs.start < rhs.end && rhs.start < lhs.end;
}

bool TextRange::conflictsForBatchEdit(const TextRange& other) const {
  const TextRange lhs = normalized();
  const TextRange rhs = other.normalized();

  if (lhs.isCollapsed() && rhs.isCollapsed()) {
    return lhs.start == rhs.start;
  }
  if (lhs.isCollapsed()) {
    return rhs.start < lhs.start && lhs.start < rhs.end;
  }
  if (rhs.isCollapsed()) {
    return lhs.start < rhs.start && rhs.start < lhs.end;
  }
  return lhs.start < rhs.end && rhs.start < lhs.end;
}

TextRange TextRange::normalized() const {
  TextRange range = *this;
  if (range.end < range.start) {
    std::swap(range.start, range.end);
  }
  return range;
}

TextPosition TextRange::transformPositionAfterEdit(TextPosition position, const TextPosition& new_end) const {
  const TextRange old_range = normalized();
  if (position < old_range.start) {
    return position;
  }
  if (position <= old_range.end) {
    return new_end;
  }

  const std::int64_t line_delta = static_cast<std::int64_t>(new_end.line) - static_cast<std::int64_t>(old_range.end.line);
  TextPosition result = position.withLineDelta(line_delta);
  if (position.line == old_range.end.line) {
    if (new_end.line == old_range.end.line) {
      const std::int64_t column_delta =
          static_cast<std::int64_t>(new_end.column) - static_cast<std::int64_t>(old_range.end.column);
      if (column_delta >= 0) {
        result.column = position.column + static_cast<std::size_t>(column_delta);
      } else {
        const std::size_t amount = static_cast<std::size_t>(-column_delta);
        result.column = position.column > amount ? position.column - amount : 0;
      }
    } else {
      result.column = new_end.column + (position.column - old_range.end.column);
    }
  }
  return result;
}

std::string TextRange::dump() const {
  return "TextRange {start = " + start.dump() + ", end = " + end.dump() + "}";
}

bool IntRange::isEmpty() const {
  return end < start;
}

bool IntRange::contains(std::int32_t value) const {
  return !isEmpty() && value >= start && value <= end;
}

std::int32_t IntRange::length() const {
  return isEmpty() ? 0 : (end - start + 1);
}

std::string IntRange::dump() const {
  return "IntRange {start = " + std::to_string(start) + ", end = " + std::to_string(end) + "}";
}

float PointF::distance(const PointF& other) const {
  return std::hypot(other.x - x, other.y - y);
}

U8String PointF::dump() const {
  return "PointF {x = " + std::to_string(x) + ", y = " + std::to_string(y) + "}";
}

}  // namespace huxerui::codeeditor
