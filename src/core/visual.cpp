#include "core/visual.h"

namespace huxerui::codeeditor {

U8String VisualRun::dump() const {
  return "VisualRun {type = " + dumpEnum(type) + ", x = " + std::to_string(x) + ", y = " + std::to_string(y) +
         "style = {font_style = " + std::to_string(style.font_style) + ", color = " + std::to_string(style.color) +
         "} }";
}

U8String VisualLine::dump() const {
  U8String result = "VisualLine {logical_line = " + std::to_string(logical_line) +
                    ", wrap_index = " + std::to_string(wrap_index) +
                    ", kind = " + std::to_string(static_cast<int>(kind)) +
                    ", owns_gutter_semantics = " + std::to_string(owns_gutter_semantics) + ", runs = [";
  for (const VisualRun& run : runs) {
    result += "\n  ";
    result += run.dump();
  }
  result += "\n]\n}";
  return result;
}

U8String Cursor::dump() const {
  return "Cursor = {text_position = " + text_position.dump() + ", position = " + position.dump() +
         ", height = " + std::to_string(height) + ", visible = " + std::to_string(visible) +
         ", show_dragger = " + std::to_string(show_dragger) + "}";
}

U8String EditorRenderModel::dump() const {
  U8String result = "EditorRenderModel {current_line = " + current_line.dump() + ", visual_lines = [";
  for (const VisualLine& line : lines) {
    result += "\n  ";
    result += line.dump();
  }
  result += "\n], cursor = " + cursor.dump() + "}";
  return result;
}

U8String dumpEnum(VisualRunType type) {
  switch (type) {
  case VisualRunType::TEXT: return "TEXT";
  case VisualRunType::WHITESPACE: return "WHITESPACE";
  case VisualRunType::TAB: return "TAB";
  case VisualRunType::NEWLINE: return "NEWLINE";
  case VisualRunType::INLAY_HINT: return "INLAY_HINT";
  case VisualRunType::PHANTOM_TEXT: return "PHANTOM_TEXT";
  case VisualRunType::FOLD_PLACEHOLDER: return "FOLD_PLACEHOLDER";
  case VisualRunType::CODELENS: return "CODELENS";
  case VisualRunType::LINK: return "LINK";
  default: return "UNDEFINED";
  }
}

U8String dumpEnum(GuideDirection direction) {
  switch (direction) {
  case GuideDirection::VERTICAL: return "VERTICAL";
  case GuideDirection::HORIZONTAL: return "HORIZONTAL";
  default: return "UNDEFINED";
  }
}

U8String dumpEnum(GuideType type) {
  switch (type) {
  case GuideType::INDENT: return "INDENT";
  case GuideType::BRACKET: return "BRACKET";
  case GuideType::FLOW: return "FLOW";
  case GuideType::SEPARATOR: return "SEPARATOR";
  default: return "UNDEFINED";
  }
}

U8String dumpEnum(GuideStyle style) {
  switch (style) {
  case GuideStyle::SOLID: return "SOLID";
  case GuideStyle::DASHED: return "DASHED";
  case GuideStyle::DOUBLE: return "DOUBLE";
  default: return "UNDEFINED";
  }
}

}  // namespace huxerui::codeeditor
