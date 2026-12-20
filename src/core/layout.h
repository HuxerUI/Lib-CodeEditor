//
// Created by Scave on 2025/12/7.
//

#ifndef HUXERUI_CODEEDITOR_CORE_LAYOUT_H
#define HUXERUI_CODEEDITOR_CORE_LAYOUT_H

#include <functional>
#include <list>
#include <optional>
#include <utility>

#include "core/decoration.h"
#include "core/document.h"
#include "core/gesture.h"
#include "core/line_height_tree.h"
#include "core/visual.h"

namespace huxerui::codeeditor {

  /// Font metric info
  struct CoreFontMetrics {
    float ascent;
    float descent;
  };

  /// Visible line region info
  struct VisibleLineInfo {
    /// Index of first visible line
    size_t first_line{0};
    /// Index of last visible line
    size_t last_line{0};
    /// Y position of the first visible line (negative when only partially visible)
    float first_line_y{0};
  };

  /// Scroll bounds and content size info (used by platform scrollbar calculations)
  struct ScrollBounds {
    /// Text area start x (usually equal to gutter width)
    float text_area_x{0};
    /// Text area width (viewport - gutter)
    float text_area_width{0};
    /// Total content width (no-wrap = longest visual line; wrap = text area width)
    double content_width{0};
    /// Total content height
    double content_height{0};
    /// Maximum horizontal scroll
    double max_scroll_x{0};
    /// Maximum vertical scroll
    double max_scroll_y{0};
  };

  struct TextRunStyleOverride {
    TextRange range;
    int32_t foreground_color{0};
    bool clear_text_background{false};
    uint32_t priority{0};
  };

  /// Input used to finalize layout runs for the render model.
  /// It does not affect geometry or layout caches.
  struct VisualRunInput {
    /// Active interactive hit target for clickable runs such as CodeLens or Link.
    HitTarget active_hit_target;
    /// Current logical text selection range
    std::optional<TextRange> selection_range;
    /// Render-time editor styles applied to visual runs (non-owning, zero-copy)
    const CoreRenderStyles* styles{nullptr};
    /// Whitespace marker rendering mode for the emitted render model
    WhitespaceRenderMode whitespace_mode{WhitespaceRenderMode::NONE};
    /// Concrete text style overrides grouped by logical source line
    HashMap<size_t, Vector<TextRunStyleOverride>> style_overrides_by_line;
  };

  enum class PointerHitPolicy : uint8_t {
    CONTENT = 0,
    OWNER_LINE_START = 1,
  };

  enum class TextBoundaryPolicy : uint8_t {
    CONTENT = 0,
    PREVIOUS_VISIBLE_LINE_END = 1,
    OWNER_LINE_END = 2,
  };

  enum class TextSemanticsPolicy : uint8_t {
    PARTICIPATES = 0,
    SKIP = 1,
  };

  struct VisualLineSemantics {
    PointerHitPolicy pointer_hit{PointerHitPolicy::CONTENT};
    TextBoundaryPolicy text_boundary{TextBoundaryPolicy::CONTENT};
    TextSemanticsPolicy text_semantics{TextSemanticsPolicy::PARTICIPATES};
  };

  inline const VisualLineSemantics& getVisualLineSemantics(VisualLineKind kind) {
    static const VisualLineSemantics content{PointerHitPolicy::CONTENT, TextBoundaryPolicy::CONTENT,
                                             TextSemanticsPolicy::PARTICIPATES};
    static const VisualLineSemantics phantom{PointerHitPolicy::CONTENT, TextBoundaryPolicy::OWNER_LINE_END,
                                             TextSemanticsPolicy::SKIP};
    static const VisualLineSemantics codelens{PointerHitPolicy::OWNER_LINE_START,
                                              TextBoundaryPolicy::PREVIOUS_VISIBLE_LINE_END, TextSemanticsPolicy::SKIP};

    switch (kind) {
    case VisualLineKind::PHANTOM:
      return phantom;
    case VisualLineKind::CODELENS:
    case VisualLineKind::DIFF_REMOVED:
    case VisualLineKind::DIFF_SPACER:
    case VisualLineKind::DIFF_COLLAPSED:
      return codelens;
    case VisualLineKind::CONTENT:
    default:
      return content;
    }
  }

  /// Text width measurement interface implemented by the upper layer (native UTF-8, zero-copy views)
  class CoreTextMeasurer {
  public:
    virtual ~CoreTextMeasurer() = default;

    /// Measure pixel width of editor main-font UTF-8 text
    virtual float measureWidth(std::string_view utf8_text, int32_t font_style) = 0;

    /// Measure pixel width of InlayHint UTF-8 text
    virtual float measureInlayHintWidth(std::string_view utf8_text) = 0;

    /// Measure pixel width of InlayHint icon by string ID
    virtual float measureIconWidth(std::string_view icon_id) = 0;

    /// Get ascent/descent metrics of current font
    virtual CoreFontMetrics getFontMetrics() = 0;
  };

  /// Vertical span of a logical line or line band in document or viewport coordinates.
  struct LineVerticalRange {
    double top_y{0};
    double bottom_y{0};
  };

  /// Cached layout entry owned by TextLayout's bounded hot-line LRU cache.
  /// All VisualLine::line_number_position.y values are stored relative to line start (0, line_height, ...).
  struct CachedLineLayout {
    Vector<VisualLine> visual_lines;
    /// Maximum visual width measured for this logical line (used for horizontal scroll bounds).
    double measured_width{0.0};
    /// Total visual rows occupied by this logical line (including prefix rows and wrapped rows).
    uint32_t visual_rows{1};
    /// True when the line exceeds kLongLineColumnThreshold and uses windowed/chunked layout.
    bool is_long_line{false};
    /// True when an ultra-long line uses fixed-column virtual soft-wrap instead of horizontal slicing.
    bool is_virtual_wrap{false};
    /// Cached UTF-16 column count of the full logical line when is_long_line is true.
    size_t total_columns{0};
    /// Inclusive start / exclusive end UTF-16 columns cached in NONE-wrap horizontal window mode.
    size_t window_start_col{0};
    size_t window_end_col{0};
    /// Estimated pixel X offset of window_start_col from line start in NONE-wrap horizontal window mode.
    double window_base_x{0.0};
    /// Fixed UTF-16 columns per virtual wrapped row (derived from viewport width / char_advance).
    size_t wrap_chunk_cols{0};
    /// Inclusive chunk index range currently materialized in visual_lines (after wrap_prefix_rows).
    size_t wrap_first_chunk{0};
    size_t wrap_last_chunk{0};
    /// Leading non-content rows (diff removed/spacer/CodeLens) stored before virtual wrap chunks.
    size_t wrap_prefix_rows{0};
    /// Reference monospace advance used to estimate horizontal/virtual-wrap column mapping.
    float char_advance{8.0f};
  };

  /// Text layout engine
  class TextLayout {
  public:
    /// Maximum number of logical lines kept in the hot-line LRU layout cache.
    static constexpr size_t kLayoutCacheCapacity = 2048;
    /// Maximum entries kept in the text-run width measurement cache.
    static constexpr size_t kMaxTextWidthEntries = 32768;
    /// UTF-16 column threshold above which a logical line switches from full-line UTF-16
    /// materialization to O(viewport) windowed slicing (NONE mode) or virtual chunked soft-wrap
    /// (wrap modes). Shared across layout, word selection, cursor clamping, and IME paths to
    /// prevent multi-megabyte single lines (e.g. minified JSON/JS) from stalling or OOMing.
    static constexpr size_t kLongLineColumnThreshold = 4096;

    // --- Configuration ---

    TextLayout(const SharedPtr<CoreTextMeasurer>& measurer, const TextStyleRegistry& text_styles);

    void loadDocument(const SharedPtr<CoreDocument>& document);

    void setDiffPresentation(const struct DiffPresentation* diff_state);

    const struct DiffPresentation* getDiffPresentation() const { return m_diff_state_; }

    void setViewport(const Size& viewport);

    void setViewState(const ViewState& view_state);

    void setWrapMode(WrapMode mode);

    void setRenderLineBreaks(bool enabled);

    void setTabSize(uint32_t tab_size);

    uint32_t getTabSize() const;

    void resetMeasurer();

    LayoutMetrics& getLayoutMetrics();

    /// Invalidate wrapped geometry if the new gutter changes the available text width.
    void setGutterMetrics(const LayoutMetrics& metrics);

    /// Refresh derived gutter columns after a change to line count or fold regions.
    void syncGutter();

    // --- Layout & render ---

    /// Ensure logical line `index` is laid out in the hot-line LRU cache and return a stable reference to it.
    const CachedLineLayout& layoutLine(size_t index);

    VisibleLineInfo layoutVisibleLines(EditorRenderModel& model);

    void finalizeVisualRuns(EditorRenderModel& model, const VisualRunInput& input);

    // --- Hit-testing & coordinate mapping ---

    CaretHit hitTestPointer(const PointF& screen_point);

    CaretHit hitTestTextBoundary(const PointF& screen_point);

    HitTarget hitTestDecoration(const PointF& screen_point);

    PointF getPositionScreenCoord(const TextPosition& position, CaretAffinity affinity = CaretAffinity::DOWNSTREAM);

    void getColumnScreenRange(size_t line, size_t col_start, size_t col_end, float& out_x_start, float& out_x_end,
                              float& out_y);

    void getColumnSelectionRects(size_t line, size_t col_start, size_t col_end, float rect_height,
                                 Vector<Rect>& out_rects);

    // --- Metrics & LineHeightTree queries ---

    float getLineHeight() const;

    double getContentHeight();

    double getMaxLineWidth();

    ScrollBounds getScrollBounds();

    void clampScroll(double& scroll_x, double& scroll_y);

    void normalizeViewState(ViewState& view_state);

    // A passive update restores this position once, without constraining subsequent user scrolling.
    struct ViewportAnchor {
      size_t line{0};
      double offset{0};
      size_t chunk_cols{0};
    };

    /// Record the top logical line and the viewport's offset into it before a layout change.
    ViewportAnchor captureViewportAnchor() const;

    /// Restore the anchor using the new line heights and clamp both scroll axes.
    void restoreViewportAnchor(ViewState& view_state, const ViewportAnchor& anchor);

    /// Get exact start y of a logical line in document coordinates via LineHeightTree in O(log K).
    double getLineStartY(size_t line) const;

    /// Get exact height of a logical line via LineHeightTree in O(log K).
    double getLineHeightAt(size_t line) const;

    /// Find the first visible logical line covering absolute document y in O(log K).
    size_t findLineAtDocumentY(double abs_y) const;

    /// Get vertical band [top_y, bottom_y] for logical line range [start_line, start_line + line_count).
    LineVerticalRange getLineBandRange(size_t start_line, size_t line_count, bool viewport_space = false);

    // --- Cache & edit synchronization ---

    /// Drop a line's cached geometry and retain its height until the next measurement.
    void invalidateLine(size_t line);

    /// Drop cached line geometry and reset the maximum width while keeping the current row counts.
    void invalidateAllLines();

    /// Discard measured heights too, rebuilding estimates from the current document and presentation.
    void resetLayout();

    /// Replace one decoration's contribution to a line's height, in visual rows.
    void adjustDecorationRows(size_t line, uint32_t before, uint32_t after);

    /// Replace phantom continuation rows. The first segment wraps with the document text.
    void adjustPhantomTextRows(size_t line, const Vector<PhantomText>& before, const Vector<PhantomText>& after);

    /// Remove continuation heights before clearing the document's phantom text.
    void removePhantomTextRows();

    /// Remove the extra row on each decorated line before clearing the document's CodeLens items.
    void removeCodeLensRows();

    /// Adjust layout cache and height tree for a document edit.
    void adjustForEdit(const TextRange& old_range, const TextPosition& new_end);

    /// Restore the old hidden ranges before applying the current folds. Other visible lines
    /// retain their measured wrap heights even when their cached geometry has been evicted.
    void syncFoldHiddenRanges(const Vector<CollapsedFoldInterval>& previously_hidden);

    // --- Fold tail projection ---

    bool isFoldTailProjectedPosition(const TextPosition& position, bool include_end, size_t* out_owner_line = nullptr);

    bool getFoldTailProjectedRange(size_t owner_line, TextRange& out_range);

  private:
    struct TextWidthKey {
      U16String text;
      int32_t font_style;
      bool operator==(const TextWidthKey& other) const {
        return font_style == other.font_style && text == other.text;
      }
    };

    struct TextWidthKeyHash {
      size_t operator()(const TextWidthKey& key) const {
        size_t h1 = std::hash<U16String>{}(key.text);
        size_t h2 = std::hash<int32_t>{}(key.font_style);
        return h1 ^ (h2 << 16);
      }
    };

    struct FoldTailProjection {
      size_t owner_line{0};
      size_t source_line{0};
      size_t visible_start{0};
      size_t visible_end{0};
    };

    CachedLineLayout* findCachedLine_(size_t line);

    CachedLineLayout& storeCachedLine_(size_t line, CachedLineLayout&& entry);

    void clearLayoutCache_();

    /// Derive gutter widths without triggering a separate layout update.
    void updateGutterMetrics_();

    /// Invalidate wrapped geometry when the viewport or gutter changes the text width.
    void onTextAreaWidthChanged_();

    /// Recompute known virtual line heights from column counts without measuring text.
    void refreshVirtualRows_();

    /// Use measured continuation rows when available. Otherwise count the explicit continuation lines.
    uint32_t phantomRows_(size_t line, const Vector<PhantomText>& items) const;

    /// Rebuild the height tree from a uniform one-row baseline.
    void syncNonDefaultRows_();

    /// Apply folds, diff rows and decoration heights to a fresh tree or a fold update.
    void applyRowEstimates_(bool preserve_measured);

    void recomputeMaxWidthFromCache_();

    void observeLineWidth_(size_t line, double width);

    /// Compute fixed UTF-16 columns per virtual wrap chunk for ultra-long lines under current viewport/metrics.
    size_t computeVirtualWrapChunkCols_() const;

    uint32_t estimateDefaultVisualRows_(size_t line) const;

    bool isLineHidden_(size_t line) const;

    bool isCachedLongLineWindowValid_(const CachedLineLayout& cached, size_t line) const;

    /// Materialize only the overscanned viewport slice/chunks of an ultra-long line (> kLongLineColumnThreshold).
    /// When prev_cached is supplied with matching virtual-wrap geometry, overlapping chunks are moved in place.
    void layoutLongLine_(size_t index, size_t total_cols, CachedLineLayout& out_cached,
                         CachedLineLayout* prev_cached = nullptr);

    float measureWidth(const U16String& text, int32_t font_style = FONT_STYLE_NORMAL);

    VisibleLineInfo resolveVisibleLines();

    void layoutLineIntoVisualLines(size_t line_index, const U16String& line_text,
                                   Vector<VisualLine>& out_visual_lines);

    void buildLineRuns(size_t line_index, const U16String& line_text, const LineLayoutDecorations& decorations,
                       Vector<VisualRun>& runs);

    void cropVisualLineRuns(VisualLine& visual_line, double scroll_x, double window_base_x);

    void finalizeVisualLineRuns(VisualLine& visual_line, const VisualRunInput& input);

    void applyWhitespaceMode(VisualLine& visual_line, const VisualRunInput& input);

    void wrapLineRuns(size_t line_index, float start_y, float line_height, Vector<VisualRun>& runs,
                      Vector<VisualLine>& out_lines, size_t wrap_index_offset = 0);

    void appendFoldTailRuns(size_t index, size_t line_columns, CachedLineLayout& cached);

    void appendLineBreakRun(size_t owner_line, CachedLineLayout& cached);

    void buildRemovedDiffVisualLine(size_t owner_line, size_t wrap_index, float y,
                                    const struct DiffRemovedLineEntry& entry, VisualLine& out_vl);

    float computeLineNumberWidth() const;

    size_t findHitLine(double abs_y);

    size_t findHitWrapIndex(const CachedLineLayout& cached, double abs_y, double line_start_y, float line_height) const;

    CaretHit hitTestInternal(const PointF& screen_point, bool text_boundary);

    TextPosition hitTestPositionInternal(const PointF& screen_point, bool text_boundary);

    TextPosition mapVisualLineToPointerTarget(size_t logical_line, const VisualLine& visual_line) const;

    TextPosition mapVisualLineToTextBoundary(size_t logical_line, const VisualLine& visual_line) const;

    TextPosition previousVisibleLineEnd(size_t logical_line) const;

    bool buildFoldTailProjection(const FoldRegion& region, FoldTailProjection& out_projection);

    bool resolveFoldTailProjectionForOwnerLine(size_t owner_line, FoldTailProjection& out_projection);

    bool resolveFoldTailProjectionForSourceLine(size_t source_line, FoldTailProjection& out_projection);

    bool resolveSourceVisualOwnerLine(size_t source_line, size_t range_start, size_t range_end, bool include_empty_end,
                                      size_t& out_owner_line);

    bool getVisualLineTextColumnExtent(const VisualLine& visual_line, size_t source_line, size_t& out_col_min,
                                       size_t& out_col_max, float& out_total_width);

    bool columnToVisualLineX(const VisualLine& visual_line, size_t source_line, size_t column, bool allow_line_end,
                             float& out_x);

    void resolveColumnXRange(size_t line, size_t col_start, size_t col_end, float& out_x_start, float& out_x_end);

    void buildGutterIconRenderItems(size_t logical_line, float line_top_screen, float gutter_offset,
                                    Vector<GutterIconRenderItem>& out_items) const;

    bool buildFoldMarkerRenderItem(size_t logical_line, float line_top_screen, float gutter_offset,
                                   FoldMarkerRenderItem& out_item) const;

    const VisualLine* findGutterOwnerLine(const CachedLineLayout& cached) const;

    float getGutterOwnerTopScreen(const CachedLineLayout& cached, double line_start_y, double scroll_y) const;

    SharedPtr<CoreTextMeasurer> m_measurer_;
    SharedPtr<CoreDocument> m_document_;
    const TextStyleRegistry& m_text_styles_;
    const struct DiffPresentation* m_diff_state_{nullptr};
    Size m_viewport_;
    ViewState m_view_state_;
    WrapMode m_wrap_mode_{WrapMode::NONE};
    bool m_render_line_breaks_{false};
    LayoutMetrics m_layout_metrics_;
    bool m_is_monospace_{true};
    float m_number_width_{8.0f};
    float m_space_width_{8.0f};
    uint32_t m_tab_size_{4};

    // Two-generation bounded text width cache (rotates into `m_prev_text_widths_` at kMaxTextWidthEntries).
    HashMap<TextWidthKey, float, TextWidthKeyHash> m_text_widths_;
    HashMap<TextWidthKey, float, TextWidthKeyHash> m_prev_text_widths_;
    mutable U8String m_measure_utf8_buf_;

    // Run-length visual-row height tree (exact integer rows -> double Y).
    LineHeightTree m_height_tree_;

    // A continuation can wrap independently of the text. Its height must outlive the drawing cache.
    SparseLineTree<uint32_t> m_phantom_rows_;

    // Track known long lines so large documents can refresh virtual heights without a full scan.
    HashSet<size_t> m_known_long_lines_;

    // Bounded reference-stable LRU cache of laid-out logical lines.
    std::list<std::pair<size_t, CachedLineLayout>> m_layout_lru_;
    HashMap<size_t, std::list<std::pair<size_t, CachedLineLayout>>::iterator> m_layout_index_;
    CachedLineLayout m_empty_cached_layout_;

    // Incremental max line width tracking (avoids O(N) document scan on layout).
    double m_max_line_width_{0.0};
    size_t m_max_width_line_{SIZE_MAX};
    bool m_max_width_dirty_{false};
  };
}

#endif //HUXERUI_CODEEDITOR_CORE_LAYOUT_H
