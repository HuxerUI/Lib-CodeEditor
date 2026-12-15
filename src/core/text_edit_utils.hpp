#ifndef HUXERUI_CODEEDITOR_CORE_TEXT_EDIT_UTILS_HPP
#define HUXERUI_CODEEDITOR_CORE_TEXT_EDIT_UTILS_HPP

#include "core/foundation.h"

namespace huxerui::codeeditor::TextEditUtils {

  enum class PositionBias {
    BEFORE,
    AFTER,
  };

  TextPosition positionAfterText(const TextPosition& start, const U8String& text);

  TextPosition transformPosition(const TextRange& old_range, const TextPosition& new_end,
                                 const TextPosition& position, PositionBias bias);

}

#endif // HUXERUI_CODEEDITOR_CORE_TEXT_EDIT_UTILS_HPP
