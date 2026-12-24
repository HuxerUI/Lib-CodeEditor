#pragma once

#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "core/foundation.h"
#include "core/macro.h"

namespace huxerui::codeeditor {

class TimeUtil {
 public:
  TimeUtil() = delete;
  TimeUtil(const TimeUtil&) = delete;
  TimeUtil& operator=(const TimeUtil&) = delete;

  static int64_t milliTime();
  static int64_t microTime();
  static int64_t nanoTime();
};

class StrUtil {
 public:
  static U8String formatString(const char* format, ...);
  static U8String vFormatString(const char* format, va_list args);

  static size_t utf16Length(const U8String& utf8_str);
  static size_t utf16Length(const char* utf8_data, size_t utf8_length, bool* valid_utf8 = nullptr);

  static void convertUTF8ToUTF16(const U8String& utf8_str, U16String& result);
  static void convertUTF8ToUTF16(std::string_view utf8_str, U16String& result);
  static void convertUTF8ToUTF16(const U8String& utf8_str, U16Char** result);

  static void convertUTF16ToUTF8(const U16String& utf16_str, U8String& result, bool replace_nul = false);
  static void convertUTF16ToUTF8(const U16Char* data, size_t length, U8String& result, bool replace_nul = false);
  static U8String toUTF8(const U16String& utf16_str);
  static U8String toUTF8(const U16Char* data, size_t length);

  static U16Char* allocU16Chars(const U16String& utf16_str);

  /// Lightweight UTF-8 decoding/encoding helpers (zero external dependency).
  static bool isValidUTF8(std::string_view text, bool allow_nul = true);
  static bool sanitizeUTF8InPlace(U8String& text, bool replace_nul = false);
  static U8String sanitizeUTF8(std::string_view text, bool replace_nul = false);
  static uint32_t utf8Next(const char*& it, const char* end);
  static uint32_t utf8Next(U8String::const_iterator& it, U8String::const_iterator end);
  static uint32_t utf8PeekNext(U8String::const_iterator it, U8String::const_iterator end);
  static void utf8Append(uint32_t code_point, U8String& out);
};

class UnicodeUtil {
 public:
  static bool isLeadSurrogate(U16Char ch);
  static bool isTrailSurrogate(U16Char ch);
  static bool isCodePointBoundary(const U16String& text, size_t column);
  static size_t clampColumnToCodePointBoundary(const U16String& text, size_t column);
  static size_t clampColumnToCodePointBoundaryLeft(const U16String& text, size_t column);
  static size_t clampColumnToCodePointBoundaryRight(const U16String& text, size_t column);
  static size_t prevCodePointColumn(const U16String& text, size_t column);
  static size_t nextCodePointColumn(const U16String& text, size_t column);
  static size_t clampColumnToGraphemeBoundaryLeft(const U16String& text, size_t column);
  static size_t clampColumnToGraphemeBoundaryRight(const U16String& text, size_t column);
  static size_t prevGraphemeBoundaryColumn(const U16String& text, size_t column);
  static size_t nextGraphemeBoundaryColumn(const U16String& text, size_t column);
  static bool hasComplexGrapheme(const U16String& text);
  static TextRange clampRangeToCodePointBoundary(const U16String& text, const TextRange& range);
};

}  // namespace huxerui::codeeditor
