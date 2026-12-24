//
// Created by Scave on 2025/12/7.
//
#include <cmath>
#include <algorithm>
#include <limits>
#include "core/diff.h"
#include "core/layout.h"
#include "core/utility.h"
#include "logging.h"
#include "text_boundary.hpp"

namespace huxerui::codeeditor {
  namespace {
    uint32_t phantomContinuationRows(const Vector<PhantomText>& items) {
      uint32_t rows = 0;
      for (const auto& item : items) {
        // The renderer emits a continuation only when there is text after the newline.
        for (size_t pos = item.text.find('\n'); pos != U8String::npos && pos + 1 < item.text.size();
             pos = item.text.find('\n', pos + 1)) {
          ++rows;
        }
      }
      return rows;
    }

    bool isSourceTextRun(const VisualRun& run) {
      return run.type == VisualRunType::TEXT || run.type == VisualRunType::LINK || run.type == VisualRunType::TAB;
    }

    size_t runSourceLine(const VisualLine& visual_line, const VisualRun& run) {
      return run.source_line == kVisualRunOwnerLine ? visual_line.logical_line : run.source_line;
    }
  }

#pragma region[Class: TextLayout]
  TextLayout::TextLayout(const SharedPtr<CoreTextMeasurer>& measurer, const TextStyleRegistry& text_styles)
      : m_measurer_(measurer),
        m_text_styles_(text_styles) {
    resetMeasurer();
  }

  void TextLayout::loadDocument(const SharedPtr<CoreDocument>& document) {
    m_document_ = document;
    m_diff_state_ = nullptr;
    updateGutterMetrics_();
    clearLayoutCache_();
    m_known_long_lines_.clear();
    m_phantom_rows_.clear();
    m_max_line_width_ = 0.0;
    m_max_width_line_ = SIZE_MAX;
    m_max_width_dirty_ = false;
    if (m_document_ != nullptr) {
      syncNonDefaultRows_();
      // Seed initial max width estimate from the first screenful of lines in O(1) so immediate
      // horizontal setScroll / gotoPosition calls before the first render frame are not clamped to 0.
      const size_t sample_count = std::min<size_t>(32, m_document_->getLineCount());
      const double char_adv = static_cast<double>(std::max(1.0f, m_number_width_ > 0.0f ? m_number_width_ : 8.0f));
      for (size_t i = 0; i < sample_count; ++i) {
        const double est_w = static_cast<double>(m_document_->getLineColumns(i)) * char_adv;
        if (est_w > m_max_line_width_) {
          m_max_line_width_ = est_w;
          m_max_width_line_ = i;
        }
      }
    } else {
      m_height_tree_.clear();
    }
  }

  void TextLayout::setDiffPresentation(const DiffPresentation* diff_state) {
    m_diff_state_ = diff_state;
    updateGutterMetrics_();
    resetLayout();
  }

  void TextLayout::setViewport(const Size& viewport) {
    const bool width_changed = m_viewport_.width != viewport.width;
    const bool initialized = !isValidViewportSize(m_viewport_) && isValidViewportSize(viewport);
    m_viewport_ = viewport;
    if (initialized && m_wrap_mode_ != WrapMode::NONE) {
      resetLayout();
    } else if (width_changed) {
      onTextAreaWidthChanged_();
    }
  }

  void TextLayout::setViewState(const ViewState& view_state) {
    m_view_state_ = view_state;
  }

  void TextLayout::setWrapMode(WrapMode mode) {
    if (m_wrap_mode_ != mode) {
      m_wrap_mode_ = mode;
      resetLayout();
    }
  }

  void TextLayout::setRenderLineBreaks(bool enabled) {
    if (m_render_line_breaks_ != enabled) {
      m_render_line_breaks_ = enabled;
      clearLayoutCache_();
    }
  }

  void TextLayout::setTabSize(uint32_t tab_size) {
    if (tab_size < 1) tab_size = 1;
    if (m_tab_size_ != tab_size) {
      m_tab_size_ = tab_size;
      if (m_wrap_mode_ == WrapMode::NONE) invalidateAllLines();
      else resetLayout();
    }
  }

  uint32_t TextLayout::getTabSize() const {
    return m_tab_size_;
  }

  CachedLineLayout* TextLayout::findCachedLine_(size_t line) {
    auto it = m_layout_index_.find(line);
    if (it == m_layout_index_.end()) {
      return nullptr;
    }
    m_layout_lru_.splice(m_layout_lru_.begin(), m_layout_lru_, it->second);
    return &it->second->second;
  }

  CachedLineLayout& TextLayout::storeCachedLine_(size_t line, CachedLineLayout&& entry) {
    auto it = m_layout_index_.find(line);
    if (it != m_layout_index_.end()) {
      it->second->second = std::move(entry);
      m_layout_lru_.splice(m_layout_lru_.begin(), m_layout_lru_, it->second);
      return it->second->second;
    }
    m_layout_lru_.emplace_front(line, std::move(entry));
    m_layout_index_.emplace(line, m_layout_lru_.begin());
    if (m_layout_lru_.size() > kLayoutCacheCapacity) {
      const size_t evicted = m_layout_lru_.back().first;
      m_layout_index_.erase(evicted);
      m_layout_lru_.pop_back();
    }
    return m_layout_lru_.front().second;
  }

  void TextLayout::clearLayoutCache_() {
    m_layout_index_.clear();
    m_layout_lru_.clear();
  }

  bool TextLayout::isLineHidden_(size_t line) const {
    if (m_document_ == nullptr) {
      return false;
    }
    return m_document_->getDecorations().isLineHidden(line)
           || (m_diff_state_ != nullptr && m_diff_state_->isLineCollapsedHidden(line));
  }

  size_t TextLayout::computeVirtualWrapChunkCols_() const {
    const float char_adv = std::max(1.0f, m_number_width_ > 0.0f ? m_number_width_ : 8.0f);
    const float text_area_w = std::max(char_adv * 16.0f, m_viewport_.width - m_layout_metrics_.textAreaX());
    return std::max<size_t>(32, static_cast<size_t>(std::floor(text_area_w / char_adv)));
  }

  uint32_t TextLayout::estimateDefaultVisualRows_(size_t line) const {
    if (m_document_ == nullptr || line >= m_document_->getLineCount()) {
      return 0;
    }
    if (isLineHidden_(line)) {
      return 0;
    }
    if (m_diff_state_ != nullptr && m_diff_state_->collapsed_at_line.contains(line)) {
      return 1;
    }
    uint32_t rows = 1;
    if (m_wrap_mode_ != WrapMode::NONE && isValidViewportSize(m_viewport_)) {
      const size_t total_cols = m_document_->getLineColumns(line);
      if (total_cols > kLongLineColumnThreshold) {
        const size_t chunk_cols = computeVirtualWrapChunkCols_();
        const size_t total_chunks = std::max<size_t>(1, (total_cols + chunk_cols - 1) / chunk_cols);
        rows = static_cast<uint32_t>(total_chunks);
      }
    }
    // Virtualized lines render a slice without CodeLens or phantom continuation rows.
    const auto& decorations = m_document_->getDecorations();
    uint32_t extra = decorations.getLineCodeLens(line).empty() ? 0 : 1;
    if (decorations.hasPhantomTexts()) extra += phantomRows_(line, decorations.getLinePhantomTexts(line));
    if (extra && m_document_->getLineColumns(line) <= kLongLineColumnThreshold) rows += extra;
    if (m_diff_state_ != nullptr) {
      if (const auto it = m_diff_state_->removed_before_line.find(line);
          it != m_diff_state_->removed_before_line.end()) {
        rows += static_cast<uint32_t>(it->second.size());
      }
      if (const auto it = m_diff_state_->spacers_before_line.find(line);
          it != m_diff_state_->spacers_before_line.end()) {
        rows += static_cast<uint32_t>(it->second);
      }
      if (line + 1 == m_document_->getLineCount()) {
        rows += static_cast<uint32_t>(m_diff_state_->removed_after_last_line.size());
        rows += static_cast<uint32_t>(m_diff_state_->spacers_after_last_line);
      }
    }
    return rows;
  }

  void TextLayout::syncNonDefaultRows_() {
    if (m_document_ == nullptr) {
      m_height_tree_.clear();
      return;
    }
    const size_t line_count = m_document_->getLineCount();
    m_height_tree_.resetUniform(line_count, 1);
    if (line_count == 0) {
      return;
    }

    applyRowEstimates_(false);

    if (m_wrap_mode_ != WrapMode::NONE && isValidViewportSize(m_viewport_)) {
      // Seed virtual heights before the first frame. For large documents, only revisit known
      // long lines and discover others as they enter the viewport.
      constexpr size_t kMaxDirectLongLineScan = 4096;
      if (line_count <= kMaxDirectLongLineScan) {
        m_known_long_lines_.clear();
        for (size_t line = 0; line < line_count; ++line) {
          if (m_document_->getLineColumns(line) > kLongLineColumnThreshold) {
            m_known_long_lines_.insert(line);
            if (!isLineHidden_(line)) {
              m_height_tree_.setLineRows(line, estimateDefaultVisualRows_(line));
            }
          }
        }
      } else if (!m_known_long_lines_.empty()) {
        for (auto it = m_known_long_lines_.begin(); it != m_known_long_lines_.end();) {
          const size_t line = *it;
          if (line >= line_count || m_document_->getLineColumns(line) <= kLongLineColumnThreshold) {
            it = m_known_long_lines_.erase(it);
            continue;
          }
          if (!isLineHidden_(line)) {
            m_height_tree_.setLineRows(line, estimateDefaultVisualRows_(line));
          }
          ++it;
        }
      }
    }
  }

  void TextLayout::applyRowEstimates_(bool preserve_measured) {
    const size_t line_count = m_height_tree_.totalLines();
    // Newly exposed lines start at one row. During a fold update, skip hidden lines (zero rows)
    // and preserve any measured heights above that baseline.
    const auto seed = [&](size_t line) {
      if (!preserve_measured || m_height_tree_.getLineRows(line) == 1) {
        m_height_tree_.setLineRows(line, estimateDefaultVisualRows_(line));
      }
    };
    const Decorations& decorations = m_document_->getDecorations();
    for (const CollapsedFoldInterval& iv : decorations.getCollapsedIntervals()) {
      if (iv.hidden_start < line_count) {
        const size_t end = std::min(iv.hidden_end, line_count - 1);
        m_height_tree_.setRangeRows(iv.hidden_start, end - iv.hidden_start + 1, 0);
      }
    }

    if (m_diff_state_ != nullptr) {
      for (const auto& [start_line, banner] : m_diff_state_->collapsed_at_line) {
        if (banner.end_line > start_line && start_line + 1 < line_count) {
          const size_t hidden_end = std::min(banner.end_line, line_count - 1);
          m_height_tree_.setRangeRows(start_line + 1, hidden_end - start_line, 0);
        }
      }
      for (const auto& [line, removed] : m_diff_state_->removed_before_line) {
        if (line < line_count && !removed.empty()) {
          seed(line);
        }
      }
      for (const auto& [line, spacers] : m_diff_state_->spacers_before_line) {
        if (line < line_count && spacers > 0) {
          seed(line);
        }
      }
      if (m_diff_state_->removed_after_last_line.size() > 0 || m_diff_state_->spacers_after_last_line > 0) {
        seed(line_count - 1);
      }
    }

    decorations.forEachCodeLens([&](size_t line, const auto&) { seed(line); });
    decorations.forEachPhantomText([&](size_t line, const auto&) { seed(line); });
  }

  void TextLayout::observeLineWidth_(size_t line, double width) {
    if (width > m_max_line_width_) {
      m_max_line_width_ = width;
      m_max_width_line_ = line;
      m_max_width_dirty_ = false;
    } else if (line == m_max_width_line_ && width < m_max_line_width_) {
      m_max_width_dirty_ = true;
    }
  }

  void TextLayout::recomputeMaxWidthFromCache_() {
    double best = 0.0;
    size_t best_line = SIZE_MAX;
    for (const auto& [line, cached] : m_layout_lru_) {
      if (cached.measured_width > best) {
        best = cached.measured_width;
        best_line = line;
      }
    }
    m_max_line_width_ = best;
    m_max_width_line_ = best_line;
    m_max_width_dirty_ = false;
  }

  // Ultra-long lines (> kLongLineColumnThreshold) cache only an overscanned slice around the current
  // viewport (+-256 columns horizontally in NONE mode, or +-16 wrapped chunks vertically in wrap mode).
  // Re-layout is triggered only once scrolling leaves the cached overscan window.
  bool TextLayout::isCachedLongLineWindowValid_(const CachedLineLayout& cached, size_t line) const {
    if (!cached.is_long_line) {
      return true;
    }
    const float char_adv = std::max(1.0f, cached.char_advance);
    if (!cached.is_virtual_wrap) {
      const double vis_start_f = std::max(0.0, m_view_state_.scroll_x / char_adv);
      const double vis_end_f =
          std::min(static_cast<double>(cached.total_columns),
                   (m_view_state_.scroll_x + std::max(1.0f, m_viewport_.width)) / char_adv);
      const size_t vis_start = static_cast<size_t>(std::floor(vis_start_f));
      const size_t vis_end = static_cast<size_t>(std::ceil(vis_end_f));
      return vis_start >= cached.window_start_col && vis_end <= cached.window_end_col;
    }
    const double line_h = std::max(1.0, static_cast<double>(getLineHeight()));
    const double line_start_y = getLineStartY(line);
    const double prefix_h = static_cast<double>(cached.wrap_prefix_rows) * line_h;
    const size_t total_chunks = std::max<size_t>(1, (cached.total_columns + cached.wrap_chunk_cols - 1) / cached.wrap_chunk_cols);
    const double rel_top = std::max(0.0, m_view_state_.scroll_y - line_start_y - prefix_h);
    const double rel_bot = std::max(0.0, (m_view_state_.scroll_y + m_viewport_.height) - line_start_y - prefix_h);
    const size_t req_first = std::min(total_chunks - 1, static_cast<size_t>(std::floor(rel_top / line_h)));
    const size_t req_last = std::min(total_chunks - 1, static_cast<size_t>(std::ceil(rel_bot / line_h)));
    return req_first >= cached.wrap_first_chunk && req_last <= cached.wrap_last_chunk;
  }

  void TextLayout::layoutLongLine_(size_t index, size_t total_cols, CachedLineLayout& out_cached,
                                   CachedLineLayout* prev_cached) {
    const float line_height = getLineHeight();
    const float char_adv = std::max(1.0f, m_number_width_ > 0.0f ? m_number_width_ : 8.0f);
    out_cached.is_long_line = true;
    out_cached.total_columns = total_cols;
    out_cached.char_advance = char_adv;

    // Build diff rows preceding the visible slice.
    float local_y = 0.0f;
    size_t prefix_rows = 0;
    if (m_diff_state_ != nullptr) {
      if (const auto cit = m_diff_state_->collapsed_at_line.find(index);
          cit != m_diff_state_->collapsed_at_line.end()) {
        layoutLineIntoVisualLines(index, {}, out_cached.visual_lines);
        out_cached.visual_rows = static_cast<uint32_t>(std::max<size_t>(1, out_cached.visual_lines.size()));
        out_cached.measured_width = 0.0;
        for (const auto& vl : out_cached.visual_lines) {
          double w = 0.0;
          for (const auto& r : vl.runs) w += r.width;
          out_cached.measured_width = std::max(out_cached.measured_width, w);
        }
        return;
      }
      if (const auto it = m_diff_state_->removed_before_line.find(index);
          it != m_diff_state_->removed_before_line.end()) {
        for (size_t idx = 0; idx < it->second.size(); ++idx) {
          VisualLine diff_vl;
          buildRemovedDiffVisualLine(index, prefix_rows++, local_y, it->second[idx], diff_vl);
          out_cached.visual_lines.push_back(std::move(diff_vl));
          local_y += line_height;
        }
      }
      if (const auto sit = m_diff_state_->spacers_before_line.find(index);
          sit != m_diff_state_->spacers_before_line.end()) {
        for (size_t sp = 0; sp < sit->second; ++sp) {
          VisualLine spacer_vl = {index, prefix_rows++};
          spacer_vl.line_number_position = {m_layout_metrics_.line_number_margin, local_y};
          spacer_vl.kind = VisualLineKind::DIFF_SPACER;
          spacer_vl.owns_gutter_semantics = false;
          spacer_vl.line_number = -1;
          spacer_vl.secondary_line_number = -1;
          spacer_vl.interaction_position = {index, 0};
          out_cached.visual_lines.push_back(std::move(spacer_vl));
          local_y += line_height;
        }
      }
    }

    if (m_wrap_mode_ == WrapMode::NONE) {
      out_cached.is_virtual_wrap = false;
      const double vis_start_f = std::max(0.0, (m_view_state_.scroll_x / char_adv) - 256.0);
      size_t req_start = std::min(total_cols, static_cast<size_t>(std::floor(vis_start_f)));
      const size_t req_span = static_cast<size_t>(std::ceil(std::max(1.0f, m_viewport_.width) / char_adv)) + 512;
      size_t req_end = std::min(total_cols, req_start + req_span);

      U16String slice_text = m_document_->getLineSliceU16(index, req_start, req_end - req_start);
      // Trim partial surrogate pairs from the overscan before mapping decorations and run positions.
      if (!slice_text.empty() && UnicodeUtil::isTrailSurrogate(slice_text.front())) {
        slice_text.erase(0, 1);
        ++req_start;
      }
      if (!slice_text.empty() && UnicodeUtil::isLeadSurrogate(slice_text.back())) {
        slice_text.pop_back();
        --req_end;
      }

      LineLayoutDecorations slice_deco = m_document_->getDecorations().getLineLayoutDecorationsInRange(
          index, req_start, req_end, req_end == total_cols);
      const uint32_t shift = static_cast<uint32_t>(req_start);
      for (auto& s : slice_deco.spans) {
        s.column -= shift;
      }
      for (auto& l : slice_deco.links) {
        l.column -= shift;
      }
      for (auto& h : slice_deco.inlay_hints) {
        h.column -= shift;
      }
      for (auto& p : slice_deco.phantom_texts) {
        p.column -= shift;
      }

      Vector<VisualRun> runs;
      buildLineRuns(index, slice_text, slice_deco, runs);
      float local_x = 0.0f;
      for (VisualRun& run : runs) {
        run.column += req_start;
        run.x = local_x;
        local_x += run.width;
      }

      VisualLine vl = {index, prefix_rows};
      vl.line_number_position = {m_layout_metrics_.line_number_margin, local_y};
      vl.kind = VisualLineKind::CONTENT;
      vl.owns_gutter_semantics = true;
      vl.runs = std::move(runs);
      out_cached.visual_lines.push_back(std::move(vl));

      out_cached.window_start_col = req_start;
      out_cached.window_end_col = req_end;
      out_cached.window_base_x = static_cast<double>(req_start) * static_cast<double>(char_adv);
      out_cached.measured_width =
          std::max(out_cached.window_base_x + static_cast<double>(local_x),
                   static_cast<double>(total_cols) * static_cast<double>(char_adv));
      out_cached.visual_rows = static_cast<uint32_t>(out_cached.visual_lines.size());
      return;
    }

    // Virtual chunked soft-wrap for ultra-long lines: O(viewport_rows) instead of O(line_len).
    m_known_long_lines_.insert(index);
    out_cached.is_virtual_wrap = true;
    out_cached.wrap_prefix_rows = prefix_rows;
    const float text_area_w = std::max(char_adv * 16.0f, m_viewport_.width - m_layout_metrics_.textAreaX());
    const size_t chunk_cols = computeVirtualWrapChunkCols_();
    const size_t total_chunks = std::max<size_t>(1, (total_cols + chunk_cols - 1) / chunk_cols);
    out_cached.wrap_chunk_cols = chunk_cols;
    out_cached.visual_rows = static_cast<uint32_t>(prefix_rows + total_chunks);

    // Update height tree BEFORE reading `getLineStartY` so the document vertical position and
    // scroll range reflect this line's full virtual wrapped height immediately.
    m_height_tree_.setLineRows(index, out_cached.visual_rows);

    const double line_start_y = getLineStartY(index);
    const double prefix_h = static_cast<double>(prefix_rows) * static_cast<double>(line_height);
    const double rel_top = std::max(0.0, m_view_state_.scroll_y - line_start_y - prefix_h);
    const double rel_bot = std::max(0.0, (m_view_state_.scroll_y + m_viewport_.height) - line_start_y - prefix_h);
    const size_t vis_first = std::min(total_chunks - 1, static_cast<size_t>(std::floor(rel_top / line_height)));
    const size_t vis_last = std::min(total_chunks - 1, static_cast<size_t>(std::ceil(rel_bot / line_height)));
    // Overscan +-16 chunks (~half a screen above/below) to amortize sliding-window rebuilds during scroll.
    const size_t pad = 16;
    const size_t first_chunk = (vis_first > pad) ? (vis_first - pad) : 0;
    const size_t last_chunk = std::min(total_chunks - 1, vis_last + pad);

    out_cached.wrap_first_chunk = first_chunk;
    out_cached.wrap_last_chunk = last_chunk;
    out_cached.measured_width = text_area_w;
    out_cached.visual_lines.reserve(prefix_rows + (last_chunk - first_chunk + 1));

    auto is_range_sorted_non_overlapping = [](const auto& items) {
      uint64_t prev_end = 0;
      for (const auto& item : items) {
        if (static_cast<uint64_t>(item.column) < prev_end) {
          return false;
        }
        prev_end = static_cast<uint64_t>(item.column) + item.length;
      }
      return true;
    };
    auto is_points_sorted = [](const auto& items) {
      uint32_t prev_col = 0;
      for (size_t i = 0; i < items.size(); ++i) {
        if (i > 0 && items[i].column < prev_col) {
          return false;
        }
        prev_col = items[i].column;
      }
      return true;
    };

    // Fetch text and clipped decorations once per contiguous missing chunk range, then slice
    // across chunks with monotonic cursors instead of re-querying Decorations per chunk.
    LineLayoutDecorations slice_deco;
    auto build_chunk_range = [&](size_t range_first, size_t range_last) {
      if (range_first > range_last) {
        return;
      }
      const size_t seg_start = range_first * chunk_cols;
      const size_t seg_end = std::min(total_cols, (range_last + 1) * chunk_cols);
      const size_t fetch_end = std::min(total_cols, seg_end + 1);
      const U16String seg_text = m_document_->getLineSliceU16(index, seg_start, fetch_end - seg_start);
      const LineLayoutDecorations range_deco = m_document_->getDecorations().getLineLayoutDecorationsInRange(
          index, seg_start, fetch_end, fetch_end == total_cols);

      const bool spans_fast = is_range_sorted_non_overlapping(range_deco.spans);
      const bool links_fast = is_range_sorted_non_overlapping(range_deco.links);
      const bool hints_fast = is_points_sorted(range_deco.inlay_hints);
      const bool phantoms_fast = is_points_sorted(range_deco.phantom_texts);

      size_t span_cursor = 0;
      size_t link_cursor = 0;
      size_t hint_cursor = 0;
      size_t phantom_cursor = 0;

      for (size_t chunk_idx = range_first; chunk_idx <= range_last; ++chunk_idx) {
        size_t c_start = chunk_idx * chunk_cols;
        size_t c_end = std::min(total_cols, c_start + chunk_cols);
        // Keep supplementary-plane surrogate pairs intact across virtual soft-wrap chunk boundaries:
        // a pair straddling a boundary stays wholly in the preceding chunk and is skipped by the next.
        if (c_start > 0 && c_start < c_end) {
          const size_t start_off = c_start - seg_start;
          if (start_off < seg_text.size() && UnicodeUtil::isTrailSurrogate(seg_text[start_off])) {
            ++c_start;
          }
        }
        if (c_end < total_cols && c_end > c_start) {
          const size_t last_off = c_end - 1 - seg_start;
          const size_t next_off = c_end - seg_start;
          if (next_off < seg_text.size() && UnicodeUtil::isLeadSurrogate(seg_text[last_off]) &&
              UnicodeUtil::isTrailSurrogate(seg_text[next_off])) {
            ++c_end;
          }
        }
        const bool include_chunk_end = (c_end == total_cols);
        const size_t rel_off = c_start - seg_start;
        const size_t rel_len = (rel_off < seg_text.size()) ? std::min(c_end - c_start, seg_text.size() - rel_off) : 0;
        const U16String slice_text = seg_text.substr(rel_off, rel_len);

        slice_deco.spans.clear();
        slice_deco.links.clear();
        slice_deco.inlay_hints.clear();
        slice_deco.phantom_texts.clear();

        if (!range_deco.spans.empty()) {
          if (spans_fast) {
            while (span_cursor < range_deco.spans.size()
                   && static_cast<size_t>(range_deco.spans[span_cursor].column) + range_deco.spans[span_cursor].length
                          <= c_start) {
              ++span_cursor;
            }
            for (size_t j = span_cursor; j < range_deco.spans.size(); ++j) {
              const auto& s = range_deco.spans[j];
              if (s.column >= c_end) {
                break;
              }
              const size_t s_start = s.column;
              const size_t s_end = static_cast<size_t>(s.column) + s.length;
              const size_t cs = std::max(s_start, c_start);
              const size_t ce = std::min(s_end, c_end);
              if (ce > cs) {
                slice_deco.spans.push_back(
                    {static_cast<uint32_t>(cs - c_start), static_cast<uint32_t>(ce - cs), s.style_id});
              }
            }
          } else {
            for (const auto& s : range_deco.spans) {
              const size_t s_start = s.column;
              const size_t s_end = static_cast<size_t>(s.column) + s.length;
              const size_t cs = std::max(s_start, c_start);
              const size_t ce = std::min(s_end, c_end);
              if (ce > cs) {
                slice_deco.spans.push_back(
                    {static_cast<uint32_t>(cs - c_start), static_cast<uint32_t>(ce - cs), s.style_id});
              }
            }
          }
        }

        if (!range_deco.links.empty()) {
          if (links_fast) {
            while (link_cursor < range_deco.links.size()
                   && static_cast<size_t>(range_deco.links[link_cursor].column) + range_deco.links[link_cursor].length
                          <= c_start) {
              ++link_cursor;
            }
            for (size_t j = link_cursor; j < range_deco.links.size(); ++j) {
              const auto& l = range_deco.links[j];
              if (l.column >= c_end) {
                break;
              }
              const size_t l_start = l.column;
              const size_t l_end = static_cast<size_t>(l.column) + l.length;
              const size_t cs = std::max(l_start, c_start);
              const size_t ce = std::min(l_end, c_end);
              if (ce > cs) {
                slice_deco.links.push_back(
                    {static_cast<uint32_t>(cs - c_start), static_cast<uint32_t>(ce - cs), l.target});
              }
            }
          } else {
            for (const auto& l : range_deco.links) {
              const size_t l_start = l.column;
              const size_t l_end = static_cast<size_t>(l.column) + l.length;
              const size_t cs = std::max(l_start, c_start);
              const size_t ce = std::min(l_end, c_end);
              if (ce > cs) {
                slice_deco.links.push_back(
                    {static_cast<uint32_t>(cs - c_start), static_cast<uint32_t>(ce - cs), l.target});
              }
            }
          }
        }

        if (!range_deco.inlay_hints.empty()) {
          if (hints_fast) {
            while (hint_cursor < range_deco.inlay_hints.size() && range_deco.inlay_hints[hint_cursor].column < c_start) {
              ++hint_cursor;
            }
            for (size_t j = hint_cursor; j < range_deco.inlay_hints.size(); ++j) {
              const auto& h = range_deco.inlay_hints[j];
              if (include_chunk_end ? (h.column > c_end) : (h.column >= c_end)) {
                break;
              }
              InlayHint copy = h;
              copy.column = static_cast<uint32_t>(h.column - c_start);
              slice_deco.inlay_hints.push_back(std::move(copy));
            }
          } else {
            for (const auto& h : range_deco.inlay_hints) {
              const bool in_chunk = include_chunk_end ? (h.column >= c_start && h.column <= c_end)
                                                      : (h.column >= c_start && h.column < c_end);
              if (in_chunk) {
                InlayHint copy = h;
                copy.column = static_cast<uint32_t>(h.column - c_start);
                slice_deco.inlay_hints.push_back(std::move(copy));
              }
            }
          }
        }

        if (!range_deco.phantom_texts.empty()) {
          if (phantoms_fast) {
            while (phantom_cursor < range_deco.phantom_texts.size()
                   && range_deco.phantom_texts[phantom_cursor].column < c_start) {
              ++phantom_cursor;
            }
            for (size_t j = phantom_cursor; j < range_deco.phantom_texts.size(); ++j) {
              const auto& p = range_deco.phantom_texts[j];
              if (include_chunk_end ? (p.column > c_end) : (p.column >= c_end)) {
                break;
              }
              PhantomText copy = p;
              copy.column = static_cast<uint32_t>(p.column - c_start);
              slice_deco.phantom_texts.push_back(std::move(copy));
            }
          } else {
            for (const auto& p : range_deco.phantom_texts) {
              const bool in_chunk = include_chunk_end ? (p.column >= c_start && p.column <= c_end)
                                                      : (p.column >= c_start && p.column < c_end);
              if (in_chunk) {
                PhantomText copy = p;
                copy.column = static_cast<uint32_t>(p.column - c_start);
                slice_deco.phantom_texts.push_back(std::move(copy));
              }
            }
          }
        }

        Vector<VisualRun> runs;
        buildLineRuns(index, slice_text, slice_deco, runs);
        float local_x = 0.0f;
        for (VisualRun& run : runs) {
          run.column += c_start;
          run.x = local_x;
          local_x += run.width;
        }

        VisualLine vl = {index, prefix_rows + chunk_idx};
        vl.line_number_position = {m_layout_metrics_.line_number_margin,
                                   static_cast<float>(prefix_rows + chunk_idx) * line_height};
        vl.kind = VisualLineKind::CONTENT;
        vl.owns_gutter_semantics = (chunk_idx == 0);
        vl.runs = std::move(runs);
        out_cached.visual_lines.push_back(std::move(vl));
      }
    };

    // When scrolling shifts the virtual-wrap window without changing wrap geometry, move
    // overlapping VisualLines out of prev_cached and rebuild only newly exposed edge chunks.
    const bool can_reuse =
        prev_cached != nullptr && prev_cached->is_long_line && prev_cached->is_virtual_wrap
        && prev_cached->wrap_chunk_cols == chunk_cols && prev_cached->total_columns == total_cols
        && prev_cached->wrap_prefix_rows == prefix_rows && prev_cached->char_advance == char_adv
        && prev_cached->wrap_first_chunk <= prev_cached->wrap_last_chunk
        && prev_cached->visual_lines.size()
               == prefix_rows + (prev_cached->wrap_last_chunk - prev_cached->wrap_first_chunk + 1);

    if (can_reuse) {
      const size_t reuse_first = std::max(first_chunk, prev_cached->wrap_first_chunk);
      const size_t reuse_last = std::min(last_chunk, prev_cached->wrap_last_chunk);
      if (reuse_first <= reuse_last) {
        if (first_chunk < reuse_first) {
          build_chunk_range(first_chunk, reuse_first - 1);
        }
        for (size_t chunk_idx = reuse_first; chunk_idx <= reuse_last; ++chunk_idx) {
          const size_t prev_slot = prefix_rows + (chunk_idx - prev_cached->wrap_first_chunk);
          VisualLine reused = std::move(prev_cached->visual_lines[prev_slot]);
          reused.line_number_position = {m_layout_metrics_.line_number_margin,
                                         static_cast<float>(prefix_rows + chunk_idx) * line_height};
          out_cached.visual_lines.push_back(std::move(reused));
        }
        if (reuse_last < last_chunk) {
          build_chunk_range(reuse_last + 1, last_chunk);
        }
        return;
      }
    }

    build_chunk_range(first_chunk, last_chunk);
  }

  const CachedLineLayout& TextLayout::layoutLine(size_t index) {
    if (m_document_ == nullptr || index >= m_document_->getLineCount()) {
      return m_empty_cached_layout_;
    }

    if (isLineHidden_(index)) {
      m_height_tree_.setLineRows(index, 0);
      invalidateLine(index);
      return m_empty_cached_layout_;
    }

    CachedLineLayout* cached = findCachedLine_(index);
    if (cached != nullptr && isCachedLongLineWindowValid_(*cached, index)) {
      return *cached;
    }

    CachedLineLayout entry;
    const size_t line_cols = m_document_->getLineColumns(index);
    if (line_cols > kLongLineColumnThreshold) {
      layoutLongLine_(index, line_cols, entry, cached);
    } else {
      const U16String& line_text = m_document_->getLineU16TextRef(index);
      layoutLineIntoVisualLines(index, line_text, entry.visual_lines);

      if (m_document_->getDecorations().getFoldStateForLine(index) == 2 && !entry.visual_lines.empty()) {
        appendFoldTailRuns(index, line_text.length(), entry);
      }

      if (m_render_line_breaks_) {
        appendLineBreakRun(index, entry);
      }

      entry.visual_rows = static_cast<uint32_t>(entry.visual_lines.size());
      double max_w = 0.0;
      for (const VisualLine& vl : entry.visual_lines) {
        double w = 0.0;
        for (const VisualRun& run : vl.runs) {
          w += run.width;
        }
        max_w = std::max(max_w, w);
      }
      entry.measured_width = max_w;
    }

    m_height_tree_.setLineRows(index, entry.visual_rows);
    observeLineWidth_(index, entry.measured_width);
    return storeCachedLine_(index, std::move(entry));
  }

  VisibleLineInfo TextLayout::layoutVisibleLines(EditorRenderModel& model) {
    PERF_TIMER("layoutVisibleLines");
    if (!isValidViewportSize(m_viewport_) || m_document_ == nullptr) {
      return {};
    }
    if (m_document_->getLineCount() == 0) {
      return {};
    }
    const bool show_dual_numbers = m_layout_metrics_.secondary_line_number_width > 0;
    const bool show_diff_markers = m_layout_metrics_.diff_marker_width > 0;
    VisibleLineInfo visible_line_info = resolveVisibleLines();
    const double scroll_x = m_view_state_.scroll_x;
    const double scroll_y = m_view_state_.scroll_y;
    const bool is_wrap_mode = (m_wrap_mode_ != WrapMode::NONE);
    const float line_height = getLineHeight();
    const float top_padding = (line_height - m_layout_metrics_.font_height) * 0.5f;
    const float split_x = m_layout_metrics_.gutterWidth();
    const float text_area_x = m_layout_metrics_.textAreaX();
    const bool gutter_sticky = m_layout_metrics_.gutter_sticky;
    const float gutter_offset = gutter_sticky ? 0.0f : static_cast<float>(-scroll_x);

    for (size_t i = visible_line_info.first_line; i <= visible_line_info.last_line;) {
      if (isLineHidden_(i)) {
        // Jump across an entire collapsed fold/diff band in O(log K) instead of stepping line-by-line.
        const uint64_t cur_row = m_height_tree_.prefixVisualRows(i);
        if (cur_row >= m_height_tree_.totalVisualRows()) {
          break;
        }
        const size_t next_vis = m_height_tree_.findLineAtVisualRow(cur_row).line;
        if (next_vis <= i) {
          break;
        }
        i = next_vis;
        continue;
      }
      const CachedLineLayout& cached = layoutLine(i);
      const double line_start_y = getLineStartY(i);
      for (const VisualLine& src_line : cached.visual_lines) {
        // Cached visual lines store line-local Y offsets (0, line_height, ...) so edits above never
        // invalidate cached geometry; convert to small viewport-local float only after subtracting scroll_y.
        const double local_y = cached.is_virtual_wrap
                                   ? static_cast<double>(src_line.wrap_index) * static_cast<double>(line_height)
                                   : static_cast<double>(src_line.line_number_position.y);
        const double abs_y = line_start_y + local_y;
        const float screen_y = static_cast<float>(abs_y - scroll_y);
        if (screen_y + line_height < 0.0f || screen_y > m_viewport_.height) {
          continue;
        }
        VisualLine visual_line = src_line;
        const float baseline_y = screen_y + top_padding + m_layout_metrics_.font_ascent;
        visual_line.line_number_position.x += gutter_offset;
        visual_line.line_number_position.y = baseline_y;
        for (VisualRun& run : visual_line.runs) {
          run.y = baseline_y;
          if (is_wrap_mode) run.x += text_area_x;
        }
        if (!is_wrap_mode) {
          cropVisualLineRuns(visual_line, scroll_x, cached.window_base_x);
        }
        if (visual_line.owns_gutter_semantics) {
          visual_line.line_number = static_cast<int32_t>(i + 1);
          if (m_diff_state_ != nullptr) {
            if (show_dual_numbers) {
              const auto sec_it = m_diff_state_->secondary_line_numbers.find(i);
              visual_line.secondary_line_number =
                  (sec_it != m_diff_state_->secondary_line_numbers.end()) ? sec_it->second : -1;
            }
            if (const auto hunk_it = m_diff_state_->line_hunk_index.find(i);
                hunk_it != m_diff_state_->line_hunk_index.end()) {
              visual_line.diff_hunk_index = static_cast<int32_t>(hunk_it->second);
            }
            if (show_diff_markers) {
              if (const auto st_it = m_diff_state_->line_status.find(i); st_it != m_diff_state_->line_status.end()) {
                switch (st_it->second) {
                case DiffLineStatus::ADDED:
                  visual_line.diff_gutter_marker = '+';
                  break;
                case DiffLineStatus::REMOVED:
                  visual_line.diff_gutter_marker = '-';
                  break;
                case DiffLineStatus::MODIFIED:
                  visual_line.diff_gutter_marker = m_diff_state_->unified_mode ? '+' : '~';
                  break;
                case DiffLineStatus::UNCHANGED:
                  break;
                }
              }
            }
          }
          if (m_layout_metrics_.gutter_visible) {
            buildGutterIconRenderItems(i, screen_y, gutter_offset, model.gutter_icons);
            int fs = m_document_->getDecorations().getFoldStateForLine(i);
            visual_line.fold_state = static_cast<FoldState>(fs);
            FoldMarkerRenderItem fold_marker;
            if (buildFoldMarkerRenderItem(i, screen_y, gutter_offset, fold_marker)) {
              model.fold_markers.push_back(std::move(fold_marker));
            }
          }
        }
        if (visual_line.kind != VisualLineKind::CONTENT && visual_line.interaction_position == TextPosition{}) {
          visual_line.interaction_position = {i, 0};
        }
        model.lines.push_back(std::move(visual_line));
      }
      ++i;
    }
    model.split_x = split_x + gutter_offset;
    model.max_gutter_icons = m_layout_metrics_.max_gutter_icons;
    model.dual_line_numbers = show_dual_numbers;
    model.line_number_column_width = m_layout_metrics_.line_number_width;
    model.secondary_line_number_width = m_layout_metrics_.secondary_line_number_width;
    model.diff_marker_width = m_layout_metrics_.diff_marker_width;
    model.scroll_x = scroll_x;
    model.scroll_y = scroll_y;
    model.viewport_size = m_viewport_;
    return visible_line_info;
  }

  void TextLayout::finalizeVisualRuns(EditorRenderModel& model, const VisualRunInput& input) {
    for (VisualLine& visual_line : model.lines) {
      finalizeVisualLineRuns(visual_line, input);
      for (VisualRun& run : visual_line.runs) {
        if (!run.text.empty()) {
          StrUtil::convertUTF16ToUTF8(run.text, run.utf8_text, true);
        } else {
          run.utf8_text.clear();
        }
      }
    }
  }

  CaretHit TextLayout::hitTestPointer(const PointF& screen_point) {
    return hitTestInternal(screen_point, false);
  }

  CaretHit TextLayout::hitTestTextBoundary(const PointF& screen_point) {
    return hitTestInternal(screen_point, true);
  }

  CaretHit TextLayout::hitTestInternal(const PointF& screen_point, bool text_boundary) {
    CaretHit hit;
    hit.position = hitTestPositionInternal(screen_point, text_boundary);
    if (m_document_ == nullptr || m_wrap_mode_ == WrapMode::NONE) {
      return hit;
    }
    const size_t line_count = m_document_->getLineCount();
    if (line_count == 0) {
      return hit;
    }
    const double abs_y = static_cast<double>(screen_point.y) + m_view_state_.scroll_y;
    const size_t hit_line = findHitLine(abs_y);
    if (hit_line >= line_count) {
      return hit;
    }
    const CachedLineLayout& cached = layoutLine(hit_line);
    if (cached.visual_lines.empty()) {
      return hit;
    }
    const double line_start_y = getLineStartY(hit_line);
    const size_t wrap_index = findHitWrapIndex(cached, abs_y, line_start_y, getLineHeight());
    if (wrap_index >= cached.visual_lines.size()) {
      return hit;
    }

    size_t column_min = SIZE_MAX;
    size_t column_max = 0;
    float width = 0;
    if (!getVisualLineTextColumnExtent(cached.visual_lines[wrap_index], hit.position.line, column_min, column_max,
                                       width)) {
      return hit;
    }
    if (wrap_index > 0 && hit.position.column == column_min) {
      hit.affinity = CaretAffinity::DOWNSTREAM;
    } else if (wrap_index + 1 < cached.visual_lines.size() && hit.position.column == column_max) {
      hit.affinity = CaretAffinity::UPSTREAM;
    }
    return hit;
  }

  TextPosition TextLayout::hitTestPositionInternal(const PointF& screen_point, bool text_boundary) {
    PERF_TIMER("hitTest");
    if (m_document_ == nullptr || m_document_->getLineCount() == 0) {
      return {0, 0};
    }

    const double scroll_x = m_view_state_.scroll_x;
    const double scroll_y = m_view_state_.scroll_y;
    const float split_x = m_layout_metrics_.gutterWidth();
    const float text_area_x = m_layout_metrics_.textAreaX();
    const float line_height = getLineHeight();

    const double abs_x = static_cast<double>(screen_point.x - text_area_x) + scroll_x;
    const double abs_y = static_cast<double>(screen_point.y) + scroll_y;

    const size_t hit_line = findHitLine(abs_y);
    const CachedLineLayout& cached = layoutLine(hit_line);
    if (cached.visual_lines.empty()) {
      return {hit_line, 0};
    }
    const double line_start_y = getLineStartY(hit_line);
    const size_t target_wrap = findHitWrapIndex(cached, abs_y, line_start_y, line_height);
    const VisualLine& vl = cached.visual_lines[target_wrap];

    const auto& semantics = getVisualLineSemantics(vl.kind);
    if (text_boundary && semantics.text_boundary != TextBoundaryPolicy::CONTENT) {
      return mapVisualLineToTextBoundary(hit_line, vl);
    }

    if (screen_point.x < split_x) {
      return {hit_line, 0};
    }

    double click_x_doc = (m_wrap_mode_ != WrapMode::NONE) ? static_cast<double>(screen_point.x - text_area_x) : abs_x;
    const float click_x = static_cast<float>(click_x_doc - cached.window_base_x);

    if (click_x_doc <= 0.0 || vl.runs.empty()) {
      if (!vl.runs.empty()) {
        for (const VisualRun& run : vl.runs) {
          if (isSourceTextRun(run)) {
            return {runSourceLine(vl, run), run.column};
          }
          if (run.type == VisualRunType::PHANTOM_TEXT) {
            return {hit_line, run.column};
          }
        }
      }
      return {hit_line, 0};
    }

    if (semantics.pointer_hit != PointerHitPolicy::CONTENT) {
      return mapVisualLineToPointerTarget(hit_line, vl);
    }

    if (cached.is_long_line && !cached.is_virtual_wrap && click_x < 0.0f) {
      const size_t est = static_cast<size_t>(std::max(0.0, std::floor(click_x_doc / std::max(1.0f, cached.char_advance))));
      return {hit_line, std::min(est, cached.total_columns)};
    }

    float run_x = 0.0f;
    for (const VisualRun& run : vl.runs) {
      const float run_right = run_x + run.width;

      if (run.type == VisualRunType::INLAY_HINT || run.type == VisualRunType::PHANTOM_TEXT
          || run.type == VisualRunType::FOLD_PLACEHOLDER || run.type == VisualRunType::CODELENS) {
        run_x = run_right;
        continue;
      }

      if (run.type == VisualRunType::TAB) {
        const size_t source_line = runSourceLine(vl, run);
        if (click_x < run_x + run.width * 0.5f) {
          return {source_line, run.column};
        } else if (click_x < run_right) {
          return {source_line, run.column + 1};
        }
        run_x = run_right;
        continue;
      }

      if (run.type == VisualRunType::NEWLINE) {
        const size_t source_line = runSourceLine(vl, run);
        if (click_x < run_right) {
          return {source_line, run.column};
        }
        run_x = run_right;
        continue;
      }

      if (click_x < run_right || &run == &vl.runs.back()) {
        if (run.text.empty()) {
          run_x = run_right;
          continue;
        }

        float char_x = run_x;
        size_t cluster_start = 0;
        const size_t source_line = runSourceLine(vl, run);

        while (cluster_start < run.text.length()) {
          size_t cluster_end = UnicodeUtil::nextGraphemeBoundaryColumn(run.text, cluster_start);
          if (cluster_end <= cluster_start) {
            break;
          }
          U16String grapheme = run.text.substr(cluster_start, cluster_end - cluster_start);
          float char_width = measureWidth(grapheme, run.style.font_style);
          if (click_x < char_x + char_width * 0.5f) {
            return {source_line, run.column + cluster_start};
          }
          char_x += char_width;
          cluster_start = cluster_end;
        }
        return {source_line, run.column + cluster_start};
      }
      run_x = run_right;
    }

    for (auto it = vl.runs.rbegin(); it != vl.runs.rend(); ++it) {
      if (isSourceTextRun(*it)) {
        return {runSourceLine(vl, *it), it->column + it->length};
      }
    }
    return {hit_line, m_document_->getLineColumns(hit_line)};
  }

  HitTarget TextLayout::hitTestDecoration(const PointF& screen_point) {
    if (m_document_ == nullptr || m_document_->getLineCount() == 0) {
      return {};
    }
    if (screen_point.x < 0.0f || screen_point.y < 0.0f || screen_point.x >= m_viewport_.width
        || screen_point.y >= m_viewport_.height) {
      return {};
    }

    const double scroll_x = m_view_state_.scroll_x;
    const double scroll_y = m_view_state_.scroll_y;
    const float split_x = m_layout_metrics_.gutterWidth();
    const float text_area_x = m_layout_metrics_.textAreaX();
    const float line_height = getLineHeight();
    const double abs_y = static_cast<double>(screen_point.y) + scroll_y;
    const float gutter_offset = m_layout_metrics_.gutter_sticky ? 0.0f : static_cast<float>(-scroll_x);
    const float effective_split_x = m_layout_metrics_.gutter_visible ? (split_x + gutter_offset) : 0.0f;

    const size_t hit_line = findHitLine(abs_y);
    const CachedLineLayout& cached = layoutLine(hit_line);
    const double line_start_y = getLineStartY(hit_line);
    const double line_end_y = line_start_y + static_cast<double>(cached.visual_rows) * static_cast<double>(line_height);
    if (abs_y < line_start_y || abs_y >= line_end_y) {
      return {};
    }

    bool is_content_row = false;
    if (!cached.visual_lines.empty()) {
      const size_t pre_wrap = findHitWrapIndex(cached, abs_y, line_start_y, line_height);
      const VisualLine& pre_vl = cached.visual_lines[pre_wrap];
      if (pre_vl.kind == VisualLineKind::DIFF_COLLAPSED) {
        return HitTarget{HitTargetType::DIFF_COLLAPSED_REGION, hit_line,
                         static_cast<size_t>(std::max(0, pre_vl.diff_region_id))};
      }
      if (pre_vl.kind == VisualLineKind::DIFF_REMOVED) {
        return HitTarget{HitTargetType::DIFF_REMOVED_LINE,
                         static_cast<size_t>(std::max(0, pre_vl.diff_original_line)),
                         static_cast<size_t>(std::max(0, pre_vl.diff_hunk_index))};
      }
      is_content_row = (pre_vl.kind == VisualLineKind::CONTENT);
    }

    if (screen_point.x < effective_split_x) {
      const float gutter_x = screen_point.x - gutter_offset;
      const float line_top_screen = getGutterOwnerTopScreen(cached, line_start_y, scroll_y);
      const float icon_size = m_layout_metrics_.font_height;
      const float item_top = line_top_screen + std::max(0.0f, (line_height - icon_size) * 0.5f);

      const bool show_fold_arrows = m_layout_metrics_.shouldShowFoldArrows();
      const float fold_width = show_fold_arrows ? m_layout_metrics_.foldArrowAreaWidth() : 0.0f;
      const int fold_state = m_document_->getDecorations().getFoldStateForLine(hit_line);
      if (fold_width > 0.0f) {
        const float fold_left = split_x - m_layout_metrics_.line_number_margin - fold_width;
        if (gutter_x >= fold_left) {
          // Reserve the entire fold arrow lane so taps near fold markers never mis-trigger GutterClicked.
          if (fold_state != 0 && screen_point.y >= line_top_screen && screen_point.y < line_top_screen + line_height) {
            return HitTarget{HitTargetType::FOLD_GUTTER, hit_line, 0};
          }
          return {};
        }
      }

      const Vector<GutterIcon>& gutter_icons = m_document_->getDecorations().getLineGutterIcons(hit_line);
      if (!gutter_icons.empty() && icon_size > 0 && screen_point.y >= item_top
          && screen_point.y < item_top + icon_size) {
        if (m_layout_metrics_.max_gutter_icons == 0) {
          const float icon_left = m_layout_metrics_.line_number_margin;
          if (gutter_x >= icon_left && gutter_x < icon_left + icon_size) {
            return HitTarget{HitTargetType::GUTTER_ICON, hit_line, 0, gutter_icons[0].icon_id};
          }
        } else {
          const size_t max_icons =
              std::min(static_cast<size_t>(m_layout_metrics_.max_gutter_icons), gutter_icons.size());
          const float fold_lane_left =
              split_x - m_layout_metrics_.line_number_margin - m_layout_metrics_.foldArrowAreaWidth();
          float icon_right = show_fold_arrows ? fold_lane_left : (split_x - 2.0f);
          for (size_t idx = 0; idx < max_icons; ++idx) {
            const size_t icon_index = max_icons - 1 - idx;
            const float icon_left = icon_right - icon_size;
            if (gutter_x >= icon_left && gutter_x < icon_right) {
              return HitTarget{HitTargetType::GUTTER_ICON, hit_line, 0, gutter_icons[icon_index].icon_id};
            }
            icon_right -= icon_size;
          }
        }
      }

      if (is_content_row) {
        return HitTarget{HitTargetType::GUTTER, hit_line, 0};
      }
      return {};
    }

    if (cached.visual_lines.empty()) {
      return {};
    }
    const size_t target_wrap = findHitWrapIndex(cached, abs_y, line_start_y, line_height);
    const VisualLine& vl = cached.visual_lines[target_wrap];

    const double click_doc_x = (m_wrap_mode_ != WrapMode::NONE)
                                   ? static_cast<double>(screen_point.x - text_area_x)
                                   : (static_cast<double>(screen_point.x - text_area_x) + scroll_x);
    const float click_x = static_cast<float>(click_doc_x - cached.window_base_x);

    float run_x = 0.0f;
    for (const VisualRun& run : vl.runs) {
      const float run_right = run_x + run.width;

      if (run.type == VisualRunType::FOLD_PLACEHOLDER) {
        if (click_x >= run_x && click_x < run_right) {
          return HitTarget{HitTargetType::FOLD_PLACEHOLDER, hit_line, run.column};
        }
      } else if (run.type == VisualRunType::INLAY_HINT) {
        if (click_x >= run_x && click_x < run_right) {
          if (run.color_value != 0) {
            return HitTarget{HitTargetType::INLAY_HINT_COLOR, hit_line, run.column, {}, {}, run.color_value};
          } else if (!run.icon_id.empty()) {
            return HitTarget{HitTargetType::INLAY_HINT_ICON, hit_line, run.column, run.icon_id};
          } else {
            return HitTarget{HitTargetType::INLAY_HINT_TEXT, hit_line, run.column};
          }
        }
      } else if (run.type == VisualRunType::CODELENS) {
        if (click_x >= run_x && click_x < run_right) {
          return HitTarget{HitTargetType::CODELENS, hit_line, run.column, {}, run.command_id};
        }
      } else if (run.type == VisualRunType::LINK) {
        if (click_x >= run_x && click_x < run_right) {
          const size_t source_line = runSourceLine(vl, run);
          const Vector<LinkSpan>& links = m_document_->getDecorations().getLineLinks(source_line);
          for (const LinkSpan& link : links) {
            if (run.column >= link.column && run.column < static_cast<size_t>(link.column) + link.length) {
              return HitTarget{HitTargetType::LINK, source_line, link.column};
            }
          }
        }
      }

      run_x = run_right;
    }

    return {};
  }

  PointF TextLayout::getPositionScreenCoord(const TextPosition& position, CaretAffinity affinity) {
    if (m_document_ == nullptr || position.line >= m_document_->getLineCount()) {
      return {0, 0};
    }

    const double scroll_x = m_view_state_.scroll_x;
    const double scroll_y = m_view_state_.scroll_y;
    const float text_area_x = m_layout_metrics_.textAreaX();
    const size_t line_count = m_document_->getLineCount();

    const size_t line_cols = m_document_->getLineColumns(position.line);
    const size_t target_col = std::min(position.column, line_cols);
    size_t owner_line = position.line;
    if (!resolveSourceVisualOwnerLine(position.line, target_col, target_col, true, owner_line)) {
      const FoldRegion* fold_region = m_document_->getDecorations().getFoldRegionForLine(position.line);
      if (fold_region != nullptr && fold_region->start_line < line_count) {
        return getPositionScreenCoord({fold_region->start_line, m_document_->getLineColumns(fold_region->start_line)});
      }
      return {0, 0};
    }

    const CachedLineLayout& owner_cached = layoutLine(owner_line);
    const double owner_start_y = getLineStartY(owner_line);
    const bool projected = owner_line != position.line;
    const double scroll_offset = (m_wrap_mode_ == WrapMode::NONE) ? scroll_x : 0.0;

    if (owner_cached.is_long_line) {
      if (!owner_cached.is_virtual_wrap) {
        if (target_col >= owner_cached.window_start_col && target_col <= owner_cached.window_end_col) {
          for (const VisualLine& vl : owner_cached.visual_lines) {
            float x_offset = 0;
            if (columnToVisualLineX(vl, position.line, target_col, true, x_offset)) {
              const float sx = static_cast<float>(static_cast<double>(text_area_x)
                                                  + (owner_cached.window_base_x + x_offset) - scroll_offset);
              const float sy = static_cast<float>((owner_start_y + vl.line_number_position.y) - scroll_y);
              return {sx, sy};
            }
          }
        }
        const float sx = static_cast<float>(static_cast<double>(text_area_x)
                                            + static_cast<double>(target_col) * owner_cached.char_advance - scroll_offset);
        const float sy = getGutterOwnerTopScreen(owner_cached, owner_start_y, scroll_y);
        return {sx, sy};
      } else {
        const size_t chunk_cols = std::max<size_t>(1, owner_cached.wrap_chunk_cols);
        const size_t total_chunks = std::max<size_t>(1, (owner_cached.total_columns + chunk_cols - 1) / chunk_cols);
        const size_t target_chunk = std::min(total_chunks - 1, target_col / chunk_cols);
        for (const VisualLine& vl : owner_cached.visual_lines) {
          if (vl.kind == VisualLineKind::CONTENT && vl.wrap_index == owner_cached.wrap_prefix_rows + target_chunk) {
            float x_offset = 0;
            if (columnToVisualLineX(vl, position.line, target_col, true, x_offset)) {
              const double local_y = static_cast<double>(vl.wrap_index) * static_cast<double>(getLineHeight());
              const float sy = static_cast<float>((owner_start_y + local_y) - scroll_y);
              return {text_area_x + x_offset, sy};
            }
          }
        }
        const size_t col_in_chunk = target_col - target_chunk * chunk_cols;
        const double abs_y = owner_start_y
                             + static_cast<double>(owner_cached.wrap_prefix_rows + target_chunk) * getLineHeight();
        return {text_area_x + static_cast<float>(col_in_chunk) * owner_cached.char_advance,
                static_cast<float>(abs_y - scroll_y)};
      }
    }

    if (target_col > 0 || projected) {
      for (const VisualLine& vl : owner_cached.visual_lines) {
        float x_offset = 0;
        const bool allow_line_end = m_wrap_mode_ == WrapMode::NONE || affinity == CaretAffinity::UPSTREAM;
        if (columnToVisualLineX(vl, position.line, target_col, allow_line_end, x_offset)) {
          return {static_cast<float>(static_cast<double>(text_area_x) + x_offset - scroll_offset),
                  static_cast<float>((owner_start_y + vl.line_number_position.y) - scroll_y)};
        }
      }

      for (auto it = owner_cached.visual_lines.rbegin(); it != owner_cached.visual_lines.rend(); ++it) {
        size_t vl_col_min = SIZE_MAX;
        size_t vl_col_max = 0;
        float vl_width = 0;
        if (getVisualLineTextColumnExtent(*it, position.line, vl_col_min, vl_col_max, vl_width)) {
          return {static_cast<float>(static_cast<double>(text_area_x) + vl_width - scroll_offset),
                  static_cast<float>((owner_start_y + it->line_number_position.y) - scroll_y)};
        }
      }

      if (!owner_cached.visual_lines.empty()) {
        const VisualLine& last_vl = owner_cached.visual_lines.back();
        float vl_width = 0;
        for (const VisualRun& run : last_vl.runs) {
          vl_width += run.width;
        }
        return {static_cast<float>(static_cast<double>(text_area_x) + vl_width - scroll_offset),
                static_cast<float>((owner_start_y + last_vl.line_number_position.y) - scroll_y)};
      }
    }

    const float screen_y = getGutterOwnerTopScreen(owner_cached, owner_start_y, scroll_y);
    return {static_cast<float>(static_cast<double>(text_area_x) - scroll_offset), screen_y};
  }

  void TextLayout::resolveColumnXRange(size_t line, size_t col_start, size_t col_end, float& out_x_start,
                                       float& out_x_end) {
    if (m_document_ == nullptr || line >= m_document_->getLineCount()) {
      out_x_start = out_x_end = 0;
      return;
    }

    const double scroll_x = m_view_state_.scroll_x;
    const float text_area_x = m_layout_metrics_.textAreaX();
    const double scroll_offset = (m_wrap_mode_ == WrapMode::NONE) ? scroll_x : 0.0;

    const size_t line_cols = m_document_->getLineColumns(line);
    size_t safe_start = std::min(col_start, line_cols);
    size_t safe_end = std::min(col_end, line_cols);
    if (safe_start > safe_end) std::swap(safe_start, safe_end);

    size_t owner_line = line;
    if (!resolveSourceVisualOwnerLine(line, safe_start, safe_end, true, owner_line)) {
      out_x_start = out_x_end = 0;
      return;
    }

    const CachedLineLayout& cached = layoutLine(owner_line);
    if (cached.is_long_line && !cached.is_virtual_wrap) {
      auto resolveLongCol = [&](size_t col) -> double {
        if (col >= cached.window_start_col && col <= cached.window_end_col) {
          for (const VisualLine& vl : cached.visual_lines) {
            float local_x = 0.0f;
            if (columnToVisualLineX(vl, line, col, true, local_x)) {
              return cached.window_base_x + local_x;
            }
          }
        }
        return static_cast<double>(col) * static_cast<double>(cached.char_advance);
      };
      out_x_start = static_cast<float>(static_cast<double>(text_area_x) + resolveLongCol(safe_start) - scroll_offset);
      out_x_end = static_cast<float>(static_cast<double>(text_area_x) + resolveLongCol(safe_end) - scroll_offset);
      return;
    }

    const bool projected = owner_line != line;
    bool found_start = (!projected && safe_start == 0);
    bool found_end = (!projected && safe_end == 0);
    float x_start = 0;
    float x_end = 0;
    float last_x = 0;
    for (const VisualLine& vl : cached.visual_lines) {
      size_t vl_col_min = SIZE_MAX;
      size_t vl_col_max = 0;
      float vl_width = 0;
      bool has_text = getVisualLineTextColumnExtent(vl, line, vl_col_min, vl_col_max, vl_width);
      if (!has_text) continue;
      last_x = vl_width;

      if (!found_start && safe_start >= vl_col_min && safe_start < vl_col_max) {
        found_start = columnToVisualLineX(vl, line, safe_start, false, x_start);
      }
      if (!found_end && safe_end >= vl_col_min && safe_end <= vl_col_max) {
        found_end = columnToVisualLineX(vl, line, safe_end, true, x_end);
      }
      if (found_start && found_end) break;
    }

    if (!found_start) x_start = last_x;
    if (!found_end) x_end = last_x;

    out_x_start = static_cast<float>(static_cast<double>(text_area_x) + x_start - scroll_offset);
    out_x_end = static_cast<float>(static_cast<double>(text_area_x) + x_end - scroll_offset);
  }

  void TextLayout::getColumnScreenRange(size_t line, size_t col_start, size_t col_end, float& out_x_start,
                                        float& out_x_end, float& out_y) {
    resolveColumnXRange(line, col_start, col_end, out_x_start, out_x_end);
    out_y = getPositionScreenCoord({line, col_start}).y;
  }

  void TextLayout::getColumnSelectionRects(size_t line, size_t col_start, size_t col_end, float rect_height,
                                           Vector<Rect>& out_rects) {
    if (m_document_ == nullptr || line >= m_document_->getLineCount()) return;

    const size_t line_cols = m_document_->getLineColumns(line);
    size_t safe_start = std::min(col_start, line_cols);
    size_t safe_end = std::min(col_end, line_cols);
    if (safe_start > safe_end) std::swap(safe_start, safe_end);
    if (safe_start == safe_end) return;

    size_t owner_line = line;
    if (!resolveSourceVisualOwnerLine(line, safe_start, safe_end, true, owner_line)) {
      return;
    }

    const CachedLineLayout& cached = layoutLine(owner_line);
    const double owner_start_y = getLineStartY(owner_line);
    const double scroll_x = m_view_state_.scroll_x;
    const double scroll_y = m_view_state_.scroll_y;
    const float text_area_x = m_layout_metrics_.textAreaX();
    const double scroll_offset = (m_wrap_mode_ == WrapMode::NONE) ? scroll_x : 0.0;

    for (const VisualLine& vl : cached.visual_lines) {
      size_t vl_col_min = SIZE_MAX;
      size_t vl_col_max = 0;
      float vl_width = 0;
      bool has_text = getVisualLineTextColumnExtent(vl, line, vl_col_min, vl_col_max, vl_width);
      if (!has_text) continue;

      size_t intersect_start = std::max(safe_start, vl_col_min);
      size_t intersect_end = std::min(safe_end, vl_col_max);
      if (intersect_start >= intersect_end) continue;

      float x_start = 0;
      float x_end = 0;
      bool found_start = columnToVisualLineX(vl, line, intersect_start, false, x_start);
      bool found_end = columnToVisualLineX(vl, line, intersect_end, true, x_end);
      if (!found_start) x_start = vl_width;
      if (!found_end) x_end = vl_width;

      const double local_y = cached.is_virtual_wrap
                                 ? static_cast<double>(vl.wrap_index) * static_cast<double>(getLineHeight())
                                 : static_cast<double>(vl.line_number_position.y);
      Rect rect;
      rect.x = static_cast<float>(static_cast<double>(text_area_x) + cached.window_base_x + x_start - scroll_offset);
      rect.y = static_cast<float>((owner_start_y + local_y) - scroll_y);
      rect.width = x_end - x_start;
      rect.height = rect_height;
      out_rects.push_back(rect);
    }
  }

  float TextLayout::getLineHeight() const {
    return m_layout_metrics_.font_height * m_layout_metrics_.line_spacing_mult + m_layout_metrics_.line_spacing_add;
  }

  double TextLayout::getContentHeight() {
    if (m_document_ == nullptr) {
      return 0.0;
    }
    return static_cast<double>(m_height_tree_.totalVisualRows()) * static_cast<double>(getLineHeight());
  }

  double TextLayout::getMaxLineWidth() {
    if (m_max_width_dirty_) {
      // An empty cache is not evidence that a horizontally scrolled document became narrow.
      const size_t widest = m_max_width_line_;
      recomputeMaxWidthFromCache_();
      if (m_view_state_.scroll_x > 0 && m_document_ && widest < m_document_->getLineCount()) {
        layoutLine(widest);
        if (m_max_line_width_ < m_view_state_.scroll_x + m_viewport_.width - m_layout_metrics_.textAreaX()) {
          resolveVisibleLines();
        }
      }
    }
    return m_max_line_width_;
  }

  ScrollBounds TextLayout::getScrollBounds() {
    ScrollBounds bounds;
    bounds.text_area_x = m_layout_metrics_.textAreaX();
    bounds.text_area_width = std::max(0.0f, m_viewport_.width - bounds.text_area_x);

    if (m_document_ == nullptr || !isValidViewportSize(m_viewport_)) {
      return bounds;
    }

    bounds.content_height = getContentHeight();
    bounds.max_scroll_y = std::max(0.0, bounds.content_height - static_cast<double>(m_viewport_.height) * 0.25);

    if (m_wrap_mode_ == WrapMode::NONE) {
      const double max_w = getMaxLineWidth();
      bounds.content_width = max_w;
      const double extra = m_layout_metrics_.gutter_sticky ? 0.0 : static_cast<double>(bounds.text_area_x);
      bounds.max_scroll_x =
          std::max(0.0, max_w - static_cast<double>(bounds.text_area_width) + static_cast<double>(getLineHeight()) * 2.0 + extra);
    } else {
      bounds.content_width = static_cast<double>(bounds.text_area_width);
      bounds.max_scroll_x = 0.0;
    }

    return bounds;
  }

  void TextLayout::clampScroll(double& scroll_x, double& scroll_y) {
    if (m_document_ == nullptr || !isValidViewportSize(m_viewport_)) return;

    ScrollBounds bounds = getScrollBounds();
    scroll_y = std::clamp(scroll_y, 0.0, bounds.max_scroll_y);
    scroll_x = std::clamp(scroll_x, 0.0, bounds.max_scroll_x);
  }

  void TextLayout::normalizeViewState(ViewState& view_state) {
    clampScroll(view_state.scroll_x, view_state.scroll_y);
    setViewState(view_state);
  }

  TextLayout::ViewportAnchor TextLayout::captureViewportAnchor() const {
    const double y = m_view_state_.scroll_y;
    if (y <= 0 || !isValidViewportSize(m_viewport_)) return {};
    const size_t line = findLineAtDocumentY(y);
    const bool virtual_wrap = m_wrap_mode_ != WrapMode::NONE && m_known_long_lines_.contains(line);
    return {line, y - getLineStartY(line), virtual_wrap ? computeVirtualWrapChunkCols_() : 0};
  }

  void TextLayout::restoreViewportAnchor(ViewState& view_state, const ViewportAnchor& anchor) {
    if (view_state.scroll_y > 0 && isValidViewportSize(m_viewport_)) {
      double offset = anchor.offset;
      if (anchor.chunk_cols) {
        // Map the first visible column to the new chunk, retaining its fractional row offset.
        const double height = std::max(1.0, static_cast<double>(getLineHeight()));
        const size_t row = static_cast<size_t>(offset / height);
        const size_t new_row = row * anchor.chunk_cols / computeVirtualWrapChunkCols_();
        offset += (static_cast<double>(new_row) - row) * height;
      }
      view_state.scroll_y = getLineStartY(anchor.line) + offset;
    }
    normalizeViewState(view_state);
  }

  void TextLayout::resetMeasurer() {
    PERF_TIMER("resetMeasurer");
    m_text_widths_.clear();
    m_prev_text_widths_.clear();
    invalidateAllLines();
    CoreFontMetrics metrics = m_measurer_->getFontMetrics();
    m_layout_metrics_.font_height = metrics.descent - metrics.ascent;
    m_layout_metrics_.font_ascent = -metrics.ascent;
    static constexpr std::string_view test_chars = "iIl1!.,;:W0@";
    static constexpr size_t test_chars_len = test_chars.size();
    float widths[test_chars_len];
    float sum = 0;
    for (size_t i = 0; i < test_chars_len; i++) {
      widths[i] = m_measurer_->measureWidth(test_chars.substr(i, 1), FONT_STYLE_NORMAL);
      sum += widths[i];
    }
    float average = sum / test_chars_len;
    float variance = 0;
    for (float w : widths) {
      variance += pow(w - average, 2);
    }
    float std_dev = sqrt(variance / test_chars_len);
    float tolerance = 0.5f;
    m_is_monospace_ = std_dev < tolerance;
    LOGD("m_is_monospace_: %s", m_is_monospace_ ? "true" : "false");
    m_number_width_ = m_measurer_->measureWidth("9", FONT_STYLE_NORMAL);
    m_space_width_ = m_measurer_->measureWidth(" ", FONT_STYLE_NORMAL);
    updateGutterMetrics_();
    m_layout_metrics_.inlay_hint_padding = std::round(m_layout_metrics_.font_height * 0.15f);
    m_layout_metrics_.inlay_hint_margin = std::round(m_layout_metrics_.font_height * 0.1f);
  }

  LayoutMetrics& TextLayout::getLayoutMetrics() {
    return m_layout_metrics_;
  }

  void TextLayout::setGutterMetrics(const LayoutMetrics& metrics) {
    const float old_x = m_layout_metrics_.textAreaX();
    m_layout_metrics_ = metrics;
    if (old_x != m_layout_metrics_.textAreaX()) onTextAreaWidthChanged_();
  }

  void TextLayout::syncGutter() {
    const float old_x = m_layout_metrics_.textAreaX();
    updateGutterMetrics_();
    if (old_x != m_layout_metrics_.textAreaX()) onTextAreaWidthChanged_();
  }

  void TextLayout::updateGutterMetrics_() {
    if (!m_document_) return;
    m_layout_metrics_.has_fold_regions = !m_document_->getDecorations().getFoldRegions().empty();
    m_layout_metrics_.line_number_width = computeLineNumberWidth();
    const bool show_dual_numbers = m_diff_state_ != nullptr && m_diff_state_->show_dual_line_numbers;
    const bool show_diff_markers = m_diff_state_ != nullptr && m_diff_state_->show_gutter_markers;
    m_layout_metrics_.secondary_line_number_width =
        show_dual_numbers ? (m_layout_metrics_.line_number_width + m_number_width_ * 0.8f) : 0.0f;
    m_layout_metrics_.diff_marker_width = show_diff_markers ? (m_number_width_ * 1.4f) : 0.0f;
  }

  void TextLayout::onTextAreaWidthChanged_() {
    // Normal lines keep their measured heights until visible. Virtual rows are exact from column counts.
    if (m_wrap_mode_ == WrapMode::NONE) return;
    clearLayoutCache_();
    refreshVirtualRows_();
  }

  void TextLayout::refreshVirtualRows_() {
    for (size_t line : m_known_long_lines_) {
      m_height_tree_.setLineRows(line, estimateDefaultVisualRows_(line));
    }
  }

  void TextLayout::invalidateLine(size_t line) {
    auto it = m_layout_index_.find(line);
    if (it != m_layout_index_.end()) {
      m_layout_lru_.erase(it->second);
      m_layout_index_.erase(it);
    }
    if (line == m_max_width_line_) {
      m_max_width_dirty_ = true;
    }
  }

  void TextLayout::invalidateAllLines() {
    clearLayoutCache_();
    m_max_line_width_ = 0.0;
    m_max_width_dirty_ = m_wrap_mode_ == WrapMode::NONE && m_view_state_.scroll_x > 0;
    if (!m_max_width_dirty_) m_max_width_line_ = SIZE_MAX;
  }

  void TextLayout::resetLayout() {
    invalidateAllLines();
    m_phantom_rows_.clear();
    syncNonDefaultRows_();
  }

  void TextLayout::adjustDecorationRows(size_t line, uint32_t before, uint32_t after) {
    if (before == after) return;
    const uint32_t rows = m_height_tree_.getLineRows(line);
    if (!rows || (m_diff_state_ && m_diff_state_->collapsed_at_line.contains(line))) return;
    if (m_document_->getLineColumns(line) > kLongLineColumnThreshold) return;
    // Preserve measured wraps and other decorations. Even a stale estimate must leave one content row.
    m_height_tree_.setLineRows(line, rows - std::min(rows - 1, before) + after);
  }

  uint32_t TextLayout::phantomRows_(size_t line, const Vector<PhantomText>& items) const {
    if (const auto* measured = m_phantom_rows_.find(line)) return *measured;
    return phantomContinuationRows(items);
  }

  void TextLayout::adjustPhantomTextRows(size_t line, const Vector<PhantomText>& before,
                                         const Vector<PhantomText>& after) {
    // The cached count belongs to the old text. The new continuations may wrap differently.
    adjustDecorationRows(line, phantomRows_(line, before), phantomContinuationRows(after));
    m_phantom_rows_.erase(line);
  }

  void TextLayout::removePhantomTextRows() {
    m_document_->getDecorations().forEachPhantomText([&](size_t line, const auto& items) {
      adjustPhantomTextRows(line, items, {});
    });
  }

  void TextLayout::removeCodeLensRows() {
    const auto& decorations = m_document_->getDecorations();
    if (!decorations.hasCodeLens()) return;
    // With no other source of variable heights, the result is exactly one row per line.
    if (m_wrap_mode_ == WrapMode::NONE && !m_diff_state_ && !decorations.hasPhantomTexts()
        && decorations.getCollapsedIntervals().empty()) {
      m_height_tree_.resetUniform(m_height_tree_.totalLines());
      return;
    }
    decorations.forEachCodeLens([&](size_t line, const auto&) { adjustDecorationRows(line, 1, 0); });
  }

  void TextLayout::adjustForEdit(const TextRange& old_range, const TextPosition& new_end) {
    if (m_document_ == nullptr) {
      return;
    }
    const size_t old_start = old_range.start.line;
    const size_t old_end = old_range.end.line;
    const size_t new_end_line = new_end.line;
    const int64_t line_delta = static_cast<int64_t>(new_end_line) - static_cast<int64_t>(old_end);

    if (!m_phantom_rows_.empty()) {
      m_phantom_rows_.erase(old_start);
      m_phantom_rows_.adjustLinesForEdit(old_start, old_end, line_delta);
    }
    m_height_tree_.adjustForEdit(old_start, old_end, new_end_line);
    if (old_start < m_document_->getLineCount()) {
      m_height_tree_.setLineRows(old_start, estimateDefaultVisualRows_(old_start));
    }
    for (size_t l = old_start + 1; l <= new_end_line && l < m_document_->getLineCount(); ++l) {
      m_height_tree_.setLineRows(l, estimateDefaultVisualRows_(l));
    }

    if (line_delta == 0 && old_start == old_end) {
      invalidateLine(old_start);
      if (old_start < m_document_->getLineCount()) {
        if (m_document_->getLineColumns(old_start) > kLongLineColumnThreshold) {
          m_known_long_lines_.insert(old_start);
        } else {
          m_known_long_lines_.erase(old_start);
        }
      }
    } else {
      if (!m_known_long_lines_.empty()) {
        HashSet<size_t> shifted_long_lines;
        const size_t new_line_count = m_document_->getLineCount();
        for (size_t line : m_known_long_lines_) {
          if (line < old_start) {
            shifted_long_lines.insert(line);
          } else if (line > old_end) {
            const size_t next_line = static_cast<size_t>(static_cast<int64_t>(line) + line_delta);
            if (next_line < new_line_count) {
              shifted_long_lines.insert(next_line);
            }
          }
        }
        m_known_long_lines_ = std::move(shifted_long_lines);
      }
      for (size_t l = old_start; l <= new_end_line && l < m_document_->getLineCount(); ++l) {
        if (m_document_->getLineColumns(l) > kLongLineColumnThreshold) {
          m_known_long_lines_.insert(l);
        }
      }
      // Shift / invalidate only the <= 2048 entries in the hot-line LRU cache.
      std::list<std::pair<size_t, CachedLineLayout>> kept;
      m_layout_index_.clear();
      for (auto& [line, cached] : m_layout_lru_) {
        if (line >= old_start && line <= old_end) {
          continue;
        }
        size_t next_line = line;
        if (line > old_end) {
          next_line = static_cast<size_t>(static_cast<int64_t>(line) + line_delta);
          for (VisualLine& vl : cached.visual_lines) {
            vl.logical_line = next_line;
          }
        }
        kept.emplace_back(next_line, std::move(cached));
        m_layout_index_.emplace(next_line, std::prev(kept.end()));
      }
      m_layout_lru_ = std::move(kept);
      if (m_max_width_line_ != SIZE_MAX) {
        if (m_max_width_line_ >= old_start && m_max_width_line_ <= old_end) {
          m_max_width_dirty_ = true;
        } else if (m_max_width_line_ > old_end) {
          m_max_width_line_ = static_cast<size_t>(static_cast<int64_t>(m_max_width_line_) + line_delta);
        }
      }
    }
  }

  void TextLayout::syncFoldHiddenRanges(const Vector<CollapsedFoldInterval>& previously_hidden) {
    updateGutterMetrics_();
    invalidateAllLines();

    // The old fold intervals are disjoint. If adding back one row per hidden line restores the
    // logical line count, a uniform reset is safe unless a diff hides additional lines.
    const size_t count = m_height_tree_.totalLines();
    uint64_t restored = m_height_tree_.totalVisualRows();
    for (const auto& range : previously_hidden) {
      if (range.hidden_start < count) restored += std::min(count - 1, range.hidden_end) - range.hidden_start + 1;
    }
    if (!m_diff_state_ && restored == count) {
      m_height_tree_.resetUniform(count);
    } else {
      for (const auto& range : previously_hidden) {
        m_height_tree_.setRangeRows(range.hidden_start, range.hidden_end - range.hidden_start + 1, 1);
      }
    }
    applyRowEstimates_(true);
    if (m_wrap_mode_ != WrapMode::NONE) refreshVirtualRows_();
  }

  bool TextLayout::buildFoldTailProjection(const FoldRegion& region, FoldTailProjection& out_projection) {
    if (m_document_ == nullptr) {
      return false;
    }
    const size_t line_count = m_document_->getLineCount();
    if (!region.collapsed || region.end_line <= region.start_line || region.start_line >= line_count
        || region.end_line >= line_count) {
      return false;
    }
    if (m_document_->getLineColumns(region.end_line) > kLongLineColumnThreshold) {
      return false;
    }

    const U16String& line_text = m_document_->getLineU16TextRef(region.end_line);
    size_t trim_pos = 0;
    while (trim_pos < line_text.size() && (line_text[trim_pos] == u' ' || line_text[trim_pos] == u'\t')) {
      ++trim_pos;
    }
    if (trim_pos >= line_text.size()) {
      return false;
    }

    out_projection.owner_line = region.start_line;
    out_projection.source_line = region.end_line;
    out_projection.visible_start = trim_pos;
    out_projection.visible_end = line_text.size();
    return true;
  }

  bool TextLayout::resolveFoldTailProjectionForOwnerLine(size_t owner_line, FoldTailProjection& out_projection) {
    if (m_document_ == nullptr) {
      return false;
    }
    const size_t line_count = m_document_->getLineCount();
    if (owner_line >= line_count || m_document_->getDecorations().isLineHidden(owner_line)) {
      return false;
    }

    bool found = false;
    m_document_->getDecorations().forEachFoldStartingAt(owner_line, [&](const FoldRegion& region) {
      if (!found && buildFoldTailProjection(region, out_projection)) {
        found = true;
      }
    });
    return found;
  }

  bool TextLayout::resolveFoldTailProjectionForSourceLine(size_t source_line, FoldTailProjection& out_projection) {
    if (m_document_ == nullptr) {
      return false;
    }
    const size_t line_count = m_document_->getLineCount();
    const Decorations& decorations = m_document_->getDecorations();
    if (source_line >= line_count || !decorations.isLineHidden(source_line)) {
      return false;
    }

    bool found = false;
    FoldTailProjection best_projection;
    decorations.forEachCollapsedFoldEndingAt(source_line, [&](const FoldRegion& region) {
      if (region.start_line >= line_count || decorations.isLineHidden(region.start_line)) {
        return;
      }
      FoldTailProjection candidate;
      if (!buildFoldTailProjection(region, candidate)) {
        return;
      }
      if (!found || candidate.owner_line > best_projection.owner_line) {
        best_projection = candidate;
        found = true;
      }
    });
    if (!found) {
      return false;
    }

    out_projection = best_projection;
    return true;
  }

  bool TextLayout::resolveSourceVisualOwnerLine(size_t source_line, size_t range_start, size_t range_end,
                                                bool include_empty_end, size_t& out_owner_line) {
    if (m_document_ == nullptr || source_line >= m_document_->getLineCount()) {
      return false;
    }

    const size_t line_cols = m_document_->getLineColumns(source_line);
    size_t safe_start = std::min(range_start, line_cols);
    size_t safe_end = std::min(range_end, line_cols);
    if (safe_start > safe_end) {
      std::swap(safe_start, safe_end);
    }

    if (!m_document_->getDecorations().isLineHidden(source_line)) {
      out_owner_line = source_line;
      return true;
    }

    FoldTailProjection projection;
    if (!resolveFoldTailProjectionForSourceLine(source_line, projection)) {
      return false;
    }

    const bool intersects =
        (safe_start == safe_end)
            ? (include_empty_end ? (safe_start >= projection.visible_start && safe_start <= projection.visible_end)
                                 : (safe_start >= projection.visible_start && safe_start < projection.visible_end))
            : (safe_start < projection.visible_end && safe_end > projection.visible_start);
    if (!intersects) {
      return false;
    }

    out_owner_line = projection.owner_line;
    return true;
  }

  bool TextLayout::isFoldTailProjectedPosition(const TextPosition& position, bool include_end, size_t* out_owner_line) {
    FoldTailProjection projection;
    if (!resolveFoldTailProjectionForSourceLine(position.line, projection)) {
      return false;
    }

    const bool inside = include_end
                            ? (position.column >= projection.visible_start && position.column <= projection.visible_end)
                            : (position.column >= projection.visible_start && position.column < projection.visible_end);
    if (!inside) {
      return false;
    }
    if (out_owner_line != nullptr) {
      *out_owner_line = projection.owner_line;
    }
    return true;
  }

  bool TextLayout::getFoldTailProjectedRange(size_t owner_line, TextRange& out_range) {
    FoldTailProjection projection;
    if (!resolveFoldTailProjectionForOwnerLine(owner_line, projection)) {
      return false;
    }
    out_range = {{projection.source_line, projection.visible_start}, {projection.source_line, projection.visible_end}};
    return true;
  }

  double TextLayout::getLineStartY(size_t line) const {
    if (m_document_ == nullptr || m_height_tree_.empty()) {
      return 0.0;
    }
    return static_cast<double>(m_height_tree_.prefixVisualRows(line)) * static_cast<double>(getLineHeight());
  }

  double TextLayout::getLineHeightAt(size_t line) const {
    if (m_document_ == nullptr || m_height_tree_.empty()) {
      return 0.0;
    }
    return static_cast<double>(m_height_tree_.getLineRows(line)) * static_cast<double>(getLineHeight());
  }

  size_t TextLayout::findLineAtDocumentY(double abs_y) const {
    if (m_document_ == nullptr || m_height_tree_.empty()) {
      return 0;
    }
    const double line_h = std::max(1.0, static_cast<double>(getLineHeight()));
    const uint64_t target_row = abs_y <= 0.0 ? 0ULL : static_cast<uint64_t>(std::floor(abs_y / line_h));
    return m_height_tree_.findLineAtVisualRow(target_row).line;
  }

  LineVerticalRange TextLayout::getLineBandRange(size_t start_line, size_t line_count, bool viewport_space) {
    LineVerticalRange range;
    if (m_document_ == nullptr) return range;
    const size_t total = m_document_->getLineCount();
    if (total == 0) return range;

    const double line_height = static_cast<double>(getLineHeight());
    const double scroll_offset = viewport_space ? m_view_state_.scroll_y : 0.0;

    auto contentTopY = [&](size_t idx) -> double {
      const CachedLineLayout& cached = layoutLine(idx);
      const double start_y = getLineStartY(idx);
      for (const VisualLine& vl : cached.visual_lines) {
        if (vl.kind == VisualLineKind::CONTENT || vl.kind == VisualLineKind::DIFF_COLLAPSED) {
          return start_y + static_cast<double>(vl.line_number_position.y);
        }
      }
      return start_y;
    };

    auto contentBottomY = [&](size_t idx) -> double {
      const CachedLineLayout& cached = layoutLine(idx);
      const double start_y = getLineStartY(idx);
      double bottom = start_y;
      bool found = false;
      for (const VisualLine& vl : cached.visual_lines) {
        if (vl.kind == VisualLineKind::CONTENT || vl.kind == VisualLineKind::PHANTOM
            || vl.kind == VisualLineKind::DIFF_COLLAPSED) {
          bottom = start_y + static_cast<double>(vl.line_number_position.y) + line_height;
          found = true;
        }
      }
      if (!found) {
        return start_y + getLineHeightAt(idx);
      }
      return bottom;
    };

    if (line_count == 0) {
      double anchor_y = 0.0;
      if (start_line < total) {
        anchor_y = contentTopY(start_line);
      } else {
        anchor_y = contentBottomY(total - 1);
      }
      range.top_y = anchor_y - scroll_offset;
      range.bottom_y = anchor_y - scroll_offset;
      return range;
    }

    const size_t clamped_start = std::min(start_line, total - 1);
    const size_t clamped_end = std::min(start_line + line_count - 1, total - 1);
    range.top_y = contentTopY(clamped_start) - scroll_offset;
    range.bottom_y = contentBottomY(clamped_end) - scroll_offset;
    if (range.bottom_y < range.top_y) {
      range.bottom_y = range.top_y;
    }
    return range;
  }

  float TextLayout::measureWidth(const U16String& text, int32_t font_style) {
    // Two-generation cache bounds memory to <= 2 * kMaxTextWidthEntries while promoting hot glyphs
    // from the previous generation instead of suffering cold-cache stalls on a hard clear().
    TextWidthKey key{text, font_style};
    if (const auto it = m_text_widths_.find(key); it != m_text_widths_.end()) {
      return it->second;
    }
    if (const auto pit = m_prev_text_widths_.find(key); pit != m_prev_text_widths_.end()) {
      const float width = pit->second;
      m_text_widths_.emplace(std::move(key), width);
      return width;
    }
    if (m_text_widths_.size() >= kMaxTextWidthEntries) {
      m_prev_text_widths_ = std::move(m_text_widths_);
      m_text_widths_.clear();
    }
    StrUtil::convertUTF16ToUTF8(text, m_measure_utf8_buf_, true);
    const float width = m_measurer_->measureWidth(m_measure_utf8_buf_, font_style);
    m_text_widths_.emplace(std::move(key), width);
    return width;
  }

  VisibleLineInfo TextLayout::resolveVisibleLines() {
    PERF_TIMER("resolveVisibleLines");
    if (m_document_ == nullptr) {
      return {};
    }
    const size_t size = m_document_->getLineCount();
    if (size == 0) {
      return {};
    }
    const double scroll_y = m_view_state_.scroll_y;
    const double viewport_bottom = scroll_y + static_cast<double>(m_viewport_.height);

    const size_t first_line = std::min(findLineAtDocumentY(scroll_y), size - 1);
    const float first_y = static_cast<float>(getLineStartY(first_line) - scroll_y);

    size_t last_line = first_line;
    for (size_t i = first_line; i < size;) {
      if (isLineHidden_(i)) {
        const uint64_t cur_row = m_height_tree_.prefixVisualRows(i);
        if (cur_row >= m_height_tree_.totalVisualRows()) {
          break;
        }
        const size_t next_vis = m_height_tree_.findLineAtVisualRow(cur_row).line;
        if (next_vis <= i) {
          break;
        }
        i = next_vis;
        continue;
      }
      layoutLine(i);
      const double line_top = getLineStartY(i);
      if (line_top > viewport_bottom) {
        return {first_line, last_line, first_y};
      }
      last_line = i;
      ++i;
    }

    return {first_line, last_line, first_y};
  }

  void TextLayout::buildRemovedDiffVisualLine(size_t owner_line, size_t wrap_index, float y,
                                               const DiffRemovedLineEntry& entry, VisualLine& out_vl) {
    out_vl = {owner_line, wrap_index};
    out_vl.line_number_position = {m_layout_metrics_.line_number_margin, y};
    out_vl.kind = VisualLineKind::DIFF_REMOVED;
    out_vl.owns_gutter_semantics = false;
    out_vl.line_number = -1;
    out_vl.secondary_line_number = static_cast<int32_t>(entry.original_line + 1);
    out_vl.diff_gutter_marker = (m_diff_state_ != nullptr && m_diff_state_->show_gutter_markers) ? '-' : '\0';
    out_vl.diff_hunk_index = static_cast<int32_t>(entry.hunk_index);
    out_vl.diff_original_line = static_cast<int32_t>(entry.original_line);
    out_vl.interaction_position = {owner_line, 0};

    U16String u16_text;
    StrUtil::convertUTF8ToUTF16(entry.text, u16_text);
    const size_t total_len = u16_text.size();

    if (total_len == 0 || (entry.inline_spans.empty() && entry.syntax_spans.empty())) {
      VisualRun run;
      run.type = VisualRunType::TEXT;
      run.source_line = kVisualRunNoDocumentLine;
      run.column = 0;
      run.length = total_len;
      run.x = 0.0f;
      run.text = std::move(u16_text);
      run.width = run.text.empty() ? 0.0f : measureWidth(run.text, FONT_STYLE_NORMAL);
      out_vl.runs.push_back(std::move(run));
      return;
    }

    Vector<size_t> boundaries;
    boundaries.reserve(2 + (entry.inline_spans.size() + entry.syntax_spans.size()) * 2);
    boundaries.push_back(0);
    boundaries.push_back(total_len);
    for (const auto& span : entry.inline_spans) {
      const size_t s = std::min(span.column, total_len);
      const size_t e = std::min(span.column + span.length, total_len);
      if (e > s) {
        boundaries.push_back(s);
        boundaries.push_back(e);
      }
    }
    for (const auto& span : entry.syntax_spans) {
      const size_t s = std::min<size_t>(span.column, total_len);
      const size_t e = std::min<size_t>(static_cast<size_t>(span.column) + span.length, total_len);
      if (e > s) {
        boundaries.push_back(s);
        boundaries.push_back(e);
      }
    }
    std::sort(boundaries.begin(), boundaries.end());
    boundaries.erase(std::unique(boundaries.begin(), boundaries.end()), boundaries.end());

    float run_x = 0.0f;
    for (size_t bi = 0; bi + 1 < boundaries.size(); ++bi) {
      const size_t seg_start = boundaries[bi];
      const size_t seg_end = boundaries[bi + 1];
      if (seg_end <= seg_start) continue;

      VisualRun run;
      run.type = VisualRunType::TEXT;
      run.source_line = kVisualRunNoDocumentLine;
      run.column = seg_start;
      run.length = seg_end - seg_start;
      run.x = run_x;
      run.text = u16_text.substr(seg_start, seg_end - seg_start);

      for (const auto& span : entry.syntax_spans) {
        if (seg_start >= span.column && seg_end <= static_cast<size_t>(span.column) + span.length) {
          run.style = m_text_styles_.getStyle(span.style_id);
          break;
        }
      }
      for (const auto& span : entry.inline_spans) {
        if (seg_start >= span.column && seg_end <= span.column + span.length) {
          run.color_value = 1;  // Marker resolved to diff_removed_word_background during finalizeVisualLineRuns.
          break;
        }
      }

      run.width = measureWidth(run.text, run.style.font_style);
      run_x += run.width;
      out_vl.runs.push_back(std::move(run));
    }
  }

  void TextLayout::layoutLineIntoVisualLines(size_t line_index, const U16String& line_text,
                                             Vector<VisualLine>& out_visual_lines) {
    float line_height = getLineHeight();
    float start_y = 0.0f;
    const float base_start_y = 0.0f;

    // Collapsed unchanged diff region banner replaces the start line of the collapsed span.
    if (m_diff_state_ != nullptr) {
      if (const auto cit = m_diff_state_->collapsed_at_line.find(line_index);
          cit != m_diff_state_->collapsed_at_line.end()) {
        const DiffCollapsedBanner& banner = cit->second;
        VisualLine collapsed_vl = {line_index, 0};
        collapsed_vl.line_number_position = {m_layout_metrics_.line_number_margin, start_y};
        collapsed_vl.kind = VisualLineKind::DIFF_COLLAPSED;
        collapsed_vl.owns_gutter_semantics = false;
        collapsed_vl.line_number = -1;
        collapsed_vl.secondary_line_number = -1;
        collapsed_vl.diff_region_id = static_cast<int32_t>(banner.region_id);
        collapsed_vl.interaction_position = {line_index, 0};

        VisualRun label_run;
        label_run.type = VisualRunType::TEXT;
        label_run.source_line = kVisualRunNoDocumentLine;
        label_run.x = 0.0f;
        const U8String label_utf8 =
            "··· " + std::to_string(banner.hidden_line_count) + " unchanged lines (click to expand) ···";
        StrUtil::convertUTF8ToUTF16(label_utf8, label_run.text);
        label_run.width = measureWidth(label_run.text, FONT_STYLE_NORMAL);
        collapsed_vl.runs.push_back(std::move(label_run));
        out_visual_lines.push_back(std::move(collapsed_vl));
        return;
      }
    }

    const Vector<DiffRemovedLineEntry>* diff_removed = nullptr;
    size_t diff_spacer_before = 0;
    if (m_diff_state_ != nullptr) {
      const auto it = m_diff_state_->removed_before_line.find(line_index);
      if (it != m_diff_state_->removed_before_line.end() && !it->second.empty()) {
        diff_removed = &it->second;
      }
      const auto sit = m_diff_state_->spacers_before_line.find(line_index);
      if (sit != m_diff_state_->spacers_before_line.end()) {
        diff_spacer_before = sit->second;
      }
    }
    const size_t diff_removed_count = diff_removed != nullptr ? diff_removed->size() : 0;
    if (diff_removed != nullptr) {
      for (size_t idx = 0; idx < diff_removed->size(); ++idx) {
        VisualLine diff_vl;
        buildRemovedDiffVisualLine(line_index, idx, start_y, (*diff_removed)[idx], diff_vl);
        out_visual_lines.push_back(std::move(diff_vl));
        start_y += line_height;
      }
    }
    for (size_t sp = 0; sp < diff_spacer_before; ++sp) {
      VisualLine spacer_vl = {line_index, diff_removed_count + sp};
      spacer_vl.line_number_position = {m_layout_metrics_.line_number_margin, start_y};
      spacer_vl.kind = VisualLineKind::DIFF_SPACER;
      spacer_vl.owns_gutter_semantics = false;
      spacer_vl.line_number = -1;
      spacer_vl.secondary_line_number = -1;
      spacer_vl.interaction_position = {line_index, 0};
      out_visual_lines.push_back(std::move(spacer_vl));
      start_y += line_height;
    }

    const size_t diff_prefix_count = diff_removed_count + diff_spacer_before;
    const float codelens_start_y = start_y;
    const Vector<CodeLensItem>& line_codelens_items = m_document_->getDecorations().getLineCodeLens(line_index);
    const bool has_codelens = !line_codelens_items.empty();
    if (has_codelens) {
      start_y += line_height;
    }

    // Build runs for original line (includes first phantom line segment)
    LineLayoutDecorations decorations = m_document_->getDecorations().getLineLayoutDecorations(line_index);
    Vector<VisualRun> all_runs;
    buildLineRuns(line_index, line_text, decorations, all_runs);

    // Build content lines first so CodeLens anchors can reuse current visual-column geometry.
    Vector<VisualLine> content_visual_lines;
    const size_t prefix_line_count = diff_prefix_count + (has_codelens ? 1 : 0);
    if (m_wrap_mode_ == WrapMode::NONE) {
      VisualLine visual_line = {line_index, prefix_line_count};
      visual_line.line_number_position = {m_layout_metrics_.line_number_margin, start_y};
      visual_line.kind = VisualLineKind::CONTENT;
      visual_line.owns_gutter_semantics = true;
      visual_line.runs = std::move(all_runs);
      content_visual_lines.push_back(std::move(visual_line));
    } else {
      wrapLineRuns(line_index, start_y, line_height, all_runs, content_visual_lines, prefix_line_count);
    }

    if (has_codelens) {
      Vector<CodeLensItem> codelens_items = line_codelens_items;
      std::stable_sort(codelens_items.begin(), codelens_items.end(),
                       [](const CodeLensItem& lhs, const CodeLensItem& rhs) {
                         return lhs.column < rhs.column;
                       });

      auto resolveCodeLensAnchorX = [&](int32_t column) -> float {
        const size_t safe_column = column <= 0 ? 0 : std::min(static_cast<size_t>(column), line_text.length());

        float line_end_x = 0;
        bool has_line_end = false;
        for (const VisualLine& vl : content_visual_lines) {
          size_t vl_col_min = SIZE_MAX;
          size_t vl_col_max = 0;
          float vl_width = 0;
          const bool has_text = getVisualLineTextColumnExtent(vl, line_index, vl_col_min, vl_col_max, vl_width);
          if (!has_text) {
            continue;
          }
          if (safe_column >= vl_col_min && safe_column < vl_col_max) {
            float anchor_x = 0;
            if (columnToVisualLineX(vl, line_index, safe_column, false, anchor_x)) {
              return anchor_x;
            }
          }
          if (safe_column == line_text.length() && safe_column == vl_col_max) {
            float anchor_x = 0;
            if (columnToVisualLineX(vl, line_index, safe_column, true, anchor_x)) {
              line_end_x = anchor_x;
              has_line_end = true;
            }
          }
        }
        return has_line_end ? line_end_x : 0.0f;
      };

      VisualLine codelens_vl = {line_index, diff_prefix_count};
      codelens_vl.line_number_position = {m_layout_metrics_.line_number_margin, codelens_start_y};
      codelens_vl.kind = VisualLineKind::CODELENS;
      codelens_vl.interaction_position = {line_index, 0};

      static const U16String kSepText = {CHAR16(' '), CHAR16('|'), CHAR16(' ')};
      const float sep_width = measureWidth(kSepText, FONT_STYLE_NORMAL);
      float run_x = 0;
      for (size_t ci = 0; ci < codelens_items.size(); ++ci) {
        const CodeLensItem& codelens_item = codelens_items[ci];
        if (ci > 0) {
          VisualRun sep;
          sep.type = VisualRunType::TEXT;
          sep.column = 0;
          sep.length = 0;
          sep.x = run_x;
          sep.text = kSepText;
          sep.width = sep_width;
          run_x += sep.width;
          codelens_vl.runs.push_back(std::move(sep));
        }

        const float anchor_x = std::max(0.0f, resolveCodeLensAnchorX(codelens_item.column));
        if (anchor_x > run_x) {
          VisualRun spacer;
          spacer.type = VisualRunType::WHITESPACE;
          spacer.column = codelens_item.column <= 0 ? 0 : static_cast<size_t>(codelens_item.column);
          spacer.length = 0;
          spacer.x = run_x;
          spacer.width = anchor_x - run_x;
          run_x = anchor_x;
          codelens_vl.runs.push_back(std::move(spacer));
        }

        VisualRun cl_run;
        cl_run.type = VisualRunType::CODELENS;
        cl_run.column = codelens_item.column <= 0 ? 0 : static_cast<size_t>(codelens_item.column);
        cl_run.length = 0;
        cl_run.x = run_x;
        cl_run.command_id = codelens_item.command_id;
        U16String cl_u16;
        StrUtil::convertUTF8ToUTF16(codelens_item.text, cl_u16);
        cl_run.text = std::move(cl_u16);
        cl_run.width = cl_run.text.empty() ? 0 : measureWidth(cl_run.text, FONT_STYLE_NORMAL);
        run_x += cl_run.width;
        codelens_vl.runs.push_back(std::move(cl_run));
      }

      out_visual_lines.push_back(std::move(codelens_vl));
    }

    for (auto& visual_line : content_visual_lines) {
      out_visual_lines.push_back(std::move(visual_line));
    }

    // Handle cross-line phantom text continuation (2nd, 3rd... lines), each segment also wraps
    const auto& phantom_texts = decorations.phantom_texts;
    const size_t continuation_start = out_visual_lines.size();
    for (const auto& phantom : phantom_texts) {
      size_t nl_pos = phantom.text.find('\n');
      if (nl_pos == U8String::npos) continue;

      // Split continuation lines by \n
      U8String remaining = phantom.text.substr(nl_pos + 1);
      while (!remaining.empty()) {
        U8String seg;
        size_t next_nl = remaining.find('\n');
        if (next_nl != U8String::npos) {
          seg = remaining.substr(0, next_nl);
          remaining = remaining.substr(next_nl + 1);
        } else {
          seg = remaining;
          remaining.clear();
        }

        // Build one PHANTOM_TEXT run for this continuation line
        size_t base_wrap_idx = out_visual_lines.size();
        float seg_y = base_start_y + base_wrap_idx * line_height;

        VisualRun run;
        run.type = VisualRunType::PHANTOM_TEXT;
        run.column = phantom.column;
        run.length = 0;

        run.style.font_style = FONT_STYLE_ITALIC;
        U16String seg_u16;
        StrUtil::convertUTF8ToUTF16(seg, seg_u16);
        run.text = std::move(seg_u16);
        run.width = run.text.empty() ? 0 : measureWidth(run.text, FONT_STYLE_ITALIC);

        if (m_wrap_mode_ == WrapMode::NONE) {
          // No wrap: generate one phantom VisualLine directly
          VisualLine phantom_vl = {line_index, base_wrap_idx};
          phantom_vl.line_number_position = {m_layout_metrics_.line_number_margin, seg_y};
          phantom_vl.kind = VisualLineKind::PHANTOM;
          phantom_vl.runs.push_back(std::move(run));
          out_visual_lines.push_back(std::move(phantom_vl));
        } else {
          // Wrap mode: phantom continuation line also goes through wrapLineRuns
          Vector<VisualRun> seg_runs;
          seg_runs.push_back(std::move(run));
          Vector<VisualLine> wrapped_lines;
          wrapLineRuns(line_index, seg_y, line_height, seg_runs, wrapped_lines);
          // Fix wrap_index and mark as phantom lines
          for (auto& wl : wrapped_lines) {
            wl.wrap_index = out_visual_lines.size();
            wl.kind = VisualLineKind::PHANTOM;
            wl.owns_gutter_semantics = false;
            wl.line_number_position.y = base_start_y + wl.wrap_index * line_height;
            out_visual_lines.push_back(std::move(wl));
          }
        }
      }
    }

    if (m_wrap_mode_ != WrapMode::NONE && out_visual_lines.size() > continuation_start) {
      m_phantom_rows_.set(line_index, static_cast<uint32_t>(out_visual_lines.size() - continuation_start));
    }

    // Trailing removed lines or side-by-side spacers anchored after the last logical line.
    if (m_diff_state_ != nullptr && m_document_ != nullptr && line_index + 1 == m_document_->getLineCount()) {
      for (const auto& entry : m_diff_state_->removed_after_last_line) {
        const size_t wrap_idx = out_visual_lines.size();
        const float row_y = base_start_y + static_cast<float>(wrap_idx) * line_height;
        VisualLine diff_vl;
        buildRemovedDiffVisualLine(line_index, wrap_idx, row_y, entry, diff_vl);
        out_visual_lines.push_back(std::move(diff_vl));
      }
      for (size_t sp = 0; sp < m_diff_state_->spacers_after_last_line; ++sp) {
        const size_t wrap_idx = out_visual_lines.size();
        const float row_y = base_start_y + static_cast<float>(wrap_idx) * line_height;
        VisualLine spacer_vl = {line_index, wrap_idx};
        spacer_vl.line_number_position = {m_layout_metrics_.line_number_margin, row_y};
        spacer_vl.kind = VisualLineKind::DIFF_SPACER;
        spacer_vl.owns_gutter_semantics = false;
        spacer_vl.line_number = -1;
        spacer_vl.secondary_line_number = -1;
        spacer_vl.interaction_position = {line_index, 0};
        out_visual_lines.push_back(std::move(spacer_vl));
      }
    }
  }

  void TextLayout::buildLineRuns(size_t line_index, const U16String& line_text,
                                 const LineLayoutDecorations& decorations, Vector<VisualRun>& runs) {
    const auto& merged_spans = decorations.spans;
    const auto& inlay_hints = decorations.inlay_hints;
    const auto& phantom_texts = decorations.phantom_texts;
    const auto& links = decorations.links;

    const size_t text_len = line_text.length();

    // Helper: split a TEXT run by tab characters, emitting TEXT and TAB runs
    auto splitTabsInRun = [&](const VisualRun& src_run, size_t& current_column) {
      const U16String& t = src_run.text;
      size_t pos = 0;
      while (pos < t.length()) {
        size_t tab_pos = t.find(u'	', pos);
        if (tab_pos == U16String::npos) tab_pos = t.length();
        if (tab_pos > pos) {
          VisualRun text_part;
          text_part.type = src_run.type;
          text_part.column = src_run.column + static_cast<uint32_t>(pos);
          text_part.length = tab_pos - pos;
          text_part.style = src_run.style;
          text_part.source_line = src_run.source_line;
          text_part.text = t.substr(pos, tab_pos - pos);
          text_part.width = measureWidth(text_part.text, text_part.style.font_style);
          runs.push_back(text_part);
          current_column += text_part.length;
        }
        if (tab_pos < t.length()) {
          uint32_t spaces = m_tab_size_ - (current_column % m_tab_size_);
          VisualRun tab_run;
          tab_run.type = VisualRunType::TAB;
          tab_run.column = src_run.column + static_cast<uint32_t>(tab_pos);
          tab_run.length = 1;
          tab_run.style = src_run.style;
          tab_run.source_line = src_run.source_line;
          tab_run.width = spaces * m_space_width_;
          runs.push_back(tab_run);
          current_column += 1;
          pos = tab_pos + 1;
        } else {
          break;
        }
      }
    };

    // If there is no decoration, generate runs directly (split tabs)
    if (merged_spans.empty() && inlay_hints.empty() && phantom_texts.empty() && links.empty()) {
      VisualRun run = {VisualRunType::TEXT, 0, text_len};
      run.style.font_style = FONT_STYLE_NORMAL;
      run.text = line_text;
      if (line_text.find(u'	') != U16String::npos) {
        size_t col = 0;
        splitTabsInRun(run, col);
      } else {
        run.width = measureWidth(line_text, FONT_STYLE_NORMAL);
        runs.push_back(run);
      }
      return;
    }

    // Collect all split points (column boundaries) in a flat sorted/unique vector
    // Sources: span [column, column+length), link [column, column+length), inlay_hint, phantom_text
    Vector<uint32_t> splits;
    splits.reserve(2 + merged_spans.size() * 2 + links.size() * 2 + inlay_hints.size() + phantom_texts.size());
    splits.push_back(0);
    splits.push_back(static_cast<uint32_t>(text_len));

    bool spans_fast = true;
    uint64_t prev_span_end = 0;
    for (const auto& span : merged_spans) {
      if (span.length == 0 || span.column >= text_len) {
        continue;
      }
      if (static_cast<uint64_t>(span.column) < prev_span_end) {
        spans_fast = false;
      }
      const uint64_t end_col = std::min<uint64_t>(static_cast<uint64_t>(span.column) + span.length, text_len);
      if (end_col > prev_span_end) {
        prev_span_end = end_col;
      }
      splits.push_back(span.column);
      splits.push_back(static_cast<uint32_t>(end_col));
    }
    for (const auto& hint : inlay_hints) {
      if (hint.column <= text_len) {
        splits.push_back(hint.column);
      }
    }
    for (const auto& phantom : phantom_texts) {
      if (phantom.column <= text_len) {
        splits.push_back(phantom.column);
      }
    }
    bool links_fast = true;
    uint64_t prev_link_end = 0;
    for (const auto& link : links) {
      if (link.length == 0 || link.column >= text_len) {
        continue;
      }
      if (static_cast<uint64_t>(link.column) < prev_link_end) {
        links_fast = false;
      }
      const uint64_t end_col = std::min<uint64_t>(static_cast<uint64_t>(link.column) + link.length, text_len);
      if (end_col > prev_link_end) {
        prev_link_end = end_col;
      }
      splits.push_back(link.column);
      splits.push_back(static_cast<uint32_t>(end_col));
    }

    std::sort(splits.begin(), splits.end());
    splits.erase(std::unique(splits.begin(), splits.end()), splits.end());

    // Monotonic O(1)-amortized lookup when spans/links are sorted and non-overlapping,
    // with exact linear fallback for overlapping or unsorted custom inputs.
    size_t span_cursor = 0;
    auto findSpanStyle = [&](uint32_t col) -> CoreTextStyle {
      if (spans_fast) {
        while (span_cursor < merged_spans.size()) {
          const auto& s = merged_spans[span_cursor];
          if (s.length == 0 || s.column >= text_len || static_cast<uint64_t>(s.column) + s.length <= col) {
            ++span_cursor;
          } else {
            break;
          }
        }
        if (span_cursor < merged_spans.size() && merged_spans[span_cursor].column <= col) {
          return m_text_styles_.getStyle(merged_spans[span_cursor].style_id);
        }
        return {};
      }
      for (const auto& span : merged_spans) {
        if (col >= span.column && col < span.column + span.length) {
          return m_text_styles_.getStyle(span.style_id);
        }
      }
      return {};
    };

    size_t link_cursor = 0;
    auto findLink = [&](uint32_t col) -> const LinkSpan* {
      if (links_fast) {
        while (link_cursor < links.size()) {
          const auto& l = links[link_cursor];
          if (l.length == 0 || l.column >= text_len || static_cast<uint64_t>(l.column) + l.length <= col) {
            ++link_cursor;
          } else {
            break;
          }
        }
        if (link_cursor < links.size() && links[link_cursor].column <= col) {
          return &links[link_cursor];
        }
        return nullptr;
      }
      for (const auto& link : links) {
        if (col >= link.column && col < link.column + link.length) {
          return &link;
        }
      }
      return nullptr;
    };

    runs.reserve(splits.size() + inlay_hints.size() + phantom_texts.size());

    // Helper to build InlayHint VisualRun
    auto makeInlayHintRun = [&](const InlayHint& hint) -> VisualRun {
      VisualRun run;
      run.type = VisualRunType::INLAY_HINT;
      run.column = hint.column;
      run.length = 0;
      run.padding = m_layout_metrics_.inlay_hint_padding;
      run.margin = m_layout_metrics_.inlay_hint_margin;
      run.style.font_style = FONT_STYLE_NORMAL;
      if (hint.type == InlayType::TEXT) {
        U16String hint_u16;
        StrUtil::convertUTF8ToUTF16(hint.text, hint_u16);
        run.text = std::move(hint_u16);
        run.width = m_measurer_->measureInlayHintWidth(hint.text) + run.padding * 2 + run.margin * 2;
      } else if (hint.type == InlayType::COLOR) {
        run.color_value = hint.color_value;
        // Color block is a square: side = font_height, no padding needed
        run.width = m_layout_metrics_.font_height + run.margin * 2;
      } else {
        run.icon_id = hint.icon_id;
        run.width = m_measurer_->measureIconWidth(hint.icon_id) + run.padding * 2 + run.margin * 2;
      }
      return run;
    };

    // Helper to build PhantomText VisualRun (first line only, before \n)
    auto makePhantomTextRun = [&](const PhantomText& phantom) -> VisualRun {
      VisualRun run;
      run.type = VisualRunType::PHANTOM_TEXT;
      run.column = phantom.column;
      run.length = 0;
      run.style.font_style = FONT_STYLE_ITALIC;
      U8String first_line_text = phantom.text;
      size_t nl_pos = phantom.text.find('\n');
      if (nl_pos != U8String::npos) {
        first_line_text = phantom.text.substr(0, nl_pos);
      }
      U16String phantom_u16;
      StrUtil::convertUTF8ToUTF16(first_line_text, phantom_u16);
      run.text = std::move(phantom_u16);
      run.width = run.text.empty() ? 0 : measureWidth(run.text, FONT_STYLE_ITALIC);
      return run;
    };

    size_t hint_idx = 0;
    size_t phantom_idx = 0;

    for (size_t i = 0; i + 1 < splits.size(); ++i) {
      uint32_t seg_start = splits[i];
      uint32_t seg_end = splits[i + 1];

      // At this column, insert all inlay_hint and phantom_text first
      while (hint_idx < inlay_hints.size() && inlay_hints[hint_idx].column == seg_start) {
        runs.push_back(makeInlayHintRun(inlay_hints[hint_idx]));
        ++hint_idx;
      }
      while (phantom_idx < phantom_texts.size() && phantom_texts[phantom_idx].column == seg_start) {
        runs.push_back(makePhantomTextRun(phantom_texts[phantom_idx]));
        ++phantom_idx;
      }

      // Build source TEXT segment (if seg_start < seg_end, there is real text)
      if (seg_start < seg_end && seg_start < text_len) {
        uint32_t actual_end = std::min(seg_end, static_cast<uint32_t>(text_len));
        VisualRun text_run;
        text_run.type = findLink(seg_start) != nullptr ? VisualRunType::LINK : VisualRunType::TEXT;
        text_run.column = seg_start;
        text_run.length = actual_end - seg_start;
        text_run.style = findSpanStyle(seg_start);
        text_run.text = line_text.substr(seg_start, actual_end - seg_start);
        if (text_run.text.find(u'	') != U16String::npos) {
          size_t col = seg_start;
          splitTabsInRun(text_run, col);
        } else {
          text_run.width = measureWidth(text_run.text, text_run.style.font_style);
          runs.push_back(text_run);
        }
      }
    }

    // Handle trailing inlay_hint and phantom_text (column == text_len)
    while (hint_idx < inlay_hints.size()) {
      runs.push_back(makeInlayHintRun(inlay_hints[hint_idx]));
      ++hint_idx;
    }
    while (phantom_idx < phantom_texts.size()) {
      runs.push_back(makePhantomTextRun(phantom_texts[phantom_idx]));
      ++phantom_idx;
    }
  }

  void TextLayout::cropVisualLineRuns(VisualLine& visual_line, double scroll_x, double window_base_x) {
    const float text_area_x = m_layout_metrics_.textAreaX();
    const double crop_margin = static_cast<double>(text_area_x);
    const double visible_left = scroll_x - crop_margin;
    const double visible_right = scroll_x + static_cast<double>(m_viewport_.width - text_area_x) + crop_margin;
    double current_x = window_base_x;

    auto run_it = visual_line.runs.begin();
    while (run_it != visual_line.runs.end()) {
      VisualRun& run = *run_it;
      const double run_left = current_x;
      const double run_right = current_x + static_cast<double>(run.width);

      if (run_right <= visible_left) {
        current_x = run_right;
        run_it = visual_line.runs.erase(run_it);
        continue;
      }

      if (run_left >= visible_right) {
        visual_line.runs.erase(run_it, visual_line.runs.end());
        break;
      }

      run.x = static_cast<float>(static_cast<double>(text_area_x) + (run_left - scroll_x));

      if (run.type == VisualRunType::INLAY_HINT || run.type == VisualRunType::TAB || run.type == VisualRunType::CODELENS
          || run.type == VisualRunType::NEWLINE) {
        current_x = run_right;
        ++run_it;
        continue;
      }

      bool need_crop_left = (run_left < visible_left);
      bool need_crop_right = (run_right > visible_right);
      const bool updates_source_range = isSourceTextRun(run) && run.length > 0;

      if (need_crop_left || need_crop_right) {
        if (m_is_monospace_ && run.length > 0 && !UnicodeUtil::hasComplexGrapheme(run.text)) {
          float char_width = run.width / run.length;
          if (char_width > 0) {
            size_t skip_left = 0;
            size_t skip_right = 0;
            if (need_crop_left) {
              skip_left = static_cast<size_t>((visible_left - run_left) / char_width);
              if (skip_left > run.length) skip_left = run.length;
            }
            if (need_crop_right) {
              double right_excess = run_right - visible_right;
              skip_right = static_cast<size_t>(right_excess / char_width);
              if (skip_right > run.length - skip_left) skip_right = run.length - skip_left;
            }
            size_t visible_start = skip_left;
            size_t visible_len = run.length - skip_left - skip_right;
            size_t visible_end = visible_start + visible_len;

            visible_start = UnicodeUtil::clampColumnToGraphemeBoundaryLeft(run.text, visible_start);
            visible_end = UnicodeUtil::clampColumnToGraphemeBoundaryRight(run.text, visible_end);
            visible_len = (visible_end > visible_start) ? (visible_end - visible_start) : 0;

            if (visible_len == 0) {
              current_x = run_right;
              run_it = visual_line.runs.erase(run_it);
              continue;
            }
            if (visible_start > 0 || visible_len < run.length) {
              float crop_offset =
                  visible_start > 0 ? measureWidth(run.text.substr(0, visible_start), run.style.font_style) : 0;
              run.x = static_cast<float>(static_cast<double>(text_area_x) + (run_left + crop_offset - scroll_x));
              if (updates_source_range) {
                run.column += visible_start;
                run.length = visible_len;
              }
              run.text = run.text.substr(visible_start, visible_len);
              run.width = measureWidth(run.text, run.style.font_style);
            }
          }
        } else {
          size_t start_u16_index = 0;
          size_t end_u16_index = run.text.length();
          size_t current_u16_index = 0;
          double char_x = run_left;
          double crop_start_x = run_left;
          bool found_start = !need_crop_left;

          while (current_u16_index < run.text.length()) {
            size_t next_u16_index = UnicodeUtil::nextGraphemeBoundaryColumn(run.text, current_u16_index);
            if (next_u16_index <= current_u16_index) {
              break;
            }
            U16String u16_char_text = run.text.substr(current_u16_index, next_u16_index - current_u16_index);
            float char_width = measureWidth(u16_char_text, run.style.font_style);

            if (!found_start) {
              if (char_x + char_width > visible_left) {
                start_u16_index = current_u16_index;
                crop_start_x = char_x;
                found_start = true;
              }
            }
            if (found_start && char_x + char_width > visible_right) {
              end_u16_index = next_u16_index;
              break;
            }
            char_x += char_width;
            current_u16_index = next_u16_index;
          }

          if (!found_start || start_u16_index >= end_u16_index) {
            current_x = run_right;
            run_it = visual_line.runs.erase(run_it);
            continue;
          }

          if (start_u16_index > 0 || end_u16_index < run.text.length()) {
            run.x = static_cast<float>(static_cast<double>(text_area_x) + (crop_start_x - scroll_x));
            if (updates_source_range) {
              run.column += start_u16_index;
              run.length = end_u16_index - start_u16_index;
            }
            run.text = run.text.substr(start_u16_index, end_u16_index - start_u16_index);
            run.width = measureWidth(run.text, run.style.font_style);
          }
        }
      }

      current_x = run_right;
      ++run_it;
    }
  }

  void TextLayout::finalizeVisualLineRuns(VisualLine& visual_line, const VisualRunInput& input) {
    static const CoreRenderStyles kEmptyStyles{};
    const CoreRenderStyles& colors = input.styles != nullptr ? *input.styles : kEmptyStyles;

    if (visual_line.kind == VisualLineKind::DIFF_REMOVED) {
      visual_line.line_background_color = colors.diff_removed_line_background;
      visual_line.gutter_background_color = colors.diff_removed_gutter_background;
      for (VisualRun& run : visual_line.runs) {
        if (run.color_value != 0) {
          if (colors.diff_removed_word.background_color != 0) {
            run.style.background_color = colors.diff_removed_word.background_color;
          }
          if (colors.diff_removed_word.foreground_color != 0) {
            run.style.color = colors.diff_removed_word.foreground_color;
          }
          run.color_value = 0;
        }
      }
    } else if (visual_line.kind == VisualLineKind::CONTENT) {
      if (m_diff_state_ != nullptr) {
        if (const auto st_it = m_diff_state_->line_status.find(visual_line.logical_line);
            st_it != m_diff_state_->line_status.end()) {
          switch (st_it->second) {
          case DiffLineStatus::ADDED:
            visual_line.line_background_color = colors.diff_added_line_background;
            visual_line.gutter_background_color = colors.diff_added_gutter_background;
            break;
          case DiffLineStatus::REMOVED:
            visual_line.line_background_color = colors.diff_removed_line_background;
            visual_line.gutter_background_color = colors.diff_removed_gutter_background;
            break;
          case DiffLineStatus::MODIFIED:
            visual_line.line_background_color = colors.diff_modified_line_background != 0
                ? colors.diff_modified_line_background
                : colors.diff_added_line_background;
            visual_line.gutter_background_color = colors.diff_modified_gutter_background != 0
                ? colors.diff_modified_gutter_background
                : colors.diff_added_gutter_background;
            break;
          case DiffLineStatus::UNCHANGED:
            break;
          }
        }
      }
      if (m_document_ != nullptr) {
        const CoreLineBackground line_bg =
            m_document_->getDecorations().getLineBackground(visual_line.logical_line);
        if (line_bg.line_color != 0) {
          visual_line.line_background_color = line_bg.line_color;
        }
        if (line_bg.gutter_color != 0) {
          visual_line.gutter_background_color = line_bg.gutter_color;
        }
      }
    }

    Vector<VisualRun> runs;
    bool has_split = false;
    HashMap<size_t, LineLayoutDecorations> line_decoration_cache;

    auto ensure_runs = [&](size_t current_index) {
      if (has_split) return;
      runs.reserve(visual_line.runs.size() + 2);
      runs.insert(runs.end(), visual_line.runs.begin(), visual_line.runs.begin() + current_index);
      has_split = true;
    };

    auto is_active_run = [&](const VisualRun& run) {
      const HitTarget& active_hit_target = input.active_hit_target;
      if (active_hit_target.type == HitTargetType::NONE) return false;
      const size_t source_line = runSourceLine(visual_line, run);
      if (source_line != active_hit_target.line) return false;

      if (run.type == VisualRunType::CODELENS) {
        return run.column == active_hit_target.column && run.command_id == active_hit_target.command_id;
      }
      if (run.type == VisualRunType::LINK) {
        auto it = line_decoration_cache.find(source_line);
        if (it == line_decoration_cache.end()) {
          LineLayoutDecorations decorations = m_document_->getDecorations().getLineLayoutDecorations(source_line);
          it = line_decoration_cache.emplace(source_line, std::move(decorations)).first;
        }
        for (const LinkSpan& link : it->second.links) {
          if (run.column >= link.column && run.column < static_cast<size_t>(link.column) + link.length) {
            return link.column == active_hit_target.column;
          }
        }
      }
      return false;
    };

    auto resolve_foreground = [&](VisualRun& run) {
      int32_t role_color = 0;
      if (run.type == VisualRunType::LINK) {
        role_color =
            run.active && colors.active_link_foreground != 0 ? colors.active_link_foreground : colors.link_foreground;
      } else if (run.type == VisualRunType::CODELENS) {
        role_color = run.active && colors.active_codelens_foreground != 0 ? colors.active_codelens_foreground
                                                                          : colors.codelens_foreground;
      }

      if (role_color != 0) {
        run.style.color = role_color;
      } else if (run.style.color == 0 && colors.text_foreground != 0) {
        switch (run.type) {
        case VisualRunType::TEXT:
        case VisualRunType::LINK:
        case VisualRunType::TAB:
        case VisualRunType::CODELENS:
          run.style.color = colors.text_foreground;
          break;
        default:
          break;
        }
      }
    };

    auto collect_override_segments = [&](const VisualRun& run, Vector<size_t>& cuts,
                                         const Vector<TextRunStyleOverride>*& line_overrides) {
      if (!isSourceTextRun(run) || run.text.empty() || run.length == 0) {
        return false;
      }

      const size_t source_line = runSourceLine(visual_line, run);
      const auto overrides_it = input.style_overrides_by_line.find(source_line);
      if (overrides_it == input.style_overrides_by_line.end() || overrides_it->second.empty()) {
        return false;
      }
      line_overrides = &overrides_it->second;

      const size_t run_start = run.column;
      const size_t run_end = run.column + run.length;
      bool has_override = false;
      cuts.clear();
      cuts.push_back(0);
      cuts.push_back(run.text.length());

      for (const TextRunStyleOverride& override : *line_overrides) {
        if (source_line < override.range.start.line || source_line > override.range.end.line) {
          continue;
        }

        const size_t override_start = source_line == override.range.start.line ? override.range.start.column : 0;
        const size_t override_end =
            source_line == override.range.end.line ? override.range.end.column : std::numeric_limits<size_t>::max();
        const size_t intersect_start = std::max(run_start, override_start);
        const size_t intersect_end = std::min(run_end, override_end);
        if (intersect_start >= intersect_end) {
          continue;
        }

        size_t local_start = std::min(intersect_start - run_start, run.text.length());
        size_t local_end = std::min(intersect_end - run_start, run.text.length());
        local_start = UnicodeUtil::clampColumnToGraphemeBoundaryLeft(run.text, local_start);
        local_end = UnicodeUtil::clampColumnToGraphemeBoundaryRight(run.text, local_end);
        if (local_start >= local_end) {
          continue;
        }
        cuts.push_back(local_start);
        cuts.push_back(local_end);
        has_override = true;
      }

      if (!has_override) return false;
      std::sort(cuts.begin(), cuts.end());
      cuts.erase(std::unique(cuts.begin(), cuts.end()), cuts.end());
      return cuts.size() > 1;
    };

    auto resolve_overrides_for_part = [&](const VisualRun& run, size_t part_start, size_t part_end,
                                          const Vector<TextRunStyleOverride>& line_overrides, int32_t& foreground,
                                          bool& clear_background) {
      foreground = 0;
      clear_background = false;
      uint32_t foreground_priority = 0;
      const size_t source_line = runSourceLine(visual_line, run);
      const size_t source_start = run.column + part_start;
      const size_t source_end = run.column + part_end;

      for (const TextRunStyleOverride& override : line_overrides) {
        if (source_line < override.range.start.line || source_line > override.range.end.line) {
          continue;
        }
        const size_t override_start = source_line == override.range.start.line ? override.range.start.column : 0;
        const size_t override_end =
            source_line == override.range.end.line ? override.range.end.column : std::numeric_limits<size_t>::max();
        if (std::max(source_start, override_start) >= std::min(source_end, override_end)) {
          continue;
        }
        if (override.clear_text_background) {
          clear_background = true;
        }
        if (override.foreground_color != 0 && override.priority >= foreground_priority) {
          foreground = override.foreground_color;
          foreground_priority = override.priority;
        }
      }
    };

    auto append_part = [&](const VisualRun& run, size_t start, size_t end, int32_t foreground, bool clear_background) {
      if (start >= end) return;
      VisualRun part = run;
      part.column = run.column + start;
      part.length = end - start;
      part.text = run.text.substr(start, end - start);
      const float prefix_width = start == 0 ? 0.0f : measureWidth(run.text.substr(0, start), run.style.font_style);
      part.x = run.x + prefix_width;
      part.width = measureWidth(part.text, part.style.font_style);
      if (foreground != 0) {
        part.style.color = foreground;
      }
      if (clear_background) {
        part.style.background_color = 0;
      }
      runs.push_back(std::move(part));
    };

    for (size_t index = 0; index < visual_line.runs.size(); ++index) {
      VisualRun& run = visual_line.runs[index];
      run.active = is_active_run(run);
      resolve_foreground(run);

      Vector<size_t> cuts;
      const Vector<TextRunStyleOverride>* line_overrides = nullptr;
      if (!collect_override_segments(run, cuts, line_overrides)) {
        if (has_split) runs.push_back(run);
        continue;
      }

      ensure_runs(index);
      for (size_t cut_index = 0; cut_index + 1 < cuts.size(); ++cut_index) {
        const size_t start = cuts[cut_index];
        const size_t end = cuts[cut_index + 1];
        int32_t foreground = 0;
        bool clear_background = false;
        resolve_overrides_for_part(run, start, end, *line_overrides, foreground, clear_background);
        append_part(run, start, end, foreground, clear_background);
      }
    }

    if (has_split) {
      visual_line.runs = std::move(runs);
    }

    applyWhitespaceMode(visual_line, input);
  }

  void TextLayout::applyWhitespaceMode(VisualLine& visual_line, const VisualRunInput& input) {
    if (input.whitespace_mode == WhitespaceRenderMode::NONE || visual_line.runs.empty()) {
      return;
    }

    struct LineWhitespaceInfo {
      const U16String* text{nullptr};
      size_t leading_end{0};
      size_t trailing_start{0};
    };

    HashMap<size_t, LineWhitespaceInfo> line_info_cache;
    auto get_line_info = [&](size_t source_line) -> const LineWhitespaceInfo* {
      auto it = line_info_cache.find(source_line);
      if (it != line_info_cache.end()) {
        return &it->second;
      }
      if (m_document_ == nullptr || source_line >= m_document_->getLineCount()) {
        return nullptr;
      }
      const U16String& line_text = m_document_->getLineU16TextRef(source_line);
      LineWhitespaceInfo info;
      info.text = &line_text;
      info.leading_end = TextBoundaryUtil::leadingWhitespaceEndColumn(line_text);
      info.trailing_start = TextBoundaryUtil::trailingWhitespaceStartColumn(line_text);
      auto inserted = line_info_cache.emplace(source_line, info);
      return &inserted.first->second;
    };

    auto is_column_selected = [&](size_t source_line, size_t column) {
      if (!input.selection_range.has_value()) return false;
      const TextRange& selection = *input.selection_range;
      if (selection.start == selection.end) return false;
      if (source_line < selection.start.line || source_line > selection.end.line) return false;
      if (selection.start.line == selection.end.line) {
        return column >= selection.start.column && column < selection.end.column;
      }
      if (source_line == selection.start.line) return column >= selection.start.column;
      if (source_line == selection.end.line) return column < selection.end.column;
      return true;
    };

    auto should_render_space = [&](size_t source_line, size_t column) {
      const LineWhitespaceInfo* info = get_line_info(source_line);
      if (info == nullptr || info->text == nullptr) return false;
      const U16String& line_text = *info->text;
      if (column >= line_text.length() || line_text[column] != CHAR16(' ')) return false;
      switch (input.whitespace_mode) {
      case WhitespaceRenderMode::ALL:
        return true;
      case WhitespaceRenderMode::TRAILING:
        return column >= info->trailing_start;
      case WhitespaceRenderMode::SELECTION:
        return is_column_selected(source_line, column);
      case WhitespaceRenderMode::BOUNDARY: {
        if (column < info->leading_end || column >= info->trailing_start) return true;
        const bool prev_space = column > 0 && line_text[column - 1] == CHAR16(' ');
        const bool next_space = column + 1 < line_text.length() && line_text[column + 1] == CHAR16(' ');
        return prev_space || next_space;
      }
      case WhitespaceRenderMode::NONE:
      default:
        return false;
      }
    };

    auto should_render_tab = [&](size_t source_line, size_t column) {
      const LineWhitespaceInfo* info = get_line_info(source_line);
      if (info == nullptr || info->text == nullptr) return false;
      const U16String& line_text = *info->text;
      if (column >= line_text.length() || line_text[column] != CHAR16('\t')) return false;
      switch (input.whitespace_mode) {
      case WhitespaceRenderMode::ALL:
      case WhitespaceRenderMode::BOUNDARY:
        return true;
      case WhitespaceRenderMode::TRAILING:
        return column >= info->trailing_start;
      case WhitespaceRenderMode::SELECTION:
        return is_column_selected(source_line, column);
      case WhitespaceRenderMode::NONE:
      default:
        return false;
      }
    };

    Vector<VisualRun> runs;
    runs.reserve(visual_line.runs.size() + 4);
    bool changed = false;

    auto append_text_part = [&](const VisualRun& run, size_t start, size_t end, VisualRunType type) {
      if (start >= end) return;
      VisualRun part = run;
      part.type = type;
      part.column = run.column + start;
      part.length = end - start;
      part.text = run.text.substr(start, end - start);
      const float prefix_width = start == 0 ? 0.0f : measureWidth(run.text.substr(0, start), run.style.font_style);
      part.x = run.x + prefix_width;
      part.width = measureWidth(part.text, part.style.font_style);
      runs.push_back(std::move(part));
    };

    for (VisualRun run : visual_line.runs) {
      const size_t source_line = runSourceLine(visual_line, run);
      if (run.type == VisualRunType::TAB) {
        if (should_render_tab(source_line, run.column)) {
          run.text = CHAR16("\t");
          changed = true;
        } else {
          run.text.clear();
        }
        runs.push_back(std::move(run));
        continue;
      }

      if ((run.type != VisualRunType::TEXT && run.type != VisualRunType::LINK) || run.text.empty()) {
        runs.push_back(std::move(run));
        continue;
      }

      size_t segment_start = 0;
      bool segment_marker = false;
      bool has_segment = false;
      for (size_t index = 0; index < run.text.length(); ++index) {
        const bool is_visible_space =
            run.text[index] == CHAR16(' ') && should_render_space(source_line, run.column + index);
        if (!has_segment) {
          segment_start = index;
          segment_marker = is_visible_space;
          has_segment = true;
          continue;
        }
        if (is_visible_space != segment_marker) {
          append_text_part(run, segment_start, index, segment_marker ? VisualRunType::WHITESPACE : run.type);
          changed = changed || segment_marker;
          segment_start = index;
          segment_marker = is_visible_space;
        }
      }

      if (has_segment) {
        append_text_part(run, segment_start, run.text.length(), segment_marker ? VisualRunType::WHITESPACE : run.type);
        changed = changed || segment_marker;
      } else {
        runs.push_back(std::move(run));
      }
    }

    if (changed) {
      visual_line.runs = std::move(runs);
    }
  }

  void TextLayout::wrapLineRuns(size_t line_index, float start_y, float line_height, Vector<VisualRun>& runs,
                                Vector<VisualLine>& out_lines, size_t wrap_index_offset) {
    const float text_area_x = m_layout_metrics_.textAreaX();
    const float wrap_width = m_viewport_.width - text_area_x;
    if (wrap_width <= 0) {
      // Viewport is too small: do not wrap, output single line
      VisualLine vl = {line_index, wrap_index_offset};
      vl.line_number_position = {m_layout_metrics_.line_number_margin, start_y};
      vl.kind = VisualLineKind::CONTENT;
      vl.owns_gutter_semantics = true;
      vl.runs = std::move(runs);
      out_lines.push_back(std::move(vl));
      return;
    }

    size_t wrap_index = wrap_index_offset;
    float current_x = 0; // Accumulated width in current line
    VisualLine current_line = {line_index, wrap_index};
    current_line.line_number_position = {m_layout_metrics_.line_number_margin, start_y};
    current_line.kind = VisualLineKind::CONTENT;
    current_line.owns_gutter_semantics = true;

    for (size_t ri = 0; ri < runs.size(); ++ri) {
      VisualRun& run = runs[ri];

      // For non-TEXT type (INLAY_HINT / TAB), keep as whole and do not split
      if (run.type == VisualRunType::INLAY_HINT || run.type == VisualRunType::TAB) {
        if (current_x + run.width > wrap_width && current_x > 0) {
          // Wrap to next line
          out_lines.push_back(std::move(current_line));
          ++wrap_index;
          float new_y = start_y + static_cast<float>(wrap_index - wrap_index_offset) * line_height;
          current_line = {line_index, wrap_index};
          current_line.line_number_position = {m_layout_metrics_.line_number_margin, new_y};
          current_line.kind = VisualLineKind::CONTENT;
          current_line.owns_gutter_semantics = false;
          current_x = 0;
        }
        run.x = current_x;
        current_x += run.width;
        current_line.runs.push_back(run);
        continue;
      }

      // TEXT / PHANTOM_TEXT: wrap grapheme by grapheme
      const U16String& run_text = run.text;
      if (run_text.empty()) {
        current_line.runs.push_back(run);
        continue;
      }

      // If full run fits, add directly
      if (current_x + run.width <= wrap_width) {
        run.x = current_x;
        current_x += run.width;
        current_line.runs.push_back(run);
        continue;
      }

      // Need to split run
      size_t seg_start_u16 = 0;
      size_t current_u16 = 0;
      float seg_width = 0;
      // In WORD_BREAK mode, record nearest word boundary
      size_t last_word_break_u16 = 0;
      float last_word_break_width = 0;
      bool has_word_break = false;

      while (current_u16 < run_text.length()) {
        const size_t grapheme_end = UnicodeUtil::nextGraphemeBoundaryColumn(run_text, current_u16);
        if (grapheme_end <= current_u16) {
          break;
        }
        const size_t grapheme_u16_len = grapheme_end - current_u16;
        U16String grapheme_text = run_text.substr(current_u16, grapheme_u16_len);
        float char_width = measureWidth(grapheme_text, run.style.font_style);

        // WORD_BREAK mode: check whether there is a word boundary after this grapheme.
        if (m_wrap_mode_ == WrapMode::WORD_BREAK && grapheme_u16_len > 0) {
          U16Char ch = run_text[current_u16];
          if (TextBoundaryUtil::isWordWrapBreakChar(ch)) {
            last_word_break_u16 = grapheme_end;
            last_word_break_width = seg_width + char_width;
            has_word_break = true;
          }
        }

        if (current_x + seg_width + char_width > wrap_width && (seg_start_u16 < current_u16 || current_x > 0)) {
          // Need to break line here
          size_t break_u16;
          float break_width;
          if (m_wrap_mode_ == WrapMode::WORD_BREAK && has_word_break && last_word_break_u16 > seg_start_u16) {
            break_u16 = last_word_break_u16;
            break_width = last_word_break_width;
          } else {
            break_u16 = current_u16;
            break_width = seg_width;
          }

          // Output [seg_start_u16, break_u16) to current line
          if (break_u16 > seg_start_u16) {
            U16String seg_text = run_text.substr(seg_start_u16, break_u16 - seg_start_u16);
            VisualRun seg_run;
            seg_run.type = run.type;
            seg_run.column = run.column + seg_start_u16;
            seg_run.length = break_u16 - seg_start_u16;
            seg_run.style = run.style;
            seg_run.source_line = run.source_line;
            seg_run.x = current_x;
            seg_run.width = break_width;
            seg_run.text = std::move(seg_text);
            current_line.runs.push_back(seg_run);
          }

          // Wrap to next line
          out_lines.push_back(std::move(current_line));
          ++wrap_index;
          float new_y = start_y + static_cast<float>(wrap_index - wrap_index_offset) * line_height;
          current_line = {line_index, wrap_index};
          current_line.line_number_position = {m_layout_metrics_.line_number_margin, new_y};
          current_line.kind = VisualLineKind::CONTENT;
          current_line.owns_gutter_semantics = false;
          current_x = 0;
          seg_start_u16 = break_u16;
          seg_width = 0;
          has_word_break = false;
          last_word_break_u16 = seg_start_u16;
          last_word_break_width = 0;

          // Recompute width from seg_start_u16 to current_u16 (scanned but not output yet)
          if (seg_start_u16 < current_u16) {
            U16String leftover = run_text.substr(seg_start_u16, current_u16 - seg_start_u16);
            seg_width = measureWidth(leftover, run.style.font_style);
          }
          // Add current grapheme
          seg_width += char_width;
          current_u16 = grapheme_end;
          continue;
        }

        seg_width += char_width;
        current_u16 = grapheme_end;
      }

      // Output remaining segment
      if (seg_start_u16 < run_text.length()) {
        U16String remaining = run_text.substr(seg_start_u16);
        VisualRun rem_run;
        rem_run.type = run.type;
        rem_run.column = run.column + seg_start_u16;
        rem_run.length = run_text.length() - seg_start_u16;
        rem_run.style = run.style;
        rem_run.source_line = run.source_line;
        rem_run.x = current_x;
        rem_run.width = seg_width;
        rem_run.text = std::move(remaining);
        current_line.runs.push_back(rem_run);
        current_x += seg_width;
      }
    }

    // Output last line (output even if empty)
    out_lines.push_back(std::move(current_line));
  }

  void TextLayout::appendFoldTailRuns(size_t index, size_t line_columns, CachedLineLayout& cached) {
    VisualLine& last_vl = cached.visual_lines.back();
    last_vl.fold_state = FoldState::COLLAPSED;

    float fold_x = 0;
    for (const VisualRun& run : last_vl.runs) {
      fold_x += run.width;
    }

    VisualRun fold_run;
    fold_run.type = VisualRunType::FOLD_PLACEHOLDER;
    fold_run.column = line_columns;
    fold_run.length = 0;
    fold_run.x = fold_x;

    static const U16String kFoldText = CHAR16(" \u2026 ");
    fold_run.text = kFoldText;
    fold_run.width = measureWidth(kFoldText, FONT_STYLE_NORMAL);
    fold_run.padding = m_layout_metrics_.inlay_hint_padding;
    fold_run.margin = m_layout_metrics_.inlay_hint_margin;
    fold_run.width += fold_run.padding * 2 + fold_run.margin * 2;
    last_vl.runs.push_back(std::move(fold_run));

    FoldTailProjection projection;
    if (!resolveFoldTailProjectionForOwnerLine(index, projection)) return;

    const size_t end_line_idx = projection.source_line;
    const U16String& end_text = m_document_->getLineU16TextRef(end_line_idx);

    LineLayoutDecorations end_decorations = m_document_->getDecorations().getLineLayoutDecorations(end_line_idx);
    Vector<VisualRun> end_runs;
    buildLineRuns(end_line_idx, end_text, end_decorations, end_runs);

    float append_x = 0;
    for (const VisualRun& r : last_vl.runs) {
      append_x += r.width;
    }

    for (VisualRun& end_run : end_runs) {
      if (!isSourceTextRun(end_run)) continue;

      size_t run_start = end_run.column;
      size_t run_end = end_run.column + end_run.length;

      if (run_end <= projection.visible_start) continue;

      if (run_start < projection.visible_start) {
        size_t skip_chars = projection.visible_start - run_start;
        end_run.text = end_run.text.substr(skip_chars);
        end_run.column += skip_chars;
        end_run.length -= skip_chars;
        end_run.width = measureWidth(end_run.text, end_run.style.font_style);
      }

      end_run.x = append_x;
      end_run.source_line = projection.source_line;

      append_x += end_run.width;
      last_vl.runs.push_back(std::move(end_run));
    }
  }

  void TextLayout::appendLineBreakRun(size_t owner_line, CachedLineLayout& cached) {
    if (m_document_ == nullptr || cached.visual_lines.empty()) return;
    const size_t line_count = m_document_->getLineCount();
    if (owner_line >= line_count) return;

    size_t source_line = owner_line;
    FoldTailProjection projection;
    if (resolveFoldTailProjectionForOwnerLine(owner_line, projection)) {
      source_line = projection.source_line;
    }
    if (source_line >= line_count || m_document_->getLineEnding(source_line) == LineEnding::NONE) {
      return;
    }

    VisualLine* target_line = nullptr;
    for (auto it = cached.visual_lines.rbegin(); it != cached.visual_lines.rend(); ++it) {
      if (it->kind == VisualLineKind::CONTENT) {
        target_line = &(*it);
        break;
      }
    }
    if (target_line == nullptr) return;

    float marker_x = 0.0f;
    for (const VisualRun& run : target_line->runs) {
      marker_x += run.width;
    }

    static const U16String kLineBreakText = CHAR16("\u21B5");
    VisualRun run;
    run.type = VisualRunType::NEWLINE;
    run.column = m_document_->getLineColumns(source_line);
    run.length = 0;
    run.source_line = source_line == target_line->logical_line ? kVisualRunOwnerLine : source_line;
    run.x = marker_x;
    run.text = kLineBreakText;
    run.width = measureWidth(kLineBreakText, FONT_STYLE_NORMAL);
    target_line->runs.push_back(std::move(run));
  }

  float TextLayout::computeLineNumberWidth() const {
    size_t line_count = std::max(static_cast<size_t>(1), m_document_->getLineCount());
    if (m_diff_state_ != nullptr && m_diff_state_->show_dual_line_numbers) {
      line_count = std::max(line_count, m_diff_state_->diff_result.original_line_count);
    }
    uint32_t line_number_bits = static_cast<uint32_t>(std::log10(line_count) + 1 + 1e-10);
    if (m_is_monospace_) {
      return m_number_width_ * line_number_bits;
    } else {
      U8String test_text(line_number_bits, '9');
      return m_measurer_->measureWidth(test_text, FONT_STYLE_NORMAL);
    }
  }

  void TextLayout::buildGutterIconRenderItems(size_t logical_line, float line_top_screen, float gutter_offset,
                                              Vector<GutterIconRenderItem>& out_items) const {
    const Vector<GutterIcon>& gutter_icons = m_document_->getDecorations().getLineGutterIcons(logical_line);
    if (gutter_icons.empty()) return;

    const float line_height = getLineHeight();
    const float icon_size = m_layout_metrics_.font_height;
    if (icon_size <= 0) return;
    const float icon_top = line_top_screen + std::max(0.0f, (line_height - icon_size) * 0.5f);

    if (m_layout_metrics_.max_gutter_icons == 0) {
      GutterIconRenderItem item;
      item.logical_line = logical_line;
      item.icon_id = gutter_icons[0].icon_id;
      item.rect = {m_layout_metrics_.line_number_margin + gutter_offset, icon_top, icon_size, icon_size};
      out_items.push_back(std::move(item));
      return;
    }

    const size_t max_icons = std::min(static_cast<size_t>(m_layout_metrics_.max_gutter_icons), gutter_icons.size());
    const float split_x = m_layout_metrics_.gutterWidth();
    const bool show_fold_arrows = m_layout_metrics_.shouldShowFoldArrows();
    const float fold_lane_left =
        split_x - m_layout_metrics_.line_number_margin - m_layout_metrics_.foldArrowAreaWidth();
    float icon_right = show_fold_arrows ? fold_lane_left : (split_x - 2.0f);
    icon_right += gutter_offset;
    for (size_t idx = 0; idx < max_icons; ++idx) {
      const size_t icon_index = max_icons - 1 - idx;
      GutterIconRenderItem item;
      item.logical_line = logical_line;
      item.icon_id = gutter_icons[icon_index].icon_id;
      item.rect = {icon_right - icon_size, icon_top, icon_size, icon_size};
      out_items.push_back(std::move(item));
      icon_right -= icon_size;
    }
  }

  bool TextLayout::buildFoldMarkerRenderItem(size_t logical_line, float line_top_screen, float gutter_offset,
                                             FoldMarkerRenderItem& out_item) const {
    if (!m_layout_metrics_.shouldShowFoldArrows()) return false;
    int fs = m_document_->getDecorations().getFoldStateForLine(logical_line);
    if (fs == 0) return false;
    const float fold_width = m_layout_metrics_.foldArrowAreaWidth();
    if (fold_width <= 0) return false;
    const float split_x = m_layout_metrics_.gutterWidth();
    const float fold_left = split_x - m_layout_metrics_.line_number_margin - fold_width + gutter_offset;
    const float marker_height = m_layout_metrics_.font_height;
    const float line_height = getLineHeight();
    const float marker_top = line_top_screen + std::max(0.0f, (line_height - marker_height) * 0.5f);
    out_item.logical_line = logical_line;
    out_item.fold_state = static_cast<FoldState>(fs);
    out_item.rect = {fold_left, marker_top, fold_width, marker_height};
    return true;
  }

  const VisualLine* TextLayout::findGutterOwnerLine(const CachedLineLayout& cached) const {
    for (const VisualLine& visual_line : cached.visual_lines) {
      if (visual_line.owns_gutter_semantics) {
        return &visual_line;
      }
    }
    return nullptr;
  }

  float TextLayout::getGutterOwnerTopScreen(const CachedLineLayout& cached, double line_start_y,
                                            double scroll_y) const {
    const VisualLine* gutter_owner = findGutterOwnerLine(cached);
    double local_y = 0.0;
    if (gutter_owner != nullptr) {
      local_y = cached.is_virtual_wrap
                    ? static_cast<double>(gutter_owner->wrap_index) * static_cast<double>(getLineHeight())
                    : static_cast<double>(gutter_owner->line_number_position.y);
    }
    return static_cast<float>((line_start_y + local_y) - scroll_y);
  }

  size_t TextLayout::findHitLine(double abs_y) {
    if (m_document_ == nullptr) {
      return 0;
    }
    const size_t size = m_document_->getLineCount();
    if (size == 0) {
      return 0;
    }
    size_t hit_line = std::min(findLineAtDocumentY(abs_y), size - 1);
    layoutLine(hit_line);
    while (hit_line < size && isLineHidden_(hit_line)) {
      if (hit_line == 0) break;
      --hit_line;
    }
    return hit_line;
  }

  size_t TextLayout::findHitWrapIndex(const CachedLineLayout& cached, double abs_y, double line_start_y,
                                      float line_height) const {
    const double local_y = abs_y - line_start_y;
    size_t target_wrap = 0;
    if (cached.visual_lines.size() > 1) {
      for (size_t vi = 0; vi < cached.visual_lines.size(); ++vi) {
        const double vl_y = cached.is_virtual_wrap
                                ? static_cast<double>(cached.visual_lines[vi].wrap_index)
                                      * static_cast<double>(line_height)
                                : static_cast<double>(cached.visual_lines[vi].line_number_position.y);
        if (local_y < vl_y + static_cast<double>(line_height)) {
          target_wrap = vi;
          break;
        }
        target_wrap = vi;
      }
    }
    return target_wrap;
  }

  TextPosition TextLayout::mapVisualLineToPointerTarget(size_t logical_line, const VisualLine& visual_line) const {
    const auto& semantics = getVisualLineSemantics(visual_line.kind);
    switch (semantics.pointer_hit) {
    case PointerHitPolicy::OWNER_LINE_START:
      return {logical_line, 0};
    case PointerHitPolicy::CONTENT:
    default:
      return {logical_line, 0};
    }
  }

  TextPosition TextLayout::mapVisualLineToTextBoundary(size_t logical_line, const VisualLine& visual_line) const {
    if (m_document_ == nullptr) {
      return {0, 0};
    }
    const auto& semantics = getVisualLineSemantics(visual_line.kind);
    switch (semantics.text_boundary) {
    case TextBoundaryPolicy::PREVIOUS_VISIBLE_LINE_END:
      return previousVisibleLineEnd(logical_line);
    case TextBoundaryPolicy::OWNER_LINE_END:
      return {logical_line, m_document_->getLineColumns(logical_line)};
    case TextBoundaryPolicy::CONTENT:
    default:
      return {logical_line, 0};
    }
  }

  bool TextLayout::getVisualLineTextColumnExtent(const VisualLine& visual_line, size_t source_line, size_t& out_col_min,
                                                 size_t& out_col_max, float& out_total_width) {
    out_col_min = SIZE_MAX;
    out_col_max = 0;
    out_total_width = 0;
    float vl_x = 0;
    for (const VisualRun& run : visual_line.runs) {
      const float run_right = vl_x + run.width;
      if (!isSourceTextRun(run) || runSourceLine(visual_line, run) != source_line) {
        vl_x = run_right;
        continue;
      }
      out_col_min = std::min(out_col_min, static_cast<size_t>(run.column));
      out_col_max = std::max(out_col_max, static_cast<size_t>(run.column + run.length));
      out_total_width = run_right;
      vl_x = run_right;
    }
    return out_col_min != SIZE_MAX;
  }

  bool TextLayout::columnToVisualLineX(const VisualLine& visual_line, size_t source_line, size_t column,
                                       bool allow_line_end, float& out_x) {
    float vl_x = 0;
    for (const VisualRun& run : visual_line.runs) {
      if (!isSourceTextRun(run) || runSourceLine(visual_line, run) != source_line) {
        vl_x += run.width;
        continue;
      }

      size_t run_start = run.column;
      size_t run_end = run.column + run.length;
      bool inside =
          allow_line_end ? (column >= run_start && column <= run_end) : (column >= run_start && column < run_end);
      if (!inside) {
        vl_x += run.width;
        continue;
      }

      if (run.type == VisualRunType::TAB) {
        out_x = (column == run_start) ? vl_x : vl_x + run.width;
      } else {
        size_t offset = column - run_start;
        float prefix_w = 0;
        if (offset > 0) {
          U16String prefix = run.text.substr(0, offset);
          prefix_w = measureWidth(prefix, run.style.font_style);
        }
        out_x = vl_x + prefix_w;
      }
      return true;
    }
    return false;
  }

  TextPosition TextLayout::previousVisibleLineEnd(size_t logical_line) const {
    if (m_document_ == nullptr || logical_line == 0 || m_document_->getLineCount() == 0) {
      return {0, 0};
    }
    size_t line = logical_line;
    while (line > 0) {
      --line;
      if (!isLineHidden_(line)) {
        return {line, m_document_->getLineColumns(line)};
      }
    }
    return {0, 0};
  }
#pragma endregion
}
