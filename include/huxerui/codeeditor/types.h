#pragma once

/// @file
/// @brief Core value types shared between the CodeEditor engine and public API.
///
/// Document coordinates use zero-based logical lines and UTF-16 code-unit
/// columns. Text payloads are UTF-8. Editor geometry uses logical layout units.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include <huxerui/geometry.h>

namespace huxerui::codeeditor {

/// @brief Zero-based logical line and UTF-16 code-unit column.
struct TextPosition {
  std::size_t line = 0;
  std::size_t column = 0;

  bool operator<(const TextPosition& other) const;
  bool operator<=(const TextPosition& other) const;
  bool operator==(const TextPosition& other) const;
  bool operator!=(const TextPosition& other) const;
  TextPosition withLineDelta(std::int64_t delta) const;
  std::string dump() const;
};

/// @brief Pair of document positions with a half-open extent when ordered.
struct TextRange {
  TextPosition start;
  TextPosition end;

  bool operator==(const TextRange& other) const;
  bool contains(const TextPosition& pos) const;
  bool isCollapsed() const;
  bool overlaps(const TextRange& other) const;
  bool conflictsForBatchEdit(const TextRange& other) const;
  TextRange normalized() const;
  TextPosition transformPositionAfterEdit(TextPosition position, const TextPosition& new_end) const;
  std::string dump() const;
};

/// @brief A document range and its UTF-8 replacement text.
struct TextEdit {
  TextRange range;
  std::string new_text;

  bool operator==(const TextEdit&) const = default;
};

/// @brief Inclusive integer range used for logical line windows.
struct IntRange {
  std::int32_t start = 0;
  std::int32_t end = -1;

  bool isEmpty() const;
  bool contains(std::int32_t value) const;
  std::int32_t length() const;
  std::string dump() const;
  bool operator==(const IntRange&) const = default;
};

/// @brief Highlight priority layer for style spans (higher layers cover lower layers).
enum class SpanLayer : std::uint8_t {
  SYNTAX = 0,
  SEMANTIC = 1,
  OVERLAY = 2,
};

/// Total number of highlight span layers.
inline constexpr std::size_t kSpanLayerCount = 3;

/// @brief Font style bit flags combinable with bitwise OR.
enum FontStyle : std::int32_t {
  FONT_STYLE_NORMAL = 0,
  FONT_STYLE_BOLD = 1 << 0,
  FONT_STYLE_ITALIC = 1 << 1,
  FONT_STYLE_STRIKETHROUGH = 1 << 2,
};

/// Packs font attribute flags into a FontStyle bitmask.
inline constexpr std::int32_t packFontStyle(bool bold, bool italic, bool strikethrough) noexcept {
  std::int32_t style = FONT_STYLE_NORMAL;
  if (bold) style |= FONT_STYLE_BOLD;
  if (italic) style |= FONT_STYLE_ITALIC;
  if (strikethrough) style |= FONT_STYLE_STRIKETHROUGH;
  return style;
}

/// @brief Line-local UTF-16 start and length with a registered style ID.
struct StyleSpan {
  std::uint32_t column = 0;
  std::uint32_t length = 0;
  std::uint32_t style_id = 0;

  bool operator==(const StyleSpan&) const = default;
};

/// @brief Content kind and payload interpretation of an inlay hint.
enum class InlayType : std::int32_t {
  TEXT = 0,
  ICON = 1,
  COLOR = 2,
};

/// @brief Line-local text, icon, or color annotation displayed inline.
struct InlayHint {
  InlayType type = InlayType::TEXT;
  std::uint32_t column = 0;
  std::string text;
  std::string icon_id;
  std::int32_t color_value = 0;

  static InlayHint Text(std::uint32_t column, std::string text) {
    return {.type = InlayType::TEXT, .column = column, .text = std::move(text)};
  }

  static InlayHint Icon(std::uint32_t column, std::string icon_id) {
    return {.type = InlayType::ICON, .column = column, .icon_id = std::move(icon_id)};
  }

  static InlayHint Color(std::uint32_t column, std::int32_t argb_color) {
    return {.type = InlayType::COLOR, .column = column, .color_value = argb_color};
  }

  bool operator==(const InlayHint&) const = default;
};

/// @brief Display-only text placed at a line-local UTF-16 column.
struct PhantomText {
  std::uint32_t column = 0;
  std::string text;

  bool operator==(const PhantomText&) const = default;
};

/// @brief An icon identifier placed in a logical line's gutter.
struct GutterIcon {
  std::string icon_id;

  bool operator==(const GutterIcon&) const = default;
};

/// @brief A line annotation with a string command identifier and display label.
struct CodeLensItem {
  std::int32_t column = 0;
  std::string command_id;
  std::string text;

  bool operator==(const CodeLensItem&) const = default;
};

/// @brief Line-local UTF-16 range and its link target.
struct LinkSpan {
  std::uint32_t column = 0;
  std::uint32_t length = 0;
  std::string target;

  bool operator==(const LinkSpan&) const = default;
};

/// @brief Diagnostic severity level.
enum class DiagnosticSeverity : std::int32_t {
  DIAG_ERROR = 0,
  DIAG_WARNING = 1,
  DIAG_INFO = 2,
  DIAG_HINT = 3,
};

/// @brief A line-local diagnostic span and severity.
struct Diagnostic {
  std::uint32_t column = 0;
  std::uint32_t length = 0;
  DiagnosticSeverity severity = DiagnosticSeverity::DIAG_ERROR;

  bool operator==(const Diagnostic&) const = default;
};

/// @brief Semantic role of a document occurrence highlight.
enum class DocumentHighlightKind : std::int32_t {
  TEXT = 0,
  READ = 1,
  WRITE = 2,
};

/// @brief A line-local occurrence highlight and its semantic kind.
struct DocumentHighlight {
  std::uint32_t column = 0;
  std::uint32_t length = 0;
  DocumentHighlightKind kind = DocumentHighlightKind::TEXT;

  bool operator==(const DocumentHighlight&) const = default;
};

/// @brief Inclusive logical line range with its collapsed state.
struct FoldRegion {
  std::size_t start_line = 0;
  std::size_t end_line = 0;
  bool collapsed = false;

  bool operator==(const FoldRegion&) const = default;
};

/// @brief Horizontal separator line style.
enum class SeparatorStyle : std::int32_t {
  SINGLE = 0,
  DOUBLE = 1,
};

/// @brief Start and end positions of an indentation guide.
struct IndentGuide {
  TextPosition start;
  TextPosition end;

  bool operator==(const IndentGuide&) const = default;
};

/// @brief Parent, branch, and end positions of a bracket guide.
struct BracketGuide {
  TextPosition parent;
  TextPosition end;
  std::vector<TextPosition> children;

  bool operator==(const BracketGuide&) const = default;
};

/// @brief Source and target positions of a control-flow guide.
struct FlowGuide {
  TextPosition start;
  TextPosition end;

  bool operator==(const FlowGuide&) const = default;
};

/// @brief A horizontal separator attached to a logical line.
struct SeparatorGuide {
  std::int32_t line = 0;
  SeparatorStyle style = SeparatorStyle::SINGLE;
  std::int32_t count = 0;
  std::uint32_t text_end_column = 0;

  bool operator==(const SeparatorGuide&) const = default;
};

/// @brief Key identifier accepted by the editor key map.
enum class KeyCode : std::uint16_t {
  NONE = 0,
  BACKSPACE = 8,
  TAB = 9,
  ENTER = 13,
  ESCAPE = 27,
  SPACE = 32,
  PAGE_UP = 33,
  PAGE_DOWN = 34,
  END = 35,
  HOME = 36,
  LEFT = 37,
  UP = 38,
  RIGHT = 39,
  DOWN = 40,
  DELETE_KEY = 46,
  A = 65,
  C = 67,
  D = 68,
  K = 75,
  V = 86,
  X = 88,
  Y = 89,
  Z = 90,
};

/// @brief Modifier flags used in editor key chords.
enum class KeyModifier : std::uint8_t {
  NONE = 0,
  SHIFT = 1 << 0,
  CTRL = 1 << 1,
  ALT = 1 << 2,
  META = 1 << 3,
};

inline constexpr KeyModifier operator&(KeyModifier a, KeyModifier b) noexcept {
  return static_cast<KeyModifier>(static_cast<std::uint8_t>(a) & static_cast<std::uint8_t>(b));
}

inline constexpr KeyModifier operator|(KeyModifier a, KeyModifier b) noexcept {
  return static_cast<KeyModifier>(static_cast<std::uint8_t>(a) | static_cast<std::uint8_t>(b));
}

inline constexpr bool hasAnyModifier(KeyModifier value, KeyModifier mask) noexcept {
  return static_cast<std::uint8_t>(value & mask) != 0;
}

/// @brief A key code with its modifier flags.
struct KeyChord {
  KeyModifier modifiers = KeyModifier::NONE;
  KeyCode key_code = KeyCode::NONE;

  bool operator==(const KeyChord& other) const;
  bool operator!=(const KeyChord& other) const;
  bool empty() const noexcept { return key_code == KeyCode::NONE; }
};

struct KeyChordHash {
  std::size_t operator()(const KeyChord& chord) const noexcept {
    return std::hash<std::uint32_t>()(
        (static_cast<std::uint32_t>(chord.key_code) << 8) | static_cast<std::uint32_t>(chord.modifiers));
  }
};

/// Numeric key map command identifier.
using EditorCommandId = std::uint32_t;

/// @brief Identifiers for built-in keyboard commands.
enum class EditorBuiltinCommand : EditorCommandId {
  NONE = 0,
  CURSOR_LEFT,
  CURSOR_RIGHT,
  CURSOR_UP,
  CURSOR_DOWN,
  CURSOR_LINE_START,
  CURSOR_LINE_END,
  CURSOR_PAGE_UP,
  CURSOR_PAGE_DOWN,
  SELECT_LEFT,
  SELECT_RIGHT,
  SELECT_UP,
  SELECT_DOWN,
  SELECT_LINE_START,
  SELECT_LINE_END,
  SELECT_PAGE_UP,
  SELECT_PAGE_DOWN,
  SELECT_ALL,
  BACKSPACE,
  DELETE_FORWARD,
  INSERT_TAB,
  INSERT_NEWLINE,
  INSERT_LINE_ABOVE,
  INSERT_LINE_BELOW,
  UNDO,
  REDO,
  MOVE_LINE_UP,
  MOVE_LINE_DOWN,
  COPY_LINE_UP,
  COPY_LINE_DOWN,
  DELETE_LINE,
  COPY,
  PASTE,
  CUT,
  TRIGGER_COMPLETION,
};

inline constexpr EditorCommandId EDITOR_BUILTIN_COMMAND_MAX =
    static_cast<EditorCommandId>(EditorBuiltinCommand::TRIGGER_COMPLETION);

/// @brief One or two key chords associated with a command ID.
struct KeyBinding {
  KeyChord first;
  KeyChord second;
  EditorCommandId command = 0;

  bool operator==(const KeyBinding&) const = default;
};

/// @brief Origin of a change, such as keyboard input, IME, or a controller command.
enum class EditorActionSource : std::uint8_t {
  NONE = 0,
  SETUP = 1,
  PROGRAMMATIC = 2,
  KEYBOARD = 3,
  IME = 4,
  GESTURE = 5,
  ANIMATION = 6,
  DECORATION = 7,
  FOLDING = 8,
  SEARCH = 9,
  LINKED_EDITING = 10,
};

/// @brief Kind of text change reported for an editing action.
enum class TextChangeKind : std::uint8_t {
  NONE = 0,
  INSERTION = 1,
  REPLACEMENT = 2,
  DELETION = 3,
  MOVE = 4,
  UNDO = 5,
  REDO = 6,
  MIXED = 7,
};

/// @brief Placement of a target line within the viewport.
enum class ScrollBehavior {
  GOTO_TOP,
  GOTO_CENTER,
  GOTO_BOTTOM,
};

/// @brief Bit flags for active editor animation work.
enum class AnimationFlag : std::uint32_t {
  NONE = 0,
  EDGE_SCROLL = 1u << 0,
  FLING = 1u << 1,
  TRANSIENT_SCROLLBAR = 1u << 2,
};

/// @brief Controls indentation applied by the default newline action.
enum class AutoIndentMode {
  NONE = 0,
  KEEP_INDENT = 1,
};

/// @brief Controls visual wrapping of logical lines.
enum class WrapMode {
  NONE,
  CHAR_BREAK,
  WORD_BREAK,
};

/// @brief Controls when fold arrows appear in the gutter.
enum class FoldArrowMode {
  AUTO = 0,
  ALWAYS = 1,
  HIDDEN = 2,
};

/// @brief Controls how the line containing the caret is drawn.
enum class CurrentLineRenderMode {
  BACKGROUND = 0,
  BORDER = 1,
  NONE = 2,
};

/// @brief Controls which whitespace characters receive visible markers.
enum class WhitespaceRenderMode {
  NONE = 0,
  BOUNDARY = 1,
  SELECTION = 2,
  TRAILING = 3,
  ALL = 4,
};

/// @brief Opening and closing characters used for bracket rules.
struct BracketPair {
  char32_t open = 0;
  char32_t close = 0;

  bool operator==(const BracketPair&) const = default;
};

/// @brief Construction-time options for the editor core.
struct CoreOptions {
  float touch_slop = 10.0F;
  std::int64_t double_tap_timeout = 300;
  std::int64_t long_press_ms = 500;
  float fling_friction = 3.5F;
  float fling_min_velocity = 50.0F;
  float fling_max_velocity = 8000.0F;
  std::size_t max_undo_stack_size = 512;
  std::int64_t key_chord_timeout_ms = 2000;
  bool reveal_selection_end_on_select_all = false;

  bool operator==(const CoreOptions&) const = default;
};

/// @brief Hit area for a selection handle relative to its caret bottom anchor.
struct HandleHitArea {
  float left = 0.0F;
  float top = 0.0F;
  float right = 0.0F;
  float bottom = 0.0F;

  bool contains(float dx, float dy) const;
  bool operator==(const HandleHitArea& other) const;
  bool operator!=(const HandleHitArea& other) const;
};

/// @brief Hit regions for selection handles relative to the caret anchors.
struct HandleConfig {
  HandleHitArea start_hit_area{-32.1F, -8.0F, 8.0F, 32.1F};
  HandleHitArea end_hit_area{-8.0F, -8.0F, 32.1F, 32.1F};

  bool operator==(const HandleConfig& other) const;
  bool operator!=(const HandleConfig& other) const;
};

/// @brief Scrollbar visibility mode.
enum class ScrollbarMode : std::uint8_t {
  ALWAYS = 0,
  TRANSIENT = 1,
  NEVER = 2,
};

/// @brief Scrollbar track tap behavior.
enum class ScrollbarTrackTapMode : std::uint8_t {
  JUMP = 0,
  DISABLED = 1,
};

/// @brief Scrollbar visibility, geometry, input, and fade timing.
struct ScrollbarConfig {
  float thickness = 12.0F;
  float min_thumb = 24.0F;
  float thumb_hit_padding = 0.0F;
  ScrollbarMode mode = ScrollbarMode::ALWAYS;
  bool thumb_draggable = true;
  ScrollbarTrackTapMode track_tap_mode = ScrollbarTrackTapMode::JUMP;
  std::uint16_t fade_delay_ms = 700;
  std::uint16_t fade_duration_ms = 300;

  bool operator==(const ScrollbarConfig& other) const;
  bool operator!=(const ScrollbarConfig& other) const;
};

/// @brief Current viewport and content scroll metrics in logical layout units.
///
/// Document-space scroll offsets and content dimensions use double precision so
/// million-line documents retain sub-pixel accuracy beyond float32's 2^24 ceiling.
struct ScrollMetrics {
  float scale = 1.0F;
  double scroll_x = 0.0;
  double scroll_y = 0.0;
  double max_scroll_x = 0.0;
  double max_scroll_y = 0.0;
  double content_width = 0.0;
  double content_height = 0.0;
  huxerui::Size viewport_size;
  float text_area_x = 0.0F;
  float text_area_width = 0.0F;
  bool can_scroll_x = false;
  bool can_scroll_y = false;
};

/// @brief Replacement range with previous and new UTF-8 text.
struct TextChange {
  TextRange range;
  std::string old_text;
  std::string new_text;

  bool operator==(const TextChange&) const = default;
};

/// @brief Document ranges edited together at a snippet tab stop.
struct TabStopGroup {
  std::uint32_t index = 0;
  std::vector<TextRange> ranges;
  std::string default_text;

  bool operator==(const TabStopGroup&) const = default;
};

/// @brief Status of the active document search.
enum class SearchStatus : std::uint8_t {
  INACTIVE = 0,
  SEARCHING = 1,
  READY = 2,
  STALE = 3,
  FAILED = 4,
};

/// @brief Search match options.
struct SearchOptions {
  bool case_sensitive = false;
  bool whole_word = false;
  bool use_regex = false;
  bool wrap_around = true;
  std::uint32_t max_matches = 10000;

  bool operator==(const SearchOptions&) const = default;
};

/// @brief Document search query and match options.
struct SearchRequest {
  std::string pattern;
  SearchOptions options;

  bool operator==(const SearchRequest&) const = default;
};

/// @brief Search status, match count, active match, and error information.
struct SearchState {
  SearchStatus status = SearchStatus::INACTIVE;
  std::string pattern;
  SearchOptions options;
  std::uint64_t generation = 0;
  std::uint32_t match_count = 0;
  std::int32_t current_index = -1;
  bool has_current_match = false;
  TextRange current_range;
  std::string error_message;

  bool operator==(const SearchState&) const = default;
};

/// @brief Kind of interactive editor element hit by a pointer action.
enum class HitTargetType : std::uint8_t {
  NONE = 0,
  INLAY_HINT_TEXT = 1,
  INLAY_HINT_ICON = 2,
  INLAY_HINT_COLOR = 3,
  CODELENS = 4,
  LINK = 5,
  GUTTER_ICON = 6,
  FOLD_GUTTER = 7,
  FOLD_PLACEHOLDER = 8,
  DIFF_COLLAPSED_REGION = 9,
  DIFF_REMOVED_LINE = 10,
  GUTTER = 11,
};

/// @brief Kind and document position of the editor element under an input point.
struct HitTarget {
  HitTargetType type = HitTargetType::NONE;
  std::size_t line = 0;
  std::size_t column = 0;
  std::string icon_id;
  std::string command_id;
  std::int32_t color_value = 0;

  bool operator==(const HitTarget& other) const;
  bool operator!=(const HitTarget& other) const;
};

}  // namespace huxerui::codeeditor
