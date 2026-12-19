#pragma once

#include <huxerui/codeeditor/diff.h>
#include "core/document.h"
#include "core/macro.h"

namespace huxerui::codeeditor {

enum class DiffLineStatus : uint8_t {
  UNCHANGED = 0,
  ADDED = 1,
  REMOVED = 2,
  MODIFIED = 3,
};

struct DiffRemovedLineEntry {
  size_t original_line{0};
  size_t hunk_index{0};
  U8String text;
  Vector<DiffInlineSpan> inline_spans;
  Vector<StyleSpan> syntax_spans;
};

struct DiffWordSpan {
  size_t column{0};
  size_t length{0};
  DiffLineStatus status{DiffLineStatus::MODIFIED};
};

struct DiffCollapsedBanner {
  size_t region_id{0};
  size_t start_line{0};
  size_t end_line{0};
  size_t hidden_line_count{0};
};

struct DiffOverviewEntry {
  size_t start_line{0};
  size_t line_count{1};
  DiffChangeType type{DiffChangeType::Modify};
};

/// Internal per-editor diff presentation state consumed by TextLayout and RenderComposer.
/// Powers both Unified/Inline diff (single pane) and Side-by-Side panes (left/right).
struct DiffPresentation {
  bool active{false};
  bool unified_mode{false};
  bool show_dual_line_numbers{false};
  bool show_gutter_markers{false};
  bool show_overview_markers{true};
  std::optional<size_t> active_hunk_index;

  /// Logical line index -> status (ADDED, REMOVED, MODIFIED). Unchanged lines omitted.
  HashMap<size_t, DiffLineStatus> line_status;
  /// Logical line index -> owning hunk index.
  HashMap<size_t, size_t> line_hunk_index;
  /// Logical line index -> 1-based secondary (original) line number in unified mode, or -1.
  HashMap<size_t, int32_t> secondary_line_numbers;
  /// Logical line index -> intra-line word/character spans on real document lines.
  HashMap<size_t, Vector<DiffWordSpan>> inline_word_spans;

  /// Unified mode: removed baseline lines displayed directly above logical line `key`.
  HashMap<size_t, Vector<DiffRemovedLineEntry>> removed_before_line;
  /// Unified mode: removed baseline lines displayed after the last logical line of the document.
  Vector<DiffRemovedLineEntry> removed_after_last_line;

  /// Side-by-side AlignedSpacers mode: virtual blank spacer row counts before/after logical lines.
  HashMap<size_t, size_t> spacers_before_line;
  size_t spacers_after_last_line{0};

  /// Collapsed unchanged regions: anchor start_line -> banner metadata, plus hidden line lookup.
  HashMap<size_t, DiffCollapsedBanner> collapsed_at_line;
  Vector<DiffCollapsedBanner> collapsed_banners;

  /// Overview markers for the vertical scrollbar track.
  Vector<DiffOverviewEntry> overview_entries;

  /// Cached structured diff result and baseline lines (used for unified revert / copy).
  DiffResult diff_result;
  Vector<U8String> original_lines;

  bool empty() const { return !active; }

  bool hasCollapsedRegion(size_t region_id) const {
    for (const auto& banner : collapsed_banners) {
      if (banner.region_id == region_id) return true;
    }
    return false;
  }

  bool isLineCollapsedHidden(size_t line) const {
    for (const auto& banner : collapsed_banners) {
      if (line > banner.start_line && line <= banner.end_line) {
        return true;
      }
    }
    return false;
  }

  void clear() {
    active = false;
    unified_mode = false;
    show_dual_line_numbers = false;
    show_gutter_markers = false;
    show_overview_markers = true;
    active_hunk_index.reset();
    line_status.clear();
    line_hunk_index.clear();
    secondary_line_numbers.clear();
    inline_word_spans.clear();
    removed_before_line.clear();
    removed_after_last_line.clear();
    spacers_before_line.clear();
    spacers_after_last_line = 0;
    collapsed_at_line.clear();
    collapsed_banners.clear();
    overview_entries.clear();
    diff_result = {};
    original_lines.clear();
  }
};

/// Splits UTF-8 text into lines matching CoreDocument::getLineCount() semantics.
Vector<U8String> splitDiffLinesUtf8(std::string_view text);

/// Extracts UTF-8 lines from a CoreDocument instance.
Vector<U8String> extractDocumentLinesUtf8(CoreDocument& document);

/// Computes DiffResult between a UTF-8 baseline string and a CoreDocument instance.
DiffResult computeDocumentDiff(std::string_view original_text, CoreDocument& document,
                               const DiffCompareOptions& options = {});

/// Builds a unified/inline DiffPresentation for the modified document.
DiffPresentation buildUnifiedDiffPresentation(
    const DiffResult& diff,
    const Vector<U8String>& original_lines,
    size_t modified_line_count,
    const InlineDiffOptions& options,
    const HashSet<size_t>& expanded_region_ids = {},
    const HashMap<size_t, Vector<StyleSpan>>& original_syntax_spans = {});

/// Builds a side-by-side pane presentation for either the Original (left) or Modified (right) pane.
DiffPresentation buildSideBySidePanePresentation(
    const DiffResult& diff,
    bool is_original_side,
    bool show_inline_changes,
    bool show_gutter_markers,
    bool show_overview_markers,
    bool aligned_spacers,
    bool collapse_unchanged_regions,
    size_t unchanged_context_lines,
    size_t min_collapse_lines,
    const HashSet<size_t>& expanded_region_ids = {});

/// Builds a TextEdit on `target_doc` to replace `target_range` lines with `replacement_lines` from the opposite side.
TextEdit buildHunkReplacementEdit(CoreDocument& target_doc,
                                  const DiffLineRange& target_range,
                                  const Vector<U8String>& replacement_lines);

}  // namespace huxerui::codeeditor
