#include "core/utility.h"

#include <algorithm>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstring>

namespace huxerui::codeeditor {

namespace {

inline uint32_t decodeUtf8At(const unsigned char* data, size_t len, size_t& index, bool* valid_utf8 = nullptr) {
  const unsigned char b0 = data[index];
  if (b0 < 0x80u) {
    ++index;
    return b0;
  }
  if ((b0 & 0xE0u) == 0xC0u && index + 1 < len) {
    const unsigned char b1 = data[index + 1];
    if ((b1 & 0xC0u) == 0x80u) {
      const uint32_t cp = ((b0 & 0x1Fu) << 6) | (b1 & 0x3Fu);
      if (cp >= 0x80u) {
        index += 2;
        return cp;
      }
    }
  } else if ((b0 & 0xF0u) == 0xE0u && index + 2 < len) {
    const unsigned char b1 = data[index + 1];
    const unsigned char b2 = data[index + 2];
    if ((b1 & 0xC0u) == 0x80u && (b2 & 0xC0u) == 0x80u) {
      const uint32_t cp = ((b0 & 0x0Fu) << 12) | ((b1 & 0x3Fu) << 6) | (b2 & 0x3Fu);
      if (cp >= 0x800u && (cp < 0xD800u || cp > 0xDFFFu)) {
        index += 3;
        return cp;
      }
    }
  } else if ((b0 & 0xF8u) == 0xF0u && index + 3 < len) {
    const unsigned char b1 = data[index + 1];
    const unsigned char b2 = data[index + 2];
    const unsigned char b3 = data[index + 3];
    if ((b1 & 0xC0u) == 0x80u && (b2 & 0xC0u) == 0x80u && (b3 & 0xC0u) == 0x80u) {
      const uint32_t cp = ((b0 & 0x07u) << 18) | ((b1 & 0x3Fu) << 12) | ((b2 & 0x3Fu) << 6) | (b3 & 0x3Fu);
      if (cp >= 0x10000u && cp <= 0x10FFFFu) {
        index += 4;
        return cp;
      }
    }
  }
  if (valid_utf8) *valid_utf8 = false;
  ++index;
  return 0xFFFDu;
}

inline uint16_t mask16(U16Char ch) {
  return static_cast<uint16_t>(ch) & 0xFFFFu;
}

// Returns the byte offset of the first ill-formed UTF-8 byte (or NUL when !allow_nul), or text.size() if all valid.
size_t findFirstInvalidUtf8(std::string_view text, bool allow_nul) {
  const auto* bytes = reinterpret_cast<const unsigned char*>(text.data());
  const size_t len = text.size();
  size_t i = 0;
  while (i < len) {
    const unsigned char b = bytes[i];
    if (b < 0x80u) {
      if (b == 0u && !allow_nul) return i;
      ++i;
    } else {
      const size_t start = i;
      bool valid = true;
      decodeUtf8At(bytes, len, i, &valid);
      if (!valid) return start;
    }
  }
  return len;
}

U8String sanitizeUtf8FromOffset(std::string_view text, size_t first_invalid, bool replace_nul) {
  U8String out;
  out.reserve(text.size() + 16);
  out.append(text.data(), first_invalid);
  const auto* bytes = reinterpret_cast<const unsigned char*>(text.data());
  const size_t len = text.size();
  size_t i = first_invalid;
  while (i < len) {
    const unsigned char b = bytes[i];
    if (b < 0x80u) {
      if (b == 0u && replace_nul) {
        StrUtil::utf8Append(0xFFFDu, out);
      } else {
        out.push_back(static_cast<char>(b));
      }
      ++i;
    } else {
      // decodeUtf8At maps each ill-formed byte to U+FFFD (1 UTF-16 code unit), preserving
      // exact 1:1 UTF-16 offset alignment with PieceTree::utf16Length.
      const uint32_t cp = decodeUtf8At(bytes, len, i);
      StrUtil::utf8Append(cp, out);
    }
  }
  return out;
}

}  // namespace

#pragma region[Class: TimeUtil]
int64_t TimeUtil::milliTime() {
  const auto now = std::chrono::steady_clock::now();
  return std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count();
}

int64_t TimeUtil::microTime() {
  const auto now = std::chrono::steady_clock::now();
  return std::chrono::duration_cast<std::chrono::microseconds>(now.time_since_epoch()).count();
}

int64_t TimeUtil::nanoTime() {
  const auto now = std::chrono::steady_clock::now();
  return std::chrono::duration_cast<std::chrono::nanoseconds>(now.time_since_epoch()).count();
}
#pragma endregion

#pragma region[Class: StrUtil]
U8String StrUtil::formatString(const char* format, ...) {
  va_list args;
  va_start(args, format);
  U8String result = vFormatString(format, args);
  va_end(args);
  return result;
}

U8String StrUtil::vFormatString(const char* format, va_list args) {
  va_list args_copy;
  va_copy(args_copy, args);
  const int size = std::vsnprintf(nullptr, 0, format, args_copy);
  va_end(args_copy);

  if (size < 0) return "";
  U8String result(static_cast<size_t>(size) + 1, '\0');
  std::vsnprintf(result.data(), static_cast<size_t>(size) + 1, format, args);
  result.resize(static_cast<size_t>(size));
  return result;
}

size_t StrUtil::utf16Length(const U8String& utf8_str) {
  return utf16Length(utf8_str.data(), utf8_str.size());
}

size_t StrUtil::utf16Length(const char* utf8_data, size_t utf8_length, bool* valid_utf8) {
  if (valid_utf8) *valid_utf8 = true;
  if (!utf8_data || utf8_length == 0) return 0;
  const auto* bytes = reinterpret_cast<const unsigned char*>(utf8_data);
  size_t count = 0;
  size_t i = 0;
  while (i < utf8_length) {
    if (bytes[i] < 0x80u) {
      // Each ASCII byte is one UTF-16 unit. Slices can start at any byte alignment.
      if (utf8_length - i >= 8) {
        uint64_t word;
        std::memcpy(&word, bytes + i, sizeof(word));
        if ((word & 0x8080808080808080ULL) == 0) {
          i += 8;
          count += 8;
          continue;
        }
      }
      // Finish the ASCII run without probing overlapping words before a multibyte character.
      do {
        ++i;
        ++count;
      } while (i < utf8_length && bytes[i] < 0x80u);
    } else {
      const uint32_t cp = decodeUtf8At(bytes, utf8_length, i, valid_utf8);
      count += (cp > 0xFFFFu) ? 2 : 1;
    }
  }
  return count;
}

void StrUtil::convertUTF8ToUTF16(const U8String& utf8_str, U16String& result) {
  convertUTF8ToUTF16(std::string_view(utf8_str), result);
}

void StrUtil::convertUTF8ToUTF16(std::string_view utf8_str, U16String& result) {
  result.clear();
  if (utf8_str.empty()) return;
  result.reserve(utf8_str.size());
  const auto* bytes = reinterpret_cast<const unsigned char*>(utf8_str.data());
  const size_t len = utf8_str.size();
  size_t i = 0;
  while (i < len) {
    const unsigned char b = bytes[i];
    if (b < 0x80u) {
      result.push_back(static_cast<U16Char>(b));
      ++i;
    } else {
      const uint32_t cp = decodeUtf8At(bytes, len, i);
      if (cp <= 0xFFFFu) {
        result.push_back(static_cast<U16Char>(cp));
      } else {
        const uint32_t v = cp - 0x10000u;
        result.push_back(static_cast<U16Char>(0xD800u + (v >> 10)));
        result.push_back(static_cast<U16Char>(0xDC00u + (v & 0x3FFu)));
      }
    }
  }
}

void StrUtil::convertUTF8ToUTF16(const U8String& utf8_str, U16Char** result) {
  U16String converted;
  convertUTF8ToUTF16(utf8_str, converted);
  *result = allocU16Chars(converted);
}

void StrUtil::convertUTF16ToUTF8(const U16String& utf16_str, U8String& result, bool replace_nul) {
  convertUTF16ToUTF8(utf16_str.data(), utf16_str.size(), result, replace_nul);
}

void StrUtil::convertUTF16ToUTF8(const U16Char* data, size_t length, U8String& result, bool replace_nul) {
  result.clear();
  if (!data || length == 0) return;
  result.reserve(length);
  for (size_t i = 0; i < length; ++i) {
    uint32_t cp = mask16(data[i]);
    if (cp < 0x80u) {
      if (cp == 0u && replace_nul) {
        utf8Append(0xFFFDu, result);
      } else {
        result.push_back(static_cast<char>(cp));
      }
      continue;
    }
    if (cp >= 0xD800u && cp <= 0xDBFFu) {
      if (i + 1 < length) {
        const uint32_t low = mask16(data[i + 1]);
        if (low >= 0xDC00u && low <= 0xDFFFu) {
          cp = 0x10000u + ((cp - 0xD800u) << 10) + (low - 0xDC00u);
          ++i;
        } else {
          cp = 0xFFFDu;
        }
      } else {
        cp = 0xFFFDu;
      }
    } else if (cp >= 0xDC00u && cp <= 0xDFFFu) {
      cp = 0xFFFDu;
    }
    utf8Append(cp, result);
  }
}

U8String StrUtil::toUTF8(const U16String& utf16_str) {
  U8String out;
  convertUTF16ToUTF8(utf16_str.data(), utf16_str.size(), out);
  return out;
}

U8String StrUtil::toUTF8(const U16Char* data, size_t length) {
  U8String out;
  convertUTF16ToUTF8(data, length, out);
  return out;
}

U16Char* StrUtil::allocU16Chars(const U16String& utf16_str) {
  const size_t length = utf16_str.length();
  auto* result = new U16Char[length + 1];
  if (length > 0) {
    std::memcpy(result, utf16_str.data(), length * sizeof(U16Char));
  }
  result[length] = 0;
  return result;
}

bool StrUtil::isValidUTF8(std::string_view text, bool allow_nul) {
  return findFirstInvalidUtf8(text, allow_nul) == text.size();
}

bool StrUtil::sanitizeUTF8InPlace(U8String& text, bool replace_nul) {
  const size_t first = findFirstInvalidUtf8(text, !replace_nul);
  if (first == text.size()) {
    return false;
  }
  text = sanitizeUtf8FromOffset(text, first, replace_nul);
  return true;
}

U8String StrUtil::sanitizeUTF8(std::string_view text, bool replace_nul) {
  const size_t first = findFirstInvalidUtf8(text, !replace_nul);
  if (first == text.size()) {
    return U8String(text);
  }
  return sanitizeUtf8FromOffset(text, first, replace_nul);
}

uint32_t StrUtil::utf8Next(const char*& it, const char* end) {
  if (it == end) return 0;
  const auto remaining = static_cast<size_t>(end - it);
  const auto* ptr = reinterpret_cast<const unsigned char*>(it);
  size_t consumed = 0;
  const uint32_t cp = decodeUtf8At(ptr, remaining, consumed);
  it += consumed;
  return cp;
}

uint32_t StrUtil::utf8Next(U8String::const_iterator& it, U8String::const_iterator end) {
  if (it == end) return 0;
  const char* ptr = &(*it);
  const char* ptr_end = ptr + (end - it);
  const uint32_t cp = utf8Next(ptr, ptr_end);
  it += (ptr - &(*it));
  return cp;
}

uint32_t StrUtil::utf8PeekNext(U8String::const_iterator it, U8String::const_iterator end) {
  return utf8Next(it, end);
}

void StrUtil::utf8Append(uint32_t cp, U8String& out) {
  if (cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu)) {
    cp = 0xFFFDu;
  }
  if (cp < 0x80u) {
    out.push_back(static_cast<char>(cp));
  } else if (cp < 0x800u) {
    out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
    out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
  } else if (cp < 0x10000u) {
    out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
    out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
    out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
  } else {
    out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
    out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
    out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
    out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
  }
}
#pragma endregion

#pragma region[Class: UnicodeUtil]
struct CodePointSpan {
  uint32_t cp{0};
  size_t start{0};
  size_t end{0};
};

static uint32_t decodeCodePoint(const U16String& text, size_t start, size_t end) {
  if (start >= text.length() || end <= start) return 0;
  const uint32_t first = mask16(text[start]);
  if (end - start == 2 && start + 1 < text.length()) {
    const uint32_t second = mask16(text[start + 1]);
    if (UnicodeUtil::isLeadSurrogate(text[start]) && UnicodeUtil::isTrailSurrogate(text[start + 1])) {
      return ((first - 0xD800u) << 10) + (second - 0xDC00u) + 0x10000u;
    }
  }
  return first;
}

static bool readCodePointAt(const U16String& text, size_t column, CodePointSpan& out) {
  const size_t start = UnicodeUtil::clampColumnToCodePointBoundaryLeft(text, column);
  if (start >= text.length()) return false;
  const size_t end = UnicodeUtil::nextCodePointColumn(text, start);
  if (end <= start) return false;
  out.start = start;
  out.end = end;
  out.cp = decodeCodePoint(text, start, end);
  return true;
}

static bool isVariationSelector(uint32_t cp) {
  return (cp >= 0xFE00u && cp <= 0xFE0Fu) || (cp >= 0xE0100u && cp <= 0xE01EFu);
}

static bool isCombiningMark(uint32_t cp) {
  return (cp >= 0x0300u && cp <= 0x036Fu) || (cp >= 0x1AB0u && cp <= 0x1AFFu) || (cp >= 0x1DC0u && cp <= 0x1DFFu) ||
         (cp >= 0x20D0u && cp <= 0x20FFu) || (cp >= 0xFE20u && cp <= 0xFE2Fu);
}

static bool isEmojiModifier(uint32_t cp) {
  return cp >= 0x1F3FBu && cp <= 0x1F3FFu;
}

static bool isRegionalIndicator(uint32_t cp) {
  return cp >= 0x1F1E6u && cp <= 0x1F1FFu;
}

static bool isZeroWidthJoiner(uint32_t cp) {
  return cp == 0x200Du;
}

static bool isGraphemeExtendLike(uint32_t cp) {
  return isCombiningMark(cp) || isVariationSelector(cp) || isEmojiModifier(cp);
}

static size_t consumeTrailingGraphemeExtend(const U16String& text, size_t column) {
  size_t cursor = column;
  CodePointSpan span;
  while (readCodePointAt(text, cursor, span) && isGraphemeExtendLike(span.cp)) {
    cursor = span.end;
  }
  return cursor;
}

bool UnicodeUtil::isLeadSurrogate(U16Char ch) {
  const uint16_t unit = mask16(ch);
  return unit >= 0xD800u && unit <= 0xDBFFu;
}

bool UnicodeUtil::isTrailSurrogate(U16Char ch) {
  const uint16_t unit = mask16(ch);
  return unit >= 0xDC00u && unit <= 0xDFFFu;
}

bool UnicodeUtil::isCodePointBoundary(const U16String& text, size_t column) {
  if (column > text.length()) return false;
  if (column == 0 || column == text.length()) return true;
  return !(isTrailSurrogate(text[column]) && isLeadSurrogate(text[column - 1]));
}

size_t UnicodeUtil::clampColumnToCodePointBoundary(const U16String& text, size_t column) {
  return clampColumnToCodePointBoundaryLeft(text, column);
}

size_t UnicodeUtil::clampColumnToCodePointBoundaryLeft(const U16String& text, size_t column) {
  column = std::min(column, text.length());
  if (column > 0 && column < text.length() && isTrailSurrogate(text[column]) && isLeadSurrogate(text[column - 1])) {
    return column - 1;
  }
  return column;
}

size_t UnicodeUtil::clampColumnToCodePointBoundaryRight(const U16String& text, size_t column) {
  column = std::min(column, text.length());
  if (column > 0 && column < text.length() && isTrailSurrogate(text[column]) && isLeadSurrogate(text[column - 1])) {
    return column + 1;
  }
  return column;
}

size_t UnicodeUtil::prevCodePointColumn(const U16String& text, size_t column) {
  const size_t safe_column = clampColumnToCodePointBoundaryLeft(text, column);
  if (safe_column == 0) return 0;
  if (safe_column >= 2 && isTrailSurrogate(text[safe_column - 1]) && isLeadSurrogate(text[safe_column - 2])) {
    return safe_column - 2;
  }
  return safe_column - 1;
}

size_t UnicodeUtil::nextCodePointColumn(const U16String& text, size_t column) {
  const size_t safe_column = clampColumnToCodePointBoundaryRight(text, column);
  if (safe_column >= text.length()) return text.length();
  if (safe_column + 1 < text.length() && isLeadSurrogate(text[safe_column]) &&
      isTrailSurrogate(text[safe_column + 1])) {
    return safe_column + 2;
  }
  return safe_column + 1;
}

size_t UnicodeUtil::nextGraphemeBoundaryColumn(const U16String& text, size_t column) {
  size_t cursor = clampColumnToCodePointBoundaryRight(text, column);
  if (cursor >= text.length()) return text.length();

  CodePointSpan current;
  if (!readCodePointAt(text, cursor, current)) return text.length();

  cursor = current.end;

  if (isRegionalIndicator(current.cp)) {
    CodePointSpan next;
    if (readCodePointAt(text, cursor, next) && isRegionalIndicator(next.cp)) {
      return next.end;
    }
    return cursor;
  }

  cursor = consumeTrailingGraphemeExtend(text, cursor);

  while (true) {
    CodePointSpan zwj;
    if (!readCodePointAt(text, cursor, zwj) || !isZeroWidthJoiner(zwj.cp)) {
      break;
    }
    CodePointSpan next;
    if (!readCodePointAt(text, zwj.end, next)) {
      break;
    }
    cursor = next.end;
    cursor = consumeTrailingGraphemeExtend(text, cursor);
  }

  return cursor;
}

// Walk backward from `column` to the nearest guaranteed grapheme cluster boundary so backward
// and clamping lookups run in O(1) instead of rescanning from column 0. A code-point boundary `pos`
// cannot be crossed by any earlier cluster when `prev_cp` is neither Regional Indicator nor ZWJ
// and `curr_cp` (if present) is neither extend-like (combining/VS/modifier) nor ZWJ.
static size_t findGraphemeSyncStart(const U16String& text, size_t column) {
  size_t pos = UnicodeUtil::clampColumnToCodePointBoundaryLeft(text, column);
  while (pos > 0) {
    const size_t prev_start = UnicodeUtil::prevCodePointColumn(text, pos);
    const uint32_t prev_cp = decodeCodePoint(text, prev_start, pos);
    bool curr_breaks_prev = true;
    if (pos < text.length()) {
      CodePointSpan curr;
      if (readCodePointAt(text, pos, curr)) {
        if (isGraphemeExtendLike(curr.cp) || isZeroWidthJoiner(curr.cp)) {
          curr_breaks_prev = false;
        }
      }
    }
    if (curr_breaks_prev && !isRegionalIndicator(prev_cp) && !isZeroWidthJoiner(prev_cp)) {
      return pos;
    }
    pos = prev_start;
  }
  return 0;
}

size_t UnicodeUtil::clampColumnToGraphemeBoundaryLeft(const U16String& text, size_t column) {
  const size_t target = std::min(text.length(), column);
  if (target == 0) return 0;
  size_t current = findGraphemeSyncStart(text, target);
  size_t previous = current;
  while (current < target) {
    previous = current;
    current = nextGraphemeBoundaryColumn(text, current);
    if (current <= previous) break;
  }
  return (current == target) ? current : previous;
}

size_t UnicodeUtil::clampColumnToGraphemeBoundaryRight(const U16String& text, size_t column) {
  const size_t target = std::min(text.length(), column);
  if (target == 0) return 0;
  size_t current = findGraphemeSyncStart(text, target);
  while (current < target) {
    const size_t next = nextGraphemeBoundaryColumn(text, current);
    if (next <= current) break;
    current = next;
  }
  return current;
}

size_t UnicodeUtil::prevGraphemeBoundaryColumn(const U16String& text, size_t column) {
  const size_t target = clampColumnToCodePointBoundaryLeft(text, column);
  if (target == 0) return 0;
  const size_t prev_cp_start = prevCodePointColumn(text, target);
  size_t current = findGraphemeSyncStart(text, prev_cp_start);
  size_t previous = current;
  while (current < target) {
    previous = current;
    current = nextGraphemeBoundaryColumn(text, current);
    if (current <= previous) break;
  }
  return previous;
}

bool UnicodeUtil::hasComplexGrapheme(const U16String& text) {
  CodePointSpan span;
  size_t cursor = 0;
  while (readCodePointAt(text, cursor, span)) {
    if (span.end - span.start > 1 || isCombiningMark(span.cp) || isVariationSelector(span.cp) ||
        isEmojiModifier(span.cp) || isRegionalIndicator(span.cp) || isZeroWidthJoiner(span.cp)) {
      return true;
    }
    cursor = span.end;
  }
  return false;
}

TextRange UnicodeUtil::clampRangeToCodePointBoundary(const U16String& text, const TextRange& range) {
  TextRange safe_range = range;
  safe_range.start.column = clampColumnToCodePointBoundaryLeft(text, safe_range.start.column);
  safe_range.end.column = clampColumnToCodePointBoundaryRight(text, safe_range.end.column);
  return safe_range;
}
#pragma endregion

}  // namespace huxerui::codeeditor
