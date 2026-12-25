#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <utility>

#include "core/foundation.h"
#include "core/macro.h"
#include "core/sparse_line_tree.hpp"

namespace huxerui::codeeditor {

/// Internal resolved text style (ARGB foreground + ARGB background + font flags).
struct CoreTextStyle {
  int32_t color{0};
  int32_t background_color{0};
  int32_t font_style{FONT_STYLE_NORMAL};
};

/// Internal resolved full-row background colors (ARGB text-area + ARGB gutter).
struct CoreLineBackground {
  int32_t line_color{0};
  int32_t gutter_color{0};

  bool isEmpty() const { return line_color == 0 && gutter_color == 0; }

  bool operator==(const CoreLineBackground&) const = default;
};

class TextStyleRegistry {
 public:
  void registerTextStyle(uint32_t style_id, CoreTextStyle&& style);

  const CoreTextStyle& getStyle(uint32_t style_id) const;

 private:
  HashMap<uint32_t, CoreTextStyle> style_map_;
  static const CoreTextStyle kDefaultStyle;
};

struct LineLayoutDecorations {
  Vector<StyleSpan> spans;
  Vector<InlayHint> inlay_hints;
  Vector<PhantomText> phantom_texts;
  Vector<LinkSpan> links;
};

/// Inclusive logical line range hidden by one or more collapsed fold regions.
struct CollapsedFoldInterval {
  size_t hidden_start{0};
  size_t hidden_end{0};

  bool operator==(const CollapsedFoldInterval&) const = default;
};

/// Describes what changed during `Decorations::setFoldRegions`.
struct FoldRegionsChange {
  /// True if the normalized fold region set changed (affects gutter arrows / redraw).
  bool regions_changed{false};
  /// True if the effective set of collapsed hidden intervals changed (requires height-tree resync).
  bool collapsed_changed{false};
};

class Decorations {
 public:
  // --- Layout aggregation ---

  LineLayoutDecorations getLineLayoutDecorations(size_t line) const;

  /// Aggregate and clip layout decorations intersecting `[col_start, col_end)`.
  /// Point decorations (inlay hints / phantom texts) at `col_end` are included only when
  /// `include_end_points` is true (used for the last slice/chunk so boundary points are not duplicated).
  LineLayoutDecorations getLineLayoutDecorationsInRange(size_t line, size_t col_start, size_t col_end,
                                                        bool include_end_points = true) const;

  // --- Highlight spans ---

  void setLineSpans(size_t line, SpanLayer layer, Vector<StyleSpan>&& spans);

  const Vector<StyleSpan>& getLineSpans(size_t line, SpanLayer layer) const;

  Vector<StyleSpan> getMergedLineSpans(size_t line) const;

  /// Merge highlight layers strictly within `[col_start, col_end)` while preserving exact layer precedence.
  Vector<StyleSpan> getMergedLineSpansInRange(size_t line, size_t col_start, size_t col_end) const;

  template <typename Fn>
  void forEachLayerSpan(SpanLayer layer, Fn&& fn) const {
    const size_t idx = static_cast<size_t>(layer);
    if (idx >= kSpanLayerCount) {
      return;
    }
    m_layer_spans_[idx].forEach([&fn](size_t line, const SpanLineEntry& entry) {
      fn(line, entry.spans);
    });
  }

  void clearHighlights(SpanLayer layer);

  void clearHighlights();

  // --- Inline hints & phantom text ---

  void setLineInlayHints(size_t line, Vector<InlayHint>&& hints);

  const Vector<InlayHint>& getLineInlayHints(size_t line) const;

  template <typename Fn>
  void forEachInlayHint(Fn&& fn) const {
    m_inlay_hints_.forEach(std::forward<Fn>(fn));
  }

  void clearInlayHints();

  void setLinePhantomTexts(size_t line, Vector<PhantomText>&& phantoms);

  const Vector<PhantomText>& getLinePhantomTexts(size_t line) const;

  template <typename Fn>
  void forEachPhantomText(Fn&& fn) const {
    m_phantom_texts_.forEach(std::forward<Fn>(fn));
  }

  bool hasPhantomTexts() const { return !m_phantom_texts_.empty(); }

  /// Report changed lines with their old and new phantom text before replacing the snapshot.
  bool replacePhantomTexts(std::map<size_t, Vector<PhantomText>>&& entries, auto on_change) {
    return replaceLines_(m_phantom_texts_, std::move(entries), on_change);
  }

  void clearPhantomTexts();

  // --- Diagnostics & document highlights ---

  void setLineDiagnostics(size_t line, Vector<Diagnostic>&& diagnostics);

  const Vector<Diagnostic>& getLineDiagnostics(size_t line) const;

  template <typename Fn>
  void forEachDiagnostic(Fn&& fn) const {
    m_diagnostics_.forEach(std::forward<Fn>(fn));
  }

  void clearDiagnostics();

  void setLineDocumentHighlights(size_t line, Vector<DocumentHighlight>&& highlights);

  const Vector<DocumentHighlight>& getLineDocumentHighlights(size_t line) const;

  template <typename Fn>
  void forEachDocumentHighlight(Fn&& fn) const {
    m_document_highlights_.forEach(std::forward<Fn>(fn));
  }

  void clearDocumentHighlights();

  // --- Gutter icons, CodeLens & links ---

  void setLineGutterIcons(size_t line, Vector<GutterIcon>&& icons);

  const Vector<GutterIcon>& getLineGutterIcons(size_t line) const;

  template <typename Fn>
  void forEachGutterIcon(Fn&& fn) const {
    m_gutter_icons_.forEach(std::forward<Fn>(fn));
  }

  void clearGutterIcons();

  void setLineBackground(size_t line, CoreLineBackground background);

  CoreLineBackground getLineBackground(size_t line) const;

  template <typename Fn>
  void forEachLineBackground(Fn&& fn) const {
    m_line_backgrounds_.forEach(std::forward<Fn>(fn));
  }

  bool hasLineBackgrounds() const { return !m_line_backgrounds_.empty(); }

  void clearLineBackgrounds();

  void setLineCodeLens(size_t line, Vector<CodeLensItem>&& items);

  const Vector<CodeLensItem>& getLineCodeLens(size_t line) const;

  template <typename Fn>
  void forEachCodeLens(Fn&& fn) const {
    m_codelens_items_.forEach(std::forward<Fn>(fn));
  }

  bool hasCodeLens() const { return !m_codelens_items_.empty(); }

  /// Report changed lines with their old and new CodeLens items before replacing the snapshot.
  bool replaceCodeLens(std::map<size_t, Vector<CodeLensItem>>&& entries, auto on_change) {
    return replaceLines_(m_codelens_items_, std::move(entries), on_change);
  }

  void clearCodeLens();

  void setLineLinks(size_t line, Vector<LinkSpan>&& links);

  const Vector<LinkSpan>& getLineLinks(size_t line) const;

  template <typename Fn>
  void forEachLink(Fn&& fn) const {
    m_links_.forEach(std::forward<Fn>(fn));
  }

  const LinkSpan* findLinkAt(size_t line, size_t column) const;

  void clearLinks();

  // --- Guides ---

  void setIndentGuides(Vector<IndentGuide>&& guides);

  void setBracketGuides(Vector<BracketGuide>&& guides);

  void setFlowGuides(Vector<FlowGuide>&& guides);

  void setSeparatorGuides(Vector<SeparatorGuide>&& guides);

  const Vector<IndentGuide>& getIndentGuides() const { return m_indent_guides_; }

  const Vector<BracketGuide>& getBracketGuides() const { return m_bracket_guides_; }

  const Vector<FlowGuide>& getFlowGuides() const { return m_flow_guides_; }

  const Vector<SeparatorGuide>& getSeparatorGuides() const { return m_separator_guides_; }

  void clearGuides();

  // --- Code folding ---

  FoldRegionsChange setFoldRegions(Vector<FoldRegion>&& regions);

  bool foldAt(size_t line);

  bool unfoldAt(size_t line);

  bool toggleFoldAt(size_t line);

  /// If any fold opens, pass the old hidden intervals to the caller for height restoration.
  /// Leave previously_hidden untouched when no fold changes.
  bool unfoldRegionsOverlapping(size_t start_line, size_t end_line, bool include_headers = true,
                                Vector<CollapsedFoldInterval>* previously_hidden = nullptr);

  void foldAll();

  void unfoldAll();

  bool isLineHidden(size_t line) const;

  /// Returns fold marker state at `line`: 0 = none, 1 = expanded, 2 = collapsed.
  int getFoldStateForLine(size_t line) const;

  const FoldRegion* getFoldRegionForLine(size_t line) const;

  const Vector<FoldRegion>& getFoldRegions() const { return m_fold_regions_; }

  const Vector<CollapsedFoldInterval>& getCollapsedIntervals() const { return m_collapsed_intervals_; }

  template <typename Fn>
  void forEachFoldStartingAt(size_t start_line, Fn&& fn) const {
    auto it = std::lower_bound(m_fold_regions_.begin(), m_fold_regions_.end(), start_line,
                               [](const FoldRegion& region, size_t line) { return region.start_line < line; });
    while (it != m_fold_regions_.end() && it->start_line == start_line) {
      fn(*it);
      ++it;
    }
  }

  template <typename Fn>
  void forEachCollapsedFoldEndingAt(size_t end_line, Fn&& fn) const {
    auto it = std::lower_bound(
        m_collapsed_by_end_.begin(), m_collapsed_by_end_.end(), end_line,
        [](const std::pair<size_t, size_t>& entry, size_t line) { return entry.first < line; });
    while (it != m_collapsed_by_end_.end() && it->first == end_line) {
      fn(m_fold_regions_[it->second]);
      ++it;
    }
  }

  void clearFoldRegions();

  // --- Bulk clear & edit synchronization ---

  void clearLine(size_t line);

  void clearAll();

  void adjustForEdit(const TextRange& old_range, const TextPosition& new_end);

 private:
  // Both sources are ordered by line. Report omissions first, then compare incoming entries
  // against the intact tree so unchanged lines keep their measured heights.
  template <class T>
  static bool replaceLines_(SparseLineTree<Vector<T>>& tree, std::map<size_t, Vector<T>>&& entries,
                            auto on_change) {
    const Vector<T> empty;
    bool changed = false;
    auto next = entries.begin();
    tree.forEach([&](size_t line, const auto& items) {
      while (next != entries.end() && next->first < line) ++next;
      if (next != entries.end() && next->first == line) return;
      on_change(line, items, empty);
      changed = true;
    });
    for (const auto& [line, items] : entries) {
      const auto* old = tree.find(line);
      const auto& before = old ? *old : empty;
      if (before == items) continue;
      on_change(line, before, items);
      changed = true;
    }
    if (!changed) return false;

    tree.clear();
    for (auto& [line, items] : entries) {
      if (!items.empty()) tree.set(line, std::move(items));
    }
    return true;
  }

  /// Per-line highlight layer payload paired with precomputed indexing hints.
  struct SpanLineEntry {
    /// Spans stored in exact caller order so getLineSpans() / tie-breaking remain stable.
    Vector<StyleSpan> spans;
    /// Maximum span.length on this line; lets sorted range queries lower_bound at (col_start - max_length).
    uint32_t max_length{0};
    /// True if spans are ordered by non-decreasing column (enables binary search + early exit).
    bool is_sorted{true};
    /// True if spans are sorted and pairwise non-overlapping (enables O(K) k-way cursor merge).
    bool is_non_overlapping{true};
  };

  Vector<StyleSpan> mergeLineSpans_(size_t line, bool clip_range, uint64_t col_start, uint64_t col_end) const;

  void rebuildFoldIndices_();

  std::array<SparseLineTree<SpanLineEntry>, kSpanLayerCount> m_layer_spans_;
  SparseLineTree<Vector<InlayHint>> m_inlay_hints_;
  SparseLineTree<Vector<PhantomText>> m_phantom_texts_;
  SparseLineTree<Vector<GutterIcon>> m_gutter_icons_;
  SparseLineTree<CoreLineBackground> m_line_backgrounds_;
  SparseLineTree<Vector<CodeLensItem>> m_codelens_items_;
  SparseLineTree<Vector<LinkSpan>> m_links_;
  SparseLineTree<Vector<Diagnostic>> m_diagnostics_;
  SparseLineTree<Vector<DocumentHighlight>> m_document_highlights_;

  Vector<IndentGuide> m_indent_guides_;
  Vector<BracketGuide> m_bracket_guides_;
  Vector<FlowGuide> m_flow_guides_;
  Vector<SeparatorGuide> m_separator_guides_;
  /// Fold regions kept sorted by (start_line, end_line).
  Vector<FoldRegion> m_fold_regions_;
  /// Monotonic prefix maximum `max_{j <= i} m_fold_regions_[j].end_line` for O(log F) pruning.
  Vector<size_t> m_fold_prefix_max_end_;
  /// Merged, disjoint, sorted hidden intervals `(start_line + 1 .. end_line]` for O(log C) visibility tests.
  Vector<CollapsedFoldInterval> m_collapsed_intervals_;
  /// Collapsed region indices sorted by `end_line` for O(log F) fold-tail projection lookup.
  Vector<std::pair<size_t, size_t>> m_collapsed_by_end_;

  static const Vector<StyleSpan> kEmptySpans;
  static const Vector<InlayHint> kEmptyInlayHints;
  static const Vector<PhantomText> kEmptyPhantomTexts;
  static const Vector<GutterIcon> kEmptyGutterIcons;
  static const Vector<Diagnostic> kEmptyDiagnostics;
  static const Vector<DocumentHighlight> kEmptyDocumentHighlights;
  static const Vector<CodeLensItem> kEmptyCodeLensItems;
  static const Vector<LinkSpan> kEmptyLinks;
};

}  // namespace huxerui::codeeditor
