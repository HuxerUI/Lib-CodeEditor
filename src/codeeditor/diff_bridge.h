#pragma once

#include <cstddef>
#include <functional>
#include <optional>

#include <huxerui/codeeditor/controller.h>
#include "core/diff.h"
#include "core/layout.h"

namespace huxerui::codeeditor::detail {

/// Internal bridge allowing DiffEditor to drive mounted CodeEditor sessions
/// without exposing core types in public headers.
struct EditorDiffBridge {
  static bool SetDiffPresentation(const EditorController& controller, DiffPresentation presentation,
                                  bool allow_inline_revert = false);

  static bool ClearDiffPresentation(const EditorController& controller);

  static bool HasCollapsedRegion(const EditorController& controller, std::size_t region_id);

  static std::optional<LineVerticalRange> GetLineBandRange(
      const EditorController& controller, std::size_t start_line, std::size_t line_count,
      bool viewport_space = false);

  static bool SetScrollSilent(const EditorController& controller, double scroll_x, double scroll_y);

  static std::optional<TextEdit> BuildHunkEdit(
      const EditorController& controller, const DiffLineRange& target_range,
      const Vector<U8String>& replacement_lines);

  static bool SetCollapsedRegionClickHandler(
      const EditorController& controller, std::function<void(std::size_t)> handler);

  static bool SetGeometryChangeHandler(
      const EditorController& controller, std::function<void()> handler);

  static Vector<U8String> ExtractLines(const EditorController& controller);

  static HashMap<size_t, Vector<StyleSpan>> ExtractSyntaxSpans(const EditorController& controller);
};

}  // namespace huxerui::codeeditor::detail
