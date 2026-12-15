#include "core/editor_types.h"

#include <algorithm>
#include "core/gesture.h"

namespace huxerui::codeeditor {

bool HandleHitArea::contains(float dx, float dy) const {
  return dx >= left && dx <= right && dy >= top && dy <= bottom;
}

bool HandleHitArea::operator==(const HandleHitArea& other) const {
  return left == other.left && top == other.top && right == other.right && bottom == other.bottom;
}

bool HandleHitArea::operator!=(const HandleHitArea& other) const {
  return !(*this == other);
}

bool HandleConfig::operator==(const HandleConfig& other) const {
  return start_hit_area == other.start_hit_area && end_hit_area == other.end_hit_area;
}

bool HandleConfig::operator!=(const HandleConfig& other) const {
  return !(*this == other);
}

bool ScrollbarConfig::operator==(const ScrollbarConfig& other) const {
  return thickness == other.thickness && min_thumb == other.min_thumb && thumb_hit_padding == other.thumb_hit_padding &&
         mode == other.mode && thumb_draggable == other.thumb_draggable && track_tap_mode == other.track_tap_mode &&
         fade_delay_ms == other.fade_delay_ms && fade_duration_ms == other.fade_duration_ms;
}

bool ScrollbarConfig::operator!=(const ScrollbarConfig& other) const {
  return !(*this == other);
}

}  // namespace huxerui::codeeditor

namespace huxerui::codeeditor {

bool isValidViewportSize(const Size& viewport) {
  return viewport.width > 1 && viewport.height > 1;
}

U8String ViewState::dump() const {
  return "ViewState {scale = " + std::to_string(scale) + ", scroll_x = " + std::to_string(scroll_x) +
         ", scroll_y = " + std::to_string(scroll_y) + "}";
}

bool CoreKeyEvent::isTextInput() const {
  return key_code == KeyCode::NONE && !text.empty();
}

bool TextEditResult::contentChanged() const {
  return !changes.empty();
}

void TextEditResult::markHandled(TextChangeKind kind) {
  handled = true;
  mergeChangeKind(kind);
}

void TextEditResult::mergeChangeKind(TextChangeKind kind) {
  if (kind == TextChangeKind::NONE || change_kind == TextChangeKind::MIXED) {
    return;
  }
  if (change_kind == TextChangeKind::NONE) {
    change_kind = kind;
    return;
  }
  if (change_kind != kind) {
    change_kind = TextChangeKind::MIXED;
  }
}

void CaretState::setSelection(const TextRange& range, CaretAffinity affinity) {
  anchor = range.start;
  active = range.end;
  active_affinity = affinity;
}

void CaretState::clearSelection() {
  anchor = active;
}

bool CaretState::hasSelection() const {
  return anchor != active;
}

TextRange CaretState::selection() const {
  return {anchor, active};
}

TextRange CaretState::normalizedSelection() const {
  TextRange r = selection();
  if (r.end < r.start) std::swap(r.start, r.end);
  return r;
}

bool CaretState::operator==(const CaretState& other) const {
  return anchor == other.anchor && active == other.active && active_affinity == other.active_affinity;
}

bool CaretState::operator!=(const CaretState& other) const {
  return !(*this == other);
}

TouchConfig toTouchConfig(const CoreOptions& options) {
  return TouchConfig{options.touch_slop,     options.double_tap_timeout, options.long_press_ms,
                     options.fling_friction, options.fling_min_velocity, options.fling_max_velocity};
}

U8String dumpCoreOptions(const CoreOptions& options) {
  return "CoreOptions {touch_slop = " + std::to_string(options.touch_slop) +
         ", double_tap_timeout = " + std::to_string(options.double_tap_timeout) +
         ", long_press_ms = " + std::to_string(options.long_press_ms) +
         ", fling_friction = " + std::to_string(options.fling_friction) +
         ", fling_min_velocity = " + std::to_string(options.fling_min_velocity) +
         ", fling_max_velocity = " + std::to_string(options.fling_max_velocity) +
         ", max_undo_stack_size = " + std::to_string(options.max_undo_stack_size) +
         ", key_chord_timeout_ms = " + std::to_string(options.key_chord_timeout_ms) +
         ", reveal_selection_end_on_select_all = " + (options.reveal_selection_end_on_select_all ? "true" : "false") +
         "}";
}

bool EditorRenderColors::operator==(const EditorRenderColors& other) const {
  return text_foreground == other.text_foreground && link_foreground == other.link_foreground &&
         active_link_foreground == other.active_link_foreground && codelens_foreground == other.codelens_foreground &&
         active_codelens_foreground == other.active_codelens_foreground &&
         diff_added_line_background == other.diff_added_line_background &&
         diff_removed_line_background == other.diff_removed_line_background &&
         diff_added_gutter_background == other.diff_added_gutter_background &&
         diff_removed_gutter_background == other.diff_removed_gutter_background;
}

bool EditorRenderColors::operator!=(const EditorRenderColors& other) const {
  return !(*this == other);
}

bool RangeEffectStyle::operator==(const RangeEffectStyle& other) const {
  return foreground_color == other.foreground_color && background_color == other.background_color &&
         border_color == other.border_color && underline_color == other.underline_color &&
         underline_style == other.underline_style;
}

bool RangeEffectStyle::operator!=(const RangeEffectStyle& other) const {
  return !(*this == other);
}

bool EditorRangeEffectStyles::operator==(const EditorRangeEffectStyles& other) const {
  return selection == other.selection && search_match == other.search_match && search_current == other.search_current &&
         document_highlight_text == other.document_highlight_text &&
         document_highlight_read == other.document_highlight_read &&
         document_highlight_write == other.document_highlight_write &&
         linked_editing_active == other.linked_editing_active &&
         linked_editing_inactive == other.linked_editing_inactive && ime_composition == other.ime_composition &&
         bracket_match == other.bracket_match && diagnostic_error == other.diagnostic_error &&
         diagnostic_warning == other.diagnostic_warning && diagnostic_info == other.diagnostic_info &&
         diagnostic_hint == other.diagnostic_hint;
}

bool EditorRangeEffectStyles::operator!=(const EditorRangeEffectStyles& other) const {
  return !(*this == other);
}

U8String CoreSettings::dump() const {
  return "CoreSettings {min_scale = " + std::to_string(min_scale) + ", max_scale = " + std::to_string(max_scale) +
         ", read_only = " + (read_only ? "true" : "false") +
         ", insert_spaces = " + (insert_spaces ? "true" : "false") +
         ", content_start_padding = " + std::to_string(content_start_padding) +
         ", show_split_line = " + (show_split_line ? "true" : "false") + "}";
}

}  // namespace huxerui::codeeditor
