//
// Created by Scave on 2025/12/10.
//
#include <algorithm>
#include <cstring>
#include "core/decoration.h"

namespace huxerui::codeeditor {
  const CoreTextStyle TextStyleRegistry::kDefaultStyle;
  const Vector<StyleSpan> Decorations::kEmptySpans;
  const Vector<InlayHint> Decorations::kEmptyInlayHints;
  const Vector<PhantomText> Decorations::kEmptyPhantomTexts;
  const Vector<GutterIcon> Decorations::kEmptyGutterIcons;
  const Vector<Diagnostic> Decorations::kEmptyDiagnostics;
  const Vector<DocumentHighlight> Decorations::kEmptyDocumentHighlights;
  const Vector<CodeLensItem> Decorations::kEmptyCodeLensItems;
  const Vector<LinkSpan> Decorations::kEmptyLinks;

#pragma region[Class: TextStyleRegistry]
  void TextStyleRegistry::registerTextStyle(uint32_t style_id, CoreTextStyle&& style) {
    style_map_.insert_or_assign(style_id, std::move(style));
  }

  const CoreTextStyle& TextStyleRegistry::getStyle(uint32_t style_id) const {
    auto it = style_map_.find(style_id);
    if (it != style_map_.end()) {
      return it->second;
    }
    return kDefaultStyle;
  }
#pragma endregion

#pragma region[Class: Decorations]
  namespace {
    struct EditParams {
      size_t old_start_line{0};
      size_t old_start_col{0};
      size_t old_end_line{0};
      size_t old_end_col{0};
      size_t new_end_line{0};
      size_t new_end_col{0};
      size_t old_line_count{0};
      size_t new_line_count{0};
      int64_t line_delta{0};
    };

    uint32_t adjustColumn(uint32_t col, size_t edit_col, int64_t col_delta) {
      if (col <= edit_col) {
        return col;
      }
      const int64_t new_col = static_cast<int64_t>(col) + col_delta;
      return static_cast<uint32_t>(std::max<int64_t>(new_col, static_cast<int64_t>(edit_col)));
    }

    template <typename T>
    void setOrEraseLine(SparseLineTree<Vector<T>>& tree, size_t line, Vector<T>&& values) {
      if (values.empty()) {
        tree.erase(line);
      } else {
        tree.set(line, std::move(values));
      }
    }

    template <typename T>
    const Vector<T>& getOrEmpty(const SparseLineTree<Vector<T>>& tree, size_t line, const Vector<T>& empty_fallback) {
      const Vector<T>* found = tree.find(line);
      return found != nullptr ? *found : empty_fallback;
    }

    template <typename T, typename MakeTailFn>
    void adjustRangeLineTree(SparseLineTree<Vector<T>>& tree, const EditParams& p, MakeTailFn&& make_tail) {
      if (tree.empty()) {
        return;
      }
      if (p.old_line_count == 0 && p.new_line_count == 0) {
        Vector<T>* spans = tree.findMut(p.old_start_line);
        if (spans == nullptr) {
          return;
        }
        const int64_t col_delta = static_cast<int64_t>(p.new_end_col) - static_cast<int64_t>(p.old_end_col);
        for (auto it = spans->begin(); it != spans->end();) {
          const uint32_t span_end = it->column + it->length;
          if (span_end <= p.old_start_col) {
            ++it;
          } else if (it->column >= p.old_end_col) {
            it->column = adjustColumn(it->column, p.old_end_col, col_delta);
            ++it;
          } else if (it->column >= p.old_start_col && span_end <= p.old_end_col) {
            it = spans->erase(it);
          } else if (it->column < p.old_start_col && span_end > p.old_end_col) {
            const uint32_t deleted = static_cast<uint32_t>(p.old_end_col - p.old_start_col);
            const uint32_t inserted = static_cast<uint32_t>(p.new_end_col - p.old_start_col);
            it->length = it->length - deleted + inserted;
            ++it;
          } else if (it->column < p.old_start_col) {
            it->length = static_cast<uint32_t>(p.old_start_col) - it->column;
            ++it;
          } else {
            const uint32_t tail = span_end - static_cast<uint32_t>(p.old_end_col);
            it->column = static_cast<uint32_t>(p.new_end_col);
            it->length = tail;
            ++it;
          }
        }
        if (spans->empty()) {
          tree.erase(p.old_start_line);
        }
        return;
      }

      Vector<T> appended_tail;
      if (p.old_end_line != p.old_start_line) {
        if (const Vector<T>* end_spans = tree.find(p.old_end_line)) {
          for (const auto& span : *end_spans) {
            if (span.column >= p.old_end_col) {
              T copy = span;
              copy.column = static_cast<uint32_t>(p.new_end_col + (span.column - p.old_end_col));
              appended_tail.push_back(std::move(copy));
            } else if (span.column + span.length > p.old_end_col) {
              const uint32_t tail_len = (span.column + span.length) - static_cast<uint32_t>(p.old_end_col);
              appended_tail.push_back(make_tail(span, static_cast<uint32_t>(p.new_end_col), tail_len));
            }
          }
        }
      }

      Vector<T>* start_spans = tree.findMut(p.old_start_line);
      if (start_spans != nullptr) {
        for (auto it = start_spans->begin(); it != start_spans->end();) {
          const uint32_t span_end = it->column + it->length;
          if (span_end <= p.old_start_col) {
            ++it;
          } else if (it->column < p.old_start_col) {
            it->length = static_cast<uint32_t>(p.old_start_col) - it->column;
            ++it;
          } else {
            it = start_spans->erase(it);
          }
        }
        for (auto& item : appended_tail) {
          start_spans->push_back(std::move(item));
        }
        if (start_spans->empty()) {
          tree.erase(p.old_start_line);
        }
      } else if (!appended_tail.empty()) {
        tree.set(p.old_start_line, std::move(appended_tail));
      }

      tree.adjustLinesForEdit(p.old_start_line, p.old_end_line, p.line_delta);
    }

    template <typename T>
    void adjustPointLineTree(SparseLineTree<Vector<T>>& tree, const EditParams& p) {
      if (tree.empty()) {
        return;
      }
      if (p.old_line_count == 0 && p.new_line_count == 0) {
        Vector<T>* items = tree.findMut(p.old_start_line);
        if (items == nullptr) {
          return;
        }
        const int64_t col_delta = static_cast<int64_t>(p.new_end_col) - static_cast<int64_t>(p.old_end_col);
        for (auto it = items->begin(); it != items->end();) {
          if (it->column > p.old_start_col && it->column < p.old_end_col) {
            it = items->erase(it);
          } else {
            if (it->column >= p.old_end_col) {
              it->column = adjustColumn(it->column, p.old_end_col, col_delta);
            }
            ++it;
          }
        }
        if (items->empty()) {
          tree.erase(p.old_start_line);
        }
        return;
      }

      Vector<T> moved_to_new_end;
      Vector<T> merged_from_end;
      if (p.old_end_line != p.old_start_line) {
        if (const Vector<T>* end_items = tree.find(p.old_end_line)) {
          for (const auto& item : *end_items) {
            if (item.column >= p.old_end_col) {
              T copy = item;
              copy.column = static_cast<uint32_t>(p.new_end_col + (copy.column - p.old_end_col));
              merged_from_end.push_back(std::move(copy));
            }
          }
        }
      }

      Vector<T>* start_items = tree.findMut(p.old_start_line);
      if (start_items != nullptr) {
        Vector<T> moved_items;
        for (auto it = start_items->begin(); it != start_items->end();) {
          if (it->column > p.old_start_col) {
            moved_items.push_back(std::move(*it));
            it = start_items->erase(it);
          } else {
            ++it;
          }
        }
        if (p.old_end_line != p.old_start_line) {
          for (auto& item : merged_from_end) {
            start_items->push_back(std::move(item));
          }
        } else if (p.new_line_count > 0 && !moved_items.empty()) {
          for (auto& item : moved_items) {
            if (item.column >= p.old_end_col) {
              item.column = static_cast<uint32_t>(p.new_end_col + (item.column - p.old_end_col));
            }
          }
          moved_to_new_end = std::move(moved_items);
        }
        if (start_items->empty()) {
          tree.erase(p.old_start_line);
        }
      } else if (!merged_from_end.empty()) {
        tree.set(p.old_start_line, std::move(merged_from_end));
      }

      tree.adjustLinesForEdit(p.old_start_line, p.old_end_line, p.line_delta);

      if (!moved_to_new_end.empty()) {
        Vector<T>* target = tree.findMut(p.new_end_line);
        if (target != nullptr) {
          for (auto& item : moved_to_new_end) {
            auto pos = std::lower_bound(target->begin(), target->end(), item,
                                        [](const T& a, const T& b) { return a.column < b.column; });
            target->insert(pos, std::move(item));
          }
        } else {
          std::sort(moved_to_new_end.begin(), moved_to_new_end.end(),
                    [](const T& a, const T& b) { return a.column < b.column; });
          tree.set(p.new_end_line, std::move(moved_to_new_end));
        }
      }
    }
  }

  LineLayoutDecorations Decorations::getLineLayoutDecorations(size_t line) const {
    LineLayoutDecorations decorations;
    decorations.spans = getMergedLineSpans(line);
    decorations.inlay_hints = getLineInlayHints(line);
    decorations.phantom_texts = getLinePhantomTexts(line);
    decorations.links = getLineLinks(line);
    return decorations;
  }

  void Decorations::setLineSpans(size_t line, SpanLayer layer, Vector<StyleSpan>&& spans) {
    const size_t idx = static_cast<size_t>(layer);
    if (idx >= kSpanLayerCount) {
      return;
    }
    setOrEraseLine(m_layer_spans_[idx], line, std::move(spans));
  }

  void Decorations::setLineInlayHints(size_t line, Vector<InlayHint>&& hints) {
    setOrEraseLine(m_inlay_hints_, line, std::move(hints));
  }

  void Decorations::setLinePhantomTexts(size_t line, Vector<PhantomText>&& phantoms) {
    setOrEraseLine(m_phantom_texts_, line, std::move(phantoms));
  }

  void Decorations::setLineGutterIcons(size_t line, Vector<GutterIcon>&& icons) {
    setOrEraseLine(m_gutter_icons_, line, std::move(icons));
  }

  const Vector<StyleSpan>& Decorations::getLineSpans(size_t line, SpanLayer layer) const {
    const size_t idx = static_cast<size_t>(layer);
    if (idx >= kSpanLayerCount) {
      return kEmptySpans;
    }
    return getOrEmpty(m_layer_spans_[idx], line, kEmptySpans);
  }

  Vector<StyleSpan> Decorations::getMergedLineSpans(size_t line) const {
    std::array<const Vector<StyleSpan>*, kSpanLayerCount> found_layers{};
    size_t non_empty_count = 0;
    const Vector<StyleSpan>* single_layer = nullptr;
    for (size_t i = 0; i < kSpanLayerCount; ++i) {
      if (const Vector<StyleSpan>* spans = m_layer_spans_[i].find(line); spans != nullptr && !spans->empty()) {
        found_layers[i] = spans;
        single_layer = spans;
        ++non_empty_count;
      }
    }
    if (non_empty_count == 0) {
      return {};
    }
    if (non_empty_count == 1) {
      return *single_layer;
    }

    Vector<uint32_t> splits;
    for (const Vector<StyleSpan>* layer : found_layers) {
      if (layer == nullptr) {
        continue;
      }
      for (const auto& span : *layer) {
        splits.push_back(span.column);
        splits.push_back(span.column + span.length);
      }
    }
    std::sort(splits.begin(), splits.end());
    splits.erase(std::unique(splits.begin(), splits.end()), splits.end());

    Vector<StyleSpan> result;
    for (size_t i = 0; i + 1 < splits.size(); ++i) {
      const uint32_t seg_start = splits[i];
      const uint32_t seg_end = splits[i + 1];
      if (seg_start >= seg_end) {
        continue;
      }

      uint32_t found_style_id = 0;
      bool found = false;
      for (int layer_idx = static_cast<int>(kSpanLayerCount) - 1; layer_idx >= 0; --layer_idx) {
        const Vector<StyleSpan>* spans = found_layers[static_cast<size_t>(layer_idx)];
        if (spans == nullptr) {
          continue;
        }
        for (const auto& span : *spans) {
          if (seg_start >= span.column && seg_start < span.column + span.length) {
            found_style_id = span.style_id;
            found = true;
            break;
          }
        }
        if (found) {
          break;
        }
      }
      if (!found) {
        continue;
      }

      if (!result.empty() && result.back().style_id == found_style_id
          && result.back().column + result.back().length == seg_start) {
        result.back().length += (seg_end - seg_start);
      } else {
        result.push_back({seg_start, seg_end - seg_start, found_style_id});
      }
    }
    return result;
  }

  const Vector<InlayHint>& Decorations::getLineInlayHints(size_t line) const {
    return getOrEmpty(m_inlay_hints_, line, kEmptyInlayHints);
  }

  const Vector<PhantomText>& Decorations::getLinePhantomTexts(size_t line) const {
    return getOrEmpty(m_phantom_texts_, line, kEmptyPhantomTexts);
  }

  const Vector<GutterIcon>& Decorations::getLineGutterIcons(size_t line) const {
    return getOrEmpty(m_gutter_icons_, line, kEmptyGutterIcons);
  }

  void Decorations::setLineCodeLens(size_t line, Vector<CodeLensItem>&& items) {
    setOrEraseLine(m_codelens_items_, line, std::move(items));
  }

  const Vector<CodeLensItem>& Decorations::getLineCodeLens(size_t line) const {
    return getOrEmpty(m_codelens_items_, line, kEmptyCodeLensItems);
  }

  void Decorations::clearCodeLens() {
    m_codelens_items_.clear();
  }

  void Decorations::setLineLinks(size_t line, Vector<LinkSpan>&& links) {
    setOrEraseLine(m_links_, line, std::move(links));
  }

  const Vector<LinkSpan>& Decorations::getLineLinks(size_t line) const {
    return getOrEmpty(m_links_, line, kEmptyLinks);
  }

  void Decorations::clearLinks() {
    m_links_.clear();
  }

  const LinkSpan* Decorations::findLinkAt(size_t line, size_t column) const {
    const Vector<LinkSpan>* links = m_links_.find(line);
    if (links == nullptr) {
      return nullptr;
    }
    for (const auto& link : *links) {
      const size_t start_column = static_cast<size_t>(link.column);
      const size_t end_column = start_column + static_cast<size_t>(link.length);
      if (column >= start_column && column < end_column) {
        return &link;
      }
    }
    return nullptr;
  }

  void Decorations::setLineDiagnostics(size_t line, Vector<Diagnostic>&& diagnostics) {
    setOrEraseLine(m_diagnostics_, line, std::move(diagnostics));
  }

  const Vector<Diagnostic>& Decorations::getLineDiagnostics(size_t line) const {
    return getOrEmpty(m_diagnostics_, line, kEmptyDiagnostics);
  }

  void Decorations::clearDiagnostics() {
    m_diagnostics_.clear();
  }

  void Decorations::setLineDocumentHighlights(size_t line, Vector<DocumentHighlight>&& highlights) {
    setOrEraseLine(m_document_highlights_, line, std::move(highlights));
  }

  const Vector<DocumentHighlight>& Decorations::getLineDocumentHighlights(size_t line) const {
    return getOrEmpty(m_document_highlights_, line, kEmptyDocumentHighlights);
  }

  void Decorations::clearDocumentHighlights() {
    m_document_highlights_.clear();
  }

  void Decorations::clearLine(size_t line) {
    for (size_t i = 0; i < kSpanLayerCount; ++i) {
      m_layer_spans_[i].erase(line);
    }
    m_inlay_hints_.erase(line);
    m_phantom_texts_.erase(line);
    m_diagnostics_.erase(line);
    m_document_highlights_.erase(line);
    m_gutter_icons_.erase(line);
    m_codelens_items_.erase(line);
    m_links_.erase(line);
  }

  void Decorations::clearHighlights(SpanLayer layer) {
    const size_t idx = static_cast<size_t>(layer);
    if (idx >= kSpanLayerCount) {
      return;
    }
    m_layer_spans_[idx].clear();
  }

  void Decorations::clearHighlights() {
    for (size_t i = 0; i < kSpanLayerCount; ++i) {
      m_layer_spans_[i].clear();
    }
  }

  void Decorations::clearInlayHints() {
    m_inlay_hints_.clear();
  }

  void Decorations::clearPhantomTexts() {
    m_phantom_texts_.clear();
  }

  void Decorations::clearGutterIcons() {
    m_gutter_icons_.clear();
  }

  void Decorations::clearAll() {
    for (size_t i = 0; i < kSpanLayerCount; ++i) {
      m_layer_spans_[i].clear();
    }
    m_inlay_hints_.clear();
    m_phantom_texts_.clear();
    m_diagnostics_.clear();
    m_document_highlights_.clear();
    m_gutter_icons_.clear();
    m_codelens_items_.clear();
    m_links_.clear();
    m_indent_guides_.clear();
    m_bracket_guides_.clear();
    m_flow_guides_.clear();
    m_separator_guides_.clear();
    clearFoldRegions();
  }

#pragma region Guide (Code Structure Lines)
  void Decorations::setIndentGuides(Vector<IndentGuide>&& guides) {
    m_indent_guides_ = std::move(guides);
  }

  void Decorations::setBracketGuides(Vector<BracketGuide>&& guides) {
    m_bracket_guides_ = std::move(guides);
  }

  void Decorations::setFlowGuides(Vector<FlowGuide>&& guides) {
    m_flow_guides_ = std::move(guides);
  }

  void Decorations::setSeparatorGuides(Vector<SeparatorGuide>&& guides) {
    m_separator_guides_ = std::move(guides);
  }

  void Decorations::clearGuides() {
    m_indent_guides_.clear();
    m_bracket_guides_.clear();
    m_flow_guides_.clear();
    m_separator_guides_.clear();
  }
#pragma endregion

#pragma region Fold (Code Folding)
  // Rebuilds all three auxiliary fold indices in one linear pass over sorted `m_fold_regions_`:
  // 1) `m_fold_prefix_max_end_` for O(log F) pruning of containment/overlap queries
  // 2) `m_collapsed_intervals_` (merged disjoint hidden spans) for O(log C) `isLineHidden`
  // 3) `m_collapsed_by_end_` for O(log F) fold-tail projection lookup
  void Decorations::rebuildFoldIndices_() {
    m_fold_prefix_max_end_.resize(m_fold_regions_.size());
    m_collapsed_intervals_.clear();
    m_collapsed_by_end_.clear();

    size_t running_max_end = 0;
    for (size_t i = 0; i < m_fold_regions_.size(); ++i) {
      const FoldRegion& region = m_fold_regions_[i];
      if (i == 0 || region.end_line > running_max_end) {
        running_max_end = region.end_line;
      }
      m_fold_prefix_max_end_[i] = running_max_end;

      if (region.collapsed && region.end_line > region.start_line) {
        const size_t h_start = region.start_line + 1;
        const size_t h_end = region.end_line;
        if (!m_collapsed_intervals_.empty() && h_start <= m_collapsed_intervals_.back().hidden_end + 1) {
          m_collapsed_intervals_.back().hidden_end = std::max(m_collapsed_intervals_.back().hidden_end, h_end);
        } else {
          m_collapsed_intervals_.push_back({h_start, h_end});
        }
        m_collapsed_by_end_.emplace_back(region.end_line, i);
      }
    }

    std::sort(m_collapsed_by_end_.begin(), m_collapsed_by_end_.end(),
              [](const std::pair<size_t, size_t>& a, const std::pair<size_t, size_t>& b) {
                if (a.first != b.first) {
                  return a.first < b.first;
                }
                return a.second < b.second;
              });
  }

  void Decorations::setFoldRegions(Vector<FoldRegion>&& regions) {
    Vector<FoldRegion> old_regions = std::move(m_fold_regions_);
    Vector<FoldRegion> normalized;
    normalized.reserve(regions.size());

    // old_regions is already sorted by (start_line, end_line); match collapsed state in O(log F).
    for (auto& region : regions) {
      if (region.end_line < region.start_line) {
        continue;
      }

      if (!old_regions.empty()) {
        auto it = std::lower_bound(old_regions.begin(), old_regions.end(), region.start_line,
                                   [](const FoldRegion& old_r, size_t s) { return old_r.start_line < s; });
        const FoldRegion* first_start_match = nullptr;
        bool exact_matched = false;
        while (it != old_regions.end() && it->start_line == region.start_line) {
          if (first_start_match == nullptr) {
            first_start_match = &(*it);
          }
          if (it->end_line == region.end_line) {
            region.collapsed = it->collapsed;
            exact_matched = true;
            break;
          }
          ++it;
        }
        if (!exact_matched && first_start_match != nullptr) {
          region.collapsed = first_start_match->collapsed;
        }
      }

      normalized.push_back(region);
    }

    std::sort(normalized.begin(), normalized.end(), [](const FoldRegion& a, const FoldRegion& b) {
      if (a.start_line != b.start_line) {
        return a.start_line < b.start_line;
      }
      return a.end_line < b.end_line;
    });

    m_fold_regions_.clear();
    m_fold_regions_.reserve(normalized.size());
    for (auto& region : normalized) {
      if (!m_fold_regions_.empty()) {
        FoldRegion& last = m_fold_regions_.back();
        if (last.start_line == region.start_line && last.end_line == region.end_line) {
          last.collapsed = last.collapsed || region.collapsed;
          continue;
        }
      }
      m_fold_regions_.push_back(region);
    }

    rebuildFoldIndices_();
  }

  // Prefers a region starting exactly at `line`; otherwise scans backward from `upper_bound(line)`
  // to locate the innermost enclosing region, breaking immediately once `prefix_max_end[i] < line`
  // because no earlier region can reach `line`.
  static FoldRegion* findTargetFoldRegion(Vector<FoldRegion>& regions, const Vector<size_t>& prefix_max_end,
                                          size_t line) {
    if (regions.empty()) {
      return nullptr;
    }
    auto exact = std::lower_bound(regions.begin(), regions.end(), line,
                                  [](const FoldRegion& r, size_t l) { return r.start_line < l; });
    if (exact != regions.end() && exact->start_line == line) {
      return &(*exact);
    }

    auto upper = std::upper_bound(regions.begin(), regions.end(), line,
                                  [](size_t l, const FoldRegion& r) { return l < r.start_line; });
    size_t end_idx = static_cast<size_t>(std::distance(regions.begin(), upper));
    FoldRegion* best = nullptr;
    while (end_idx > 0) {
      --end_idx;
      if (prefix_max_end[end_idx] < line) {
        break;
      }
      FoldRegion& region = regions[end_idx];
      if (line >= region.start_line && line <= region.end_line) {
        if (best == nullptr || (region.end_line - region.start_line) < (best->end_line - best->start_line)) {
          best = &region;
        }
      }
    }
    return best;
  }

  bool Decorations::foldAt(size_t line) {
    FoldRegion* target = findTargetFoldRegion(m_fold_regions_, m_fold_prefix_max_end_, line);
    if (target != nullptr && !target->collapsed) {
      target->collapsed = true;
      rebuildFoldIndices_();
      return true;
    }
    return false;
  }

  bool Decorations::unfoldAt(size_t line) {
    FoldRegion* target = findTargetFoldRegion(m_fold_regions_, m_fold_prefix_max_end_, line);
    if (target != nullptr && target->collapsed) {
      target->collapsed = false;
      rebuildFoldIndices_();
      return true;
    }
    return false;
  }

  bool Decorations::toggleFoldAt(size_t line) {
    FoldRegion* target = findTargetFoldRegion(m_fold_regions_, m_fold_prefix_max_end_, line);
    if (target != nullptr) {
      target->collapsed = !target->collapsed;
      rebuildFoldIndices_();
      return true;
    }
    return false;
  }

  bool Decorations::unfoldRegionsOverlapping(size_t start_line, size_t end_line) {
    if (m_fold_regions_.empty() || m_collapsed_intervals_.empty()) {
      return false;
    }
    auto upper = std::upper_bound(m_fold_regions_.begin(), m_fold_regions_.end(), end_line,
                                  [](size_t l, const FoldRegion& r) { return l < r.start_line; });
    size_t idx = static_cast<size_t>(std::distance(m_fold_regions_.begin(), upper));
    bool unfolded = false;
    while (idx > 0) {
      --idx;
      if (m_fold_prefix_max_end_[idx] < start_line) {
        break;
      }
      FoldRegion& fr = m_fold_regions_[idx];
      if (fr.collapsed && start_line <= fr.end_line && end_line >= fr.start_line) {
        fr.collapsed = false;
        unfolded = true;
      }
    }
    if (unfolded) {
      rebuildFoldIndices_();
    }
    return unfolded;
  }

  void Decorations::foldAll() {
    bool changed = false;
    for (auto& region : m_fold_regions_) {
      if (!region.collapsed) {
        region.collapsed = true;
        changed = true;
      }
    }
    if (changed) {
      rebuildFoldIndices_();
    }
  }

  void Decorations::unfoldAll() {
    bool changed = false;
    for (auto& region : m_fold_regions_) {
      if (region.collapsed) {
        region.collapsed = false;
        changed = true;
      }
    }
    if (changed) {
      rebuildFoldIndices_();
    }
  }

  bool Decorations::isLineHidden(size_t line) const {
    if (m_collapsed_intervals_.empty()) {
      return false;
    }
    auto it = std::upper_bound(m_collapsed_intervals_.begin(), m_collapsed_intervals_.end(), line,
                               [](size_t l, const CollapsedFoldInterval& iv) { return l < iv.hidden_start; });
    if (it == m_collapsed_intervals_.begin()) {
      return false;
    }
    --it;
    return line >= it->hidden_start && line <= it->hidden_end;
  }

  int Decorations::getFoldStateForLine(size_t line) const {
    auto it = std::lower_bound(m_fold_regions_.begin(), m_fold_regions_.end(), line,
                               [](const FoldRegion& r, size_t l) { return r.start_line < l; });
    if (it != m_fold_regions_.end() && it->start_line == line) {
      return it->collapsed ? 2 : 1;
    }
    return 0;
  }

  // Finds the earliest-starting fold region containing `line` in O(log F).
  // Proof: let `idx` be the first index with `prefix_max_end[idx] >= line`.
  // Then `prefix_max_end[idx - 1] < line`, so no region `j < idx` reaches `line`, and necessarily
  // `m_fold_regions_[idx].end_line == prefix_max_end[idx] >= line`. Because `m_fold_regions_` is
  // sorted by `start_line`, `idx` contains `line` iff `m_fold_regions_[idx].start_line <= line`;
  // otherwise every `j >= idx` also has `start_line > line` and no region covers `line`.
  const FoldRegion* Decorations::getFoldRegionForLine(size_t line) const {
    if (m_fold_regions_.empty()) {
      return nullptr;
    }
    auto it = std::lower_bound(m_fold_prefix_max_end_.begin(), m_fold_prefix_max_end_.end(), line);
    if (it == m_fold_prefix_max_end_.end()) {
      return nullptr;
    }
    const size_t idx = static_cast<size_t>(std::distance(m_fold_prefix_max_end_.begin(), it));
    if (m_fold_regions_[idx].start_line <= line) {
      return &m_fold_regions_[idx];
    }
    return nullptr;
  }

  void Decorations::clearFoldRegions() {
    m_fold_regions_.clear();
    m_fold_prefix_max_end_.clear();
    m_collapsed_intervals_.clear();
    m_collapsed_by_end_.clear();
  }
#pragma endregion

  void Decorations::adjustForEdit(const TextRange& old_range, const TextPosition& new_end) {
    EditParams p;
    p.old_start_line = old_range.start.line;
    p.old_start_col = old_range.start.column;
    p.old_end_line = old_range.end.line;
    p.old_end_col = old_range.end.column;
    p.new_end_line = new_end.line;
    p.new_end_col = new_end.column;
    p.old_line_count = p.old_end_line - p.old_start_line;
    p.new_line_count = p.new_end_line - p.old_start_line;
    p.line_delta = static_cast<int64_t>(p.new_end_line) - static_cast<int64_t>(p.old_end_line);

    // StyleSpan (all layers)
    for (size_t li = 0; li < kSpanLayerCount; ++li) {
      adjustRangeLineTree(m_layer_spans_[li], p, [](const StyleSpan& s, uint32_t col, uint32_t len) {
        return StyleSpan{col, len, s.style_id};
      });
    }

    // InlayHint & PhantomText (point decorations)
    adjustPointLineTree(m_inlay_hints_, p);
    adjustPointLineTree(m_phantom_texts_, p);

    // Diagnostic & LinkSpan (range decorations)
    adjustRangeLineTree(m_diagnostics_, p, [](const Diagnostic& d, uint32_t col, uint32_t len) {
      return Diagnostic{col, len, d.severity};
    });
    adjustRangeLineTree(m_links_, p, [](const LinkSpan& l, uint32_t col, uint32_t len) {
      return LinkSpan{col, len, l.target};
    });

    // Line-level sparse trees
    if (p.old_line_count > 0 || p.line_delta != 0) {
      m_gutter_icons_.adjustLinesForEdit(p.old_start_line, p.old_end_line, p.line_delta);
      m_codelens_items_.adjustLinesForEdit(p.old_start_line, p.old_end_line, p.line_delta);
      m_document_highlights_.adjustLinesForEdit(p.old_start_line, p.old_end_line, p.line_delta);
    }

    // Guides
    auto adjustPosition = [&](TextPosition& pos) {
      if (pos.line < p.old_start_line) {
        return;
      }
      if (pos.line > p.old_end_line) {
        pos.line = static_cast<size_t>(static_cast<int64_t>(pos.line) + p.line_delta);
        return;
      }
      if (pos.line == p.old_start_line && pos.column <= p.old_start_col) {
        return;
      }
      pos.line = p.new_end_line;
      pos.column = p.new_end_col;
    };

    for (auto& g : m_indent_guides_) {
      adjustPosition(g.start);
      adjustPosition(g.end);
    }
    for (auto& g : m_bracket_guides_) {
      adjustPosition(g.parent);
      adjustPosition(g.end);
      for (auto& child : g.children) {
        adjustPosition(child);
      }
    }
    for (auto& g : m_flow_guides_) {
      adjustPosition(g.start);
      adjustPosition(g.end);
    }
    for (auto& g : m_separator_guides_) {
      const size_t line = static_cast<size_t>(g.line);
      if (line > p.old_end_line) {
        g.line = static_cast<int32_t>(static_cast<int64_t>(line) + p.line_delta);
      } else if (line > p.old_start_line && line <= p.old_end_line) {
        g.line = static_cast<int32_t>(p.new_end_line);
      }
    }

    // FoldRegion: O(F) in-place compaction + index rebuild
    if (!m_fold_regions_.empty()) {
      size_t write = 0;
      bool needs_sort = false;
      for (size_t i = 0; i < m_fold_regions_.size(); ++i) {
        FoldRegion fr = m_fold_regions_[i];
        if (fr.end_line < p.old_start_line) {
          m_fold_regions_[write++] = fr;
          continue;
        }
        if (fr.start_line > p.old_end_line) {
          fr.start_line = static_cast<size_t>(static_cast<int64_t>(fr.start_line) + p.line_delta);
          fr.end_line = static_cast<size_t>(static_cast<int64_t>(fr.end_line) + p.line_delta);
          m_fold_regions_[write++] = fr;
          continue;
        }
        if (fr.start_line >= p.old_start_line && fr.end_line <= p.old_end_line) {
          continue;
        }
        if (fr.start_line < p.old_start_line) {
          if (fr.end_line <= p.old_end_line) {
            fr.end_line = p.old_start_line;
          } else {
            fr.end_line = static_cast<size_t>(static_cast<int64_t>(fr.end_line) + p.line_delta);
          }
        } else {
          fr.start_line = p.new_end_line;
          fr.end_line = static_cast<size_t>(static_cast<int64_t>(fr.end_line) + p.line_delta);
          needs_sort = true;
        }
        if (fr.start_line < fr.end_line) {
          if (write > 0 && (m_fold_regions_[write - 1].start_line > fr.start_line
                            || (m_fold_regions_[write - 1].start_line == fr.start_line
                                && m_fold_regions_[write - 1].end_line > fr.end_line))) {
            needs_sort = true;
          }
          m_fold_regions_[write++] = fr;
        }
      }
      m_fold_regions_.resize(write);
      if (needs_sort) {
        std::sort(m_fold_regions_.begin(), m_fold_regions_.end(), [](const FoldRegion& a, const FoldRegion& b) {
          if (a.start_line != b.start_line) {
            return a.start_line < b.start_line;
          }
          return a.end_line < b.end_line;
        });
      }
      rebuildFoldIndices_();
    }
  }
#pragma endregion
}
