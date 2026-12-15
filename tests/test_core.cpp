#include <catch2/catch_amalgamated.hpp>

#include "core/buffer.h"
#include "core/document.h"
#include "core/editor_core.h"
#include "core/keymap.h"
#include "core/utility.h"

namespace ce = huxerui::codeeditor;

namespace {

class FixedWidthMeasurer final : public ce::CoreTextMeasurer {
 public:
  float measureWidth(std::string_view utf8_text, int32_t) override {
    last_measured_utf8 = std::string(utf8_text);
    ++measure_calls;
    return static_cast<float>(ce::StrUtil::utf16Length(utf8_text.data(), utf8_text.size())) * 8.0F;
  }

  float measureInlayHintWidth(std::string_view utf8_text) override {
    last_inlay_utf8 = std::string(utf8_text);
    return static_cast<float>(ce::StrUtil::utf16Length(utf8_text.data(), utf8_text.size())) * 7.0F;
  }

  float measureIconWidth(std::string_view icon_id) override {
    last_icon_id = std::string(icon_id);
    return 16.0F;
  }

  ce::CoreFontMetrics getFontMetrics() override { return {-12.0F, 4.0F}; }

  std::string last_measured_utf8;
  std::string last_inlay_utf8;
  std::string last_icon_id;
  std::size_t measure_calls = 0;
};

}  // namespace

TEST_CASE("Core UTF-8 and UTF-16 codec handles ASCII, CJK, emoji, and invalid bytes", "[core][unicode]") {
  const std::string utf8 = "Hello \xE4\xB8\x96\xE7\x95\x8C \xF0\x9F\x99\x82!";
  REQUIRE(ce::StrUtil::utf16Length(utf8) == 12);

  ce::U16String u16;
  ce::StrUtil::convertUTF8ToUTF16(utf8, u16);
  REQUIRE(u16.size() == 12);

  std::string roundtrip;
  ce::StrUtil::convertUTF16ToUTF8(u16, roundtrip);
  REQUIRE(roundtrip == utf8);

  // Invalid byte sequence decodes safely to U+FFFD replacement char.
  const std::string invalid = "a\xFF" "b";
  ce::U16String invalid_u16;
  ce::StrUtil::convertUTF8ToUTF16(invalid, invalid_u16);
  REQUIRE(invalid_u16.size() == 3);
  REQUIRE(static_cast<uint16_t>(invalid_u16[1]) == 0xFFFDu);
}

TEST_CASE("Core LineArrayDocument and PieceTableDocument preserve offsets and edits", "[core][document]") {
  auto verify = [](ce::DocumentStorage& doc) {
    REQUIRE(doc.getLineCount() == 3);
    REQUIRE(doc.getU8Text() == "alpha\nbeta\ngamma");
    REQUIRE(doc.getCharIndexFromPosition({1, 2}) == 8);
    REQUIRE(doc.getPositionFromCharIndex(8) == ce::TextPosition{1, 2});

    doc.replaceU8Text({{1, 0}, {1, 4}}, "BETA\nDELTA");
    REQUIRE(doc.getLineCount() == 4);
    REQUIRE(doc.getU8Text() == "alpha\nBETA\nDELTA\ngamma");
  };

  ce::LineArrayDocument line_doc("alpha\nbeta\ngamma");
  verify(line_doc);

  ce::PieceTableDocument piece_doc(std::make_unique<ce::U8StringBuffer>("alpha\nbeta\ngamma"));
  verify(piece_doc);
}

TEST_CASE("Core KeyMap directly exports default bindings and resolves multi-chord sequences", "[core][keymap]") {
  const auto km = ce::KeyMap::createDefault();
  const auto bindings = km.getBindings();
  REQUIRE(bindings.size() >= 30);

  bool found_copy = false;
  bool found_undo = false;
  for (const auto& binding : bindings) {
    if (binding.first == ce::KeyChord{ce::KeyModifier::CTRL, ce::KeyCode::C} &&
        binding.command == static_cast<ce::EditorCommandId>(ce::EditorBuiltinCommand::COPY)) {
      found_copy = true;
    }
    if (binding.first == ce::KeyChord{ce::KeyModifier::CTRL, ce::KeyCode::Z} &&
        binding.command == static_cast<ce::EditorCommandId>(ce::EditorBuiltinCommand::UNDO)) {
      found_undo = true;
    }
  }
  REQUIRE(found_copy);
  REQUIRE(found_undo);

  ce::KeyMap custom = ce::KeyMap::createDefault();
  constexpr ce::EditorCommandId kChordCmd = ce::EDITOR_BUILTIN_COMMAND_MAX + 7;
  custom.addBinding({{ce::KeyModifier::CTRL, ce::KeyCode::K}, {ce::KeyModifier::CTRL, ce::KeyCode::C}, kChordCmd});
  ce::KeyResolver resolver(2000);
  resolver.setKeyMap(std::move(custom));

  const auto first = resolver.resolve({ce::KeyModifier::CTRL, ce::KeyCode::K});
  REQUIRE(first.status == ce::ResolveStatus::PENDING);
  REQUIRE(resolver.isPending());

  const auto second = resolver.resolve({ce::KeyModifier::CTRL, ce::KeyCode::C});
  REQUIRE(second.status == ce::ResolveStatus::MATCHED);
  REQUIRE(second.command == kChordCmd);
  REQUIRE_FALSE(resolver.isPending());
}

TEST_CASE("Core batch edits reject conflicts and apply valid edits atomically with Undo/Redo", "[core][edit]") {
  auto measurer = std::make_shared<FixedWidthMeasurer>();
  ce::EditorCore editor(measurer, ce::CoreOptions{});
  editor.setViewport({400.0F, 240.0F});
  auto doc = std::make_shared<ce::LineArrayDocument>("one two three");
  editor.loadDocument(doc);

  // Overlapping edits must be rejected without modifying the document.
  const auto rejected = editor.applyTextEdits({
      {{{0, 0}, {0, 5}}, "X"},
      {{{0, 3}, {0, 7}}, "Y"},
  });
  REQUIRE_FALSE(rejected.handled);
  REQUIRE(doc->getU8Text() == "one two three");

  // Non-overlapping edits apply in one undoable transaction.
  const auto applied = editor.applyTextEdits({
      {{{0, 0}, {0, 3}}, "ONE"},
      {{{0, 8}, {0, 13}}, "THREE"},
  });
  REQUIRE(applied.handled);
  REQUIRE(doc->getU8Text() == "ONE two THREE");
  REQUIRE(editor.canUndo());

  REQUIRE(editor.undo().handled);
  REQUIRE(doc->getU8Text() == "one two three");
  REQUIRE(editor.canRedo());

  REQUIRE(editor.redo().handled);
  REQUIRE(doc->getU8Text() == "ONE two THREE");
}

TEST_CASE("Core search supports literal, regex, capture replacement, and error reporting", "[core][search]") {
  auto measurer = std::make_shared<FixedWidthMeasurer>();
  ce::EditorCore editor(measurer, ce::CoreOptions{});
  editor.setViewport({400.0F, 240.0F});
  auto doc = std::make_shared<ce::LineArrayDocument>("foo_1 foo_2 bar_3");
  editor.loadDocument(doc);

  const auto regex_res = editor.search({
      .pattern = "foo_([0-9]+)",
      .options = {.case_sensitive = true, .use_regex = true},
  });
  REQUIRE(regex_res.handled);
  const auto state = editor.getSearchState();
  REQUIRE(state.status == ce::SearchStatus::READY);
  REQUIRE(state.match_count == 2);

  REQUIRE(editor.replaceAllSearchMatches("item_$1").handled);
  REQUIRE(doc->getU8Text() == "item_1 item_2 bar_3");

  // Invalid regex sets FAILED status with error message.
  editor.search({.pattern = "[unclosed", .options = {.use_regex = true}});
  const auto failed = editor.getSearchState();
  REQUIRE(failed.status == ce::SearchStatus::FAILED);
  REQUIRE_FALSE(failed.error_message.empty());
}

TEST_CASE("Core snippet expansion and linked editing navigate tab stops", "[core][snippet]") {
  auto measurer = std::make_shared<FixedWidthMeasurer>();
  ce::EditorCore editor(measurer, ce::CoreOptions{});
  editor.setViewport({400.0F, 240.0F});
  auto doc = std::make_shared<ce::LineArrayDocument>("");
  editor.loadDocument(doc);

  REQUIRE(editor.insertSnippet("for (int ${1:i} = 0; ${1:i} < ${2:n}; ++${1:i}) { $0 }").handled);
  REQUIRE(editor.isInLinkedEditing());
  REQUIRE(doc->getU8Text() == "for (int i = 0; i < n; ++i) {  }");

  // Editing tab stop 1 updates all linked occurrences simultaneously.
  REQUIRE(editor.insertText("idx").handled);
  REQUIRE(doc->getU8Text() == "for (int idx = 0; idx < n; ++idx) {  }");

  REQUIRE(editor.linkedEditingNextTabStop().handled);
  REQUIRE(editor.insertText("count").handled);
  REQUIRE(doc->getU8Text() == "for (int idx = 0; idx < count; ++idx) {  }");

  // Advance to $0, then one more Tab finishes linked editing.
  REQUIRE(editor.linkedEditingNextTabStop().handled);
  REQUIRE(editor.isInLinkedEditing());
  editor.linkedEditingNextTabStop();
  REQUIRE_FALSE(editor.isInLinkedEditing());
}

TEST_CASE("Core render model materializes UTF-8 runs, string IDs, and reuses capacity", "[core][render]") {
  auto measurer = std::make_shared<FixedWidthMeasurer>();
  ce::EditorCore editor(measurer, ce::CoreOptions{});
  editor.setViewport({400.0F, 240.0F});
  editor.loadDocument(std::make_shared<ce::LineArrayDocument>("int main() {\n  return 0;\n}\n"));
  editor.setMaxGutterIcons(1);
  editor.setLineGutterIcons(0, {ce::GutterIcon{"breakpoint"}});
  editor.setLineCodeLens(0, {ce::CodeLensItem{0, "action.run", "Run Main"}});
  editor.setLineInlayHints(1, {
      ce::InlayHint::Text(9, ": int"),
      ce::InlayHint::Icon(9, "hint.info"),
      ce::InlayHint::Color(9, static_cast<int32_t>(0xFF2563EB)),
  });

  ce::EditorRenderModel model;
  editor.buildRenderModel(model);

  REQUIRE(measurer->last_icon_id == "hint.info");
  REQUIRE(measurer->last_inlay_utf8 == ": int");
  REQUIRE(model.gutter_icons.size() == 1);
  REQUIRE(model.gutter_icons[0].icon_id == "breakpoint");

  bool found_codelens = false;
  bool found_text_utf8 = false;
  bool found_inlay_text = false;
  bool found_inlay_icon = false;
  bool found_inlay_color = false;
  for (const auto& line : model.lines) {
    for (const auto& run : line.runs) {
      if (run.type == ce::VisualRunType::CODELENS) {
        found_codelens = true;
        REQUIRE(run.command_id == "action.run");
        REQUIRE(run.utf8_text == "Run Main");
      } else if (run.type == ce::VisualRunType::TEXT && run.utf8_text == "int main() {") {
        found_text_utf8 = true;
      } else if (run.type == ce::VisualRunType::INLAY_HINT) {
        if (run.utf8_text == ": int") found_inlay_text = true;
        if (run.icon_id == "hint.info") found_inlay_icon = true;
        if (run.color_value == static_cast<int32_t>(0xFF2563EB)) found_inlay_color = true;
      }
    }
  }
  REQUIRE(found_codelens);
  REQUIRE(found_text_utf8);
  REQUIRE(found_inlay_text);
  REQUIRE(found_inlay_icon);
  REQUIRE(found_inlay_color);

  // Rebuilding into the same render model preserves vector buffer capacity.
  const std::size_t lines_capacity = model.lines.capacity();
  editor.buildRenderModel(model);
  REQUIRE(model.lines.capacity() >= lines_capacity);
}

TEST_CASE("Core hit testing returns distinct string command_id and icon_id", "[core][hittest]") {
  auto measurer = std::make_shared<FixedWidthMeasurer>();
  ce::EditorCore editor(measurer, ce::CoreOptions{});
  editor.setViewport({400.0F, 240.0F});
  editor.loadDocument(std::make_shared<ce::LineArrayDocument>("class Foo {}\n"));
  editor.setMaxGutterIcons(1);
  editor.setLineGutterIcons(0, {ce::GutterIcon{"class.symbol"}});
  editor.setLineCodeLens(0, {ce::CodeLensItem{0, "cmd.run_foo", "Run"}});

  ce::EditorRenderModel model;
  editor.buildRenderModel(model);

  REQUIRE(model.gutter_icons.size() == 1);
  const auto& gutter_rect = model.gutter_icons[0].rect;
  ce::GestureEvent gutter_down;
  gutter_down.type = ce::EventType::MOUSE_DOWN;
  gutter_down.points.push_back({gutter_rect.x + 4.0F, gutter_rect.y + 4.0F});
  const auto gutter_result = editor.handleGestureEvent(gutter_down);
  ce::GestureEvent gutter_up = gutter_down;
  gutter_up.type = ce::EventType::MOUSE_UP;
  editor.handleGestureEvent(gutter_up);
  REQUIRE(gutter_result.hit_target.type == ce::HitTargetType::GUTTER_ICON);
  REQUIRE(gutter_result.hit_target.icon_id == "class.symbol");
  REQUIRE(gutter_result.hit_target.command_id.empty());

  ce::PointF cl_point{};
  bool have_cl = false;
  for (const auto& line : model.lines) {
    if (line.kind == ce::VisualLineKind::CODELENS && !line.runs.empty()) {
      cl_point = {line.runs[0].x + 4.0F, line.runs[0].y - 4.0F};
      have_cl = true;
      break;
    }
  }
  REQUIRE(have_cl);
  ce::GestureEvent cl_down;
  cl_down.type = ce::EventType::MOUSE_DOWN;
  cl_down.points.push_back(cl_point);
  const auto cl_result = editor.handleGestureEvent(cl_down);
  ce::GestureEvent cl_up = cl_down;
  cl_up.type = ce::EventType::MOUSE_UP;
  editor.handleGestureEvent(cl_up);
  REQUIRE(cl_result.hit_target.type == ce::HitTargetType::CODELENS);
  REQUIRE(cl_result.hit_target.command_id == "cmd.run_foo");
  REQUIRE(cl_result.hit_target.icon_id.empty());
}

TEST_CASE("Core inline diff highlights added lines and inserts removed virtual rows", "[core][diff]") {
  auto measurer = std::make_shared<FixedWidthMeasurer>();
  ce::EditorCore editor(measurer, ce::CoreOptions{});
  editor.setViewport({400.0F, 240.0F});
  ce::EditorRenderColors colors;
  colors.diff_added_line_background = static_cast<int32_t>(0xFF1B3025);
  colors.diff_removed_line_background = static_cast<int32_t>(0xFF342126);
  editor.setEditorRenderColors(colors);
  editor.loadDocument(std::make_shared<ce::LineArrayDocument>("keep\nadded\nend\n"));
  editor.computeDiff("keep\nremoved\nend\n");

  ce::EditorRenderModel model;
  editor.buildRenderModel(model);

  bool saw_removed = false;
  bool saw_added = false;
  for (const auto& line : model.lines) {
    if (line.kind == ce::VisualLineKind::DIFF_REMOVED) {
      saw_removed = true;
      REQUIRE(line.line_background_color == colors.diff_removed_line_background);
      REQUIRE(line.line_number == -1);
      REQUIRE_FALSE(line.runs.empty());
      REQUIRE(line.runs[0].utf8_text == "removed");
    } else if (line.kind == ce::VisualLineKind::CONTENT && line.logical_line == 1) {
      saw_added = true;
      REQUIRE(line.line_background_color == colors.diff_added_line_background);
      REQUIRE(line.line_number == 2);
    }
  }
  REQUIRE(saw_removed);
  REQUIRE(saw_added);

  editor.clearDiff();
  editor.buildRenderModel(model);
  for (const auto& line : model.lines) {
    REQUIRE(line.kind != ce::VisualLineKind::DIFF_REMOVED);
    REQUIRE(line.line_background_color == 0);
  }
}
