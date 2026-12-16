#pragma once

/// @file
/// @brief Headless line-level and inline diff models and comparison functions for CodeEditor.
///
/// Include <huxerui/codeeditor/diff.h> or <huxerui/codeeditor.h> and link HuxerUI::CodeEditor.
/// ComputeDiff() runs independently of a mounted View or UI thread and can be called from worker threads.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

namespace huxerui::codeeditor {

class Document;

/// @brief Line-level diff algorithm used to align original and modified documents.
enum class DiffAlgorithm : std::uint8_t {
  /// Prefers low-frequency anchor lines before falling back to Myers; best default for source code.
  Histogram = 0,
  /// Runs linear-space Myers O((N + M) * D) diff directly without histogram anchoring.
  Myers = 1,
};

/// @brief How horizontal whitespace differences are treated when comparing lines.
enum class DiffWhitespaceMode : std::uint8_t {
  /// Compares every byte of each line verbatim.
  Exact = 0,
  /// Ignores leading and trailing spaces and tabs on each line.
  IgnoreLeadingTrailing = 1,
  /// Ignores all horizontal spaces and tabs within each line.
  IgnoreAll = 2,
};

/// @brief Tokenization granularity for intra-line highlights inside modified hunks.
enum class DiffInlineGranularity : std::uint8_t {
  /// Diffs identifier, number, whitespace, and punctuation tokens.
  Word = 0,
  /// Diffs individual Unicode scalar values.
  Character = 1,
};

/// @brief Comparison options controlling line alignment and intra-line diff computation.
struct DiffCompareOptions {
  /// Line-level diff algorithm.
  DiffAlgorithm algorithm = DiffAlgorithm::Histogram;
  /// Horizontal whitespace normalization policy.
  DiffWhitespaceMode whitespace = DiffWhitespaceMode::Exact;
  /// Whether CRLF, LF, and CR line endings compare equal.
  bool ignore_eol = true;
  /// Whether modified hunks compute intra-line spans for changed words or characters.
  bool compute_inline_changes = true;
  /// Tokenization granularity used when compute_inline_changes is enabled.
  DiffInlineGranularity inline_granularity = DiffInlineGranularity::Word;
  /// Maximum line length in UTF-16 code units eligible for intra-line diff; longer lines fall back to line-level tinting.
  std::size_t max_inline_diff_line_length = 4096;

  bool operator==(const DiffCompareOptions&) const = default;
};

/// @brief Semantic change category of one diff hunk.
enum class DiffChangeType : std::uint8_t {
  /// Lines were added only in the modified document; original_range is empty.
  Insert = 0,
  /// Lines were removed from the original document; modified_range is empty.
  Delete = 1,
  /// Lines on both sides were replaced; both original_range and modified_range are nonempty.
  Modify = 2,
};

/// @brief Half-open zero-based logical line range [start_line, start_line + line_count).
struct DiffLineRange {
  /// Zero-based first logical line, or insertion anchor when line_count is zero.
  std::size_t start_line = 0;
  /// Number of logical lines covered by this range.
  std::size_t line_count = 0;

  /// @brief Returns the exclusive end line index.
  /// @return start_line + line_count.
  std::size_t EndLine() const noexcept { return start_line + line_count; }

  /// @brief Reports whether this range covers zero lines.
  /// @return True if line_count is zero, otherwise false.
  bool Empty() const noexcept { return line_count == 0; }

  bool operator==(const DiffLineRange&) const = default;
};

/// @brief One intra-line changed span relative to its owning hunk's start line.
struct DiffInlineSpan {
  /// Zero-based line offset within the owning hunk's original_range or modified_range.
  std::size_t line_offset = 0;
  /// Starting UTF-16 code-unit column on that line.
  std::size_t column = 0;
  /// Length in UTF-16 code units.
  std::size_t length = 0;

  bool operator==(const DiffInlineSpan&) const = default;
};

/// @brief One contiguous difference region between original and modified documents.
struct DiffHunk {
  /// Zero-based sequential index inside DiffResult::hunks.
  std::size_t index = 0;
  /// Semantic category of the change.
  DiffChangeType type = DiffChangeType::Modify;
  /// Line range in the original (left) document.
  DiffLineRange original_range;
  /// Line range in the modified (right) document.
  DiffLineRange modified_range;
  /// Intra-line highlight spans on lines within original_range.
  std::vector<DiffInlineSpan> original_inline_spans;
  /// Intra-line highlight spans on lines within modified_range.
  std::vector<DiffInlineSpan> modified_inline_spans;

  bool operator==(const DiffHunk&) const = default;
};

/// @brief Summary line counts produced by a diff comparison.
struct DiffStats {
  /// Total number of hunks.
  std::size_t hunk_count = 0;
  /// Lines in Insert hunks plus net added lines in Modify hunks.
  std::size_t added_lines = 0;
  /// Lines in Delete hunks plus net deleted lines in Modify hunks.
  std::size_t deleted_lines = 0;
  /// Paired lines modified in place inside Modify hunks.
  std::size_t modified_lines = 0;

  bool operator==(const DiffStats&) const = default;
};

/// @brief One collapsible span of identical lines shared by both documents.
struct DiffCollapsedRegion {
  /// Stable zero-based identifier within the computed unchanged-region list.
  std::size_t id = 0;
  /// Corresponding unchanged line range in the original document.
  DiffLineRange original_range;
  /// Corresponding unchanged line range in the modified document.
  DiffLineRange modified_range;

  bool operator==(const DiffCollapsedRegion&) const = default;
};

/// @brief Immutable result of comparing an original document against a modified document.
///
/// Shared by both single-pane inline/unified views and side-by-side DiffEditor sessions.
/// @code{.cpp}
/// using namespace huxerui::codeeditor;
/// const DiffResult diff = ComputeDiff("int a = 1;\n", "int a = 2;\n");
/// const bool has_changes = !diff.IsEmpty();
/// @endcode
struct DiffResult {
  /// Ordered non-overlapping hunks from top to bottom of the documents.
  std::vector<DiffHunk> hunks;
  /// Aggregated hunk and line counts.
  DiffStats stats;
  /// Logical line count of the original document used to compute this result.
  std::size_t original_line_count = 0;
  /// Logical line count of the modified document used to compute this result.
  std::size_t modified_line_count = 0;

  /// @brief Reports whether the two documents have no differences under the active compare options.
  /// @return True when hunks is empty, otherwise false.
  bool IsEmpty() const noexcept { return hunks.empty(); }

  /// @brief Finds the hunk whose original_range contains or anchors a logical line.
  /// @param line Zero-based logical line in the original document.
  /// @return Matching hunk index, or std::nullopt when no hunk covers line.
  std::optional<std::size_t> FindHunkAtOriginalLine(std::size_t line) const;

  /// @brief Finds the hunk whose modified_range contains or anchors a logical line.
  /// @param line Zero-based logical line in the modified document.
  /// @return Matching hunk index, or std::nullopt when no hunk covers line.
  std::optional<std::size_t> FindHunkAtModifiedLine(std::size_t line) const;

  /// @brief Finds the next hunk strictly after a logical line in the modified document.
  /// @param modified_line Zero-based reference line in the modified document.
  /// @param wrap True to wrap around to hunk 0 after the last hunk; false to return std::nullopt at the end.
  /// @return Target hunk index, or std::nullopt if hunks is empty or no later hunk exists without wrap.
  std::optional<std::size_t> NextHunkIndex(std::size_t modified_line, bool wrap = true) const;

  /// @brief Finds the previous hunk strictly before a logical line in the modified document.
  /// @param modified_line Zero-based reference line in the modified document.
  /// @param wrap True to wrap around to the last hunk before hunk 0; false to return std::nullopt at the start.
  /// @return Target hunk index, or std::nullopt if hunks is empty or no earlier hunk exists without wrap.
  std::optional<std::size_t> PreviousHunkIndex(std::size_t modified_line, bool wrap = true) const;

  /// @brief Computes collapsible unchanged spans outside the requested context around each hunk.
  /// @param context_lines Number of unchanged lines kept visible immediately above and below every hunk.
  /// @param min_collapse_lines Minimum hidden line count required to emit a collapsible region.
  /// @return Ordered unchanged regions matching equal line counts on both sides.
  std::vector<DiffCollapsedRegion> ComputeUnchangedRegions(
      std::size_t context_lines = 3, std::size_t min_collapse_lines = 4) const;

  bool operator==(const DiffResult&) const = default;
};

/// @brief Computes a structured line-level and optional intra-line diff between two UTF-8 strings.
///
/// Thread-safe and stateless. Safe to invoke on background worker threads.
/// @param original_text UTF-8 baseline text.
/// @param modified_text UTF-8 comparison text.
/// @param options Algorithm, whitespace, line-ending, and inline-highlight settings.
/// @return Structured diff result containing ordered hunks and summary statistics.
DiffResult ComputeDiff(std::string_view original_text, std::string_view modified_text,
                       const DiffCompareOptions& options = {});

/// @brief Computes a structured diff between two Document snapshots.
/// @param original Baseline document snapshot.
/// @param modified Comparison document snapshot.
/// @param options Algorithm, whitespace, line-ending, and inline-highlight settings.
/// @return Structured diff result containing ordered hunks and summary statistics.
/// @throws std::invalid_argument If either document handle is empty.
DiffResult ComputeDiff(const Document& original, const Document& modified,
                       const DiffCompareOptions& options = {});

/// @brief Presentation and recomputation options for CodeEditor's built-in inline diff mode.
struct InlineDiffOptions {
  /// Line and intra-line comparison settings.
  DiffCompareOptions compare;
  /// Whether changed words or characters inside modified lines receive stronger inline highlights.
  bool show_inline_changes = true;
  /// Whether the gutter renders paired original and modified line numbers.
  bool show_dual_line_numbers = true;
  /// Whether the gutter displays '+' and '-' change markers.
  bool show_gutter_markers = true;
  /// Whether the vertical scrollbar track paints diff overview markers.
  bool show_overview_markers = true;
  /// Whether unchanged regions outside unchanged_context_lines start collapsed.
  bool collapse_unchanged_regions = false;
  /// Unchanged context lines kept visible above and below each hunk when collapsing is enabled.
  std::size_t unchanged_context_lines = 3;
  /// Minimum hidden line count required before forming a collapsed unchanged region.
  std::size_t min_collapse_lines = 4;
  /// Nonnegative debounce interval in milliseconds before recomputing diff after an edit. Zero recomputes immediately.
  std::int32_t recompute_debounce_ms = 80;

  bool operator==(const InlineDiffOptions&) const = default;
};

}  // namespace huxerui::codeeditor
