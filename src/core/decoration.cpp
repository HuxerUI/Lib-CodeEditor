//
// Created by Scave on 2025/12/10.
//
#include <algorithm>
#include <cstring>
#include <limits>
#include <queue>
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

    uint32_t adjustColumn(uint32_t col, const EditParams& p) {
      return static_cast<uint32_t>(p.new_end_col + (col - p.old_end_col));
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

    template <typename T>
    void adjustRangeVectorSingleLine(Vector<T>& spans, const EditParams& p) {
      size_t write = 0;
      for (size_t i = 0; i < spans.size(); ++i) {
        T& item = spans[i];
        const uint32_t span_end = item.column + item.length;
        if (span_end <= p.old_start_col) {
          if (write != i) {
            spans[write] = std::move(item);
          }
          ++write;
        } else if (item.column >= p.old_end_col) {
          item.column = adjustColumn(item.column, p);
          if (write != i) {
            spans[write] = std::move(item);
          }
          ++write;
        } else if (item.column >= p.old_start_col && span_end <= p.old_end_col) {
          // Fully deleted by the edit.
        } else if (item.column < p.old_start_col && span_end > p.old_end_col) {
          const uint32_t deleted = static_cast<uint32_t>(p.old_end_col - p.old_start_col);
          const uint32_t inserted = static_cast<uint32_t>(p.new_end_col - p.old_start_col);
          item.length = item.length - deleted + inserted;
          if (write != i) {
            spans[write] = std::move(item);
          }
          ++write;
        } else if (item.column < p.old_start_col) {
          item.length = static_cast<uint32_t>(p.old_start_col) - item.column;
          if (write != i) {
            spans[write] = std::move(item);
          }
          ++write;
        } else {
          const uint32_t tail = span_end - static_cast<uint32_t>(p.old_end_col);
          item.column = static_cast<uint32_t>(p.new_end_col);
          item.length = tail;
          if (write != i) {
            spans[write] = std::move(item);
          }
          ++write;
        }
      }
      spans.resize(write);
    }

    template <typename T, typename MakeTailFn>
    Vector<T> collectRangeTailFromEndLine(const Vector<T>& end_spans, const EditParams& p, MakeTailFn&& make_tail) {
      Vector<T> appended_tail;
      for (const auto& span : end_spans) {
        if (span.column >= p.old_end_col) {
          T copy = span;
          copy.column = static_cast<uint32_t>(p.new_end_col + (span.column - p.old_end_col));
          appended_tail.push_back(std::move(copy));
        } else if (span.column + span.length > p.old_end_col) {
          const uint32_t tail_len = (span.column + span.length) - static_cast<uint32_t>(p.old_end_col);
          appended_tail.push_back(make_tail(span, static_cast<uint32_t>(p.new_end_col), tail_len));
        }
      }
      return appended_tail;
    }

    template <typename T>
    void truncateRangeVectorAtStart(Vector<T>& start_spans, size_t old_start_col, Vector<T>& appended_tail) {
      size_t write = 0;
      for (size_t i = 0; i < start_spans.size(); ++i) {
        T& item = start_spans[i];
        const uint32_t span_end = item.column + item.length;
        if (span_end <= old_start_col) {
          if (write != i) {
            start_spans[write] = std::move(item);
          }
          ++write;
        } else if (item.column < old_start_col) {
          item.length = static_cast<uint32_t>(old_start_col) - item.column;
          if (write != i) {
            start_spans[write] = std::move(item);
          }
          ++write;
        }
      }
      start_spans.resize(write);
      for (auto& item : appended_tail) {
        start_spans.push_back(std::move(item));
      }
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
        adjustRangeVectorSingleLine(*spans, p);
        if (spans->empty()) {
          tree.erase(p.old_start_line);
        }
        return;
      }

      Vector<T> appended_tail;
      if (p.old_end_line != p.old_start_line) {
        if (const Vector<T>* end_spans = tree.find(p.old_end_line)) {
          appended_tail = collectRangeTailFromEndLine(*end_spans, p, make_tail);
        }
      }

      Vector<T>* start_spans = tree.findMut(p.old_start_line);
      if (start_spans != nullptr) {
        truncateRangeVectorAtStart(*start_spans, p.old_start_col, appended_tail);
        if (start_spans->empty()) {
          tree.erase(p.old_start_line);
        }
      } else if (!appended_tail.empty()) {
        tree.set(p.old_start_line, std::move(appended_tail));
      }

      tree.adjustLinesForEdit(p.old_start_line, p.old_end_line, p.line_delta);
    }

    template <typename Entry>
    void refreshSpanLineEntryMetadata(Entry& entry) {
      uint32_t max_len = 0;
      bool sorted = true;
      bool non_overlapping = true;
      uint32_t prev_col = 0;
      uint64_t prev_end = 0;
      for (size_t i = 0; i < entry.spans.size(); ++i) {
        const StyleSpan& s = entry.spans[i];
        if (s.length > max_len) {
          max_len = s.length;
        }
        if (i > 0) {
          if (s.column < prev_col) {
            sorted = false;
            non_overlapping = false;
          } else if (static_cast<uint64_t>(s.column) < prev_end) {
            non_overlapping = false;
          }
        }
        prev_col = s.column;
        const uint64_t end = static_cast<uint64_t>(s.column) + s.length;
        if (end > prev_end) {
          prev_end = end;
        }
      }
      entry.max_length = max_len;
      entry.is_sorted = sorted;
      entry.is_non_overlapping = sorted && non_overlapping;
    }

    template <typename Entry>
    void adjustSpanLineTree(SparseLineTree<Entry>& tree, const EditParams& p) {
      if (tree.empty()) {
        return;
      }
      auto make_tail = [](const StyleSpan& s, uint32_t col, uint32_t len) {
        return StyleSpan{col, len, s.style_id};
      };
      if (p.old_line_count == 0 && p.new_line_count == 0) {
        Entry* entry = tree.findMut(p.old_start_line);
        if (entry == nullptr) {
          return;
        }
        adjustRangeVectorSingleLine(entry->spans, p);
        if (entry->spans.empty()) {
          tree.erase(p.old_start_line);
        } else {
          refreshSpanLineEntryMetadata(*entry);
        }
        return;
      }

      Vector<StyleSpan> appended_tail;
      if (p.old_end_line != p.old_start_line) {
        if (const Entry* end_entry = tree.find(p.old_end_line)) {
          appended_tail = collectRangeTailFromEndLine(end_entry->spans, p, make_tail);
        }
      }

      Entry* start_entry = tree.findMut(p.old_start_line);
      if (start_entry != nullptr) {
        truncateRangeVectorAtStart(start_entry->spans, p.old_start_col, appended_tail);
        if (start_entry->spans.empty()) {
          tree.erase(p.old_start_line);
        } else {
          refreshSpanLineEntryMetadata(*start_entry);
        }
      } else if (!appended_tail.empty()) {
        Entry entry;
        entry.spans = std::move(appended_tail);
        refreshSpanLineEntryMetadata(entry);
        tree.set(p.old_start_line, std::move(entry));
      }

      tree.adjustLinesForEdit(p.old_start_line, p.old_end_line, p.line_delta);
    }

    void appendCoalescedSpan(Vector<StyleSpan>& out, uint64_t seg_start, uint64_t seg_end, uint32_t style_id) {
      if (seg_end <= seg_start) {
        return;
      }
      if (!out.empty() && out.back().style_id == style_id
          && static_cast<uint64_t>(out.back().column) + out.back().length == seg_start) {
        out.back().length += static_cast<uint32_t>(seg_end - seg_start);
      } else {
        out.push_back({static_cast<uint32_t>(seg_start), static_cast<uint32_t>(seg_end - seg_start), style_id});
      }
    }

    // Clip one layer's spans to [col_start, col_end). When sorted, any span overlapping col_start
    // must begin at or after (col_start - max_length), so lower_bound skips all earlier spans in O(log S).
    template <typename Entry>
    void collectClippedLayerSpans(const Entry& entry, uint64_t col_start, uint64_t col_end, Vector<StyleSpan>& out) {
      const Vector<StyleSpan>& src = entry.spans;
      if (src.empty() || col_start >= col_end) {
        return;
      }
      size_t i = 0;
      if (entry.is_sorted) {
        const uint64_t search_col = col_start > entry.max_length ? (col_start - entry.max_length) : 0;
        auto it = std::lower_bound(src.begin(), src.end(), search_col,
                                   [](const StyleSpan& s, uint64_t col) { return static_cast<uint64_t>(s.column) < col; });
        i = static_cast<size_t>(std::distance(src.begin(), it));
      }
      for (; i < src.size(); ++i) {
        const StyleSpan& s = src[i];
        if (entry.is_sorted && static_cast<uint64_t>(s.column) >= col_end) {
          break;
        }
        if (s.length == 0) {
          continue;
        }
        const uint64_t s_start = s.column;
        const uint64_t s_end = s_start + s.length;
        const uint64_t cs = std::max(s_start, col_start);
        const uint64_t ce = std::min(s_end, col_end);
        if (ce > cs) {
          out.push_back({static_cast<uint32_t>(cs), static_cast<uint32_t>(ce - cs), s.style_id});
        }
      }
    }

    // Fast O(K) k-way event sweep when every active layer is sorted and non-overlapping.
    // Resolves style precedence from highest layer (OVERLAY) down to lowest (SYNTAX).
    Vector<StyleSpan> sweepNonOverlappingLayers(
        const std::array<const Vector<StyleSpan>*, kSpanLayerCount>& layer_spans) {
      std::array<size_t, kSpanLayerCount> pos{};
      auto advance_layer = [&](size_t li, uint64_t cur) {
        const Vector<StyleSpan>* vec = layer_spans[li];
        if (vec == nullptr) {
          return;
        }
        size_t& p = pos[li];
        const size_t n = vec->size();
        while (p < n) {
          const StyleSpan& s = (*vec)[p];
          if (s.length == 0 || static_cast<uint64_t>(s.column) + s.length <= cur) {
            ++p;
          } else {
            break;
          }
        }
      };

      constexpr uint64_t kInf = std::numeric_limits<uint64_t>::max();
      uint64_t cur = kInf;
      size_t reserve_hint = 0;
      for (size_t li = 0; li < kSpanLayerCount; ++li) {
        advance_layer(li, 0);
        if (layer_spans[li] != nullptr && pos[li] < layer_spans[li]->size()) {
          cur = std::min<uint64_t>(cur, (*layer_spans[li])[pos[li]].column);
          reserve_hint += layer_spans[li]->size();
        }
      }
      if (cur == kInf) {
        return {};
      }

      Vector<StyleSpan> result;
      result.reserve(reserve_hint);

      while (true) {
        for (size_t li = 0; li < kSpanLayerCount; ++li) {
          advance_layer(li, cur);
        }

        bool found = false;
        uint32_t winning_style = 0;
        uint64_t next_start = kInf;
        for (int li = static_cast<int>(kSpanLayerCount) - 1; li >= 0; --li) {
          const size_t uli = static_cast<size_t>(li);
          const Vector<StyleSpan>* vec = layer_spans[uli];
          if (vec == nullptr || pos[uli] >= vec->size()) {
            continue;
          }
          const StyleSpan& s = (*vec)[pos[uli]];
          if (s.column <= cur) {
            if (!found) {
              winning_style = s.style_id;
              found = true;
            }
          } else {
            next_start = std::min<uint64_t>(next_start, s.column);
          }
        }

        if (!found) {
          if (next_start == kInf) {
            break;
          }
          cur = next_start;
          continue;
        }

        uint64_t next_event = kInf;
        for (size_t li = 0; li < kSpanLayerCount; ++li) {
          const Vector<StyleSpan>* vec = layer_spans[li];
          if (vec == nullptr || pos[li] >= vec->size()) {
            continue;
          }
          const StyleSpan& s = (*vec)[pos[li]];
          if (s.column <= cur) {
            next_event = std::min<uint64_t>(next_event, static_cast<uint64_t>(s.column) + s.length);
          } else {
            next_event = std::min<uint64_t>(next_event, s.column);
          }
        }

        appendCoalescedSpan(result, cur, next_event, winning_style);
        cur = next_event;
      }

      return result;
    }

    // General O(K log K) fallback for unsorted or intra-layer overlapping spans.
    // A per-layer min-heap keyed by original caller index preserves exact first-match tie-breaking
    // within a layer while resolving cross-layer priority (OVERLAY > SEMANTIC > SYNTAX).
    template <typename Entry>
    Vector<StyleSpan> mergeGeneralLayers(const std::array<const Entry*, kSpanLayerCount>& found_layers,
                                         bool clip_range, uint64_t col_start, uint64_t col_end) {
      struct IndexedSpan {
        uint64_t start{0};
        uint64_t end{0};
        uint32_t style_id{0};
        size_t orig_idx{0};
      };
      struct ActiveSpan {
        size_t orig_idx{0};
        uint64_t end{0};
        uint32_t style_id{0};
      };
      struct ActiveSpanGreater {
        bool operator()(const ActiveSpan& a, const ActiveSpan& b) const {
          return a.orig_idx > b.orig_idx;
        }
      };

      std::array<Vector<IndexedSpan>, kSpanLayerCount> layer_items;
      Vector<uint64_t> splits;
      for (size_t li = 0; li < kSpanLayerCount; ++li) {
        const Entry* entry = found_layers[li];
        if (entry == nullptr) {
          continue;
        }
        const Vector<StyleSpan>& src = entry->spans;
        size_t i = 0;
        if (clip_range && entry->is_sorted) {
          const uint64_t search_col = col_start > entry->max_length ? (col_start - entry->max_length) : 0;
          auto it = std::lower_bound(src.begin(), src.end(), search_col,
                                     [](const StyleSpan& s, uint64_t col) { return static_cast<uint64_t>(s.column) < col; });
          i = static_cast<size_t>(std::distance(src.begin(), it));
        }
        for (; i < src.size(); ++i) {
          const StyleSpan& s = src[i];
          if (clip_range && entry->is_sorted && static_cast<uint64_t>(s.column) >= col_end) {
            break;
          }
          if (s.length == 0) {
            continue;
          }
          uint64_t cs = s.column;
          uint64_t ce = cs + s.length;
          if (clip_range) {
            cs = std::max(cs, col_start);
            ce = std::min(ce, col_end);
          }
          if (ce > cs) {
            layer_items[li].push_back({cs, ce, s.style_id, i});
            splits.push_back(cs);
            splits.push_back(ce);
          }
        }
        std::sort(layer_items[li].begin(), layer_items[li].end(),
                  [](const IndexedSpan& a, const IndexedSpan& b) {
                    if (a.start != b.start) {
                      return a.start < b.start;
                    }
                    return a.orig_idx < b.orig_idx;
                  });
      }

      if (splits.empty()) {
        return {};
      }
      std::sort(splits.begin(), splits.end());
      splits.erase(std::unique(splits.begin(), splits.end()), splits.end());

      std::array<size_t, kSpanLayerCount> cursors{};
      std::array<std::priority_queue<ActiveSpan, Vector<ActiveSpan>, ActiveSpanGreater>, kSpanLayerCount> heaps;

      Vector<StyleSpan> result;
      result.reserve(splits.size());
      for (size_t i = 0; i + 1 < splits.size(); ++i) {
        const uint64_t seg_start = splits[i];
        const uint64_t seg_end = splits[i + 1];
        if (seg_start >= seg_end) {
          continue;
        }
        for (size_t li = 0; li < kSpanLayerCount; ++li) {
          const Vector<IndexedSpan>& items = layer_items[li];
          size_t& cur = cursors[li];
          auto& heap = heaps[li];
          while (cur < items.size() && items[cur].start <= seg_start) {
            if (items[cur].end > seg_start) {
              heap.push({items[cur].orig_idx, items[cur].end, items[cur].style_id});
            }
            ++cur;
          }
          while (!heap.empty() && heap.top().end <= seg_start) {
            heap.pop();
          }
        }

        uint32_t found_style_id = 0;
        bool found = false;
        for (int li = static_cast<int>(kSpanLayerCount) - 1; li >= 0; --li) {
          const auto& heap = heaps[static_cast<size_t>(li)];
          if (!heap.empty()) {
            found_style_id = heap.top().style_id;
            found = true;
            break;
          }
        }
        if (found) {
          appendCoalescedSpan(result, seg_start, seg_end, found_style_id);
        }
      }

      return result;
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
        for (auto it = items->begin(); it != items->end();) {
          if (it->column <= p.old_start_col) {
            // A point at the insertion column stays before the inserted text.
            ++it;
          } else if (it->column < p.old_end_col) {
            it = items->erase(it);
          } else {
            it->column = adjustColumn(it->column, p);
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

  LineLayoutDecorations Decorations::getLineLayoutDecorationsInRange(size_t line, size_t col_start, size_t col_end,
                                                                     bool include_end_points) const {
    LineLayoutDecorations decorations;
    if (col_end > col_start) {
      decorations.spans = getMergedLineSpansInRange(line, col_start, col_end);
    }

    const Vector<LinkSpan>& links = getLineLinks(line);
    if (!links.empty() && col_end > col_start) {
      for (const auto& l : links) {
        if (l.length == 0) {
          continue;
        }
        const size_t l_start = l.column;
        const size_t l_end = static_cast<size_t>(l.column) + l.length;
        const size_t cs = std::max(l_start, col_start);
        const size_t ce = std::min(l_end, col_end);
        if (ce > cs) {
          decorations.links.push_back({static_cast<uint32_t>(cs), static_cast<uint32_t>(ce - cs), l.target});
        }
      }
    }

    const Vector<InlayHint>& hints = getLineInlayHints(line);
    if (!hints.empty()) {
      for (const auto& h : hints) {
        const bool in_range = include_end_points ? (h.column >= col_start && h.column <= col_end)
                                                 : (h.column >= col_start && h.column < col_end);
        if (in_range) {
          decorations.inlay_hints.push_back(h);
        }
      }
    }

    const Vector<PhantomText>& phantoms = getLinePhantomTexts(line);
    if (!phantoms.empty()) {
      for (const auto& p : phantoms) {
        const bool in_range = include_end_points ? (p.column >= col_start && p.column <= col_end)
                                                 : (p.column >= col_start && p.column < col_end);
        if (in_range) {
          decorations.phantom_texts.push_back(p);
        }
      }
    }

    return decorations;
  }

  void Decorations::setLineSpans(size_t line, SpanLayer layer, Vector<StyleSpan>&& spans) {
    const size_t idx = static_cast<size_t>(layer);
    if (idx >= kSpanLayerCount) {
      return;
    }
    if (spans.empty()) {
      m_layer_spans_[idx].erase(line);
    } else {
      SpanLineEntry entry;
      entry.spans = std::move(spans);
      refreshSpanLineEntryMetadata(entry);
      m_layer_spans_[idx].set(line, std::move(entry));
    }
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

  void Decorations::setLineBackground(size_t line, CoreLineBackground background) {
    if (background.isEmpty()) {
      m_line_backgrounds_.erase(line);
      return;
    }
    m_line_backgrounds_.set(line, background);
  }

  const Vector<StyleSpan>& Decorations::getLineSpans(size_t line, SpanLayer layer) const {
    const size_t idx = static_cast<size_t>(layer);
    if (idx >= kSpanLayerCount) {
      return kEmptySpans;
    }
    const SpanLineEntry* found = m_layer_spans_[idx].find(line);
    return found != nullptr ? found->spans : kEmptySpans;
  }

  Vector<StyleSpan> Decorations::mergeLineSpans_(size_t line, bool clip_range, uint64_t col_start,
                                                 uint64_t col_end) const {
    if (clip_range && col_start >= col_end) {
      return {};
    }

    std::array<const SpanLineEntry*, kSpanLayerCount> found_layers{};
    size_t non_empty_count = 0;
    const SpanLineEntry* single_layer = nullptr;
    bool all_non_overlapping = true;
    for (size_t i = 0; i < kSpanLayerCount; ++i) {
      if (const SpanLineEntry* entry = m_layer_spans_[i].find(line); entry != nullptr && !entry->spans.empty()) {
        found_layers[i] = entry;
        single_layer = entry;
        ++non_empty_count;
        if (!entry->is_non_overlapping) {
          all_non_overlapping = false;
        }
      }
    }
    if (non_empty_count == 0) {
      return {};
    }
    if (non_empty_count == 1) {
      if (!clip_range) {
        return single_layer->spans;
      }
      Vector<StyleSpan> clipped;
      collectClippedLayerSpans(*single_layer, col_start, col_end, clipped);
      return clipped;
    }

    if (all_non_overlapping) {
      std::array<Vector<StyleSpan>, kSpanLayerCount> clipped_storage;
      std::array<const Vector<StyleSpan>*, kSpanLayerCount> layer_ptrs{};
      size_t active_layers = 0;
      for (size_t i = 0; i < kSpanLayerCount; ++i) {
        if (found_layers[i] == nullptr) {
          continue;
        }
        if (clip_range) {
          collectClippedLayerSpans(*found_layers[i], col_start, col_end, clipped_storage[i]);
          if (!clipped_storage[i].empty()) {
            layer_ptrs[i] = &clipped_storage[i];
            ++active_layers;
          }
        } else {
          layer_ptrs[i] = &found_layers[i]->spans;
          ++active_layers;
        }
      }
      if (active_layers == 0) {
        return {};
      }
      return sweepNonOverlappingLayers(layer_ptrs);
    }

    return mergeGeneralLayers(found_layers, clip_range, col_start, col_end);
  }

  Vector<StyleSpan> Decorations::getMergedLineSpans(size_t line) const {
    return mergeLineSpans_(line, false, 0, std::numeric_limits<uint64_t>::max());
  }

  Vector<StyleSpan> Decorations::getMergedLineSpansInRange(size_t line, size_t col_start, size_t col_end) const {
    return mergeLineSpans_(line, true, static_cast<uint64_t>(col_start), static_cast<uint64_t>(col_end));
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

  CoreLineBackground Decorations::getLineBackground(size_t line) const {
    const CoreLineBackground* found = m_line_backgrounds_.find(line);
    return found != nullptr ? *found : CoreLineBackground{};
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
    m_line_backgrounds_.erase(line);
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

  void Decorations::clearLineBackgrounds() {
    m_line_backgrounds_.clear();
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
    m_line_backgrounds_.clear();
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

  FoldRegionsChange Decorations::setFoldRegions(Vector<FoldRegion>&& regions) {
    if (regions.empty() && m_fold_regions_.empty()) {
      return {false, false};
    }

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

    // Short-circuit unchanged fold sets so async decoration refreshes do not rebuild fold indices
    // or flush wrapped layout heights unnecessarily.
    if (m_fold_regions_ == old_regions) {
      return {false, false};
    }

    Vector<std::pair<size_t, size_t>> old_collapsed;
    for (const auto& r : old_regions) {
      if (r.collapsed) {
        old_collapsed.emplace_back(r.start_line, r.end_line);
      }
    }
    Vector<std::pair<size_t, size_t>> new_collapsed;
    for (const auto& r : m_fold_regions_) {
      if (r.collapsed) {
        new_collapsed.emplace_back(r.start_line, r.end_line);
      }
    }

    rebuildFoldIndices_();
    return {true, old_collapsed != new_collapsed};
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

  bool Decorations::unfoldRegionsOverlapping(size_t start_line, size_t end_line, bool include_headers,
                                              Vector<CollapsedFoldInterval>* previously_hidden) {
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
      // Navigation to a header only needs its ancestors to be visible.
      if (!include_headers && fr.start_line == end_line) continue;
      if (fr.collapsed && start_line <= fr.end_line && end_line >= fr.start_line) {
        fr.collapsed = false;
        unfolded = true;
      }
    }
    if (unfolded) {
      // Ordinary edits check for enclosing folds too. Transfer intervals only when a fold actually opens.
      if (previously_hidden) *previously_hidden = std::move(m_collapsed_intervals_);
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
      adjustSpanLineTree(m_layer_spans_[li], p);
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
      m_line_backgrounds_.adjustLinesForEdit(p.old_start_line, p.old_end_line, p.line_delta);
      m_codelens_items_.adjustLinesForEdit(p.old_start_line, p.old_end_line, p.line_delta);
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
