#include <catch2/catch_amalgamated.hpp>

#include <huxerui/codeeditor.h>
#include <huxerui/huxerui.h>
#include <huxerui/modifier.h>
#include <huxerui/testing/ui_test.h>

#include <chrono>

namespace {

using namespace huxerui;
using namespace huxerui::testing;
using namespace std::chrono_literals;
namespace ce = huxerui::codeeditor;

thread_local std::function<View()> ui_root;

class UiTestApp {
 public:
  explicit UiTestApp(std::function<View()> view) { ui_root = std::move(view); }
  ~UiTestApp() { ui_root = {}; }

  const Application app{[] { return ui_root(); }, {.show_debug_overlay = false}};
};

}  // namespace

TEST_CASE("Character hits exclude gutter and trailing space without moving the caret", "[ui][pointer][hover]") {
  const ce::EditorController editor;
  CHECK_FALSE(editor.GetTextPositionAt({0, 0}));
  const UiTestApp app([&] {
    return ce::CodeEditor(editor, {.document = "A\xF0\x9F\x99\x82Z\nnext"});
  });
  UiTest ui(app.app, {.viewport = {480, 260}});
  ui.Pump();
  const auto a = editor.GetPositionRect({0, 0});
  const auto emoji = editor.GetPositionRect({0, 1});
  const auto z = editor.GetPositionRect({0, 3});
  REQUIRE(a);
  REQUIRE(emoji);
  REQUIRE(z);
  const auto y = a->y + a->height * 0.5F;
  CHECK_FALSE(editor.GetTextPositionAt({0, y}));
  CHECK_FALSE(editor.GetTextPositionAt({465, y}));
  CHECK_FALSE(editor.GetTextPositionAt({a->x, -1}));
  CHECK(editor.GetTextPositionAt({emoji->x - 1, y}) == ce::TextPosition{0, 0});
  CHECK(editor.GetTextPositionAt({z->x - 1, y}) == ce::TextPosition{0, 1});
  CHECK(editor.GetTextPositionAt({z->x + 1, y}) == ce::TextPosition{0, 3});
  CHECK(editor.GetCursorPosition() == ce::TextPosition{0, 0});
}

TEST_CASE("UI pointer interactions place caret, double-tap selects words, and drag selects ranges", "[ui][pointer]") {
  const ce::EditorController editor;
  std::vector<ce::CursorChangedEvent> cursor_events;
  std::optional<ce::DoubleTapEvent> double_tap;
  const UiTestApp app([&] {
    return ce::CodeEditor(editor, {.document = "hello world\nsecond line"})
        .On<ce::EditorEvents::CursorChanged>([&](const auto& event) { cursor_events.push_back(event); })
        .On<ce::EditorEvents::DoubleTapped>([&](const auto& event) { double_tap = event; });
  });

  UiTest ui(app.app, {.viewport = {480, 260}});
  ui.UpdateWindowLifecycleState(WindowLifecycleState::Active);
  ui.Pump();

  const auto start_rect = editor.GetPositionRect({0, 1});
  const auto end_rect = editor.GetPositionRect({0, 5});
  const auto word_rect = editor.GetPositionRect({0, 8});
  REQUIRE(start_rect);
  REQUIRE(end_rect);
  REQUIRE(word_rect);

  // Single click places cursor and fires CursorChanged.
  ui.TapAt({start_rect->x + 1.0F, start_rect->y + start_rect->height * 0.5F},
           {.device_kind = PointerDeviceKind::Mouse});
  ui.Pump();
  REQUIRE(editor.GetCursorPosition() == ce::TextPosition{0, 1});
  REQUIRE_FALSE(cursor_events.empty());

  // Select a single character via Shift+Right, then Shift+Click extends the selection.
  ui.PressKey(Key::ArrowRight, {.shift = true});
  ui.Pump();
  REQUIRE(editor.GetSelectedText() == "e");

  const Point shift_target{end_rect->x + 1.0F, end_rect->y + end_rect->height * 0.5F};
  ui.SendPointer({.type = PointerEventType::Down,
                  .pointer_id = 1,
                  .position = shift_target,
                  .device_kind = PointerDeviceKind::Mouse,
                  .changed_button = PointerButton::Primary,
                  .pressed_buttons = PointerButton::Primary,
                  .modifiers = {.shift = true}});
  ui.SendPointer({.type = PointerEventType::Up,
                  .pointer_id = 1,
                  .position = shift_target,
                  .device_kind = PointerDeviceKind::Mouse,
                  .changed_button = PointerButton::Primary,
                  .modifiers = {.shift = true}});
  ui.Pump();
  REQUIRE(editor.GetSelectedText() == "ello");

  // Double-tap selects the word under pointer.
  const Point word_pt{word_rect->x + 1.0F, word_rect->y + word_rect->height * 0.5F};
  ui.TapAt(word_pt, {.device_kind = PointerDeviceKind::Mouse});
  ui.TapAt(word_pt, {.device_kind = PointerDeviceKind::Mouse});
  ui.Pump();
  REQUIRE(double_tap);
  REQUIRE(double_tap->has_selection);
  REQUIRE(editor.GetSelectedText() == "world");

  // Mouse drag across a range selects that range.
  const auto line2_start = editor.GetPositionRect({1, 0});
  const auto line2_end = editor.GetPositionRect({1, 6});
  REQUIRE(line2_start);
  REQUIRE(line2_end);
  ui.Drag({line2_start->x + 1.0F, line2_start->y + line2_start->height * 0.5F},
          {line2_end->x + 1.0F, line2_end->y + line2_end->height * 0.5F},
          {.duration = 60ms, .segments = 6, .pointer = {.device_kind = PointerDeviceKind::Mouse}});
  ui.Pump();
  REQUIRE(editor.GetSelectedText() == "second");
}

TEST_CASE("Split editors keep completions, focus and undo histories independent", "[ui][ide][session]") {
  const ce::EditorController left;
  const ce::EditorController right;
  const UiTestApp app([&] {
    return Row{
        ce::CodeEditor(left, {.document = "left"}).With(Grow{}),
        ce::CodeEditor(right, {.document = "right"}).With(Grow{}),
    }.With(CrossAlign(CrossAxisAlignment::Stretch));
  });
  UiTest ui(app.app, {.viewport = {800, 240}});
  ui.TapAt({80, 12});
  REQUIRE(left.SetCursorPosition({0, 4}));
  REQUIRE(left.InsertText("."));
  REQUIRE(left.ShowCompletionItems({{.label = "leftOnly"}}));
  ui.PumpUntil([&] { return ui.Find(UiSelector::Text("leftOnly")).Exists(); });
  // The popup consumes an outside press. Focus the other pane after it closes.
  ui.TapAt({520, 12});
  ui.PumpUntil([&] { return !ui.Find(UiSelector::Text("leftOnly")).Exists(); });
  REQUIRE_FALSE(ui.Find(UiSelector::Text("leftOnly")).Exists());
  ui.TapAt({520, 12});
  REQUIRE(right.SetCursorPosition({0, 5}));
  ui.Pump();
  REQUIRE(ui.ActiveTextInput());
  REQUIRE(ui.ActiveTextInput()->selection.active == 5);
  REQUIRE(right.InsertText("!"));
  ui.PressKey(Key::Z, {.control = true});
  CHECK(right.GetDocument()->GetText() == "right");
  CHECK(right.CanRedo());
  CHECK(left.GetDocument()->GetText() == "left.");
  CHECK(left.CanUndo());
  ui.TapAt({80, 12});
  ui.PressKey(Key::Z, {.control = true});
  CHECK(left.GetDocument()->GetText() == "left");
  REQUIRE(right.Redo());
  CHECK(right.GetDocument()->GetText() == "right!");
  CHECK(left.CanRedo());
}

TEST_CASE("Replacing a built-in shortcut dispatches only the custom command until reset", "[ui][ide][keymap]") {
  const ce::EditorController editor;
  auto keys = ce::EditorKeyMap::DefaultKeyMap();
  unsigned calls = 0;
  keys.RegisterCommand({{ce::KeyModifier::CTRL, ce::KeyCode::A}}, [&](const auto&, const auto&) { ++calls; });
  const UiTestApp app([&] { return ce::CodeEditor(editor, {.document = "code"}); });
  UiTest ui(app.app);
  ui.TapAt({85, 12});
  REQUIRE(editor.SetKeyMap(std::move(keys)));
  ui.PressKey(Key::A, {.control = true});
  CHECK(calls == 1);
  CHECK_FALSE(editor.GetSelection());
  REQUIRE(editor.SetKeyMap(ce::EditorKeyMap::DefaultKeyMap()));
  ui.PressKey(Key::A, {.control = true});
  CHECK(calls == 1);
  CHECK(editor.GetSelectedText() == "code");
  CHECK_FALSE(editor.CanUndo());
}

TEST_CASE("Changing settings on the same document preserves both sides of the undo stack", "[ui][ide][session]") {
  const ce::EditorController editor;
  const ce::Document source("file");
  const UiTestApp app([&] {
    const auto wrap = UseState(false);
    return Column{
        Button("Wrap").OnClick([wrap] { wrap = true; }),
        ce::CodeEditor(editor, {.document = source, .settings = {
            .wrap_mode = wrap.Get() ? ce::WrapMode::WORD_BREAK : ce::WrapMode::NONE,
        }}).With(Grow{}),
    }.With(CrossAlign(CrossAxisAlignment::Stretch));
  });
  UiTest ui(app.app);
  ui.Pump();
  REQUIRE(editor.SetCursorPosition({0, 4}));
  REQUIRE(editor.InsertText("()"));
  REQUIRE(editor.InsertText("\n"));
  REQUIRE(editor.Undo());
  ui.Find(UiSelector::Text("Wrap")).Tap();
  REQUIRE(editor.GetSettings()->Get()->wrap_mode == ce::WrapMode::WORD_BREAK);
  REQUIRE(editor.GetDocument() == source);
  REQUIRE(editor.CanUndo());
  REQUIRE(editor.CanRedo());
  REQUIRE(editor.Redo());
  CHECK(source.GetText() == "file()\n");
  REQUIRE(editor.Undo());
  REQUIRE(editor.Undo());
  CHECK(source.GetText() == "file");
}

TEST_CASE("DocumentLoaded can install language rules, links and folds for each new file", "[ui][ide][session]") {
  const ce::EditorController editor;
  const auto decorations = std::make_shared<ce::PushDecorationProvider>(
      std::set<ce::DecorationType>{ce::DecorationType::Link, ce::DecorationType::FoldRegion});
  unsigned loaded = 0;
  const UiTestApp app([&] {
    return ce::CodeEditor(editor, {.document = "first {\nbody\n}", .decoration_providers = {decorations}})
        .On<ce::EditorEvents::DocumentLoaded>([&] {
          ++loaded;
          const auto name = editor.GetDocument()->GetLineText(0);
          editor.SetLanguageConfiguration(ce::LanguageConfiguration{.language_id = "cpp"});
          ce::DecorationResult result;
          result.links.values[0] = {{0, 3, name}};
          result.fold_regions.values = {{0, 2}};
          decorations->Publish(std::move(result));
          editor.FoldAt(0);
        });
  });
  UiTest ui(app.app);
  ui.Pump();
  REQUIRE(loaded == 1);
  CHECK(editor.GetLinkTargetAt({0, 0}) == "first {");
  CHECK_FALSE(editor.IsLineVisible(1));
  REQUIRE(editor.LoadDocument(ce::Document("next {\ncode\n}")));
  ui.Pump();
  CHECK(loaded == 2);
  REQUIRE(editor.GetLanguageConfiguration());
  CHECK(editor.GetLanguageConfiguration()->language_id == "cpp");
  CHECK(editor.GetLinkTargetAt({0, 0}) == "next {");
  CHECK_FALSE(editor.IsLineVisible(1));
  CHECK_FALSE(editor.CanUndo());
}

TEST_CASE("Changing language rules during composition preserves the IME replacement target", "[ui][ide][ime]") {
  const ce::EditorController editor;
  const UiTestApp app([&] { return ce::CodeEditor(editor, {.document = "x = old;"}); });
  UiTest ui(app.app);
  ui.TapAt({80, 12});
  REQUIRE(editor.SetSelection({{0, 4}, {0, 7}}));
  const auto input = ui.ActiveTextInput();
  REQUIRE(input);
  const TextInputCommand update{.kind = TextInputCommandKind::UpdateComposition, .text = "ni"};
  REQUIRE(ui.SendTextInput({input->session_id, {update}}).result_code == TextInputResultCode::Ok);
  REQUIRE(editor.GetDocument()->GetText() == "x = ni;");
  REQUIRE(editor.SetLanguageConfiguration(ce::LanguageConfiguration{.language_id = "cpp", .tab_size = 2}));
  ui.Pump();
  const auto current = ui.ActiveTextInput();
  REQUIRE(current);
  REQUIRE(current->composition == huxerui::TextRange{4, 6});
  const TextInputCommand commit{.kind = TextInputCommandKind::CommitText, .text = "\xE4\xBD\xA0"};
  REQUIRE(ui.SendTextInput({current->session_id, {commit}}).result_code == TextInputResultCode::Ok);
  CHECK(editor.GetDocument()->GetText() == "x = \xE4\xBD\xA0;");
  REQUIRE(editor.Undo());
  CHECK(editor.GetDocument()->GetText() == "x = old;");
  CHECK_FALSE(editor.CanUndo());
}

TEST_CASE("A late IME commit cannot write into the newly opened file", "[ui][ide][ime][session]") {
  const ce::EditorController editor;
  const UiTestApp app([&] { return ce::CodeEditor(editor, {.document = "first"}); });
  UiTest ui(app.app);
  ui.TapAt({80, 12});
  const auto old = ui.ActiveTextInput();
  REQUIRE(old);
  const TextInputCommand start{.kind = TextInputCommandKind::UpdateComposition, .text = "ni"};
  REQUIRE(ui.SendTextInput({old->session_id, {start}}).result_code == TextInputResultCode::Ok);
  REQUIRE(ui.ActiveTextInput());
  REQUIRE(ui.ActiveTextInput()->composition);
  REQUIRE(editor.LoadDocument(ce::Document("other")));
  ui.Pump();
  const auto fresh = ui.ActiveTextInput();
  REQUIRE(fresh);
  CHECK_FALSE(fresh->composition);
  REQUIRE(fresh->session_id != old->session_id);
  const TextInputCommand commit{.kind = TextInputCommandKind::CommitText, .text = "\xE4\xBD\xA0"};
  CHECK(ui.SendTextInput({old->session_id, {commit}}).result_code == TextInputResultCode::SessionMismatch);
  CHECK(editor.GetDocument()->GetText() == "other");
  CHECK_FALSE(editor.CanUndo());
  REQUIRE(ui.SendTextInput({fresh->session_id, {commit}}).result_code == TextInputResultCode::Ok);
  CHECK(editor.GetDocument()->GetText() == "\xE4\xBD\xA0other");
  REQUIRE(editor.Undo());
  CHECK(editor.GetDocument()->GetText() == "other");
}

TEST_CASE("UI keyboard editing handles auto-indent, line ops, undo/redo, and linked snippets", "[ui][keyboard]") {
  const ce::EditorController editor;
  const UiTestApp app([&] {
    return ce::CodeEditor(editor, {
        .document = "    indented\nsecond\nthird",
        .settings = {.auto_indent_mode = ce::AutoIndentMode::KEEP_INDENT, .tab_size = 4, .insert_spaces = true},
    });
  });

  UiTest ui(app.app, {.viewport = {480, 260}});
  ui.UpdateWindowLifecycleState(WindowLifecycleState::Active);
  ui.Pump();
  ui.TapAt({120, 12}, {.device_kind = PointerDeviceKind::Mouse});

  // Enter keeps leading 4-space indentation.
  REQUIRE(editor.SetCursorPosition({0, 12}));
  ui.PressKey(Key::Enter);
  ui.Pump();
  REQUIRE(editor.GetDocument()->GetLineText(1) == "    ");

  // Backspace on an all-whitespace line merges it upward into line 0.
  ui.PressKey(Key::Backspace);
  ui.Pump();
  REQUIRE(editor.GetDocument()->GetLineCount() == 3);

  // Insert a new indented line again, then add text and unindent its leading spaces.
  REQUIRE(editor.SetCursorPosition({0, 12}));
  ui.PressKey(Key::Enter);
  ui.Pump();
  REQUIRE(editor.GetDocument()->GetLineText(1) == "    ");
  REQUIRE(editor.InsertText("ok"));
  REQUIRE(editor.SetCursorPosition({1, 4}));
  ui.PressKey(Key::Backspace);
  ui.Pump();
  REQUIRE(editor.GetDocument()->GetLineText(1) == "ok");

  // Tab inserts spaces according to EditorSettings.
  ui.PressKey(Key::Tab);
  ui.Pump();
  REQUIRE(editor.GetDocument()->GetLineText(1) == "    ok");

  // Line manipulation commands and Undo/Redo through controller & keyboard.
  REQUIRE(editor.SetCursorPosition({2, 0}));
  REQUIRE(editor.MoveLineDown());
  REQUIRE(editor.GetDocument()->GetLineText(2) == "third");
  REQUIRE(editor.GetDocument()->GetLineText(3) == "second");

  const auto before_delete = editor.GetDocument()->GetText();
  REQUIRE(editor.DeleteLine());
  REQUIRE(editor.GetDocument()->GetLineCount() == 3);
  REQUIRE(editor.GetDocument()->GetLineText(2) == "third");
  const auto after_delete = editor.GetDocument()->GetText();

  ui.PressKey(Key::Z, {.control = true});
  ui.Pump();
  REQUIRE(editor.GetDocument()->GetText() == before_delete);
  REQUIRE(editor.CanRedo());
  ui.PressKey(Key::Y, {.control = true});
  ui.Pump();
  REQUIRE(editor.GetDocument()->GetText() == after_delete);
  REQUIRE_FALSE(editor.CanRedo());

  // Snippet expansion and Tab navigation in mounted UI session.
  REQUIRE(editor.SetCursorPosition({1, 6}));
  REQUIRE(editor.InsertSnippet(" fn ${1:name}(${2:arg}) { $0 }"));
  REQUIRE(editor.IsInLinkedEditing());
  REQUIRE(editor.InsertText("run"));
  ui.PressKey(Key::Tab);
  ui.Pump();
  REQUIRE(editor.IsInLinkedEditing());
  REQUIRE(editor.InsertText("x"));
  ui.PressKey(Key::Tab);
  ui.Pump();
  // Now at $0; Enter finishes linked editing cleanly.
  ui.PressKey(Key::Enter);
  ui.Pump();
  REQUIRE_FALSE(editor.IsInLinkedEditing());
  REQUIRE(editor.GetDocument()->GetLineText(1) == "    ok fn run(x) {  }");
}

TEST_CASE("UI interactive decorations deliver string IDs for GutterIcon, InlayHint, Link, and Fold", "[ui][decorations]") {
  const ce::EditorController editor;
  std::optional<ce::GutterIconClickEvent> gutter_click;
  std::optional<ce::InlayHintClickEvent> inlay_click;
  std::optional<ce::LinkClickEvent> link_click;
  std::optional<ce::FoldToggleEvent> fold_toggle;

  const UiTestApp app([&] {
    return ce::CodeEditor(editor, {
        .document = "fn demo() {\n  visit docs\n}\n",
        .settings = {.fold_arrow_mode = ce::FoldArrowMode::ALWAYS, .max_gutter_icons = 1},
    })
        .On<ce::EditorEvents::GutterIconClicked>([&](const auto& event) { gutter_click = event; })
        .On<ce::EditorEvents::InlayHintClicked>([&](const auto& event) { inlay_click = event; })
        .On<ce::EditorEvents::LinkClicked>([&](const auto& event) { link_click = event; })
        .On<ce::EditorEvents::FoldToggled>([&](const auto& event) { fold_toggle = event; });
  });

  UiTest ui(app.app, {.viewport = {480, 260}});
  ui.UpdateWindowLifecycleState(WindowLifecycleState::Active);
  const auto decorations = std::make_shared<ce::PushDecorationProvider>(std::set<ce::DecorationType>{
      ce::DecorationType::GutterIcon, ce::DecorationType::InlayHint, ce::DecorationType::Link,
      ce::DecorationType::FoldRegion});
  REQUIRE(editor.AddDecorationProvider(decorations));
  ce::DecorationResult result;
  result.gutter_icons.values[0] = {{"bp.main"}};
  result.inlay_hints.values[0] = {ce::InlayHint::Icon(9, "hint.return_type")};
  result.links.values[1] = {{8, 4, "https://huxerui.dev/docs"}};
  result.fold_regions.values = {{0, 2}};
  decorations->Publish(std::move(result));
  ui.Pump();

  // Ctrl+Click link on line 1 activates LinkClicked.
  const auto link_rect = editor.GetPositionRect({1, 9});
  REQUIRE(link_rect);
  const Point link_pt{link_rect->x + 2.0F, link_rect->y + link_rect->height * 0.5F};
  ui.SendPointer({.type = PointerEventType::Down,
                  .pointer_id = 1,
                  .position = link_pt,
                  .device_kind = PointerDeviceKind::Mouse,
                  .changed_button = PointerButton::Primary,
                  .pressed_buttons = PointerButton::Primary,
                  .modifiers = {.control = true}});
  ui.SendPointer({.type = PointerEventType::Up,
                  .pointer_id = 1,
                  .position = link_pt,
                  .device_kind = PointerDeviceKind::Mouse,
                  .changed_button = PointerButton::Primary,
                  .modifiers = {.control = true}});
  ui.Pump();
  REQUIRE(link_click);
  REQUIRE(link_click->target == "https://huxerui.dev/docs");

  // Click inlay icon on line 0 right after column 9.
  const auto inlay_anchor = editor.GetPositionRect({0, 9});
  REQUIRE(inlay_anchor);
  CHECK_FALSE(editor.GetTextPositionAt({inlay_anchor->x + 6.0F, inlay_anchor->y + inlay_anchor->height * 0.5F}));
  ui.TapAt({inlay_anchor->x + 6.0F, inlay_anchor->y + inlay_anchor->height * 0.5F},
           {.device_kind = PointerDeviceKind::Mouse});
  ui.Pump();
  REQUIRE(inlay_click);
  REQUIRE(inlay_click->type == ce::InlayType::ICON);
  REQUIRE(inlay_click->icon_id == "hint.return_type");

  // Click gutter icon and fold arrow on line 0 (to the left of text start).
  const auto line0_rect = editor.GetPositionRect({0, 0});
  REQUIRE(line0_rect);
  const float mid_y = line0_rect->y + line0_rect->height * 0.5F;
  // Scan gutter x positions to exercise both gutter icon and fold toggle hit targets.
  for (float x = 8.0F; x < line0_rect->x; x += 6.0F) {
    ui.TapAt({x, mid_y}, {.device_kind = PointerDeviceKind::Mouse});
    ui.Pump();
    if (gutter_click && fold_toggle) break;
  }
  REQUIRE(gutter_click);
  REQUIRE(gutter_click->line == 0);
  REQUIRE(gutter_click->icon_id == "bp.main");
  REQUIRE(fold_toggle);
  REQUIRE(fold_toggle->line == 0);
  REQUIRE(fold_toggle->is_gutter);
}

TEST_CASE("UI completion popup supports custom row renderer, arrow navigation, and click confirmation", "[ui][completion]") {
  const ce::EditorController editor;
  const UiTestApp app([&] {
    return ce::CodeEditor(editor, {.document = "std::"});
  });

  UiTest ui(app.app, {.viewport = {480, 300}});
  ui.UpdateWindowLifecycleState(WindowLifecycleState::Active);
  ui.TapAt({100, 12}, {.device_kind = PointerDeviceKind::Mouse});
  REQUIRE(editor.SetCursorPosition({0, 5}));
  REQUIRE(editor.SetCompletionItemRenderer([](const ce::CompletionItem& item, bool selected) {
    return Text((selected ? "> " : "  ") + item.label);
  }));
  REQUIRE(editor.ShowCompletionItems({
      {.label = "string", .insert_text = "string", .sort_key = "a"},
      {.label = "vector", .insert_text = "vector", .sort_key = "b"},
  }));
  ui.PumpUntil([&] { return ui.Find(UiSelector::Text("> string")).Exists(); });
  REQUIRE(ui.Find(UiSelector::Text("  vector")).Exists());

  // Move selection with ArrowDown and confirm via Enter.
  ui.PressKey(Key::ArrowDown);
  ui.PumpUntil([&] { return ui.Find(UiSelector::Text("> vector")).Exists(); });

  ui.PressKey(Key::Enter);
  ui.PumpUntil([&] { return !ui.Find(UiSelector::Text("> vector")).Exists(); });
  REQUIRE(editor.GetDocument()->GetText() == "std::vector");
  REQUIRE_FALSE(ui.Find(UiSelector::Text("> vector")).Exists());

  // Re-open completion and confirm by clicking a row.
  REQUIRE(editor.ShowCompletionItems({
      {.label = "push_back", .insert_text = ".push_back()", .sort_key = "a"},
  }));
  ui.PumpUntil([&] { return ui.Find(UiSelector::Text("> push_back")).Exists(); });
  ui.Find(UiSelector::Text("> push_back")).Tap();
  ui.Pump();
  REQUIRE(editor.GetDocument()->GetText() == "std::vector.push_back()");
}

TEST_CASE("A completion near the bottom right of a narrow editor remains clickable", "[ui][ide][completion]") {
  const ce::EditorController editor;
  const std::string original = std::string(20, '\n') + std::string(90, 'x') + ".";
  const UiTestApp app([&] { return ce::CodeEditor(editor, {.document = original}); });
  UiTest ui(app.app, {.viewport = {260, 150}});
  ui.TapAt({80, 12});
  REQUIRE(editor.GotoPosition({20, 91}));
  REQUIRE(editor.ScrollToLine(20, ce::ScrollBehavior::GOTO_BOTTOM));
  ui.Pump();
  REQUIRE(editor.ShowCompletionItems({{.label = "begin"}, {.label = "end"}, {.label = "size"}}));
  ui.PumpUntil([&] { return ui.Find(UiSelector::Text("begin")).Exists(); });
  ui.PressKey(Key::ArrowDown);
  const auto row = ui.Find(UiSelector::Text("end"));
  ui.PumpUntil([&] { return row.Exists() && row.One().in_viewport; });
  row.Tap();
  CHECK(editor.GetDocument()->GetText() == original + "end");
  REQUIRE(editor.Undo());
  CHECK(editor.GetDocument()->GetText() == original);
}

TEST_CASE("Completion on a snippet placeholder updates its mirrors and retains the next stop",
          "[ui][ide][completion][snippet]") {
  const ce::EditorController editor;
  const UiTestApp app([&] { return ce::CodeEditor(editor, {.document = ""}); });
  UiTest ui(app.app);
  ui.TapAt({80, 12});
  REQUIRE(editor.InsertSnippet("let ${1:name} = ${2:value}; use(${1:name});$0"));
  REQUIRE(editor.GetSelection());
  REQUIRE(editor.GetSelectedText() == "name");
  REQUIRE(editor.ShowCompletionItems({{.label = "count", .text_edit = ce::TextEdit{*editor.GetSelection(), "count"}}}));
  ui.PressKey(Key::Tab);
  CHECK(editor.GetDocument()->GetText() == "let count = value; use(count);");
  CHECK(editor.IsInLinkedEditing());
  if (editor.IsInLinkedEditing()) {
    ui.PressKey(Key::Tab);
    CHECK(editor.GetSelectedText() == "value");
  }
  REQUIRE(editor.Undo());
  CHECK(editor.GetDocument()->GetText() == "let name = value; use(name);");
  REQUIRE(editor.Undo());
  CHECK(editor.GetDocument()->GetText().empty());
}

TEST_CASE("Only local plain completions participate in linked editing", "[ui][completion][snippet]") {
  const ce::EditorController editor;
  const UiTestApp app([&] { return ce::CodeEditor(editor, {.document = ""}); });
  UiTest ui(app.app);
  ui.TapAt({80, 12});
  REQUIRE(editor.InsertSnippet("let ${1:name} = ${1:name};$0"));
  const auto original = editor.GetDocument()->GetText();
  SECTION("Label replaces the selected placeholder") {
    REQUIRE(editor.ShowCompletionItems({{.label = "count"}}));
    ui.PressKey(Key::Enter);
    CHECK(editor.GetDocument()->GetText() == "let count = count;");
    CHECK(editor.IsInLinkedEditing());
  }
  SECTION("Explicit edit outside the placeholder") {
    REQUIRE(editor.ShowCompletionItems({{.label = "var", .text_edit = ce::TextEdit{{{0, 0}, {0, 3}}, "var"}}}));
    ui.PressKey(Key::Tab);
    CHECK(editor.GetDocument()->GetText() == "var name = name;");
    CHECK_FALSE(editor.IsInLinkedEditing());
  }
  SECTION("Additional import makes the entire completion a separate batch") {
    REQUIRE(editor.ShowCompletionItems({{
        .label = "count", .text_edit = ce::TextEdit{*editor.GetSelection(), "count"},
        .additional_text_edits = {{{{0, 0}, {0, 0}}, "import x;\n"}},
    }}));
    ui.PressKey(Key::Tab);
    CHECK(editor.GetDocument()->GetText() == "import x;\nlet count = name;");
    CHECK_FALSE(editor.IsInLinkedEditing());
  }
  REQUIRE(editor.Undo());
  CHECK(editor.GetDocument()->GetText() == original);
  REQUIRE(editor.Undo());
  CHECK(editor.GetDocument()->GetText().empty());
}

TEST_CASE("Accepting a multiline inline suggestion inserts it once and undoes it as one edit",
          "[ui][ide][suggestion]") {
  const ce::EditorController editor;
  unsigned accepted = 0;
  unsigned dismissed = 0;
  const UiTestApp app([&] {
    return ce::CodeEditor(editor, {.document = "if (ok) "})
        .On<ce::EditorEvents::InlineSuggestionAccepted>([&](const auto&) { ++accepted; })
        .On<ce::EditorEvents::InlineSuggestionDismissed>([&](const auto&) { ++dismissed; });
  });
  UiTest ui(app.app);
  ui.TapAt({80, 12});
  REQUIRE(editor.SetCursorPosition({0, 8}));
  const std::string body = "{\r\n  log('\xF0\x9F\x99\x82');\r\n}";
  REQUIRE(editor.ShowInlineSuggestion({0, 8, body}));
  ui.PressKey(Key::Tab);
  REQUIRE(editor.GetDocument()->GetText() == "if (ok) " + body);
  CHECK(editor.GetCursorPosition() == ce::TextPosition{2, 1});
  CHECK_FALSE(editor.IsInlineSuggestionShowing());
  REQUIRE(editor.Undo());
  CHECK(editor.GetDocument()->GetText() == "if (ok) ");
  CHECK_FALSE(editor.CanUndo());
  REQUIRE(editor.Redo());
  CHECK(editor.GetDocument()->GetText() == "if (ok) " + body);
  CHECK(accepted == 1);
  CHECK(dismissed == 0);
}

TEST_CASE("A folded code block can be copied without losing hidden text", "[ui][ide][clipboard][fold]") {
  const ce::EditorController editor;
  const std::string block = "fn() {\n  body();\n}\n";
  const UiTestApp app([&] { return ce::CodeEditor(editor, {.document = block + "tail"}); });
  UiTest ui(app.app);
  ui.Pump();
  const auto folds = std::make_shared<ce::PushDecorationProvider>(
      std::set<ce::DecorationType>{ce::DecorationType::FoldRegion});
  REQUIRE(editor.AddDecorationProvider(folds));
  ce::DecorationResult fold_result;
  fold_result.fold_regions.values = {{0, 2}};
  folds->Publish(std::move(fold_result));
  REQUIRE(editor.FoldAt(0));
  REQUIRE_FALSE(editor.IsLineVisible(1));
  REQUIRE(editor.SetSelection({{0, 0}, {3, 0}}));
  REQUIRE(editor.CopyToClipboard());
  REQUIRE(editor.SetCursorPosition({3, 0}));
  REQUIRE(editor.PasteFromClipboard());
  CHECK(editor.GetDocument()->GetText() == block + block + "tail");
  REQUIRE(editor.Undo());
  CHECK(editor.GetDocument()->GetText() == block + "tail");
  CHECK_FALSE(editor.CanUndo());
}

TEST_CASE("A read-only editor permits copying but cannot cut or paste", "[ui][ide][clipboard]") {
  const ce::EditorController editor;
  std::shared_ptr<Clipboard> clipboard;
  const UiTestApp app([&] {
    clipboard = UseApplication().Clipboard();
    return ce::CodeEditor(editor, {.document = "let value", .settings = {.read_only = true}});
  });
  UiTest ui(app.app);
  ui.Pump();
  const ce::TextRange selection{{0, 4}, {0, 9}};
  REQUIRE(editor.SetSelection(selection));
  REQUIRE(editor.CopyToClipboard());
  REQUIRE(clipboard);
  CHECK(clipboard->ReadText() == "value");
  REQUIRE(clipboard->WriteText("keep"));
  CHECK_FALSE(editor.CutToClipboard());
  CHECK_FALSE(editor.PasteFromClipboard());
  CHECK(clipboard->ReadText() == "keep");
  CHECK(editor.GetDocument()->GetText() == "let value");
  CHECK(editor.GetSelection() == selection);
  CHECK_FALSE(editor.CanUndo());
}

TEST_CASE("Pasting a single character inserts the literal clipboard contents", "[ui][ide][clipboard]") {
  const auto text = GENERATE(std::string("("), std::string("\""), std::string("\n"));
  CAPTURE(text);
  const ce::EditorController editor;
  std::shared_ptr<Clipboard> clipboard;
  const UiTestApp app([&] {
    clipboard = UseApplication().Clipboard();
    return ce::CodeEditor(editor, {
        .document = "  body", .settings = {.auto_indent_mode = ce::AutoIndentMode::KEEP_INDENT},
    });
  });
  UiTest ui(app.app);
  ui.Pump();
  REQUIRE(clipboard);
  REQUIRE(clipboard->WriteText(text));
  REQUIRE(editor.SetCursorPosition({0, 6}));
  REQUIRE(editor.PasteFromClipboard());
  CHECK(editor.GetDocument()->GetText() == "  body" + text);
  REQUIRE(editor.Undo());
  CHECK(editor.GetDocument()->GetText() == "  body");
  CHECK_FALSE(editor.CanUndo());
}

TEST_CASE("An empty paste leaves selected code and its redo history intact", "[ui][ide][clipboard]") {
  const ce::EditorController editor;
  std::shared_ptr<Clipboard> clipboard;
  const UiTestApp app([&] {
    clipboard = UseApplication().Clipboard();
    return ce::CodeEditor(editor, {.document = "value()"});
  });
  UiTest ui(app.app);
  ui.Pump();
  REQUIRE(clipboard);
  REQUIRE(clipboard->WriteText(""));
  REQUIRE(editor.InsertText("!"));
  REQUIRE(editor.Undo());
  const ce::TextRange selection{{0, 0}, {0, 5}};
  REQUIRE(editor.SetSelection(selection));
  CHECK_FALSE(editor.PasteFromClipboard());
  CHECK(editor.GetDocument()->GetText() == "value()");
  CHECK(editor.GetSelection() == selection);
  CHECK_FALSE(editor.CanUndo());
  CHECK(editor.CanRedo());
}

TEST_CASE("A single pasted bracket replaces the selection and stays separate from typing", "[ui][clipboard][undo]") {
  const ce::EditorController editor;
  std::shared_ptr<Clipboard> clipboard;
  const UiTestApp app([&] {
    clipboard = UseApplication().Clipboard();
    return ce::CodeEditor(editor, {.document = "code"});
  });
  UiTest ui(app.app);
  ui.Pump();
  REQUIRE(clipboard);
  REQUIRE(clipboard->WriteText("("));
  const ce::TextRange selection{{0, 4}, {0, 0}};
  REQUIRE(editor.SetSelection(selection));
  REQUIRE(editor.PasteFromClipboard());
  REQUIRE(editor.GetDocument()->GetText() == "(");
  REQUIRE(editor.InsertText("x"));
  REQUIRE(editor.Undo());
  REQUIRE(editor.GetDocument()->GetText() == "(");
  REQUIRE(editor.Undo());
  CHECK(editor.GetSelection() == selection);
  CHECK(editor.GetDocument()->GetText() == "code");
}

TEST_CASE("Cut and paste round-trip a backwards Unicode selection across CRLF", "[ui][ide][clipboard]") {
  const ce::EditorController editor;
  const std::string middle = "\xF0\x9F\x99\x82\r\n\xE4\xB8\xAD";
  const std::string original = "A" + middle + "B";
  const UiTestApp app([&] { return ce::CodeEditor(editor, {.document = original}); });
  UiTest ui(app.app);
  ui.Pump();
  const ce::TextRange selection{{1, 1}, {0, 1}};
  REQUIRE(editor.SetSelection(selection));
  REQUIRE(editor.CutToClipboard());
  REQUIRE(editor.GetDocument()->GetText() == "AB");
  REQUIRE(editor.PasteFromClipboard());
  CHECK(editor.GetDocument()->GetText() == original);
  REQUIRE(editor.Undo());
  CHECK(editor.GetDocument()->GetText() == "AB");
  REQUIRE(editor.Undo());
  CHECK(editor.GetDocument()->GetText() == original);
  CHECK(editor.GetSelection() == selection);
}

TEST_CASE("UI layout responds to compact/wide viewports, word wrap, themes, scale, and semantics", "[ui][layout][semantics]") {
  const ce::EditorController editor;
  std::optional<ce::ScaleChangedEvent> last_scale;
  const UiTestApp app([&] {
    const auto dark = UseState(true);
    const auto wrap = UseState(false);
    const auto read_only = UseState(false);
    return Column{
        Row{
            Button("Light").OnClick([dark] { dark = false; }),
            Button("Wrap").OnClick([wrap] { wrap = true; }),
            Button("ReadOnly").OnClick([read_only] { read_only = true; }),
        },
        ce::CodeEditor(editor, {
            .document = "one two three four five six seven eight nine ten eleven twelve thirteen fourteen fifteen",
            .settings = {.wrap_mode = wrap ? ce::WrapMode::WORD_BREAK : ce::WrapMode::NONE, .read_only = read_only},
            .theme = dark ? ce::EditorTheme::Dark() : ce::EditorTheme::Light(),
        })
            .On<ce::EditorEvents::ScaleChanged>([&](const auto& event) { last_scale = event; })
            .With(Grow{}),
    }.With(CrossAlign(CrossAxisAlignment::Stretch));
  });

  // Start in wide viewport.
  UiTest ui(app.app, {.viewport = {720, 420}});
  ui.UpdateWindowLifecycleState(WindowLifecycleState::Active);
  ui.Pump();

  // Semantics publishes TextField role with document value.
  REQUIRE(ui.FindSemantics(UiSemanticSelector::Role(SemanticRole::TextField)).Exists());
  const auto dark_wide = ui.CaptureSnapshot();

  // Switch theme to Light and verify render intent changes.
  ui.Find(UiSelector::Text("Light")).Tap();
  ui.Pump();
  const auto light_wide = ui.CaptureSnapshot();
  REQUIRE(light_wide != dark_wide);

  // Switch to compact viewport and enable word wrap.
  ui.SetWindowMetrics({.viewport = {260, 420}});
  ui.Pump();
  const auto compact_nowrap = ui.CaptureSnapshot();
  ui.Find(UiSelector::Text("Wrap")).Tap();
  ui.Pump();
  const auto compact_wrap = ui.CaptureSnapshot();
  REQUIRE(compact_wrap != compact_nowrap);

  // Ctrl+Wheel up zooms in (delta_y < 0 increases scale > 1.0).
  ui.SendScroll({.position = {120, 120}, .delta_y = -120.0F, .modifiers = {.control = true}});
  ui.Pump();
  REQUIRE(last_scale);
  REQUIRE(last_scale->scale > 1.0F);

  // Continuous trackpad scroll gesture phases round on End, discard movement on Cancel, and pass boundary scrolls out.
  std::string tall_doc;
  for (int line = 0; line < 80; ++line) tall_doc += "line " + std::to_string(line) + "\n";
  REQUIRE(editor.LoadDocument(ce::Document(tall_doc)));
  ui.Pump();
  REQUIRE(ui.SendScroll({.position = {120, 120}, .kind = ScrollInputKind::Gesture, .phase = ScrollPhase::Begin}) ==
          Point{0.0F, 0.0F});
  REQUIRE(ui.SendScroll({.position = {120, 120}, .delta_y = -20.0F, .kind = ScrollInputKind::Gesture,
                         .phase = ScrollPhase::Update}) == Point{0.0F, 0.0F});
  REQUIRE(ui.SendScroll({.position = {120, 120}, .delta_y = 33.4F, .kind = ScrollInputKind::Gesture,
                         .phase = ScrollPhase::Update}).y == Catch::Approx(33.4F));
  REQUIRE(ui.SendScroll({.position = {120, 120}, .delta_y = 10.2F, .kind = ScrollInputKind::Gesture,
                         .phase = ScrollPhase::End}).y == Catch::Approx(10.2F));
  ui.Pump();
  const auto after_gesture = editor.GetScrollMetrics();
  REQUIRE(after_gesture);
  REQUIRE(after_gesture->scroll_y == Catch::Approx(44.0));

  ui.SendScroll({.position = {120, 120}, .kind = ScrollInputKind::Momentum, .phase = ScrollPhase::Begin});
  ui.SendScroll({.position = {120, 120}, .delta_y = 25.0F, .kind = ScrollInputKind::Momentum, .phase = ScrollPhase::Cancel});
  ui.Pump();
  REQUIRE(editor.GetScrollMetrics()->scroll_y == Catch::Approx(44.0));

  // Switching to read-only blocks edits and updates semantic state.
  ui.Find(UiSelector::Text("ReadOnly")).Tap();
  ui.Pump();
  REQUIRE_FALSE(editor.InsertText("blocked"));
}

TEST_CASE("UI touch selection menu does not intercept editor touches and dismisses on focus loss", "[ui][touch][selection]") {
  const ce::EditorController editor;
  std::optional<ce::SelectionMenuItemClickEvent> clicked_menu_item;
  const UiTestApp app([&] {
    const auto other_field = UseState(TextEditingValue{});
    return Column{
        ce::CodeEditor(editor, {
            .document = "line zero\nline one\nline two\nalpha beta gamma\nline four\nline five\nline six\n",
        })
            .On<ce::EditorEvents::SelectionMenuItemClicked>([&](const auto& event) { clicked_menu_item = event; })
            .With(Grow{}),
        TextField(other_field).Label("Other").Placeholder("Other")
            .OnChanged([other_field](const TextEditingValue& v) { other_field = v; }),
    }.With(CrossAlign(CrossAxisAlignment::Stretch));
  });

  UiTest ui(app.app, {.viewport = {480, 320}});
  ui.UpdateWindowLifecycleState(WindowLifecycleState::Active);
  ui.Pump();
  REQUIRE(editor.SetSelectionMenuItemProvider([](const ce::TextRange&) {
    return std::vector<ce::SelectionMenuItem>{{"custom_copy", "CustomCopy"}};
  }));

  const auto beta_rect = editor.GetPositionRect({3, 8});
  const auto line5_rect = editor.GetPositionRect({5, 2});
  REQUIRE(beta_rect);
  REQUIRE(line5_rect);

  const Point beta_pt{beta_rect->x + 1.0F, beta_rect->y + beta_rect->height * 0.5F};
  const Point line5_pt{line5_rect->x + 1.0F, line5_rect->y + line5_rect->height * 0.5F};

  // Double-tap with Touch selects "beta" and shows the selection menu above line 3 after the 200 ms delay.
  ui.TapAt(beta_pt, {.device_kind = PointerDeviceKind::Touch});
  ui.TapAt(beta_pt, {.device_kind = PointerDeviceKind::Touch});
  ui.Pump();
  REQUIRE(editor.GetSelectedText() == "beta");
  ui.Pump(250ms);
  ui.Pump();
  REQUIRE(ui.Find(UiSelector::Text("CustomCopy")).Exists());

  // The very first touch inside the editor (e.g. grabbing a selection handle or tapping text) must pass straight
  // through instead of being swallowed by a modal popup barrier.
  ui.TapAt(line5_pt, {.device_kind = PointerDeviceKind::Touch});
  ui.Pump();
  REQUIRE(editor.GetCursorPosition());
  REQUIRE(editor.GetCursorPosition()->line == 5);
  REQUIRE_FALSE(editor.GetSelection().has_value());
  ui.PumpUntil([&] { return !ui.Find(UiSelector::Text("CustomCopy")).Exists(); });
  REQUIRE_FALSE(ui.Find(UiSelector::Text("CustomCopy")).Exists());

  // Reopen selection menu and verify tapping an item inside the menu still works while retaining focus.
  ui.TapAt(beta_pt, {.device_kind = PointerDeviceKind::Touch});
  ui.TapAt(beta_pt, {.device_kind = PointerDeviceKind::Touch});
  ui.Pump();
  REQUIRE(editor.GetSelectedText() == "beta");
  ui.Pump(250ms);
  ui.Pump();
  REQUIRE(ui.Find(UiSelector::Text("CustomCopy")).Exists());
  ui.Find(UiSelector::Text("CustomCopy")).Tap();
  ui.Pump();
  REQUIRE(clicked_menu_item);
  REQUIRE(clicked_menu_item->item.id == "custom_copy");
  ui.PumpUntil([&] { return !ui.Find(UiSelector::Text("CustomCopy")).Exists(); });
  REQUIRE_FALSE(ui.Find(UiSelector::Text("CustomCopy")).Exists());

  // Reopen selection menu, then focus another control to verify it dismisses automatically on focus loss.
  ui.TapAt(beta_pt, {.device_kind = PointerDeviceKind::Touch});
  ui.TapAt(beta_pt, {.device_kind = PointerDeviceKind::Touch});
  ui.Pump();
  REQUIRE(editor.GetSelectedText() == "beta");
  ui.Pump(250ms);
  ui.Pump();
  REQUIRE(ui.Find(UiSelector::Text("CustomCopy")).Exists());

  ui.TapAt({240.0F, 300.0F}, {.device_kind = PointerDeviceKind::Touch});
  ui.PumpUntil([&] { return !ui.Find(UiSelector::Text("CustomCopy")).Exists(); });
  REQUIRE_FALSE(ui.Find(UiSelector::Text("CustomCopy")).Exists());
}

TEST_CASE("CodeLens range refresh with an indent guide settles on the partially visible wrapped line",
          "[ui][wrap][scroll][decoration][codelens]") {
  struct Provider final : ce::DecorationProvider {
    int requests = 0;

    std::set<ce::DecorationType> GetCapabilities() const override {
      return {ce::DecorationType::IndentGuide, ce::DecorationType::CodeLens};
    }

    Task<void> ProvideDecorations(ce::DecorationContext context, ce::DecorationReceiver receiver) override {
      ++requests;
      const auto first = static_cast<std::size_t>(context.visible_line_range.start);
      ce::DecorationResult result;
      result.indent_guides.mode = ce::ApplyMode::ReplaceAll;
      result.indent_guides.values.push_back({{first, 0}, {4, 0}});
      result.code_lens_items.mode = ce::ApplyMode::ReplaceRange;
      result.code_lens_items.values[3] = {{0, "run", "Run"}};
      receiver.Accept(std::move(result));
      co_return;
    }
  };

  const ce::EditorController editor;
  const UiTestApp app([&] {
    return ce::CodeEditor(editor, {.document = "header\nA long sentence that wraps across several visual rows "
                                              "in the editor when the viewport is narrow.\nnext\nmain()\nend",
                                   .settings = {.wrap_mode = ce::WrapMode::WORD_BREAK}});
  });
  UiTest ui(app.app, {.viewport = {240, 180}});
  ui.Pump();
  const auto next = editor.GetPositionRect({2, 0});
  REQUIRE(next);
  // Leave only the bottom half of the last wrapped row above "next".
  REQUIRE(editor.SetScroll(0, next->y - next->height * 0.5));
  ui.Pump();
  const auto visible = editor.GetVisibleLineRange();
  REQUIRE(visible.start == 1);
  REQUIRE(visible.end == 4);
  const auto scroll = editor.GetScrollMetrics()->scroll_y;
  const auto end = editor.GetPositionRect({4, 0});
  REQUIRE(end);

  const auto provider = std::make_shared<Provider>();
  REQUIRE(editor.AddDecorationProvider(provider));
  ui.PumpUntil([&] { return provider->requests > 0; });
  for (int frame = 0; frame < 8; ++frame) {
    CAPTURE(frame);
    ui.Pump();
    CHECK(editor.GetVisibleLineRange() == visible);
    CHECK(editor.GetScrollMetrics()->scroll_y == Catch::Approx(scroll));
  }
  CHECK(provider->requests == 1);
  CHECK(editor.GetPositionRect({2, 0})->y == Catch::Approx(next->height * 0.5).margin(0.01));
  CHECK(editor.GetPositionRect({4, 0})->y == Catch::Approx(end->y + end->height).margin(0.01));
}

TEST_CASE("UI ultra-long wrapped line click and scrollbar drag do not jump back on decoration refresh",
          "[ui][wrap][scroll][decorations]") {
  class WrapFoldDecorationProvider final : public ce::DecorationProvider {
   public:
    std::set<ce::DecorationType> GetCapabilities() const override {
      using T = ce::DecorationType;
      return {T::SyntaxHighlight, T::OverlayHighlight, T::FoldRegion};
    }

    Task<void> ProvideDecorations(ce::DecorationContext context, ce::DecorationReceiver receiver) override {
      ce::DecorationResult stage1;
      stage1.syntax_spans.mode = ce::ApplyMode::ReplaceRange;
      std::vector<ce::StyleSpan> syn;
      for (std::uint32_t c = 0; c < 4096; c += 8) {
        syn.push_back({c, 4, 1});
      }
      stage1.syntax_spans.values[0] = std::move(syn);
      receiver.Accept(std::move(stage1));

      if (!context.viewport_settled) co_return;

      ce::DecorationResult stage2;
      stage2.overlay_spans.mode = ce::ApplyMode::ReplaceRange;
      stage2.overlay_spans.values[0] = {{16, 1, 2}, {64, 1, 2}};
      stage2.fold_regions = {{}, ce::ApplyMode::ReplaceAll};
      receiver.Accept(std::move(stage2));
      co_return;
    }
  };

  std::string long_json(300'000, 'a');
  const ce::EditorController editor;
  const ce::Document doc(long_json);
  auto provider = std::make_shared<WrapFoldDecorationProvider>();
  const UiTestApp app([&] {
    ce::EditorOptions opts;
    opts.document = doc;
    opts.settings.wrap_mode = ce::WrapMode::WORD_BREAK;
    opts.decoration_providers.push_back(provider);
    return ce::CodeEditor(editor, std::move(opts));
  });

  UiTest ui(app.app, {.viewport = {800, 480}});
  ui.UpdateWindowLifecycleState(WindowLifecycleState::Active);
  for (int i = 0; i < 4; ++i) ui.Pump();

  // Scroll via mouse wheel well past the highlighted prefix (0..4096).
  for (int i = 0; i < 20; ++i) {
    ui.SendScroll({.position = {300, 240}, .delta_y = 600.0F});
  }
  ui.Pump();
  const double scrolled_y = editor.GetScrollMetrics()->scroll_y;
  REQUIRE(scrolled_y > 8'000.0);

  // Clicking in the unhighlighted area triggers cursor-changed decoration refresh; neither scroll nor cursor may jump.
  ui.TapAt({300, 240}, {.device_kind = PointerDeviceKind::Mouse});
  for (int i = 0; i < 6; ++i) ui.Pump();
  REQUIRE(editor.GetScrollMetrics()->scroll_y == Catch::Approx(scrolled_y));
  REQUIRE(editor.GetCursorPosition());
  REQUIRE(editor.GetCursorPosition()->line == 0);
  REQUIRE(editor.GetCursorPosition()->column > 30'000);

  // Dragging the vertical scrollbar thumb down (10px inward from the 800px right edge, clear of
  // Windows custom-chrome resize borders) and releasing must preserve scroll_y after decorations settle.
  REQUIRE(editor.SetScroll(0.0, 0.0));
  ui.Pump();
  ui.Drag({790, 10}, {790, 260});
  const double dragged_y = editor.GetScrollMetrics()->scroll_y;
  REQUIRE(dragged_y > 10'000.0);
  for (int i = 0; i < 6; ++i) ui.Pump();
  REQUIRE(editor.GetScrollMetrics()->scroll_y == Catch::Approx(dragged_y));
}

TEST_CASE("UI linked editing supports Shift+Tab, Escape, pointer cancellation, controller API, and snippet completion",
          "[ui][linked_editing]") {
  const ce::EditorController editor;
  const UiTestApp app([&] {
    return ce::CodeEditor(editor, {.document = "head\n  for\n"});
  });

  UiTest ui(app.app, {.viewport = {640, 360}});
  ui.UpdateWindowLifecycleState(WindowLifecycleState::Active);
  ui.TapAt({120, 12}, {.device_kind = PointerDeviceKind::Mouse});
  ui.Pump();

  // 1) Snippet completion with text_edit + additional_text_edits expands and enters linked editing.
  REQUIRE(editor.SetCursorPosition({1, 5}));
  REQUIRE(editor.ShowCompletionItems({
      ce::CompletionItem{
          .label = "for-loop",
          .insert_text_format = ce::InsertTextFormat::Snippet,
          .text_edit = ce::TextEdit{{{1, 2}, {1, 5}}, "for (int ${1:i} = 0; ${1:i} < ${2:n}; ++${1:i}) {\n  $0\n}"},
          .additional_text_edits = {{{{0, 0}, {0, 0}}, "// loop\n"}},
          .sort_key = "a",
          .kind = ce::CompletionItemKind::Snippet,
      },
  }));
  ui.Pump();
  ui.PressKey(Key::Enter);
  ui.PumpUntil([&] { return !ui.Find(UiSelector::Text("for-loop")).Exists(); });

  REQUIRE(editor.IsInLinkedEditing());
  REQUIRE(editor.GetDocument()->GetLineText(0) == "// loop");
  REQUIRE(editor.GetDocument()->GetLineText(1) == "head");
  REQUIRE(editor.GetDocument()->GetLineText(2) == "  for (int i = 0; i < n; ++i) {");
  REQUIRE(editor.GetSelection() == ce::TextRange{{2, 11}, {2, 12}});

  // Edit $1 -> updates all 3 mirrors, Tab -> $2, Shift+Tab -> back to $1, Escape -> cancels in place.
  REQUIRE(editor.InsertText("idx"));
  REQUIRE(editor.GetDocument()->GetLineText(2) == "  for (int idx = 0; idx < n; ++idx) {");

  ui.PressKey(Key::Tab);
  ui.Pump();
  REQUIRE(editor.IsInLinkedEditing());
  REQUIRE(editor.GetSelection() == ce::TextRange{{2, 26}, {2, 27}});
  REQUIRE(editor.InsertText("len"));
  REQUIRE(editor.GetDocument()->GetLineText(2) == "  for (int idx = 0; idx < len; ++idx) {");

  ui.PressKey(Key::Tab, {.shift = true});
  ui.Pump();
  REQUIRE(editor.IsInLinkedEditing());
  REQUIRE(editor.GetSelection() == ce::TextRange{{2, 11}, {2, 14}});

  ui.PressKey(Key::Escape);
  ui.Pump();
  REQUIRE_FALSE(editor.IsInLinkedEditing());

  // 2) EditorController::StartLinkedEditing / LinkedEditingNext / LinkedEditingPrevious / CancelLinkedEditing.
  REQUIRE(editor.LoadDocument(ce::Document("lead alpha mid alpha tail\nsecond")));
  ui.Pump();
  REQUIRE(editor.StartLinkedEditing({
      ce::TabStopGroup{1, {{{0, 5}, {0, 10}}, {{0, 15}, {0, 20}}}, "alpha"},
      ce::TabStopGroup{2, {{{0, 21}, {0, 25}}}, "tail"},
      ce::TabStopGroup{0, {{{1, 6}, {1, 6}}}, ""},
  }));
  REQUIRE(editor.IsInLinkedEditing());
  REQUIRE(editor.GetSelection() == ce::TextRange{{0, 5}, {0, 10}});
  REQUIRE(editor.InsertText("beta"));
  REQUIRE(editor.GetDocument()->GetLineText(0) == "lead beta mid beta tail");

  REQUIRE(editor.LinkedEditingNext());
  REQUIRE(editor.GetSelection() == ce::TextRange{{0, 19}, {0, 23}});
  REQUIRE(editor.LinkedEditingPrevious());
  REQUIRE(editor.GetSelection() == ce::TextRange{{0, 5}, {0, 9}});

  // 3) Pointer tap inside an active tab stop keeps linked editing active; tap outside cancels it.
  REQUIRE(editor.SetCursorPosition({0, 6}));
  ui.Pump();
  const auto inside_rect = editor.GetCursorRect();
  REQUIRE(inside_rect.has_value());
  ui.TapAt({inside_rect->x + 1.0F, inside_rect->y + inside_rect->height * 0.5F},
           {.device_kind = PointerDeviceKind::Mouse});
  ui.Pump();
  REQUIRE(editor.IsInLinkedEditing());

  // Tap on line 1 col 0 ("second"), outside all tab stops -> cancels linked editing.
  REQUIRE(editor.SetCursorPosition({1, 0}));
  ui.Pump();
  const auto outside_rect = editor.GetCursorRect();
  REQUIRE(outside_rect.has_value());
  ui.TapAt({outside_rect->x + 1.0F, outside_rect->y + outside_rect->height * 0.5F},
           {.device_kind = PointerDeviceKind::Mouse});
  ui.Pump();
  REQUIRE_FALSE(editor.IsInLinkedEditing());

  // Explicit CancelLinkedEditing works cleanly.
  REQUIRE(editor.StartLinkedEditing({
      ce::TabStopGroup{1, {{{0, 0}, {0, 4}}}, "lead"},
  }));
  REQUIRE(editor.IsInLinkedEditing());
  REQUIRE(editor.CancelLinkedEditing());
  REQUIRE_FALSE(editor.IsInLinkedEditing());
}

TEST_CASE("UI mobile touch double-tap at bottom of wrapped ultra-long line selects word without freezing",
          "[ui][wrap][touch][long_line]") {
  std::string text;
  text.reserve(2'050'000);
  while (text.size() < 2'000'000) {
    text += "{\"node\":\"piece_012345\",\"ok\":true},";
  }
  const std::size_t target_col = text.size() + 9;
  text += "{\"node\":\"bottom_identifier_token\",\"ok\":false}";

  const ce::EditorController editor;
  const ce::Document doc(text);
  const UiTestApp app([&] {
    ce::EditorOptions opts;
    opts.document = doc;
    opts.settings.wrap_mode = ce::WrapMode::WORD_BREAK;
    return ce::CodeEditor(editor, std::move(opts));
  });

  UiTest ui(app.app, {.viewport = {390, 844}});
  ui.UpdateWindowLifecycleState(WindowLifecycleState::Active);
  ui.Pump();

  const auto metrics = editor.GetScrollMetrics();
  REQUIRE(metrics.has_value());
  REQUIRE(metrics->max_scroll_y > 100'000.0);
  REQUIRE(editor.SetScroll(0.0, metrics->max_scroll_y));
  ui.Pump();
  const double bottom_y = editor.GetScrollMetrics()->scroll_y;

  REQUIRE(editor.SetCursorPosition({0, target_col + 15}));
  ui.Pump();
  const auto rect = editor.GetCursorRect();
  REQUIRE(rect.has_value());

  const Point pt{rect->x + 1.0F, rect->y + rect->height * 0.5F};
  const auto t0 = std::chrono::steady_clock::now();
  ui.TapAt(pt, {.device_kind = PointerDeviceKind::Touch});
  ui.TapAt(pt, {.device_kind = PointerDeviceKind::Touch});
  ui.Pump(300ms);
  const double elapsed_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();

  REQUIRE(editor.GetSelection() == ce::TextRange{{0, target_col}, {0, target_col + 23}});
  REQUIRE(editor.GetSelectedText() == "bottom_identifier_token");
  REQUIRE(editor.GetScrollMetrics()->scroll_y == Catch::Approx(bottom_y));
  REQUIRE(elapsed_ms < 250.0);
}

TEST_CASE("UI GutterClicked and LineBackground support DAP breakpoint toggle and execution line highlight",
          "[ui][decorations][gutter][line_background]") {
  class LineBgProvider final : public ce::DecorationProvider {
   public:
    explicit LineBgProvider(std::map<std::size_t, ce::LineBackground> entries_arg, ce::ApplyMode mode_arg)
        : entries(std::move(entries_arg)), mode(mode_arg) {}

    std::set<ce::DecorationType> GetCapabilities() const override {
      return {ce::DecorationType::LineBackground};
    }

    Task<void> ProvideDecorations(ce::DecorationContext, ce::DecorationReceiver receiver) override {
      ++calls;
      ce::DecorationResult res;
      res.line_backgrounds.mode = mode;
      res.line_backgrounds.values = entries;
      receiver.Accept(std::move(res));
      co_return;
    }

    std::map<std::size_t, ce::LineBackground> entries;
    ce::ApplyMode mode = ce::ApplyMode::ReplaceAll;
    int calls = 0;
  };

  const ce::EditorController editor;
  auto provider = std::make_shared<LineBgProvider>(
      std::map<std::size_t, ce::LineBackground>{
          {1, {Color::Argb32(0x40F5C542U), Color::Argb32(0x55F5C542U)}},
      },
      ce::ApplyMode::ReplaceAll);

  std::vector<ce::GutterClickEvent> gutter_clicks;
  std::vector<ce::GutterIconClickEvent> icon_clicks;
  std::vector<ce::FoldToggleEvent> fold_toggles;

  const UiTestApp app([&] {
    return ce::CodeEditor(editor, {
        .document = "fn debug_target() {\n  int x = 1;\n  int y = x + 2;\n  return y;\n}\n",
        .settings = {.fold_arrow_mode = ce::FoldArrowMode::ALWAYS, .max_gutter_icons = 1},
        .decoration_providers = {provider},
    })
        .On<ce::EditorEvents::GutterClicked>([&](const ce::GutterClickEvent& ev) { gutter_clicks.push_back(ev); })
        .On<ce::EditorEvents::GutterIconClicked>([&](const ce::GutterIconClickEvent& ev) { icon_clicks.push_back(ev); })
        .On<ce::EditorEvents::FoldToggled>([&](const ce::FoldToggleEvent& ev) { fold_toggles.push_back(ev); });
  });

  UiTest ui(app.app, {.viewport = {520, 300}});
  ui.UpdateWindowLifecycleState(WindowLifecycleState::Active);
  ui.PumpUntil([&] { return provider->calls >= 1; });

  const auto folds = std::make_shared<ce::PushDecorationProvider>(
      std::set<ce::DecorationType>{ce::DecorationType::FoldRegion});
  const auto icons = std::make_shared<ce::PushDecorationProvider>(
      std::set<ce::DecorationType>{ce::DecorationType::GutterIcon});
  const auto backgrounds = std::make_shared<ce::PushDecorationProvider>(
      std::set<ce::DecorationType>{ce::DecorationType::LineBackground});
  REQUIRE(editor.AddDecorationProvider(folds));
  REQUIRE(editor.AddDecorationProvider(icons));
  REQUIRE(editor.AddDecorationProvider(backgrounds));
  {
    ce::DecorationResult fold_result;
    fold_result.fold_regions.values = {{0, 4}};
    folds->Publish(std::move(fold_result));
  }
  REQUIRE(editor.SetCursorPosition({2, 4}));
  ui.Pump();

  const auto line1_rect = editor.GetPositionRect({1, 0});
  REQUIRE(line1_rect);
  const float line1_mid_y = line1_rect->y + line1_rect->height * 0.5F;

  // 1) Click empty gutter on line 1 (line-number area) -> fires GutterClicked(line=1, icon_id=nullopt) without moving caret.
  ui.TapAt({6.0F, line1_mid_y}, {.device_kind = PointerDeviceKind::Mouse});
  ui.Pump();
  REQUIRE(gutter_clicks.size() == 1);
  CHECK(gutter_clicks.back().line == 1);
  CHECK_FALSE(gutter_clicks.back().icon_id.has_value());
  CHECK(icon_clicks.empty());
  CHECK(editor.GetCursorPosition() == ce::TextPosition{2, 4});

  // 2) Add breakpoint icon on line 1, then tap the icon -> emits BOTH GutterIconClicked and GutterClicked(icon_id).
  {
    ce::DecorationResult icon_result;
    icon_result.gutter_icons.values[1] = {{"breakpoint"}};
    icons->Publish(std::move(icon_result));
  }
  ui.Pump();
  gutter_clicks.clear();
  icon_clicks.clear();
  for (float x = 8.0F; x < line1_rect->x; x += 4.0F) {
    ui.TapAt({x, line1_mid_y}, {.device_kind = PointerDeviceKind::Mouse});
    ui.Pump();
    if (!icon_clicks.empty()) break;
  }
  REQUIRE(icon_clicks.size() == 1);
  CHECK(icon_clicks.back().line == 1);
  CHECK(icon_clicks.back().icon_id == "breakpoint");
  REQUIRE_FALSE(gutter_clicks.empty());
  CHECK(gutter_clicks.back().line == 1);
  CHECK(gutter_clicks.back().icon_id == std::optional<std::string>("breakpoint"));
  CHECK(editor.GetCursorPosition() == ce::TextPosition{2, 4});

  // 3) Click fold arrow on line 0 -> emits FoldToggled without firing GutterClicked.
  const auto line0_rect = editor.GetPositionRect({0, 0});
  REQUIRE(line0_rect);
  const float line0_mid_y = line0_rect->y + line0_rect->height * 0.5F;
  gutter_clicks.clear();
  fold_toggles.clear();
  for (float x = line0_rect->x - 4.0F; x > 0.0F; x -= 4.0F) {
    ui.TapAt({x, line0_mid_y}, {.device_kind = PointerDeviceKind::Mouse});
    ui.Pump();
    if (!fold_toggles.empty()) break;
  }
  REQUIRE(fold_toggles.size() == 1);
  CHECK(fold_toggles.back().line == 0);
  CHECK(fold_toggles.back().is_gutter);
  CHECK(gutter_clicks.empty());
  REQUIRE(editor.UnfoldAt(0));
  ui.Pump();

  // 4) Click below the last line in the gutter -> must NOT fire GutterClicked.
  gutter_clicks.clear();
  ui.TapAt({6.0F, 280.0F}, {.device_kind = PointerDeviceKind::Mouse});
  ui.Pump();
  CHECK(gutter_clicks.empty());

  // 5) PushDecorationProvider line background snapshots and Clear() render cleanly alongside provider.
  {
    ce::DecorationResult bg_single;
    bg_single.line_backgrounds.values[2] = {Color::Argb32(0x45FFD54FU), Color::Argb32(0x60FFD54FU)};
    backgrounds->Publish(std::move(bg_single));
  }
  {
    ce::DecorationResult bg_batch;
    bg_batch.line_backgrounds.values[0] = {Color::Argb32(0x2238BDF8U), Color::Transparent()};
    bg_batch.line_backgrounds.values[3] = {Color::Argb32(0x22F87171U), Color::Argb32(0x33F87171U)};
    backgrounds->Publish(std::move(bg_batch));
  }
  ui.Pump();
  backgrounds->Clear();
  ui.Pump();
}
