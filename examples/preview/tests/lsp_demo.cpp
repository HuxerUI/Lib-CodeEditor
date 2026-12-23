#include <huxerui/huxerui.h>
#include <huxerui/testing/ui_test.h>

#include <chrono>
#include <iostream>
#include <thread>

using namespace huxerui;
using namespace huxerui::testing;
using namespace std::chrono_literals;

const Application& CodeEditorPreview();

namespace {

class PackageResources final : public PlatformResources {
 public:
  ResourceConfiguration Configuration() const override { return {}; }
  std::optional<InputStream> OpenRead(std::string_view path) override {
    auto stream = File(std::string(CODEEDITOR_PREVIEW_RESOURCES) + "/" + std::string(path)).OpenRead();
    if (!stream.Succeeded()) return std::nullopt;
    return std::move(stream).Value();
  }
};

void WaitUntil(UiTest& ui, const std::function<bool()>& ready, std::string message) {
  const auto deadline = std::chrono::steady_clock::now() + 8s;
  while (!ready()) {
    if (std::chrono::steady_clock::now() >= deadline) throw std::runtime_error(message);
    ui.Pump(16ms);
    std::this_thread::sleep_for(2ms);
  }
}

void Wait(UiTest& ui, const std::string& text) {
  WaitUntil(ui, [&] { return ui.Find(UiSelector::Text(text)).Exists(); }, "Expected " + text);
}

bool HasDialogSurface(UiTest& ui, Color expected) {
  const auto bounds = ui.FindSemantics(UiSemanticSelector::Role(SemanticRole::Dialog)).One().bounds;
  const auto scene = ui.CaptureSnapshot().ToString();
  // The dialog surface is painted before its title. Match its full bounds to exclude the scrim and controls.
  const auto title = scene.find("text=\"Configure clangd\"");
  if (title == std::string::npos) return false;
  const auto rect = scene.rfind("rect {", title);
  if (rect == std::string::npos) return false;
  // Only inspect the fill. The border may be opaque even when the background is translucent.
  const auto end = scene.find("corner_radii {", rect);
  if (end > title) return false;
  const auto surface = std::string_view(scene).substr(rect, end - rect);
  const auto has = [&](const char* field, float value) {
    return surface.find(field + std::to_string(value)) != std::string_view::npos;
  };
  return has("width=", bounds.width) && has("height=", bounds.height) &&
         has("red=", expected.red) && has("green=", expected.green) && has("blue=", expected.blue) &&
         has("alpha=", 1.0F);
}

bool HasText(UiTest& ui, std::string_view part) {
  for (const auto& node : ui.Find(UiSelector::Type<Text>()).All()) {
    if (node.text && node.text->find(part) != std::string::npos) return true;
  }
  return false;
}

void Input(UiTest& ui, TextInputCommand command) {
  const auto active = ui.ActiveTextInput();
  if (!active || ui.SendTextInput({active->session_id, {command}}).result_code != TextInputResultCode::Ok) {
    throw std::runtime_error(std::string(active ? "Rejected " : "No focus for ") +
                             (command.selection_after ? "selection at " + std::to_string(command.selection_after->active)
                                                      : "input " + command.text));
  }
  ui.Pump();
}

void Click(UiTest& ui, const std::string& text) {
  Wait(ui, text);
  ui.Pump(250ms);
  ui.Find(UiSelector::Text(text)).Tap();
  ui.Pump(250ms);
}

void ReplaceDocument(UiTest& ui, std::string text, TextOffset caret) {
  ui.Pump(300ms);
  if (!ui.ActiveTextInput()) ui.Find(UiSelector::Key("preview-editor-0")).Tap();
  ui.Pump();
  ui.PressKey(Key::A, {.control = true});
  Input(ui, {.kind = TextInputCommandKind::CommitText, .text = std::move(text)});
  Input(ui, {.selection_after = TextSelection{caret, caret}});
}

void CheckSignatureHelp(UiTest& ui) {
  const std::string code = "void add(int a);\nvoid add(int a, int b);\nvoid f() { add(1); }";
  const auto argument = static_cast<TextOffset>(code.find("1)"));
  ReplaceDocument(ui, code, argument);
  ui.PressKey(Key::Space, {.shift = true, .control = true});
  Wait(ui, "1 / 2   Alt+Up/Down");
  ui.PressKey(Key::ArrowDown, {.alt = true});
  Wait(ui, "2 / 2   Alt+Up/Down");
  ui.PressKey(Key::Escape);
  WaitUntil(ui, [&] { return !HasText(ui, "Alt+Up/Down"); }, "Signature not dismissed");

  Input(ui, {.selection_after = TextSelection{argument + 1, argument + 1}});
  Input(ui, {.kind = TextInputCommandKind::CommitText, .text = ","});
  WaitUntil(ui, [&] { return HasText(ui, "add(int a, int b)"); }, "Missing parameter hint after comma");
  Input(ui, {.selection_after = TextSelection{0, 0}});
  WaitUntil(ui, [&] { return !HasText(ui, "add(int a, int b)"); }, "Signature remained after leaving call");

  const std::string prefix = "int area(int width, int height);\nint x = area";
  ReplaceDocument(ui, prefix, static_cast<TextOffset>(prefix.size()));
  Input(ui, {.kind = TextInputCommandKind::CommitText, .text = "("});
  WaitUntil(ui, [&] { return HasText(ui, "area(int width, int height)"); }, "Missing signature after opening call");
  ui.PressKey(Key::Escape);
}

void CheckQuickFix(UiTest& ui) {
  const std::string code = "int number = 42";
  ReplaceDocument(ui, code, 0);
  WaitUntil(ui, [&] {
    ui.PressKey(Key::F8);
    return HasText(ui, "Expected ';'");
  }, "Missing semicolon diagnostic");
  ui.PressKey(Key::Period, {.control = true});
  WaitUntil(ui, [&] { return HasText(ui, "insert ';'"); }, "Missing quick fix menu");
  Click(ui, HasText(ui, "(preferred)") ? "insert ';' (preferred)" : "insert ';'");
  Wait(ui, "Quick fix applied");
  ui.Pump(250ms);
  if (!ui.FindSemantics(UiSemanticSelector::Value(code + ";")).Exists()) {
    throw std::runtime_error("Quick fix did not insert the missing semicolon");
  }
  ui.PressKey(Key::Period, {.control = true});
  Wait(ui, "No quick fixes available");
  ui.PressKey(Key::Z, {.control = true});
  ui.Pump();
  if (!ui.FindSemantics(UiSemanticSelector::Value(code)).Exists()) {
    throw std::runtime_error("Quick fix was not undone in one step");
  }
}

void CheckRename(UiTest& ui) {
  const std::string code = "int count = 1;\nint twice = count + count;\n// count";
  ReplaceDocument(ui, code, 5);
  ui.PressKey(Key::F2);
  Wait(ui, "Rename symbol");
  ui.Pump(300ms);
  const auto field = ui.Find(UiSelector::Key("rename-input"));
  if (!ui.FindSemantics(UiSemanticSelector::Value("count")).Exists()) {
    throw std::runtime_error("Rename did not suggest the symbol under the caret");
  }
  field.ReplaceText("aborted");
  Click(ui, "Cancel");
  WaitUntil(ui, [&] { return !field.Exists() && ui.ActiveTextInput().has_value(); }, "Editor did not regain focus");
  if (!ui.FindSemantics(UiSemanticSelector::Value(code)).Exists()) throw std::runtime_error("Rename ignored Cancel");

  ui.PressKey(Key::F2);
  Wait(ui, "Rename symbol");
  ui.Pump(300ms);
  field.EnterText("amount");
  ui.PressKey(Key::Enter);
  Wait(ui, "Symbol renamed");
  WaitUntil(ui, [&] { return !field.Exists() && ui.ActiveTextInput().has_value(); }, "Rename remained open");
  if (!ui.FindSemantics(UiSemanticSelector::Value("int amount = 1;\nint twice = amount + amount;\n// count")).Exists()) {
    throw std::runtime_error("Rename must change the declaration and references but preserve comments");
  }
  ui.PressKey(Key::Z, {.control = true});
  ui.Pump();
  if (!ui.FindSemantics(UiSemanticSelector::Value(code)).Exists()) throw std::runtime_error("Rename undo was partial");
}

void WaitForSelection(UiTest& ui, TextOffset start, TextOffset length) {
  WaitUntil(ui, [&] {
    const auto input = ui.ActiveTextInput();
    return input && input->selection.anchor == start && input->selection.active == start + length &&
           !ui.Find(UiSelector::Key("location-filter")).Exists();
  }, "Expected selection at " + std::to_string(start) + " with length " + std::to_string(length));
}

void CheckReferences(UiTest& ui) {
  const std::string code = "int source = 42;\nint first = source;\nint second = source;";
  ReplaceDocument(ui, code, 5);
  ui.PressKey(Key::F12, {.shift = true});
  Wait(ui, "Find references");
  ui.Pump(300ms);
  const auto filter = ui.Find(UiSelector::Key("location-filter"));
  Wait(ui, "int first = source;");
  Wait(ui, "int second = source;");
  if (HasText(ui, "int source = 42;")) throw std::runtime_error("Declaration listed as a reference");
  filter.ReplaceText("missing");
  Wait(ui, "No matches");
  filter.ReplaceText("SOURCE");
  Wait(ui, "int first = source;");
  ui.PressKey(Key::ArrowDown);
  ui.Pump();
  ui.PressKey(Key::Enter);
  WaitForSelection(ui, static_cast<TextOffset>(code.rfind("source")), 6);

  ui.PressKey(Key::F12, {.shift = true});
  Wait(ui, "Find references");
  Click(ui, "int first = source;");
  WaitForSelection(ui, static_cast<TextOffset>(code.find("source;")), 6);
}

void CheckDocumentSymbols(UiTest& ui) {
  const std::string code = "struct Pair {\n  int left;\n  int right;\n"
                           "  int sum() const { return left + right; }\n};\nint main() { Pair p; return p.sum(); }";
  ReplaceDocument(ui, code, 0);
  ui.PressKey(Key::O, {.shift = true, .control = true});
  Wait(ui, "Document symbols");
  ui.Pump(300ms);
  if (!HasText(ui, "Pair::left") || !HasText(ui, "Pair::sum") || !HasText(ui, "main")) {
    throw std::runtime_error("Missing nested or top-level symbols");
  }
  ui.PressKey(Key::Escape);
  WaitForSelection(ui, 0, 0);

  Click(ui, "clangd ready");
  Click(ui, "Document symbols (Ctrl+Shift+O)");
  Wait(ui, "Document symbols");
  ui.Pump(300ms);
  ui.Find(UiSelector::Key("location-filter")).ReplaceText("pair::s");
  WaitUntil(ui, [&] { return HasText(ui, "Pair::sum") && !HasText(ui, "Pair::left"); }, "Symbol filter failed");
  ui.PressKey(Key::Enter);
  WaitForSelection(ui, static_cast<TextOffset>(code.find("sum()")), 3);
}

void CheckTypeDefinition(UiTest& ui) {
  const std::string code = "struct Point { int x; };\nauto target = Point{42};\nint size = 0;";
  ReplaceDocument(ui, code, static_cast<TextOffset>(code.find("target") + 1));
  Click(ui, "clangd ready");
  Click(ui, "Go to type definition");
  Wait(ui, "Type definition in language_server.cpp");
  WaitForSelection(ui, static_cast<TextOffset>(code.find("Point")), 5);

  const auto number = static_cast<TextOffset>(code.find("size") + 1);
  Input(ui, {.selection_after = TextSelection{number, number}});
  Click(ui, "clangd ready");
  Click(ui, "Go to type definition");
  Wait(ui, "No type definition found");
  WaitForSelection(ui, number, 0);
  if (!ui.FindSemantics(UiSemanticSelector::Value(code)).Exists()) throw std::runtime_error("Type navigation edited text");
}

void CheckLanguageTools(UiTest& ui) {
  CheckSignatureHelp(ui);
  CheckQuickFix(ui);
  CheckRename(ui);
  CheckReferences(ui);
  CheckDocumentSymbols(ui);
  CheckTypeDefinition(ui);
}

}  // namespace

int main() try {
  const File directory(CODEEDITOR_PREVIEW_TEST_DIR);
  const auto settings = directory.Child("clangd-path.txt");
  if (!directory.CreateDirectories() || !settings.WriteString(directory.Child("missing-clangd").Path())) {
    throw std::runtime_error("Unable to initialize test settings");
  }

  UiTest ui(CodeEditorPreview(), {.viewport = {1180, 760}, .resource_provider = std::make_shared<PackageResources>()});
  Click(ui, "language_server.cpp");
  Click(ui, "clangd unavailable");
  Click(ui, "Configure clangd path...");
  WaitUntil(ui, [&] { return HasDialogSurface(ui, Color::Rgb(24, 27, 33)); }, "Incorrect dark dialog background");
  Click(ui, "Reset");
  auto field = ui.Find(UiSelector::Key("clangd-path"));
  field.Tap();
  field.EnterText(CODEEDITOR_CLANGD);
  Click(ui, "Apply");
  Wait(ui, "clangd ready");
  if (settings.ReadString().Value() != CODEEDITOR_CLANGD) throw std::runtime_error("Path was not saved");

  Click(ui, "clangd ready");
  Click(ui, "Stop language server");
  Click(ui, "clangd stopped");
  Click(ui, "Restart language server");
  Wait(ui, "clangd ready");
  Click(ui, "showcase.cpp");
  Click(ui, "language_server.cpp");
  Click(ui, "showcase.cpp");
  ui.Pump(350ms);
  if (ui.Find(UiSelector::Text("clangd ready")).Exists()) throw std::runtime_error("Stale server");
  Click(ui, "language_server.cpp");
  Wait(ui, "clangd ready");
  const auto editor = ui.Find(UiSelector::Key("preview-editor-0"));
  const auto bounds = editor.One().bounds;
  // The type name in "struct Point" on the fourth line of the sample.
  const Point point{bounds.x + 148, bounds.y + 70};
  ui.SendPointer({.type = PointerEventType::Move, .position = point, .device_kind = PointerDeviceKind::Mouse});
  ui.Pump(400ms);
  WaitUntil(ui, [&] { return HasText(ui, "Point"); }, "Missing type hover");
  // A popup taking the hover away from its editor used to dismiss and reopen every few frames.
  const auto expect_stable = [&] {
    for (int frame = 0; frame < 35; ++frame) {
      ui.Pump(16ms);
      if (!HasText(ui, "Point")) throw std::runtime_error("Hover flickered");
      std::this_thread::sleep_for(2ms);
    }
  };
  expect_stable();
  for (float offset : {0.25F, 9.0F}) {
    ui.SendPointer({.type = PointerEventType::Move, .position = {point.x + offset, point.y},
                    .device_kind = PointerDeviceKind::Mouse});
    expect_stable();
  }
  ui.SendPointer({.type = PointerEventType::Move, .position = {bounds.x + 400, point.y},
                  .device_kind = PointerDeviceKind::Mouse});
  WaitUntil(ui, [&] { return !HasText(ui, "Point"); }, "Hover lingered beyond the end of the line");
  ui.SendPointer({.type = PointerEventType::Move, .position = point, .device_kind = PointerDeviceKind::Mouse});
  WaitUntil(ui, [&] { return HasText(ui, "Point"); }, "Hover did not reopen");
  ui.SendPointer({.type = PointerEventType::Move, .position = {5, 5}, .device_kind = PointerDeviceKind::Mouse});
  WaitUntil(ui, [&] { return !HasText(ui, "Point"); }, "Hover was not dismissed");
  editor.Tap();
  WaitUntil(ui, [&] {
    ui.PressKey(Key::F8);
    return HasText(ui, "squaredLenght");
  }, "Missing clangd diagnostic");
  const auto input = ui.ActiveTextInput();
  if (!input || input->selection.anchor == input->selection.active) throw std::runtime_error("No diagnostic selection");
  Input(ui, {.kind = TextInputCommandKind::CommitText, .text = "squ"});
  ui.PressKey(Key::Space, {.control = true});
  WaitUntil(ui, [&] { return HasText(ui, "squaredLength"); }, "Missing member completion");
  ui.PressKey(Key::Enter);
  WaitUntil(ui, [&] {
    const auto after = ui.ActiveTextInput();
    return after && after->selection.active >= input->selection.anchor + std::string_view("squaredLength").size();
  }, "Completion not applied");
  WaitUntil(ui, [&] { return !HasText(ui, "squaredLength"); }, "Completion popup not dismissed");
  const auto member = input->selection.anchor + 2;
  Input(ui, {.selection_after = TextSelection{member, member}});
  ui.PressKey(Key::F12);
  Wait(ui, "Definition in language_server.cpp");
  const auto definition = ui.ActiveTextInput();
  if (!definition || definition->selection.anchor >= member ||
      definition->selection.active - definition->selection.anchor != 13) {
    throw std::runtime_error("Definition did not select squaredLength");
  }

  ui.PressKey(Key::A, {.control = true});
  Input(ui, {.kind = TextInputCommandKind::CommitText, .text = "int     a=1;\nint     b=2;"});
  Input(ui, {.selection_after = TextSelection{0, 12}});
  Click(ui, "clangd ready");
  Click(ui, "Format selection");
  Wait(ui, "Selection formatted");
  const auto partial = ui.CaptureSnapshot().ToString();
  if (partial.find("int a = 1;") == std::string::npos || partial.find("int     b=2;") == std::string::npos) {
    throw std::runtime_error("Selection formatting changed the wrong range");
  }
  Click(ui, "clangd ready");
  Click(ui, "Format document");
  Wait(ui, "Document formatted");
  if (ui.CaptureSnapshot().ToString().find("int b = 2;") == std::string::npos) {
    throw std::runtime_error("Document not formatted");
  }
  editor.Tap();
  ui.PressKey(Key::Z, {.control = true});
  if (ui.CaptureSnapshot().ToString().find("int     b=2;") == std::string::npos) {
    throw std::runtime_error("Document formatting was not undone in one step");
  }

  CheckLanguageTools(ui);

  ui.FindSemantics(UiSemanticSelector::Label("Light theme")).PerformSemanticAction({SemanticActionKind::Activate, {}});
  ui.PressKey(Key::B, {.control = true});
  ui.Pump(300ms);
  ui.SetWindowMetrics({.viewport = {540, 600}});
  ui.Pump(300ms);
  Click(ui, "clangd ready");
  Click(ui, "Configure clangd path...");
  WaitUntil(ui, [&] { return HasDialogSurface(ui, Color::Rgb(245, 247, 250)); }, "Incorrect light dialog background");
  Click(ui, "Reset");
  field.Tap();
  field.EnterText("relative/clangd");
  Click(ui, "Apply");
  Wait(ui, "Choose an absolute path or leave the field empty.");
  Click(ui, "Cancel");
  Wait(ui, "clangd ready");
  if (settings.ReadString().Value() != CODEEDITOR_CLANGD) throw std::runtime_error("Cancelled path was saved");
  CheckLanguageTools(ui);
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
