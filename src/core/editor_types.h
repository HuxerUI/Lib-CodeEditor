#pragma once

#include "core/foundation.h"
#include "core/keymap.h"

namespace huxerui::codeeditor {



struct TouchConfig;

TouchConfig toTouchConfig(const CoreOptions& options);
U8String dumpCoreOptions(const CoreOptions& options);

bool isValidViewportSize(const Size& viewport);

struct ViewState {
  float scale{1};
  double scroll_x{0};
  double scroll_y{0};

  U8String dump() const;
};

struct CoreKeyEvent {
  KeyCode key_code{KeyCode::NONE};
  U8String text;
  KeyModifier modifiers{KeyModifier::NONE};

  bool isTextInput() const;
};

enum class InteractionFlag : uint32_t {
  NONE = 0,
  PRIMARY_POINTER = 1u << 0,
  SELECTION_DRAG = 1u << 1,
  VIEWPORT_GESTURE = 1u << 2,
};

enum class CaretAffinity : uint8_t {
  DOWNSTREAM = 0,
  UPSTREAM = 1,
};

struct CaretState {
  TextPosition anchor;
  TextPosition active;
  CaretAffinity active_affinity{CaretAffinity::DOWNSTREAM};

  void setSelection(const TextRange& range, CaretAffinity affinity = CaretAffinity::DOWNSTREAM);
  void clearSelection();
  bool hasSelection() const;
  TextRange selection() const;
  TextRange normalizedSelection() const;
  bool operator==(const CaretState& other) const;
  bool operator!=(const CaretState& other) const;
};

struct CaretHit {
  TextPosition position;
  CaretAffinity affinity{CaretAffinity::DOWNSTREAM};
};

enum class RangeEffectUnderlineStyle {
  NONE = 0,
  SOLID = 1,
  DASHED = 2,
  WAVY = 3,
};

struct RangeEffectStyle {
  int32_t foreground_color{0};
  int32_t background_color{0};
  int32_t border_color{0};
  int32_t underline_color{0};
  RangeEffectUnderlineStyle underline_style{RangeEffectUnderlineStyle::NONE};

  bool operator==(const RangeEffectStyle&) const = default;
};

struct CoreRenderStyles {
  // Base text and interactive run foreground colors.
  int32_t text_foreground{0};
  int32_t link_foreground{0};
  int32_t active_link_foreground{0};
  int32_t codelens_foreground{0};
  int32_t active_codelens_foreground{0};

  // Diff row, gutter, and scrollbar overview colors.
  int32_t diff_added_line_background{0};
  int32_t diff_removed_line_background{0};
  int32_t diff_modified_line_background{0};
  int32_t diff_added_gutter_background{0};
  int32_t diff_removed_gutter_background{0};
  int32_t diff_modified_gutter_background{0};
  int32_t diff_added_overview_color{0};
  int32_t diff_removed_overview_color{0};
  int32_t diff_modified_overview_color{0};

  // Range-effect styles resolved by RenderModelComposer.
  RangeEffectStyle selection;
  RangeEffectStyle search_match;
  RangeEffectStyle search_current;
  RangeEffectStyle document_highlight_text;
  RangeEffectStyle document_highlight_read;
  RangeEffectStyle document_highlight_write;
  RangeEffectStyle linked_editing_active;
  RangeEffectStyle linked_editing_inactive;
  RangeEffectStyle ime_composition;
  RangeEffectStyle bracket_match;
  RangeEffectStyle diagnostic_error;
  RangeEffectStyle diagnostic_warning;
  RangeEffectStyle diagnostic_info;
  RangeEffectStyle diagnostic_hint;
  RangeEffectStyle diff_added_word;
  RangeEffectStyle diff_removed_word;
  RangeEffectStyle diff_modified_word;

  bool operator==(const CoreRenderStyles&) const = default;
};

struct CoreSettings {
  float min_scale{0.75f};
  float max_scale{5.0f};
  bool read_only{false};
  AutoIndentMode auto_indent_mode{AutoIndentMode::KEEP_INDENT};
  bool backspace_unindent{true};
  bool insert_spaces{false};
  HandleConfig handle;
  ScrollbarConfig scrollbar;
  float content_start_padding{0.0f};
  bool show_split_line{true};
  CurrentLineRenderMode current_line_render_mode{CurrentLineRenderMode::BACKGROUND};
  bool gutter_sticky{true};
  bool gutter_visible{true};
  WrapMode wrap_mode{WrapMode::NONE};
  WhitespaceRenderMode render_whitespace{WhitespaceRenderMode::NONE};
  bool render_line_breaks{false};
  CoreRenderStyles render_styles;

  U8String dump() const;
};

struct TextEditResult {
  bool handled{false};
  TextChangeKind change_kind{TextChangeKind::NONE};
  std::vector<TextChange> changes;
  TextPosition cursor_before;
  TextPosition cursor_after;

  bool contentChanged() const;
  void markHandled(TextChangeKind kind = TextChangeKind::NONE);
  void mergeChangeKind(TextChangeKind kind);
};

struct CursorRect {
  float x{0};
  float y{0};
  float height{0};
};

}  // namespace huxerui::codeeditor
