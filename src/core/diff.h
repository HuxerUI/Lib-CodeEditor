#pragma once

#include "core/document.h"
#include "core/macro.h"

namespace huxerui::codeeditor {

struct InlineDiffState {
  HashSet<size_t> added_lines;
  HashMap<size_t, Vector<U8String>> removed_before_line;

  bool empty() const { return added_lines.empty() && removed_before_line.empty(); }
  void clear() {
    added_lines.clear();
    removed_before_line.clear();
  }
};

/// Computes line-level inline diff between original UTF-8 text and current document.
InlineDiffState computeInlineDiff(const U8String& original_text, DocumentStorage& document);

}  // namespace huxerui::codeeditor
