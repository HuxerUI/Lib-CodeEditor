//
// Created by Scave on 2025/12/6.
//

#ifndef HUXERUI_CODEEDITOR_CORE_VISUAL_H
#define HUXERUI_CODEEDITOR_CORE_VISUAL_H

#include <cstdint>
#include <limits>
#include "core/foundation.h"
#include "core/editor_types.h"
#include "core/decoration.h"
#include "core/utility.h"

namespace huxerui::codeeditor {
  inline constexpr size_t kVisualRunOwnerLine = std::numeric_limits<size_t>::max();
  inline constexpr size_t kVisualRunNoDocumentLine = std::numeric_limits<size_t>::max() - 1;

  /// Enum for visual render run types
  enum class VisualRunType {
    /// Normal text
    TEXT,
    /// Whitespace
    WHITESPACE,
    /// Tab character (width computed by core based on tab_size and column position)
    TAB,
    /// Newline
    NEWLINE,
    /// Inlay content (text or icon)
    INLAY_HINT,
    /// Ghost text (for Copilot-style code suggestions)
    PHANTOM_TEXT,
    /// Fold placeholder ("..." shown at end of folded region first line)
    FOLD_PLACEHOLDER,
    /// CodeLens clickable label (above code line)
    CODELENS,
    /// Clickable document link embedded in content text
    LINK
  };

  /// Data for each rendered text run
  struct VisualRun {
    /// Run type
    VisualRunType type{VisualRunType::TEXT};
    /// Start column in line
    size_t column{0};
    /// Character length in line
    size_t length{0};
    /// Source line for projected runs; owner line means VisualLine.logical_line
    size_t source_line{kVisualRunOwnerLine};
    /// Start x for drawing
    float x{0};
    /// Start y for drawing
    float y{0};
    /// Run text content for layout (UTF-16)
    U16String text;
    /// Finalized UTF-8 text materialized once per rebuild for zero-conversion painting
    U8String utf8_text;
    /// Text style (color + background color + font style)
    CoreTextStyle style;
    /// Icon resource ID for INLAY_HINT(ICON)
    U8String icon_id;
    /// Command ID for CODELENS
    U8String command_id;
    /// Color value (ARGB, used by INLAY_HINT(COLOR) only)
    int32_t color_value{0};
    /// Precomputed width (filled during layout, used for viewport clipping and platform drawing)
    float width{0};
    /// Horizontal background padding (InlayHint only; both left and right; width already includes 2*padding)
    float padding{0};
    /// Horizontal margin with previous/next run (InlayHint only; both left and right; width already includes 2*margin)
    float margin{0};
    /// Whether this run is in active state (hovered/pressed), used by clickable runs (CODELENS, future hyperlinks)
    bool active{false};

    U8String dump() const;
  };


  /// Line fold state
  enum class FoldState {
    /// Not the first line of a fold region
    NONE = 0,
    /// Expandable (expanded state, click to fold)
    EXPANDED = 1,
    /// Folded (click to expand)
    COLLAPSED = 2,
  };

  /// Visual line semantic kind
  enum class VisualLineKind : uint8_t {
    /// Real content line (primary line or wrapped continuation)
    CONTENT = 0,
    /// Phantom text continuation line
    PHANTOM = 1,
    /// CodeLens virtual line above a code line
    CODELENS = 2,
    /// Removed line shown inline during diff view
    DIFF_REMOVED = 3,
    /// Virtual blank spacer row used to align side-by-side hunks in AlignedSpacers mode
    DIFF_SPACER = 4,
    /// Clickable banner representing a collapsed unchanged diff region
    DIFF_COLLAPSED = 5,
  };

  /// Pointer cursor hint for desktop platforms
  enum class PointerCursorType : uint8_t {
    DEFAULT = 0,
    TEXT = 1,
    HAND = 2,
  };

  /// Visual rendered line data
  struct VisualLine {
    /// Logical line index
    size_t logical_line{0};
    /// Wrapped line index in auto-wrap mode (0 = first line, 1,2,... = continuation)
    size_t wrap_index{0};
    /// Line number position
    PointF line_number_position;
    /// Text runs in this visual line
    Vector<VisualRun> runs;
    /// Semantic kind of this visual line
    VisualLineKind kind{VisualLineKind::CONTENT};
    /// Whether this visual line owns gutter semantics (line number, gutter icon, fold marker)
    bool owns_gutter_semantics{false};
    /// Display line number (1-based) when owns_gutter_semantics is true, or -1 if omitted
    int32_t line_number{-1};
    /// Secondary (original) 1-based line number shown in unified dual-line-number diff mode, or -1 if omitted
    int32_t secondary_line_number{-1};
    /// Optional diff gutter marker ('+', '-', '~', or '\0')
    char diff_gutter_marker{'\0'};
    /// Owning diff hunk index when part of a diff hunk, or -1
    int32_t diff_hunk_index{-1};
    /// Collapsed diff region ID for DIFF_COLLAPSED lines, or -1
    int32_t diff_region_id{-1};
    /// Original logical line index for DIFF_REMOVED lines, or -1
    int32_t diff_original_line{-1};
    /// Optional full-row background tint (ARGB, e.g. inline diff added/removed)
    int32_t line_background_color{0};
    /// Optional gutter background tint (ARGB, e.g. inline diff added/removed)
    int32_t gutter_background_color{0};
    /// Fallback logical position for virtual lines (CodeLens / Diff removed)
    TextPosition interaction_position;
    /// Fold state (NONE=not fold line, EXPANDED=expandable, COLLAPSED=folded)
    FoldState fold_state{FoldState::NONE};

    U8String dump() const;
  };

  /// Cursor data
  struct Cursor {
    /// Cursor logical position in text
    TextPosition text_position;
    /// Cursor screen position
    PointF position;
    /// Cursor height
    float height{0};
    /// Whether cursor is visible
    bool visible{true};
    /// Whether drag handle is visible
    bool show_dragger{false};

    U8String dump() const;
  };

  /// Selection handle (drag handle), used by platform to draw the droplet-style control
  struct SelectionHandle {
    /// Handle position (bottom-center of cursor vertical line; platform draws handle using this anchor)
    PointF position;
    /// Handle height (same as line height, used for drawing vertical line part)
    float height{0};
    /// Whether handle is visible
    bool visible{false};
  };

  /// Guide direction
  enum class GuideDirection {
    VERTICAL,
    HORIZONTAL,
  };

  /// Guide semantic type
  enum class GuideType {
    INDENT,    // Indent vertical line
    BRACKET,   // Bracket pair branch line (joined by "|-" shape)
    FLOW,      // Control-flow return segment
    SEPARATOR, // Custom separator line
  };

  /// Guide style
  enum class GuideStyle {
    SOLID,  // Solid line
    DASHED, // Dashed line
    DOUBLE, // Double line (SEPARATOR only)
  };

  /// Render primitive for code structure guides
  struct GuideSegment {
    GuideDirection direction{GuideDirection::VERTICAL};
    GuideType type{GuideType::INDENT};
    GuideStyle style{GuideStyle::SOLID};
    PointF start;
    PointF end;
    bool arrow_end{false};
  };

  /// Gutter icon render item (fully resolved geometry for one icon)
  struct GutterIconRenderItem {
    size_t logical_line{0};
    U8String icon_id;
    Rect rect;
  };

  /// Fold marker render item (one gutter fold toggle marker)
  struct FoldMarkerRenderItem {
    size_t logical_line{0};
    FoldState fold_state{FoldState::NONE};
    Rect rect;
  };

  /// Semantic range effect kind.
  enum class RangeEffectKind {
    SELECTION = 0,
    SEARCH_MATCH = 1,
    SEARCH_CURRENT = 2,
    DOCUMENT_HIGHLIGHT_TEXT = 3,
    DOCUMENT_HIGHLIGHT_READ = 4,
    DOCUMENT_HIGHLIGHT_WRITE = 5,
    LINKED_EDITING_ACTIVE = 6,
    LINKED_EDITING_INACTIVE = 7,
    IME_COMPOSITION = 8,
    BRACKET_MATCH = 9,
    DIAGNOSTIC_ERROR = 10,
    DIAGNOSTIC_WARNING = 11,
    DIAGNOSTIC_INFO = 12,
    DIAGNOSTIC_HINT = 13,
    DIFF_ADDED_WORD = 14,
    DIFF_REMOVED_WORD = 15,
    DIFF_MODIFIED_WORD = 16,
  };

  /// Fully resolved range effect item for platform renderers.
  struct RangeEffectRenderItem {
    Rect rect;
    RangeEffectKind kind{RangeEffectKind::SELECTION};
    RangeEffectStyle style;
  };

  /// Scrollbar render model (one axis)
  struct ScrollbarModel {
    /// Whether scrollbar is visible for this axis
    bool visible{false};
    /// Scrollbar alpha in [0, 1]
    float alpha{0};
    /// Whether the thumb is currently being dragged
    bool thumb_active{false};
    /// Scrollbar track rectangle
    Rect track;
    /// Scrollbar thumb rectangle
    Rect thumb;
  };

  /// Overview marker painted along the vertical scrollbar track (e.g. diff hunk indicators)
  struct ScrollbarMarker {
    /// Normalized start position along the scrollbar track in [0, 1]
    float normalized_start{0};
    /// Normalized height along the scrollbar track in [0, 1]
    float normalized_height{0};
    /// Marker ARGB color
    int32_t color{0};
  };

  /// Editor render model
  struct EditorRenderModel {
    /// Line-number split x position
    float split_x{0};
    /// Whether split line should be rendered
    bool split_line_visible{true};
    /// Current horizontal scroll offset
    double scroll_x{0};
    /// Current vertical scroll offset
    double scroll_y{0};
    /// Editor viewport size
    Size viewport_size;
    /// Current line background coordinate
    PointF current_line;
    /// Current line render mode
    CurrentLineRenderMode current_line_render_mode{CurrentLineRenderMode::BACKGROUND};
    /// Text lines to render visually (visible region only)
    Vector<VisualLine> lines;
    /// Cursor
    Cursor cursor;
    /// Range effects to render over visible text
    Vector<RangeEffectRenderItem> range_effects;
    /// Selection start handle (anchor side)
    SelectionHandle selection_start_handle;
    /// Selection end handle (active side / cursor side)
    SelectionHandle selection_end_handle;
    /// Code structure guide lines
    Vector<GuideSegment> guide_segments;
    /// Maximum gutter icon count (0=overlay mode, icon overlays line number; >0=exclusive mode with reserved fixed space)
    uint32_t max_gutter_icons{0};
    /// Gutter icon render list (fully resolved, visible region only)
    Vector<GutterIconRenderItem> gutter_icons;
    /// Fold marker render list (fully resolved, visible region only)
    Vector<FoldMarkerRenderItem> fold_markers;
    /// Vertical scrollbar render model
    ScrollbarModel vertical_scrollbar;
    /// Overview markers painted along the vertical scrollbar track
    Vector<ScrollbarMarker> vertical_scrollbar_markers;
    /// Horizontal scrollbar render model
    ScrollbarModel horizontal_scrollbar;
    /// Whether dual line numbers (original | modified) are active in the gutter
    bool dual_line_numbers{false};
    /// Measured width of the primary/secondary line-number column
    float line_number_column_width{0};
    /// Width reserved for the secondary line-number column (0 when inactive)
    float secondary_line_number_width{0};
    /// Width reserved for diff gutter markers ('+' / '-' / '~')
    float diff_marker_width{0};
    /// Whether gutter stays fixed during horizontal scroll
    bool gutter_sticky{true};
    /// Whether gutter area is visible
    bool gutter_visible{true};
    /// Pointer cursor hint for the current mouse location
    PointerCursorType pointer_cursor_type{PointerCursorType::TEXT};

    void clearForReuse() {
      split_x = 0;
      split_line_visible = true;
      scroll_x = 0;
      scroll_y = 0;
      viewport_size = {};
      current_line = {};
      current_line_render_mode = CurrentLineRenderMode::BACKGROUND;
      lines.clear();
      cursor = {};
      range_effects.clear();
      selection_start_handle = {};
      selection_end_handle = {};
      guide_segments.clear();
      max_gutter_icons = 0;
      gutter_icons.clear();
      fold_markers.clear();
      vertical_scrollbar = {};
      vertical_scrollbar_markers.clear();
      horizontal_scrollbar = {};
      dual_line_numbers = false;
      line_number_column_width = 0;
      secondary_line_number_width = 0;
      diff_marker_width = 0;
      gutter_sticky = true;
      gutter_visible = true;
      pointer_cursor_type = PointerCursorType::TEXT;
    }

    U8String dump() const;
  };

  /// Editor layout metrics
  struct LayoutMetrics {
    /// Font height
    float font_height{20};
    /// Absolute font ascent (distance from baseline to line top, positive)
    float font_ascent{0};
    /// Line spacing (add)
    float line_spacing_add{0};
    /// Line spacing (mult)
    float line_spacing_mult{1.2f};
    /// Line number margin
    float line_number_margin{10};
    /// Line number width
    float line_number_width{10};
    /// Extra secondary line-number column width in unified dual-line-number diff mode (0 when disabled)
    float secondary_line_number_width{0};
    /// Width reserved for diff gutter markers ('+' / '-' / '~') when enabled
    float diff_marker_width{0};
    /// Extra horizontal padding between gutter split and text rendering start
    float content_start_padding{0};
    /// Maximum gutter icon count (icon width = line height, reserve fixed space; 0 = no reserve)
    uint32_t max_gutter_icons{0};
    /// Horizontal background padding for InlayHint (left and right)
    float inlay_hint_padding{0};
    /// Horizontal margin between InlayHint and neighboring runs (left and right)
    float inlay_hint_margin{0};
    /// Fold arrow display mode (AUTO=show when fold regions exist, ALWAYS=always reserve, HIDDEN=always hide)
    FoldArrowMode fold_arrow_mode{FoldArrowMode::AUTO};
    /// Whether fold regions exist (auto-updated by EditorCore in setFoldRegions, used in AUTO mode)
    bool has_fold_regions{false};
    /// Whether gutter stays fixed during horizontal scroll
    bool gutter_sticky{true};
    /// Whether gutter area is visible (false = hide line numbers, icons, fold arrows)
    bool gutter_visible{true};

    /// Compute fold-arrow area width
    float foldArrowAreaWidth() const {
      switch (fold_arrow_mode) {
        case FoldArrowMode::AUTO:    return has_fold_regions ? font_height : 0;
        case FoldArrowMode::ALWAYS:  return font_height;
        case FoldArrowMode::HIDDEN:  return 0;
      }
      return 0;
    }

    /// Whether fold arrows should be shown now (used by layout and hit testing)
    bool shouldShowFoldArrows() const {
      switch (fold_arrow_mode) {
        case FoldArrowMode::AUTO:    return has_fold_regions;
        case FoldArrowMode::ALWAYS:  return true;
        case FoldArrowMode::HIDDEN:  return false;
      }
      return false;
    }

    /// Compute total gutter width (line-number area + icon area + fold-arrow area + margins)
    /// = line_number_margin + line_number_width + icon_area + fold_arrow_area + line_number_margin
    float gutterWidth() const {
      if (!gutter_visible) return 0;
      float icon_area = (max_gutter_icons > 0) ? (font_height * max_gutter_icons) : 0;
      return line_number_margin + secondary_line_number_width + line_number_width + diff_marker_width +
             icon_area + foldArrowAreaWidth() + line_number_margin;
    }

    /// Compute content text area x (gutter split + extra content start padding)
    float textAreaX() const {
      return gutterWidth() + content_start_padding;
    }
  };

  U8String dumpEnum(VisualRunType type);
  U8String dumpEnum(GuideDirection direction);
  U8String dumpEnum(GuideType type);
  U8String dumpEnum(GuideStyle style);

}

#endif //HUXERUI_CODEEDITOR_CORE_VISUAL_H
