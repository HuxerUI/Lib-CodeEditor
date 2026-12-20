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

bool HasText(UiTest& ui, std::string_view part) {
  for (const auto& node : ui.Find(UiSelector::Type<Text>()).All()) {
    if (node.text && node.text->find(part) != std::string::npos) return true;
  }
  return false;
}

void Input(UiTest& ui, TextInputCommand command) {
  const auto active = ui.ActiveTextInput();
  if (!active || ui.SendTextInput({active->session_id, {command}}).result_code != TextInputResultCode::Ok) {
    throw std::runtime_error("Editor rejected text input");
  }
  ui.Pump();
}

void Click(UiTest& ui, const std::string& text) {
  Wait(ui, text);
  ui.Pump(250ms);
  ui.Find(UiSelector::Text(text)).Tap();
  ui.Pump(250ms);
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
  ui.Pump(300ms);
  if (HasText(ui, "Point")) throw std::runtime_error("Hover was not dismissed");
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

  ui.FindSemantics(UiSemanticSelector::Label("Light theme")).PerformSemanticAction({SemanticActionKind::Activate, {}});
  ui.PressKey(Key::B, {.control = true});
  ui.Pump(300ms);
  ui.SetWindowMetrics({.viewport = {540, 600}});
  ui.Pump(300ms);
  Click(ui, "clangd ready");
  Click(ui, "Configure clangd path...");
  Click(ui, "Reset");
  field.Tap();
  field.EnterText("relative/clangd");
  Click(ui, "Apply");
  Wait(ui, "Choose an absolute path or leave the field empty.");
  Click(ui, "Cancel");
  Wait(ui, "clangd ready");
  if (settings.ReadString().Value() != CODEEDITOR_CLANGD) throw std::runtime_error("Cancelled path was saved");
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
