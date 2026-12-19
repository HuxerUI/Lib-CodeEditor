#pragma once

#include "core/editor_core.h"
#include "core/utility.h"

#include <stdexcept>
#include <string>
#include <string_view>

namespace codeeditor_test {

namespace ce = huxerui::codeeditor;

class FixedWidthMeasurer final : public ce::CoreTextMeasurer {
 public:
  float measureWidth(std::string_view utf8_text, int32_t) override {
    last_measured_utf8 = std::string(utf8_text);
    ++measure_calls;
    return static_cast<float>(ce::StrUtil::utf16Length(utf8_text.data(), utf8_text.size())) * 8.0F;
  }

  float measureInlayHintWidth(std::string_view utf8_text) override {
    last_inlay_utf8 = std::string(utf8_text);
    return static_cast<float>(ce::StrUtil::utf16Length(utf8_text.data(), utf8_text.size())) * 7.0F;
  }

  float measureIconWidth(std::string_view icon_id) override {
    last_icon_id = std::string(icon_id);
    return 16.0F;
  }

  ce::CoreFontMetrics getFontMetrics() override { return {-12.0F, 4.0F}; }

  std::string last_measured_utf8;
  std::string last_inlay_utf8;
  std::string last_icon_id;
  std::size_t measure_calls = 0;
};

// Scan the flat UTF-8 reference independently of the PieceTree's line and column indices.
inline std::size_t ReferenceByteOffset(std::string_view text, ce::TextPosition position) {
  std::size_t offset = 0;
  for (std::size_t line = 0; line < position.line; ++line) {
    const auto end = text.find_first_of("\r\n", offset);
    if (end == std::string_view::npos) throw std::out_of_range("Missing reference line");
    offset = end + (text.substr(end, 2) == "\r\n" ? 2 : 1);
  }
  for (std::size_t column = 0; column < position.column;) {
    const auto ch = static_cast<unsigned char>(text.at(offset));
    if (ch == '\r' || ch == '\n') throw std::out_of_range("Missing reference column");
    column += ch >= 0xF0 ? 2 : 1;
    if (column > position.column) throw std::out_of_range("Split reference surrogate pair");
    offset += ch < 0x80 ? 1 : ch < 0xE0 ? 2 : ch < 0xF0 ? 3 : 4;
  }
  return offset;
}

}  // namespace codeeditor_test
