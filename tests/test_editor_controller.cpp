#include <catch2/catch_amalgamated.hpp>

#include <huxerui/codeeditor.h>
#include <huxerui/huxerui.h>
#include <huxerui/modifier.h>
#include <huxerui/testing/ui_test.h>

#include "core/utility.h"

#include <algorithm>
#include <chrono>
#include <exception>
#include <filesystem>
#include <fstream>
#include <limits>
#include <span>
#include <stdexcept>
#include <thread>

namespace {

using namespace huxerui;
using namespace huxerui::testing;
using namespace std::chrono_literals;
namespace ce = huxerui::codeeditor;

thread_local std::function<View()> root;

class TestApplication {
 public:
  explicit TestApplication(std::function<View()> view) { root = std::move(view); }
  ~TestApplication() { root = {}; }

  const Application app{[] { return root(); }, {.show_debug_overlay = false}};
};

struct TemporaryDocumentFile {
  std::filesystem::path directory = std::filesystem::temp_directory_path() /
      ("codeeditor_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  std::filesystem::path path;
  File file;

  explicit TemporaryDocumentFile(const std::filesystem::path& name = "source.txt")
      : path(directory / name), file(path.u8string()) {
    REQUIRE(std::filesystem::create_directory(directory));
  }

  ~TemporaryDocumentFile() {
    std::error_code error;
    std::filesystem::remove(path, error);
    std::filesystem::remove(directory, error);
  }
};

ce::Document OpenDocument(const File& file, ce::FileLoadMode mode = ce::FileLoadMode::Auto) {
  auto opened = ce::Document::Open(file, mode);
  if (!opened.Succeeded()) FAIL(opened.Error().message);
  return std::move(opened).Value();
}

IoResult<ce::Document> AwaitOpen(Task<IoResult<ce::Document>> task) {
  std::optional<IoResult<ce::Document>> result;
  std::exception_ptr failure;
  Application app{[]() -> View { return Text("Opening"); }, {.application_hooks = {[&](ApplicationContext&) {
    UseApplicationTaskScope().Launch([&]() -> Task<void> {
      try {
        result.emplace(co_await std::move(task));
      } catch (...) {
        failure = std::current_exception();
      }
    });
  }}}};
  UiTest ui(app);
  const auto deadline = std::chrono::steady_clock::now() + 5s;
  while (!result && !failure && std::chrono::steady_clock::now() < deadline) {
    ui.Pump();
    std::this_thread::sleep_for(1ms);
  }
  if (failure) std::rethrow_exception(failure);
  REQUIRE(result.has_value());
  return std::move(*result);
}

class LinkProvider final : public ce::DecorationProvider {
 public:
  std::set<ce::DecorationType> GetCapabilities() const override { return {ce::DecorationType::Link}; }

  Task<void> ProvideDecorations(ce::DecorationContext context, ce::DecorationReceiver receiver) override {
    latest = std::move(receiver);
    last_context = std::move(context);
    co_return;
  }

  std::optional<ce::DecorationReceiver> latest;
  ce::DecorationContext last_context;
};

ce::DecorationResult LinkUpdate(std::string target) {
  ce::DecorationResult result;
  result.links.mode = ce::ApplyMode::ReplaceAll;
  result.links.values[0].push_back({0, 2, std::move(target)});
  return result;
}

class PendingCompletionSource final : public ce::CompletionProvider {
 public:
  struct Request {
    ce::CompletionContext context;
    CallbackCompletion<ce::CompletionResult> reply;
  };

  bool IsTriggerCharacter(std::string_view value) const override { return value == "."; }

  Task<ce::CompletionResult> ProvideCompletions(ce::CompletionContext context) override {
    return AwaitCallback<ce::CompletionResult>([this, context = std::move(context)](auto reply) mutable {
      requests.push_back({std::move(context), std::move(reply)});
      return std::function<void()>{};
    });
  }

  std::vector<Request> requests;
};

class CompletionSource final : public ce::CompletionProvider {
 public:
  CompletionSource(ce::CompletionItem item, std::chrono::milliseconds delay) : item_(std::move(item)), delay_(delay) {}

  bool IsTriggerCharacter(std::string_view value) const override { return value == "."; }

  Task<ce::CompletionResult> ProvideCompletions(ce::CompletionContext context) override {
    co_await Delay(delay_);
    last_context = std::move(context);
    co_return ce::CompletionResult{{item_}};
  }

  std::optional<ce::CompletionContext> last_context;

 private:
  ce::CompletionItem item_;
  std::chrono::milliseconds delay_;
};

class NewLineSource final : public ce::NewLineActionProvider {
 public:
  explicit NewLineSource(std::optional<ce::NewLineAction> result) : result_(std::move(result)) {}
  std::optional<ce::NewLineAction> ProvideNewLineAction(const ce::NewLineContext& context) override {
    last_context = context;
    return result_;
  }

  std::optional<ce::NewLineContext> last_context;

 private:
  std::optional<ce::NewLineAction> result_;
};

}  // namespace

TEST_CASE("Unbound CodeEditor controllers reject work and expose empty queries") {
  const ce::EditorController editor;
  REQUIRE_FALSE(editor.GetDocument());
  REQUIRE_FALSE(editor.GetSettings());
  REQUIRE_FALSE(editor.GetTheme());
  REQUIRE_FALSE(editor.GetSelection());
  REQUIRE_FALSE(editor.GetCursorPosition());
  REQUIRE_FALSE(editor.LoadDocument(ce::Document("hello")));
  REQUIRE_FALSE(editor.InsertText("hello"));
  REQUIRE_FALSE(editor.SetCursorPosition({0, 0}));
  REQUIRE_FALSE(editor.Search({}));
  REQUIRE_FALSE(editor.RequestDecorationRefresh());
  REQUIRE_FALSE(editor.SelectAll());
  REQUIRE(editor.GetVisibleLineRange().isEmpty());
  REQUIRE(editor.GetTotalLineCount() == 0);
  REQUIRE(editor.GetLinkTargetAt({0, 0}).empty());
  REQUIRE(editor == ce::EditorController(editor));
  REQUIRE_FALSE(editor == ce::EditorController());
}

TEST_CASE("UseCodeEditor retains a controller across updates and DocumentLoaded enables commands") {
  std::optional<ce::EditorController> composed_controller;
  const ce::Document initial("first\nsecond");
  const ce::Document next("next\npage");
  std::vector<std::string> loaded;
  bool initialized = false;
  const TestApplication app([&] {
    const auto editor = ce::UseCodeEditor();
    composed_controller = editor;
    const auto document = UseState(initial);
    const auto visible = UseState(true);
    const auto dark = UseState(false);
    return Column{
        Button("Recompose").OnClick([dark] { dark = true; }),
        Button("Load next").OnClick([document, next] { document = next; }),
        Button("Unmount").OnClick([visible] { visible = false; }),
        visible.Get() ? ce::CodeEditor(editor, {
            .document = document.Get(),
            .theme = dark.Get() ? ce::EditorTheme::Dark() : ce::EditorTheme::Light(),
        }).On<ce::EditorEvents::DocumentLoaded>([&, editor] {
          if (const auto active = editor.GetDocument()) {
            if (loaded.empty()) initialized = editor.SetMetadata(std::string("metadata"));
            loaded.push_back(active->GetText());
          }
        }).With(Grow{}) : View{},
    }.With(CrossAlign(CrossAxisAlignment::Stretch));
  });
  UiTest ui(app.app, {.viewport = {400, 300}});
  ui.Pump();

  REQUIRE(composed_controller);
  const auto editor = *composed_controller;
  REQUIRE(initialized);
  REQUIRE(loaded == std::vector<std::string>{"first\nsecond"});
  REQUIRE(editor.GetDocument() == initial);
  const auto settings = *editor.GetSettings();
  auto config = *settings.Get();
  config.tab_size = 8;
  REQUIRE(settings.Apply(config));
  REQUIRE(editor.InsertText("x"));
  REQUIRE(editor.CanUndo());

  ui.Find(UiSelector::Text("Recompose")).Tap();
  ui.Pump();
  REQUIRE(composed_controller == editor);
  REQUIRE(loaded.size() == 1);
  REQUIRE(editor.GetTheme() == ce::EditorTheme::Dark());
  REQUIRE(editor.GetDocument()->GetText() == "xfirst\nsecond");
  REQUIRE(editor.GetSettings()->Get()->tab_size == 8);

  ui.Find(UiSelector::Text("Load next")).Tap();
  ui.Pump();
  REQUIRE(loaded == std::vector<std::string>{"first\nsecond", "next\npage"});
  REQUIRE(editor.GetDocument() == next);
  REQUIRE(editor.GetSettings()->Get()->tab_size == 8);
  REQUIRE(std::any_cast<std::string>(editor.GetMetadata()) == "metadata");
  REQUIRE_FALSE(editor.CanUndo());

  ui.Find(UiSelector::Text("Unmount")).Tap();
  ui.Pump();
  REQUIRE_FALSE(editor.GetDocument());
  REQUIRE_FALSE(editor.GetSettings());
  REQUIRE_FALSE(settings.Get());
  REQUIRE_FALSE(settings.Apply(config));
  REQUIRE_FALSE(editor.LoadDocument(initial));
}

TEST_CASE("CodeEditor replaces text-backed documents only when the declared text changes") {
  const ce::EditorController editor;
  std::size_t loads = 0;
  const TestApplication app([&] {
    const auto source = UseState(std::string("seed"));
    const auto wrap = UseState(false);
    const std::string& text = source;
    return Column{
        Button("Toggle wrapping").OnClick([wrap] { wrap = !wrap; }),
        Button("Replace text source").OnClick([source] { source = "replacement"; }),
        ce::CodeEditor(editor, {
            .document = text,
            .settings = {.wrap_mode = wrap ? ce::WrapMode::WORD_BREAK : ce::WrapMode::NONE},
        }).On<ce::EditorEvents::DocumentLoaded>([&loads] { ++loads; }).With(Grow{}),
    }.With(CrossAlign(CrossAxisAlignment::Stretch));
  });
  UiTest ui(app.app, {.viewport = {400, 300}});
  ui.Pump();

  const auto initial = editor.GetDocument();
  REQUIRE(initial);
  REQUIRE(initial->GetText() == "seed");
  REQUIRE(editor.GetTheme() == ce::EditorTheme::Dark());
  REQUIRE(loads == 1);
  REQUIRE(editor.SetCursorPosition({0, 4}));
  REQUIRE(editor.InsertText("!"));
  const auto caret = editor.GetCursorPosition();
  REQUIRE(caret == ce::TextPosition{0, 5});

  ui.Find(UiSelector::Text("Toggle wrapping")).Tap();
  ui.Pump();
  REQUIRE(editor.GetSettings()->Get()->wrap_mode == ce::WrapMode::WORD_BREAK);
  REQUIRE(editor.GetDocument() == initial);
  REQUIRE(editor.GetDocument()->GetText() == "seed!");
  REQUIRE(editor.GetCursorPosition() == caret);
  REQUIRE(editor.CanUndo());
  REQUIRE(loads == 1);

  const ce::Document opened("opened by a command");
  REQUIRE(editor.LoadDocument(opened));
  ui.Find(UiSelector::Text("Toggle wrapping")).Tap();
  ui.Pump();
  REQUIRE(editor.GetSettings()->Get()->wrap_mode == ce::WrapMode::NONE);
  REQUIRE(editor.GetDocument() == opened);
  REQUIRE(loads == 2);

  ui.Find(UiSelector::Text("Replace text source")).Tap();
  ui.Pump();
  REQUIRE(editor.GetDocument() != opened);
  REQUIRE(editor.GetDocument()->GetText() == "replacement");
  REQUIRE_FALSE(editor.CanUndo());
  REQUIRE(loads == 3);
}

TEST_CASE("No-op batches preserve redo without publishing text changes", "[ui][edit][undo]") {
  const ce::EditorController editor;
  unsigned events = 0;
  const TestApplication app([&] {
    return ce::CodeEditor(editor, {.document = "one\r\ntwo"})
        .On<ce::EditorEvents::TextChanged>([&](const auto&) { ++events; });
  });
  UiTest ui(app.app);
  ui.Pump();
  REQUIRE(editor.InsertText("prefix "));
  REQUIRE(editor.Undo());
  ui.Pump();
  REQUIRE(events == 2);
  REQUIRE(editor.CanRedo());
  REQUIRE_FALSE(editor.CanUndo());

  SECTION("Empty insertions") {
    editor.ApplyTextEdits({{{{0, 1}, {0, 1}}, ""}, {{{1, 2}, {1, 2}}, ""}});
  }
  SECTION("Identical replacements") {
    editor.ApplyTextEdits({{{{1, 0}, {1, 3}}, "two"}, {{{0, 0}, {0, 3}}, "one"}});
  }
  ui.Pump();
  CHECK(events == 2);
  CHECK(editor.GetDocument()->GetText() == "one\r\ntwo");
  CHECK_FALSE(editor.CanUndo());
  REQUIRE(editor.CanRedo());
  REQUIRE(editor.Redo());
  CHECK(editor.GetDocument()->GetText() == "prefix one\r\ntwo");
}

TEST_CASE("Conflicting batch edits preserve selection, redo history and event count", "[ui][edit][undo]") {
  const ce::EditorController editor;
  unsigned events = 0;
  const TestApplication app([&] {
    return ce::CodeEditor(editor, {.document = "one two three"})
        .On<ce::EditorEvents::TextChanged>([&](const auto&) { ++events; });
  });
  UiTest ui(app.app);
  ui.Pump();
  REQUIRE(editor.InsertText("prefix "));
  REQUIRE(editor.Undo());
  REQUIRE(editor.CanRedo());
  const ce::TextRange selection{{0, 4}, {0, 7}};
  REQUIRE(editor.SetSelection(selection));
  ui.Pump();
  REQUIRE(events == 2);
  SECTION("Overlapping replacements") {
    REQUIRE_FALSE(editor.ApplyTextEdits({
        {{{0, 8}, {0, 13}}, "valid"},
        {{{0, 0}, {0, 5}}, "first"},
        {{{0, 3}, {0, 7}}, "second"},
    }));
  }
  SECTION("Two insertions at the same position") {
    REQUIRE_FALSE(editor.ApplyTextEdits({
        {{{0, 8}, {0, 13}}, "valid"},
        {{{0, 4}, {0, 4}}, "first"},
        {{{0, 4}, {0, 4}}, "second"},
    }));
  }
  ui.Pump();
  CHECK(events == 2);
  CHECK(editor.GetDocument()->GetText() == "one two three");
  CHECK(editor.GetSelection() == selection);
  CHECK(editor.GetCursorPosition() == selection.end);
  CHECK_FALSE(editor.CanUndo());
  REQUIRE(editor.CanRedo());
  REQUIRE(editor.Redo());
  REQUIRE(editor.GetDocument()->GetText() == "prefix one two three");
}

TEST_CASE("A Unicode edit batch publishes one ordered TextChanged event in UTF-16 coordinates", "[ui][edit][unicode]") {
  const ce::EditorController editor;
  const std::string smile = "\xF0\x9F\x99\x82";
  const std::string cjk = "\xE4\xB8\xAD";
  const std::string original = "A" + smile + cjk + "B\r\nend";
  std::vector<ce::TextChangedEvent> events;
  const TestApplication app([&] {
    return ce::CodeEditor(editor, {.document = original})
        .On<ce::EditorEvents::TextChanged>([&](const auto& event) { events.push_back(event); });
  });
  UiTest ui(app.app);
  ui.Pump();
  REQUIRE(editor.ApplyTextEdits({
      {{{0, 3}, {0, 4}}, cjk + smile},
      {{{0, 0}, {0, 0}}, ">"},
      {{{1, 0}, {1, 3}}, "next\nline"},
  }));
  ui.Pump();
  REQUIRE(editor.GetDocument()->GetText() == ">A" + smile + cjk + smile + "B\r\nnext\nline");
  REQUIRE(editor.GetCursorPosition() == ce::TextPosition{0, 7});
  REQUIRE(events.size() == 1);
  CHECK(events[0].source == ce::EditorActionSource::PROGRAMMATIC);
  CHECK(events[0].kind == ce::TextChangeKind::MIXED);
  REQUIRE(events[0].changes == std::vector<ce::TextChange>{
      {{{1, 0}, {1, 3}}, "end", "next\nline"},
      {{{0, 3}, {0, 4}}, cjk, cjk + smile},
      {{{0, 0}, {0, 0}}, "", ">"},
  });
}

namespace {

std::string ReplayChanges(std::string text, const std::vector<ce::TextChange>& changes) {
  for (const auto& change : changes) {
    const ce::Document current(text);
    const auto offset = [&](ce::TextPosition position) {
      REQUIRE(position.line < current.GetLineCount());
      REQUIRE(position.column <= current.GetLineColumns(position.line));
      size_t start = 0;
      for (size_t line = 0; line < position.line; ++line) {
        const auto eol = text.find_first_of("\r\n", start);
        REQUIRE(eol != std::string::npos);
        start = eol + (text.compare(eol, 2, "\r\n") == 0 ? 2 : 1);
      }
      return start + current.GetLineSlice(position.line, 0, position.column).size();
    };
    const auto start = offset(change.range.start);
    const auto end = offset(change.range.end);
    REQUIRE(start <= end);
    REQUIRE(text.substr(start, end - start) == change.old_text);
    text.replace(start, end - start, change.new_text);
  }
  return text;
}

}  // namespace

TEST_CASE("A language client can replay format, undo and redo events across Unicode and CRLF",
          "[ui][ide][events][undo]") {
  const ce::EditorController editor;
  const std::string prefix = "// \xF0\x9F\x99\x82 ";
  const std::string original = prefix + "x  \r\nfoo();\r\nend";
  const std::string formatted = "import lib;\r\n" + prefix + "note\r\n  call(\r\n    x);\r\nend";
  std::vector<ce::TextChangedEvent> events;
  const TestApplication app([&] {
    return ce::CodeEditor(editor, {.document = original})
        .On<ce::EditorEvents::TextChanged>([&](const auto& event) { events.push_back(event); });
  });
  UiTest ui(app.app);
  ui.Pump();
  REQUIRE(editor.ApplyTextEdits({
      {{{1, 0}, {1, 6}}, "  call(\r\n    x);"},
      {{{0, 8}, {0, 9}}, ""},
      {{{0, 0}, {0, 0}}, "import lib;\r\n"},
      {{{0, 6}, {0, 7}}, "note"},
      {{{0, 7}, {0, 8}}, ""},
  }));
  REQUIRE(events.size() == 1);
  REQUIRE(events[0].changes.size() == 5);
  REQUIRE(ReplayChanges(original, events[0].changes) == formatted);
  REQUIRE(editor.GetDocument()->GetText() == formatted);
  CHECK(editor.GetCursorPosition() == ce::TextPosition{3, 7});
  REQUIRE(editor.Undo());
  REQUIRE(events.size() == 2);
  CHECK(events[1].kind == ce::TextChangeKind::UNDO);
  REQUIRE(ReplayChanges(formatted, events[1].changes) == original);
  REQUIRE(editor.GetDocument()->GetText() == original);
  REQUIRE(editor.Redo());
  REQUIRE(events.size() == 3);
  CHECK(events[2].kind == ce::TextChangeKind::REDO);
  CHECK(ReplayChanges(original, events[2].changes) == formatted);
  CHECK(editor.GetDocument()->GetText() == formatted);
}

TEST_CASE("A text change handler can apply a follow-up edit without publishing a stale final cursor",
          "[ui][ide][events]") {
  const ce::EditorController editor;
  std::vector<ce::TextChangedEvent> edits;
  std::vector<ce::TextPosition> cursors;
  bool inserted = false;
  const TestApplication app([&] {
    return ce::CodeEditor(editor, {.document = ""})
        .On<ce::EditorEvents::TextChanged>([&](const auto& event) {
          edits.push_back(event);
          if (edits.size() == 1) inserted = editor.InsertText(";");
        })
        .On<ce::EditorEvents::CursorChanged>([&](const auto& event) { cursors.push_back(event.cursor_position); });
  });
  UiTest ui(app.app);
  ui.Pump();
  REQUIRE(editor.InsertText("run()"));
  ui.Pump();
  REQUIRE(inserted);
  REQUIRE(edits.size() == 2);
  CHECK(ReplayChanges(ReplayChanges("", edits[0].changes), edits[1].changes) == "run();");
  REQUIRE(editor.GetDocument()->GetText() == "run();");
  REQUIRE(editor.GetCursorPosition() == ce::TextPosition{0, 6});
  REQUIRE_FALSE(cursors.empty());
  CAPTURE(cursors.back().line, cursors.back().column);
  CHECK(cursors.back() == editor.GetCursorPosition());
}

TEST_CASE("A selection made inside TextChanged supersedes the previous selection event", "[ui][events]") {
  const ce::EditorController editor;
  std::vector<ce::SelectionChangedEvent> events;
  const ce::TextRange next{{0, 1}, {0, 3}};
  const TestApplication app([&] {
    return ce::CodeEditor(editor, {.document = "abc"})
        .On<ce::EditorEvents::TextChanged>([&](const auto&) { editor.SetSelection(next); })
        .On<ce::EditorEvents::SelectionChanged>([&](const auto& event) { events.push_back(event); });
  });
  UiTest ui(app.app);
  ui.Pump();
  REQUIRE(editor.SelectAll());
  events.clear();
  REQUIRE(editor.InsertText("xyz"));
  REQUIRE(events.size() == 1);
  CHECK(events.back().selection == next);
  CHECK(editor.GetSelection() == next);
}

TEST_CASE("CodeEditor dispatches one atomic IME batch with UTF-16 offsets") {
  const ce::EditorController editor;
  std::vector<ce::TextChangedEvent> changes;
  const TestApplication app([&] {
    return ce::CodeEditor(editor, {.document = "A\xf0\x9f\x99\x82" "BC"})
        .On<ce::EditorEvents::TextChanged>([&](const auto& change) { changes.push_back(change); });
  });
  UiTest ui(app.app);
  ui.TapAt({80, 12});
  REQUIRE(ui.ActiveTextInput());
  auto session = ui.ActiveTextInput()->session_id;

  const TextInputCommand select{.kind = TextInputCommandKind::SetSelection, .selection_after = TextSelection{1, 3}};
  const TextInputCommand replace{.kind = TextInputCommandKind::CommitText, .text = "x"};
  REQUIRE(ui.SendTextInput({session, {select, replace}}).result_code == TextInputResultCode::Ok);
  ui.Pump();
  REQUIRE(editor.GetDocument()->GetText() == "AxBC");
  REQUIRE(ui.ActiveTextInput()->selection.active == 2);
  REQUIRE(changes.size() == 1);
  REQUIRE(changes[0].source == ce::EditorActionSource::IME);
  REQUIRE(changes[0].kind == ce::TextChangeKind::REPLACEMENT);
  REQUIRE(changes[0].changes.size() == 1);
  REQUIRE(changes[0].changes[0].range == ce::TextRange{{0, 1}, {0, 3}});

  session = ui.ActiveTextInput()->session_id;
  const TextInputCommand invalid{.kind = TextInputCommandKind::SetSelection, .selection_after = TextSelection{900, 900}};
  REQUIRE(ui.SendTextInput({session, {replace, invalid}}).result_code == TextInputResultCode::Rejected);
  ui.Pump();
  REQUIRE(editor.GetDocument()->GetText() == "AxBC");
  REQUIRE(changes.size() == 1);

  REQUIRE(editor.Undo());
  REQUIRE(editor.GetDocument()->GetText() == "A\xf0\x9f\x99\x82" "BC");
  REQUIRE(editor.LoadDocument(ce::Document("fresh")));
  ui.Pump();
  REQUIRE(ui.ActiveTextInput());
  REQUIRE(ui.ActiveTextInput()->session_id != session);
  REQUIRE(ui.SendTextInput({session, {replace}}).result_code == TextInputResultCode::SessionMismatch);
  REQUIRE(editor.GetDocument()->GetText() == "fresh");
}

TEST_CASE("CodeEditor combines decoration updates and rejects retired receivers") {
  const ce::EditorController editor;
  const auto first = std::make_shared<LinkProvider>();
  const auto second = std::make_shared<LinkProvider>();
  std::string document = "abcdefghij";
  for (int i = 0; i < 120; ++i) document += "\nabcdefghij";
  const TestApplication app([&] {
    return ce::CodeEditor(editor, {.document = document, .decoration_providers = {first, second}});
  });
  UiTest ui(app.app, {.viewport = {340, 150}});
  ui.PumpUntil([&] { return first->latest && second->latest; });
  REQUIRE(first->last_context.visible_line_range.end < 100);

  ce::DecorationResult merge;
  merge.links.values[0].push_back({0, 2, "first"});
  merge.links.values[100].push_back({0, 2, "offscreen"});
  REQUIRE(first->latest->Accept(std::move(merge)));
  ui.PumpUntil([&] { return editor.GetLinkTargetAt({0, 0}) == "first"; });

  ce::DecorationResult range;
  range.links.mode = ce::ApplyMode::ReplaceRange;
  range.links.values[0].push_back({3, 2, "second"});
  range.links.values[100].push_back({0, 2, "ignored"});
  REQUIRE(second->latest->Accept(std::move(range)));
  ui.PumpUntil([&] { return editor.GetLinkTargetAt({0, 3}) == "second"; });
  REQUIRE(editor.GetLinkTargetAt({0, 0}) == "first");
  REQUIRE(editor.GetLinkTargetAt({100, 0}) == "offscreen");

  ce::DecorationResult all;
  all.links.mode = ce::ApplyMode::ReplaceAll;
  all.links.values[0].push_back({6, 2, "replacement"});
  REQUIRE(second->latest->Accept(std::move(all)));
  ui.PumpUntil([&] { return editor.GetLinkTargetAt({0, 6}) == "replacement"; });
  REQUIRE(editor.GetLinkTargetAt({0, 0}) == "first");
  REQUIRE(editor.GetLinkTargetAt({0, 3}).empty());

  const auto retired = *second->latest;
  REQUIRE(editor.LoadDocument(ce::Document("replacement document")));
  REQUIRE(retired.IsCancelled());
  REQUIRE_FALSE(retired.Accept({}));
  REQUIRE(editor.GetLinkTargetAt({0, 6}).empty());
}

TEST_CASE("Empty ReplaceRange clears visible links but preserves offscreen links", "[ui][decoration]") {
  const ce::EditorController editor;
  const auto provider = std::make_shared<LinkProvider>();
  std::string text = "row";
  for (int i = 1; i < 100; ++i) text += "\nrow";
  const TestApplication app([&] {
    return ce::CodeEditor(editor, {.document = text, .decoration_providers = {provider}});
  });
  UiTest ui(app.app, {.viewport = {340, 150}});
  ui.PumpUntil([&] { return provider->latest.has_value(); });
  const auto& context = provider->last_context;
  REQUIRE(context.visible_line_range.start == 0);
  REQUIRE(context.visible_line_range.end > 0);
  REQUIRE(context.requested_line_range.end > context.visible_line_range.end);
  const auto last = static_cast<std::size_t>(context.visible_line_range.end);
  auto initial = LinkUpdate("first");
  initial.links.values[last].push_back({0, 2, "last"});
  initial.links.values[last + 1].push_back({0, 2, "prefetched"});
  initial.links.values[99].push_back({0, 2, "offscreen"});
  REQUIRE(provider->latest->Accept(std::move(initial)));
  ui.PumpUntil([&] { return editor.GetLinkTargetAt({0, 0}) == "first"; });
  REQUIRE(editor.GetLinkTargetAt({last, 0}) == "last");
  REQUIRE(editor.GetLinkTargetAt({last + 1, 0}) == "prefetched");
  REQUIRE(editor.GetLinkTargetAt({99, 0}) == "offscreen");

  ce::DecorationResult empty;
  empty.links.mode = ce::ApplyMode::ReplaceRange;
  REQUIRE(provider->latest->Accept(std::move(empty)));
  ui.Pump();
  ui.Pump();
  CHECK(editor.GetLinkTargetAt({0, 0}).empty());
  CHECK(editor.GetLinkTargetAt({last, 0}).empty());
  CHECK(editor.GetLinkTargetAt({last + 1, 0}) == "prefetched");
  CHECK(editor.GetLinkTargetAt({99, 0}) == "offscreen");
}

TEST_CASE("Successive ReplaceAll updates remove omitted links even for an empty result", "[ui][decoration]") {
  const bool empty = GENERATE(false, true);
  const ce::EditorController editor;
  const auto provider = std::make_shared<LinkProvider>();
  const TestApplication app([&] {
    return ce::CodeEditor(editor, {.document = "first\nsecond", .decoration_providers = {provider}});
  });
  UiTest ui(app.app);
  ui.PumpUntil([&] { return provider->latest.has_value(); });
  auto initial = LinkUpdate("first");
  initial.links.values[0].push_back({3, 2, "extra"});
  initial.links.values[1].push_back({0, 2, "second"});
  REQUIRE(provider->latest->Accept(std::move(initial)));
  ui.PumpUntil([&] { return editor.GetLinkTargetAt({0, 0}) == "first"; });
  REQUIRE(editor.GetLinkTargetAt({0, 3}) == "extra");
  REQUIRE(editor.GetLinkTargetAt({1, 0}) == "second");

  ce::DecorationResult next;
  next.links.mode = ce::ApplyMode::ReplaceAll;
  if (!empty) next.links.values[0].push_back({0, 2, "new"});
  REQUIRE(provider->latest->Accept(std::move(next)));
  ui.Pump();
  ui.Pump();
  CHECK(editor.GetLinkTargetAt({0, 0}) == (empty ? "" : "new"));
  CHECK(editor.GetLinkTargetAt({0, 3}).empty());
  CHECK(editor.GetLinkTargetAt({1, 0}).empty());
}

TEST_CASE("Providers cannot write undeclared decorations or out-of-range lines", "[ui][decoration]") {
  const ce::EditorController editor;
  const auto provider = std::make_shared<LinkProvider>();
  const TestApplication app([&] {
    return ce::CodeEditor(editor, {.document = "one\ntwo\nthree", .decoration_providers = {provider}});
  });
  UiTest ui(app.app);
  ui.PumpUntil([&] { return provider->latest.has_value(); });
  auto result = LinkUpdate("valid");
  result.links.values[3].push_back({0, 2, "outside"});
  result.links.values[999].push_back({0, 2, "far outside"});
  result.fold_regions.mode = ce::ApplyMode::ReplaceAll;
  result.fold_regions.values.push_back({0, 2, true});
  REQUIRE(provider->latest->Accept(std::move(result)));
  ui.PumpUntil([&] { return editor.GetLinkTargetAt({0, 0}) == "valid"; });
  CHECK(editor.GetLinkTargetAt({3, 0}).empty());
  CHECK(editor.GetLinkTargetAt({999, 0}).empty());
  CHECK(editor.IsLineVisible(1));
  CHECK_FALSE(editor.FoldAt(0));
}

TEST_CASE("Decoration requests clamp overscan at both ends of the document", "[ui][decoration][scroll]") {
  const ce::EditorController editor;
  const auto provider = std::make_shared<LinkProvider>();
  std::string text = "row";
  for (int i = 1; i < 120; ++i) text += "\nrow";
  const TestApplication app([&] {
    return ce::CodeEditor(editor, {.document = text,
                                   .settings = {.decoration_overscan_viewport_multiplier = 1.0F},
                                   .decoration_providers = {provider}});
  });
  UiTest ui(app.app, {.viewport = {340, 150}});
  const auto check = [&](int line) {
    CAPTURE(line);
    ui.PumpUntil([&] { return provider->latest && provider->last_context.visible_line_range.contains(line); });
    const auto& context = provider->last_context;
    REQUIRE(context.total_line_count == 120);
    const auto visible = editor.GetVisibleLineRange();
    REQUIRE(context.visible_line_range == visible);
    REQUIRE(visible.start >= 0);
    REQUIRE(visible.end <= 119);
    const auto margin = visible.end - visible.start + 1;
    CHECK(context.requested_line_range.start == std::max(0, visible.start - margin));
    CHECK(context.requested_line_range.end == std::min(119, visible.end + margin));
  };
  check(0);
  REQUIRE(editor.ScrollToLine(60, ce::ScrollBehavior::GOTO_CENTER));
  check(60);
  REQUIRE(editor.ScrollToLine(119, ce::ScrollBehavior::GOTO_BOTTOM));
  check(119);
}

TEST_CASE("Metadata and language changes retire requests and refresh the provider context", "[ui][decoration]") {
  const ce::EditorController editor;
  const auto provider = std::make_shared<LinkProvider>();
  const TestApplication app([&] {
    return ce::CodeEditor(editor, {.document = "source", .decoration_providers = {provider}});
  });
  UiTest ui(app.app);
  ui.PumpUntil([&] { return provider->latest.has_value(); });
  const auto original = *provider->latest;
  const auto generation = provider->last_context.document_generation;
  provider->latest.reset();
  REQUIRE(editor.SetMetadata(std::string("project")));
  ui.PumpUntil([&] { return provider->latest.has_value(); });
  CHECK(original.IsCancelled());
  CHECK_FALSE(original.Accept(LinkUpdate("old metadata")));
  CHECK(std::any_cast<std::string>(provider->last_context.editor_metadata) == "project");
  CHECK_FALSE(provider->last_context.language_configuration);

  const auto previous = *provider->latest;
  provider->latest.reset();
  REQUIRE(editor.SetLanguageConfiguration(ce::LanguageConfiguration{.language_id = "cpp", .tab_size = 2}));
  ui.PumpUntil([&] { return provider->latest.has_value(); });
  CHECK(previous.IsCancelled());
  CHECK_FALSE(previous.Accept(LinkUpdate("old language")));
  const auto& context = provider->last_context;
  CHECK(context.document_generation == generation);
  CHECK(std::any_cast<std::string>(context.editor_metadata) == "project");
  REQUIRE(context.language_configuration);
  CHECK(context.language_configuration->language_id == "cpp");
  CHECK(context.language_configuration->tab_size == 2);
  REQUIRE(provider->latest->Accept(LinkUpdate("current")));
  ui.PumpUntil([&] { return editor.GetLinkTargetAt({0, 0}) == "current"; });
}

TEST_CASE("Queued decoration updates cannot reach a replacement document", "[ui][decoration]") {
  const bool pump_before_switch = GENERATE(false, true);
  CAPTURE(pump_before_switch);
  const ce::EditorController editor;
  const auto provider = std::make_shared<LinkProvider>();
  const TestApplication app([&] {
    return ce::CodeEditor(editor, {.document = "source", .decoration_providers = {provider}});
  });
  UiTest ui(app.app);
  ui.PumpUntil([&] { return provider->latest.has_value(); });
  const auto old = *provider->latest;
  bool accepted = false;
  std::thread worker([&] { accepted = old.Accept(LinkUpdate("stale")); });
  worker.join();
  REQUIRE(accepted);
  REQUIRE(editor.GetLinkTargetAt({0, 0}).empty());
  if (pump_before_switch) ui.Pump();

  provider->latest.reset();
  REQUIRE(editor.LoadDocument(ce::Document("target")));
  REQUIRE(old.IsCancelled());
  ui.PumpUntil([&] { return provider->latest.has_value(); });
  REQUIRE(editor.GetLinkTargetAt({0, 0}).empty());
  REQUIRE(provider->latest->Accept(LinkUpdate("fresh")));
  ui.PumpUntil([&] { return editor.GetLinkTargetAt({0, 0}) == "fresh"; });
}

TEST_CASE("A late decoration result cannot replace links from a newer refresh", "[ui][decoration]") {
  const ce::EditorController editor;
  const auto provider = std::make_shared<LinkProvider>();
  const TestApplication app([&] {
    return ce::CodeEditor(editor, {.document = "source", .decoration_providers = {provider}});
  });
  UiTest ui(app.app);
  ui.PumpUntil([&] { return provider->latest.has_value(); });
  const auto old = *provider->latest;
  provider->latest.reset();
  REQUIRE(editor.RequestDecorationRefresh());
  ui.PumpUntil([&] { return provider->latest.has_value(); });
  REQUIRE(provider->latest->Accept(LinkUpdate("fresh")));
  ui.PumpUntil([&] { return editor.GetLinkTargetAt({0, 0}) == "fresh"; });

  CHECK(old.IsCancelled());
  CHECK_FALSE(old.Accept(LinkUpdate("late")));
  ui.Pump();
  ui.Pump();
  REQUIRE(editor.GetLinkTargetAt({0, 0}) == "fresh");
}

TEST_CASE("Removing a decoration provider or unmounting the editor retires its receiver", "[ui][decoration]") {
  const ce::EditorController editor;
  const auto provider = std::make_shared<LinkProvider>();
  const TestApplication app([&] {
    const auto visible = UseState(true);
    return Column{
        Button("Unmount").OnClick([visible] { visible = false; }),
        visible.Get() ? ce::CodeEditor(editor, {.document = "source", .decoration_providers = {provider}})
                            .With(Grow{}) : View{},
    }.With(CrossAlign(CrossAxisAlignment::Stretch));
  });
  UiTest ui(app.app);
  ui.PumpUntil([&] { return provider->latest.has_value(); });
  const auto receiver = *provider->latest;
  REQUIRE_FALSE(receiver.IsCancelled());
  SECTION("Provider removed") {
    REQUIRE(editor.RemoveDecorationProvider(provider));
    REQUIRE(editor.GetDocument());
  }
  SECTION("Editor unmounted") {
    ui.Find(UiSelector::Text("Unmount")).Tap();
    ui.Pump();
    REQUIRE_FALSE(editor.GetDocument());
  }
  REQUIRE(receiver.IsCancelled());
  REQUIRE_FALSE(receiver.Accept(LinkUpdate("late")));
}

TEST_CASE("Decoration changes replay from the previous snapshot across edits and Undo", "[ui][decoration]") {
  const ce::EditorController editor;
  const auto provider = std::make_shared<LinkProvider>();
  const TestApplication app([&] {
    return ce::CodeEditor(editor, {.document = "abcd", .decoration_providers = {provider}});
  });
  UiTest ui(app.app);
  ui.PumpUntil([&] { return provider->latest.has_value(); });
  const auto initial = provider->last_context;
  const auto verify_changes = [&](const ce::DecorationContext& previous, std::size_t count) {
    ui.PumpUntil([&] { return provider->last_context.text_revision > previous.text_revision; });
    const auto& next = provider->last_context;
    REQUIRE(next.document_generation == previous.document_generation);
    REQUIRE(next.previous_text_revision == previous.text_revision);
    REQUIRE(next.text_changes.size() == count);
    // On a single ASCII line, UTF-16 columns index the reference string directly.
    auto replay = previous.document.GetText();
    for (const auto& change : next.text_changes) {
      const auto& [start, end] = change.range;
      REQUIRE(start.line == 0);
      REQUIRE(end.line == 0);
      REQUIRE(start.column <= end.column);
      REQUIRE(end.column <= replay.size());
      REQUIRE(replay.substr(start.column, end.column - start.column) == change.old_text);
      replay.replace(start.column, end.column - start.column, change.new_text);
    }
    REQUIRE(replay == next.document.GetText());
    REQUIRE(replay == editor.GetDocument()->GetText());
  };

  REQUIRE(editor.ReplaceText({{0, 1}, {0, 3}}, "LONG"));
  REQUIRE(editor.InsertText("!"));
  verify_changes(initial, 2);
  const auto edited = provider->last_context;
  REQUIRE(editor.Undo());
  verify_changes(edited, 1);
  REQUIRE(initial.document.GetText() == "abcd");
  REQUIRE(edited.document.GetText() == "aLONG!d");
  REQUIRE(provider->last_context.document.GetText() == "aLONGd");
}

TEST_CASE("Merged diagnostics respect replacement modes regardless of provider delivery order",
          "[ui][ide][decoration]") {
  struct Diagnostics final : ce::DecorationProvider {
    std::optional<ce::DecorationReceiver> receiver;
    std::set<ce::DecorationType> GetCapabilities() const override {
      return {ce::DecorationType::Diagnostic, ce::DecorationType::Link};
    }
    Task<void> ProvideDecorations(ce::DecorationContext, ce::DecorationReceiver target) override {
      receiver = std::move(target);
      co_return;
    }
  };
  const bool reverse = GENERATE(false, true);
  CAPTURE(reverse);
  const ce::EditorController editor;
  const auto lint = std::make_shared<Diagnostics>();
  const auto syntax = std::make_shared<Diagnostics>();
  const auto build = std::make_shared<Diagnostics>();
  const TestApplication app([&] {
    return ce::CodeEditor(editor, {.document = "one two three old", .decoration_providers = {lint, syntax, build}});
  });
  UiTest ui(app.app);
  ui.PumpUntil([&] { return lint->receiver && syntax->receiver && build->receiver; });
  {
    ce::DecorationResult seed;
    seed.diagnostics.mode = ce::ApplyMode::ReplaceAll;
    seed.diagnostics.values[0].push_back({14, 3, ce::DiagnosticSeverity::DIAG_ERROR});
    seed.links.values[0].push_back({14, 3, "seed"});
    REQUIRE(build->receiver->Accept(std::move(seed)));
    ui.PumpUntil([&] { return editor.GetLinkTargetAt({0, 14}) == "seed"; });
  }
  const ce::Diagnostic warning{0, 3, ce::DiagnosticSeverity::DIAG_WARNING};
  const ce::Diagnostic error{4, 3, ce::DiagnosticSeverity::DIAG_ERROR};
  const ce::Diagnostic info{8, 5, ce::DiagnosticSeverity::DIAG_INFO};
  const auto send = [&](const auto& provider, ce::ApplyMode mode, ce::Diagnostic diagnostic) {
    ce::DecorationResult update;
    update.diagnostics.mode = mode;
    update.diagnostics.values[0].push_back(diagnostic);
    update.links.mode = ce::ApplyMode::ReplaceAll;
    update.links.values[0].push_back({diagnostic.column, diagnostic.length, "ready"});
    REQUIRE(provider->receiver->Accept(std::move(update)));
  };
  if (reverse) send(build, ce::ApplyMode::ReplaceAll, info);
  send(syntax, ce::ApplyMode::ReplaceRange, error);
  send(lint, ce::ApplyMode::Merge, warning);
  if (!reverse) send(build, ce::ApplyMode::ReplaceAll, info);
  ui.PumpUntil([&] {
    return editor.GetLinkTargetAt({0, 0}) == "ready" && editor.GetLinkTargetAt({0, 4}) == "ready"
           && editor.GetLinkTargetAt({0, 8}) == "ready" && editor.GetLinkTargetAt({0, 14}).empty();
  });
  const auto actual = ui.CaptureSnapshot();
  REQUIRE(editor.RemoveDecorationProvider(lint));
  REQUIRE(editor.RemoveDecorationProvider(syntax));
  REQUIRE(editor.RemoveDecorationProvider(build));
  const auto reference = std::make_shared<ce::PushDecorationProvider>(
      std::set<ce::DecorationType>{ce::DecorationType::Diagnostic, ce::DecorationType::Link});
  REQUIRE(editor.AddDecorationProvider(reference));
  ce::DecorationResult expected;
  expected.diagnostics.values[0] = {warning, error, info};
  expected.links.values[0] = {{warning.column, warning.length, "ready"},
                              {error.column, error.length, "ready"},
                              {info.column, info.length, "ready"}};
  reference->Publish(std::move(expected));
  ui.Pump();
  CHECK(ui.CaptureSnapshot() == actual);
  reference->Clear();
  ui.Pump();
  CHECK(ui.CaptureSnapshot() != actual);
}

TEST_CASE("An incremental highlighter can replay a batch followed by undo and redo before the next frame",
          "[ui][ide][decoration][undo]") {
  const ce::EditorController editor;
  const auto provider = std::make_shared<LinkProvider>();
  const std::string original = "\xF0\x9F\x99\x82 id  \r\nid";
  const std::string renamed = "\xF0\x9F\x99\x82 item\r\nitem";
  const TestApplication app([&] {
    return ce::CodeEditor(editor, {.document = original, .decoration_providers = {provider}});
  });
  UiTest ui(app.app);
  ui.PumpUntil([&] { return provider->latest.has_value(); });
  const auto before = provider->last_context;
  REQUIRE(editor.ApplyTextEdits({
      {{{0, 3}, {0, 5}}, "item"},
      {{{0, 5}, {0, 6}}, ""},
      {{{0, 6}, {0, 7}}, ""},
      {{{1, 0}, {1, 2}}, "item"},
  }));
  REQUIRE(editor.Undo());
  REQUIRE(editor.Redo());
  ui.PumpUntil([&] { return provider->last_context.text_revision > before.text_revision; });
  const auto& after = provider->last_context;
  CHECK(after.previous_text_revision == before.text_revision);
  CHECK(after.document_generation == before.document_generation);
  REQUIRE(after.text_changes.size() == 11);
  CHECK(ReplayChanges(before.document.GetText(), after.text_changes) == renamed);
  CHECK(before.document.GetText() == original);
  CHECK(after.document.GetText() == renamed);
  CHECK(after.document.GetText() == editor.GetDocument()->GetText());
}

TEST_CASE("A provider added after edits can rebuild from its snapshot and then resume incremental updates",
          "[ui][ide][decoration]") {
  const ce::EditorController editor;
  const auto active = std::make_shared<LinkProvider>();
  const auto late = std::make_shared<LinkProvider>();
  const TestApplication app([&] {
    return ce::CodeEditor(editor, {.document = "old", .decoration_providers = {active}});
  });
  UiTest ui(app.app);
  ui.PumpUntil([&] { return active->latest.has_value(); });
  const auto stale = active->last_context;
  REQUIRE(editor.ReplaceText({{0, 0}, {0, 3}}, "new\r\nfile"));
  ui.PumpUntil([&] { return active->last_context.text_revision > stale.text_revision; });
  REQUIRE(editor.AddDecorationProvider(late));
  ui.PumpUntil([&] { return late->latest.has_value(); });
  const auto rebuilt = late->last_context;
  CHECK(rebuilt.previous_text_revision != stale.text_revision);
  CHECK(rebuilt.document.GetText() == "new\r\nfile");
  REQUIRE(editor.InsertText("!"));
  ui.PumpUntil([&] { return late->last_context.text_revision > rebuilt.text_revision; });
  const auto& next = late->last_context;
  CHECK(next.previous_text_revision == rebuilt.text_revision);
  CHECK(ReplayChanges(rebuilt.document.GetText(), next.text_changes) == "new\r\nfile!");
  CHECK(next.document.GetText() == "new\r\nfile!");
  CHECK(rebuilt.document.GetText() == "new\r\nfile");
}

TEST_CASE("A parser result for an old viewport cannot clear links in the new viewport", "[ui][ide][decoration]") {
  const ce::EditorController editor;
  const auto provider = std::make_shared<LinkProvider>();
  std::string document = "link";
  for (size_t i = 1; i < 200; ++i) document += "\nlink";
  const TestApplication app([&] {
    return ce::CodeEditor(editor, {.document = document, .decoration_providers = {provider}});
  });
  UiTest ui(app.app, {.viewport = {320, 120}});
  ui.PumpUntil([&] { return provider->latest.has_value(); });
  const auto top = *provider->latest;
  REQUIRE(editor.ScrollToLine(90, ce::ScrollBehavior::GOTO_CENTER));
  REQUIRE(editor.ScrollToLine(199, ce::ScrollBehavior::GOTO_BOTTOM));
  ui.PumpUntil([&] { return provider->last_context.visible_line_range.end == 199; });
  REQUIRE(top.IsCancelled());
  ce::DecorationResult current;
  current.links.mode = ce::ApplyMode::ReplaceAll;
  current.links.values[199].push_back({0, 4, "bottom"});
  REQUIRE(provider->latest->Accept(std::move(current)));
  ui.PumpUntil([&] { return editor.GetLinkTargetAt({199, 0}) == "bottom"; });
  CHECK_FALSE(top.Accept(LinkUpdate("obsolete")));
  ui.Pump();
  CHECK(editor.GetLinkTargetAt({0, 0}).empty());
  CHECK(editor.GetLinkTargetAt({199, 0}) == "bottom");
}

TEST_CASE("A worker cannot publish stale analysis after an editor is removed", "[ui][ide][decoration]") {
  const ce::EditorController editor;
  const auto provider = std::make_shared<LinkProvider>();
  const TestApplication app([&] {
    const auto mounted = UseState(true);
    return Column{
        Button("Close file").OnClick([mounted] { mounted = false; }),
        mounted.Get() ? ce::CodeEditor(editor, {.document = "source", .decoration_providers = {provider}})
                            .With(Grow{}) : View{},
    }.With(CrossAlign(CrossAxisAlignment::Stretch));
  });
  UiTest ui(app.app);
  ui.PumpUntil([&] { return provider->latest.has_value(); });
  const auto receiver = *provider->latest;
  const auto snapshot = provider->last_context.document;
  ui.Find(UiSelector::Text("Close file")).Tap();
  ui.Pump();
  REQUIRE_FALSE(editor.GetDocument());
  bool accepted = true;
  std::string text;
  std::thread worker([&] {
    text = snapshot.GetText();
    accepted = receiver.Accept(LinkUpdate("late"));
  });
  worker.join();
  CHECK(text == "source");
  CHECK_FALSE(accepted);
  CHECK(receiver.IsCancelled());
  ui.Pump();
  CHECK_FALSE(editor.GetDocument());
}

TEST_CASE("A throwing decoration provider does not prevent other providers from updating", "[ui][ide][decoration]") {
  struct FailingProvider final : ce::DecorationProvider {
    bool attempted = false;
    std::set<ce::DecorationType> GetCapabilities() const override { return {ce::DecorationType::Diagnostic}; }
    Task<void> ProvideDecorations(ce::DecorationContext, ce::DecorationReceiver) override {
      attempted = true;
      throw std::runtime_error("diagnostics unavailable");
    }
  };
  const ce::EditorController editor;
  const auto failing = std::make_shared<FailingProvider>();
  const auto working = std::make_shared<LinkProvider>();
  const TestApplication app([&] {
    return ce::CodeEditor(editor, {.document = "source", .decoration_providers = {failing, working}});
  });
  UiTest ui(app.app);
  ui.PumpUntil([&] { return failing->attempted && working->latest.has_value(); });
  REQUIRE(working->latest->Accept(LinkUpdate("working")));
  ui.PumpUntil([&] { return editor.GetLinkTargetAt({0, 0}) == "working"; });
  CHECK(editor.GetDocument()->GetText() == "source");
  CHECK_FALSE(editor.CanUndo());
}

TEST_CASE("Loading an equal-length document starts a new decoration generation without pending edits",
          "[ui][decoration]") {
  const ce::EditorController editor;
  const auto provider = std::make_shared<LinkProvider>();
  const TestApplication app([&] {
    return ce::CodeEditor(editor, {.document = "source", .decoration_providers = {provider}});
  });
  UiTest ui(app.app);
  ui.PumpUntil([&] { return provider->latest.has_value(); });
  const auto initial = provider->last_context;
  REQUIRE(editor.ReplaceText({{0, 0}, {0, 1}}, "S"));
  REQUIRE(editor.GetDocument()->GetText() == "Source");
  provider->latest.reset();
  REQUIRE(editor.LoadDocument(ce::Document("target")));
  ui.PumpUntil([&] { return provider->latest.has_value(); });
  const auto& next = provider->last_context;
  REQUIRE(next.document_generation != initial.document_generation);
  REQUIRE(next.text_changes.empty());
  REQUIRE(next.previous_text_revision == next.text_revision);
  REQUIRE(next.document.GetText() == "target");
  REQUIRE(initial.document.GetText() == "source");
}

TEST_CASE("Completion skips long line copies only when every provider opts out", "[ui][completion][long_line]") {
  class SyncedProvider final : public ce::CompletionProvider {
   public:
    bool IsTriggerCharacter(std::string_view) const override { return false; }

    bool NeedsLineText() const noexcept override { return false; }

    Task<ce::CompletionResult> ProvideCompletions(ce::CompletionContext context) override {
      received = std::move(context);
      co_return ce::CompletionResult{};
    }

    std::optional<ce::CompletionContext> received;
  };

  const ce::EditorController editor;
  const std::string line(100'000, 'x');
  const auto synced = std::make_shared<SyncedProvider>();
  const TestApplication app([&] {
    return ce::CodeEditor(editor, {.document = line, .completion_providers = {synced}});
  });
  UiTest ui(app.app);
  ui.Pump();
  REQUIRE(editor.SetCursorPosition({0, 50000}));
  REQUIRE(editor.TriggerCompletion());
  ui.PumpUntil([&] { return synced->received.has_value(); });
  CHECK(synced->received->line_text.empty());
  CHECK(synced->received->cursor_position.column == 50000);

  auto local = std::make_shared<PendingCompletionSource>();
  REQUIRE(editor.AddCompletionProvider(local));
  REQUIRE(editor.TriggerCompletion());
  ui.PumpUntil([&] { return !local->requests.empty(); });
  CHECK(local->requests.front().context.line_text == line);
}

TEST_CASE("CodeEditor merges Task completions and applies the selected item as one edit batch") {
  const ce::EditorController editor;
  ce::CompletionItem slow{.label = "chosen", .insert_text = "ignored",
      .text_edit = ce::TextEdit{{{1, 0}, {1, 2}}, "value"},
      .additional_text_edits = {{{{0, 0}, {0, 0}}, "import\n"}}, .sort_key = "a"};
  const auto first = std::make_shared<CompletionSource>(std::move(slow), 70ms);
  const auto second = std::make_shared<CompletionSource>(
      ce::CompletionItem{.label = "other", .insert_text = "wrong", .sort_key = "z"}, 20ms);
  const TestApplication app([&] {
    return ce::CodeEditor(editor, {.document = "header\nab tail", .completion_providers = {first, second}});
  });
  UiTest ui(app.app, {.viewport = {420, 300}});
  ui.TapAt({80, 12});
  REQUIRE(editor.SetCursorPosition({1, 2}));
  ui.PressKey(Key::Space, {.control = true});
  ui.PumpUntil([&] { return first->last_context && second->last_context; });
  REQUIRE(first->last_context->trigger_kind == ce::CompletionTriggerKind::Invoked);
  REQUIRE(first->last_context->word_range == ce::TextRange{{1, 0}, {1, 2}});
  ui.PressKey(Key::Enter);
  REQUIRE(editor.GetDocument()->GetText() == "import\nheader\nvalue tail");
  REQUIRE(editor.Undo());
  REQUIRE(editor.GetDocument()->GetText() == "header\nab tail");

  REQUIRE(editor.ShowCompletionItems({ce::CompletionItem{.label = "!", .insert_text = "!"}}));
  ui.PressKey(Key::Tab);
  REQUIRE(editor.GetDocument()->GetText() == "header\nab! tail");
  first->last_context.reset();
  second->last_context.reset();
  REQUIRE(editor.TriggerCompletion());
  REQUIRE(editor.LoadDocument(ce::Document("next")));
  ui.Pump(100ms);
  REQUIRE_FALSE(first->last_context);
  REQUIRE_FALSE(second->last_context);
}

TEST_CASE("Late completion callbacks cannot overwrite a newer result", "[ui][completion]") {
  const ce::EditorController editor;
  const auto source = std::make_shared<PendingCompletionSource>();
  const TestApplication app([&] {
    return ce::CodeEditor(editor, {.document = "ab", .completion_providers = {source}});
  });
  UiTest ui(app.app);
  ui.TapAt({80, 12});
  REQUIRE(editor.SetCursorPosition({0, 2}));
  REQUIRE(editor.TriggerCompletion());
  ui.PumpUntil([&] { return source->requests.size() == 1; });
  REQUIRE(editor.TriggerCompletion());
  ui.PumpUntil([&] { return source->requests.size() == 2; });

  source->requests[1].reply.Complete({.items = {{.label = "fresh"}}});
  ui.PumpUntil([&] { return ui.Find(UiSelector::Text("fresh")).Exists(); });
  source->requests[0].reply.Complete({.items = {{.label = "obsolete"}}});
  ui.Pump();
  CHECK_FALSE(ui.Find(UiSelector::Text("obsolete")).Exists());
  CHECK(ui.Find(UiSelector::Text("fresh")).Exists());
  ui.PressKey(Key::Enter);
  REQUIRE(editor.GetDocument()->GetText() == "abfresh");
}

TEST_CASE("A completion reply for the previous file cannot replace candidates in a new file", "[ui][completion]") {
  const ce::EditorController editor;
  const auto source = std::make_shared<PendingCompletionSource>();
  const TestApplication app([&] {
    return ce::CodeEditor(editor, {.document = "a.", .completion_providers = {source}});
  });
  UiTest ui(app.app);
  ui.TapAt({80, 12});
  REQUIRE(editor.SetCursorPosition({0, 2}));
  REQUIRE(editor.TriggerCompletion());
  ui.PumpUntil([&] { return source->requests.size() == 1; });
  REQUIRE(editor.LoadDocument(ce::Document("b.")));
  REQUIRE(editor.SetCursorPosition({0, 2}));
  REQUIRE(editor.TriggerCompletion());
  ui.PumpUntil([&] { return source->requests.size() == 2; });
  CHECK(source->requests[0].context.line_text == "a.");
  CHECK(source->requests[1].context.line_text == "b.");
  source->requests[1].reply.Complete({.items = {{.label = "current"}}});
  ui.PumpUntil([&] { return ui.Find(UiSelector::Text("current")).Exists(); });
  source->requests[0].reply.Complete({.items = {{.label = "obsolete"}}});
  ui.Pump();
  CHECK_FALSE(ui.Find(UiSelector::Text("obsolete")).Exists());
  REQUIRE(ui.Find(UiSelector::Text("current")).Exists());
  ui.PressKey(Key::Enter);
  CHECK(editor.GetDocument()->GetText() == "b.current");
  REQUIRE(editor.Undo());
  CHECK(editor.GetDocument()->GetText() == "b.");
  CHECK_FALSE(editor.CanUndo());
}

TEST_CASE("A failing completion provider does not suppress another provider's results", "[ui][completion]") {
  class FailingSource final : public ce::CompletionProvider {
   public:
    bool attempted = false;
    bool IsTriggerCharacter(std::string_view) const override { return false; }

    Task<ce::CompletionResult> ProvideCompletions(ce::CompletionContext) override {
      attempted = true;
      throw std::runtime_error("completion unavailable");
    }
  };

  const ce::EditorController editor;
  const auto failing = std::make_shared<FailingSource>();
  const auto working = std::make_shared<PendingCompletionSource>();
  const TestApplication app([&] {
    return ce::CodeEditor(editor, {.document = "obj.", .completion_providers = {failing, working}});
  });
  UiTest ui(app.app);
  ui.TapAt({80, 12});
  REQUIRE(editor.SetCursorPosition({0, 4}));
  REQUIRE(editor.TriggerCompletion());
  ui.PumpUntil([&] { return failing->attempted && working->requests.size() == 1; });
  working->requests.front().reply.Complete({.items = {{.label = "size"}}});
  ui.PumpUntil([&] { return ui.Find(UiSelector::Text("size")).Exists(); });
  ui.PressKey(Key::Enter);
  CHECK(editor.GetDocument()->GetText() == "obj.size");
  REQUIRE(editor.Undo());
  CHECK(editor.GetDocument()->GetText() == "obj.");
}

TEST_CASE("Escape and provider removal dismiss pending completions before their callback", "[ui][completion]") {
  const ce::EditorController editor;
  const auto source = std::make_shared<PendingCompletionSource>();
  const TestApplication app([&] {
    return ce::CodeEditor(editor, {.document = "ab", .completion_providers = {source}});
  });
  UiTest ui(app.app);
  ui.TapAt({80, 12});
  REQUIRE(editor.TriggerCompletion());
  ui.PumpUntil([&] { return source->requests.size() == 1; });
  SECTION("Escape") {
    ui.PressKey(Key::Escape);
  }
  SECTION("Provider removed") {
    REQUIRE(editor.RemoveCompletionProvider(source));
  }
  source->requests[0].reply.Complete({.items = {{.label = "obsolete"}}});
  ui.Pump();
  ui.Pump();
  CHECK_FALSE(ui.Find(UiSelector::Text("obsolete")).Exists());
  CHECK_FALSE(editor.DismissCompletion());
  REQUIRE(editor.GetDocument()->GetText() == "ab");
  REQUIRE_FALSE(editor.CanUndo());
}

TEST_CASE("Only incomplete empty results retrigger completion with the updated word and caret", "[ui][completion]") {
  const bool incomplete = GENERATE(false, true);
  CAPTURE(incomplete);
  const ce::EditorController editor;
  const auto source = std::make_shared<PendingCompletionSource>();
  const TestApplication app([&] {
    return ce::CodeEditor(editor, {.document = "obj", .completion_providers = {source}});
  });
  UiTest ui(app.app);
  ui.TapAt({80, 12});
  REQUIRE(editor.SetCursorPosition({0, 3}));
  const auto type = [&](std::string text) {
    const auto input = ui.ActiveTextInput();
    REQUIRE(input);
    const TextInputCommand command{.kind = TextInputCommandKind::CommitText, .text = std::move(text)};
    REQUIRE(ui.SendTextInput({input->session_id, {command}}).result_code == TextInputResultCode::Ok);
  };

  type(".");
  ui.PumpUntil([&] { return source->requests.size() == 1; });
  const auto& trigger = source->requests[0].context;
  REQUIRE(trigger.trigger_kind == ce::CompletionTriggerKind::Character);
  REQUIRE(trigger.trigger_character == ".");
  REQUIRE(trigger.line_text == "obj.");
  REQUIRE(trigger.cursor_position == ce::TextPosition{0, 4});
  source->requests[0].reply.Complete({.is_incomplete = incomplete});
  ui.Pump();

  type("s");
  if (!incomplete) {
    ui.Pump();
    REQUIRE(source->requests.size() == 1);
    REQUIRE(editor.GetDocument()->GetText() == "obj.s");
    return;
  }
  ui.PumpUntil([&] { return source->requests.size() == 2; });
  const auto& retry = source->requests[1].context;
  REQUIRE(retry.trigger_kind == ce::CompletionTriggerKind::Retrigger);
  REQUIRE(retry.trigger_character.empty());
  REQUIRE(retry.line_text == "obj.s");
  REQUIRE(retry.cursor_position == ce::TextPosition{0, 5});
  REQUIRE(retry.word_range == ce::TextRange{{0, 4}, {0, 5}});
  const ce::CompletionItem item{.label = "size", .text_edit = ce::TextEdit{retry.word_range, "size"}};
  source->requests[1].reply.Complete({.items = {item}});
  ui.PumpUntil([&] { return ui.Find(UiSelector::Text("size")).Exists(); });
  ui.PressKey(Key::Enter);
  REQUIRE(editor.GetDocument()->GetText() == "obj.size");
}

TEST_CASE("A late provider in the same request keeps the user's highlighted candidate",
          "[ui][ide][completion]") {
  const ce::EditorController editor;
  const auto fast = std::make_shared<PendingCompletionSource>();
  const auto slow = std::make_shared<PendingCompletionSource>();
  const TestApplication app([&] {
    return ce::CodeEditor(editor, {.document = "obj.", .completion_providers = {fast, slow}});
  });
  UiTest ui(app.app);
  ui.TapAt({80, 12});
  REQUIRE(editor.SetCursorPosition({0, 4}));
  REQUIRE(editor.SetCompletionItemRenderer([](const ce::CompletionItem& item, bool selected) {
    return Text((selected ? "> " : "") + item.label);
  }));
  REQUIRE(editor.TriggerCompletion());
  ui.PumpUntil([&] { return fast->requests.size() == 1 && slow->requests.size() == 1; });
  fast->requests[0].reply.Complete({.items = {{.label = "get"}, {.label = "size"}}});
  ui.PumpUntil([&] { return ui.Find(UiSelector::Text("size")).Exists(); });
  ui.PressKey(Key::ArrowDown);
  ui.PumpUntil([&] { return ui.Find(UiSelector::Text("> size")).Exists(); });
  slow->requests[0].reply.Complete({.items = {{.label = "clear"}}});
  ui.PumpUntil([&] {
    return ui.Find(UiSelector::Text("clear")).Exists() || ui.Find(UiSelector::Text("> clear")).Exists();
  });
  CHECK(ui.Find(UiSelector::Text("> size")).Exists());
  ui.PressKey(Key::Enter);
  CHECK(editor.GetDocument()->GetText() == "obj.size");
  REQUIRE(editor.Undo());
  CHECK(editor.GetDocument()->GetText() == "obj.");
}

TEST_CASE("A manually selected completion survives a different overload with the same label", "[ui][completion]") {
  const ce::EditorController editor;
  const auto first = std::make_shared<PendingCompletionSource>();
  const auto second = std::make_shared<PendingCompletionSource>();
  const TestApplication app([&] {
    return ce::CodeEditor(editor, {.document = "", .completion_providers = {first, second}});
  });
  UiTest ui(app.app);
  ui.TapAt({80, 12});
  REQUIRE(editor.SetCompletionItemRenderer([](const ce::CompletionItem& item, bool selected) {
    return Text((selected ? "> " : "") + item.insert_text.value_or(item.label));
  }));
  REQUIRE(editor.TriggerCompletion());
  ui.PumpUntil([&] { return first->requests.size() == 1 && second->requests.size() == 1; });
  second->requests[0].reply.Complete({.items = {{.label = "add", .insert_text = "add(x)"}, {.label = "get"}}});
  ui.PumpUntil([&] { return ui.Find(UiSelector::Text("> add(x)")).Exists(); });
  ui.PressKey(Key::ArrowDown);
  ui.PressKey(Key::ArrowUp);
  first->requests[0].reply.Complete({.items = {{.label = "add", .insert_text = "add(x, y)"}}});
  ui.PumpUntil([&] { return ui.Find(UiSelector::Text("add(x, y)")).Exists(); });
  ui.PressKey(Key::Tab);
  CHECK(editor.GetDocument()->GetText() == "add(x)");
}

TEST_CASE("A resolved selection survives a late provider with the same label", "[ui][completion]") {
  const ce::EditorController editor;
  const auto first = std::make_shared<PendingCompletionSource>();
  const auto second = std::make_shared<PendingCompletionSource>();
  const TestApplication app([&] {
    return ce::CodeEditor(editor, {.document = "", .completion_providers = {first, second}});
  });
  UiTest ui(app.app);
  ui.TapAt({80, 12});
  REQUIRE(editor.SetCompletionItemRenderer([](const ce::CompletionItem& item, bool selected) {
    return Text((selected ? "> " : "") + item.label + item.detail);
  }));
  REQUIRE(editor.TriggerCompletion());
  ui.PumpUntil([&] { return first->requests.size() == 1 && second->requests.size() == 1; });
  int calls = 0;
  second->requests[0].reply.Complete({.items = {{.label = "a"}, {.label = "b", .resolve = [&]() -> Task<ce::CompletionDetails> {
    ++calls;
    co_return ce::CompletionDetails{.detail = "()"};
  }}}});
  ui.PumpUntil([&] { return ui.Find(UiSelector::Text("> a")).Exists(); });
  ui.PressKey(Key::ArrowDown);
  ui.PumpUntil([&] { return ui.Find(UiSelector::Text("> b()")).Exists(); });
  first->requests[0].reply.Complete({.items = {{.label = "b"}}});
  ui.PumpUntil([&] { return ui.Find(UiSelector::Text("b")).Exists(); });
  CHECK(ui.Find(UiSelector::Text("> b()")).Exists());
  CHECK(calls == 1);
}

TEST_CASE("Tied completion sort keys follow provider order regardless of response order", "[ui][ide][completion]") {
  const ce::EditorController editor;
  const auto first = std::make_shared<PendingCompletionSource>();
  const auto second = std::make_shared<PendingCompletionSource>();
  const TestApplication app([&] {
    return ce::CodeEditor(editor, {.document = "obj.", .completion_providers = {first, second}});
  });
  UiTest ui(app.app);
  ui.TapAt({80, 12});
  REQUIRE(editor.SetCursorPosition({0, 4}));
  REQUIRE(editor.TriggerCompletion());
  ui.PumpUntil([&] { return first->requests.size() == 1 && second->requests.size() == 1; });
  second->requests[0].reply.Complete({.items = {{.label = "alpha", .sort_key = "1"}}});
  ui.PumpUntil([&] { return ui.Find(UiSelector::Text("alpha")).Exists(); });
  first->requests[0].reply.Complete({.items = {{.label = "zoom", .insert_text = "zoom()", .sort_key = "1"}}});
  ui.PumpUntil([&] { return ui.Find(UiSelector::Text("zoom")).Exists(); });
  ui.PressKey(Key::Tab);
  CHECK(editor.GetDocument()->GetText() == "obj.zoom()");
}

TEST_CASE("A pending completion cannot edit the file after its context changes", "[ui][ide][completion]") {
  const ce::EditorController editor;
  const auto source = std::make_shared<PendingCompletionSource>();
  const TestApplication app([&] {
    return ce::CodeEditor(editor, {.document = "foo", .completion_providers = {source}});
  });
  UiTest ui(app.app);
  ui.TapAt({80, 12});
  REQUIRE(editor.SetCursorPosition({0, 3}));
  REQUIRE(editor.InsertText("s"));
  const auto request = [&] {
    REQUIRE(editor.TriggerCompletion());
    ui.PumpUntil([&] { return source->requests.size() == 1; });
  };
  SECTION("Caret moved") {
    request();
    REQUIRE(editor.SetCursorPosition({0, 1}));
  }
  SECTION("Undo") {
    request();
    REQUIRE(editor.Undo());
  }
  SECTION("Redo") {
    REQUIRE(editor.Undo());
    request();
    REQUIRE(editor.Redo());
  }
  SECTION("Language switched") {
    request();
    REQUIRE(editor.SetLanguageConfiguration(ce::LanguageConfiguration{.language_id = "python"}));
  }
  SECTION("Project metadata changed") {
    request();
    REQUIRE(editor.SetMetadata(std::string("new-project")));
  }
  const auto before = editor.GetDocument()->GetText();
  const auto cursor = editor.GetCursorPosition();
  const bool redo = editor.CanRedo();
  const auto range = source->requests.front().context.word_range;
  const ce::CompletionItem old{.label = "obsolete", .text_edit = ce::TextEdit{range, "wrong"}};
  source->requests.front().reply.Complete({.items = {old}});
  ui.Pump();
  ui.Pump();
  CHECK_FALSE(ui.Find(UiSelector::Text("obsolete")).Exists());
  CHECK_FALSE(editor.DismissCompletion());
  CHECK(editor.GetDocument()->GetText() == before);
  CHECK(editor.GetCursorPosition() == cursor);
  CHECK(editor.CanRedo() == redo);
}

TEST_CASE("An older prefix cannot replace the latest typed completion or its import", "[ui][ide][completion]") {
  const ce::EditorController editor;
  const auto source = std::make_shared<PendingCompletionSource>();
  const TestApplication app([&] {
    return ce::CodeEditor(editor, {.document = "val = s", .completion_providers = {source}});
  });
  UiTest ui(app.app);
  ui.TapAt({80, 12});
  REQUIRE(editor.SetCursorPosition({0, 7}));
  REQUIRE(editor.TriggerCompletion());
  ui.PumpUntil([&] { return source->requests.size() == 1; });
  const auto input = ui.ActiveTextInput();
  REQUIRE(input);
  const TextInputCommand type{.kind = TextInputCommandKind::CommitText, .text = "q"};
  REQUIRE(ui.SendTextInput({input->session_id, {type}}).result_code == TextInputResultCode::Ok);
  ui.PumpUntil([&] { return source->requests.size() == 2; });
  const auto& latest = source->requests[1].context;
  REQUIRE(latest.word_range == ce::TextRange{{0, 6}, {0, 8}});
  source->requests[1].reply.Complete({.items = {{
      .label = "sqrt", .text_edit = ce::TextEdit{latest.word_range, "sqrt()"},
      .additional_text_edits = {{{{0, 0}, {0, 0}}, "from math import sqrt\n"}},
  }}});
  ui.PumpUntil([&] { return ui.Find(UiSelector::Text("sqrt")).Exists(); });
  source->requests[0].reply.Complete({.items = {{.label = "str"}}});
  ui.Pump();
  ui.PressKey(Key::Enter);
  REQUIRE(editor.GetDocument()->GetText() == "from math import sqrt\nval = sqrt()");
  CHECK(editor.GetCursorPosition() == ce::TextPosition{1, 12});
  REQUIRE(editor.Undo());
  CHECK(editor.GetDocument()->GetText() == "val = sq");
  REQUIRE(editor.Undo());
  CHECK(editor.GetDocument()->GetText() == "val = s");
}

TEST_CASE("A completion popup owns Tab and Enter before an inline suggestion or newline provider",
          "[ui][ide][completion]") {
  const auto key = GENERATE(Key::Tab, Key::Enter);
  const ce::EditorController editor;
  const auto newline = std::make_shared<NewLineSource>(ce::NewLineAction{"\nwrong"});
  unsigned accepted = 0;
  unsigned dismissed = 0;
  const TestApplication app([&] {
    return ce::CodeEditor(editor, {.document = "obj.", .newline_action_providers = {newline}})
        .On<ce::EditorEvents::InlineSuggestionAccepted>([&](const auto&) { ++accepted; })
        .On<ce::EditorEvents::InlineSuggestionDismissed>([&](const auto&) { ++dismissed; });
  });
  UiTest ui(app.app);
  ui.TapAt({80, 12});
  REQUIRE(editor.SetCursorPosition({0, 4}));
  REQUIRE(editor.ShowInlineSuggestion({0, 4, "wrong"}));
  REQUIRE(editor.ShowCompletionItems({{.label = "size"}}));
  ui.PressKey(key);
  CHECK(editor.GetDocument()->GetText() == "obj.size");
  CHECK_FALSE(newline->last_context);
  CHECK_FALSE(editor.IsInlineSuggestionShowing());
  CHECK(accepted == 0);
  CHECK(dismissed == 1);
  REQUIRE(editor.Undo());
  CHECK(editor.GetDocument()->GetText() == "obj.");
  CHECK_FALSE(editor.CanUndo());
}

TEST_CASE("Escape closes the completion popup before the inline suggestion", "[ui][ide][completion]") {
  const ce::EditorController editor;
  const TestApplication app([&] { return ce::CodeEditor(editor, {.document = "obj."}); });
  UiTest ui(app.app);
  ui.TapAt({80, 12});
  REQUIRE(editor.SetCursorPosition({0, 4}));
  REQUIRE(editor.ShowInlineSuggestion({0, 4, "hint"}));
  REQUIRE(editor.ShowCompletionItems({{.label = "candidate"}}));
  ui.PressKey(Key::Escape);
  CHECK_FALSE(editor.DismissCompletion());
  REQUIRE(editor.IsInlineSuggestionShowing());
  ui.PressKey(Key::Escape);
  CHECK_FALSE(editor.IsInlineSuggestionShowing());
  CHECK(editor.GetDocument()->GetText() == "obj.");
  CHECK_FALSE(editor.CanUndo());
}

TEST_CASE("Starting IME composition retires code completions before the candidate is committed",
          "[ui][ide][completion][ime]") {
  const bool popup_visible = GENERATE(false, true);
  CAPTURE(popup_visible);
  const ce::EditorController editor;
  const auto source = std::make_shared<PendingCompletionSource>();
  const TestApplication app([&] {
    return ce::CodeEditor(editor, {.document = "// ", .completion_providers = {source}});
  });
  UiTest ui(app.app);
  ui.TapAt({80, 12});
  REQUIRE(editor.SetCursorPosition({0, 3}));
  const auto input = ui.ActiveTextInput();
  REQUIRE(input);
  REQUIRE(editor.TriggerCompletion());
  ui.PumpUntil([&] { return source->requests.size() == 1; });
  const auto respond = [&] { source->requests[0].reply.Complete({.items = {{.label = "obsolete"}}}); };
  if (popup_visible) {
    respond();
    ui.PumpUntil([&] { return ui.Find(UiSelector::Text("obsolete")).Exists(); });
  }
  const TextInputCommand update{.kind = TextInputCommandKind::UpdateComposition, .text = "zhong"};
  REQUIRE(ui.SendTextInput({input->session_id, {update}}).result_code == TextInputResultCode::Ok);
  REQUIRE_FALSE(editor.TriggerCompletion());
  if (!popup_visible) respond();
  ui.Pump();
  ui.PumpUntil([&] { return !ui.Find(UiSelector::Text("obsolete")).Exists(); });
  CHECK_FALSE(ui.Find(UiSelector::Text("obsolete")).Exists());
  const TextInputCommand commit{.kind = TextInputCommandKind::CommitText, .text = "\xE4\xB8\xAD"};
  REQUIRE(ui.SendTextInput({input->session_id, {commit}}).result_code == TextInputResultCode::Ok);
  CHECK(editor.GetDocument()->GetText() == "// \xE4\xB8\xAD");
  REQUIRE(ui.ActiveTextInput());
  CHECK_FALSE(ui.ActiveTextInput()->composition);
  REQUIRE(editor.Undo());
  CHECK(editor.GetDocument()->GetText() == "// ");
  CHECK_FALSE(editor.CanUndo());
}

TEST_CASE("A completion with conflicting additional edits rejects the entire batch", "[ui][completion]") {
  const bool snippet = GENERATE(false, true);
  CAPTURE(snippet);
  const ce::EditorController editor;
  unsigned events = 0;
  const TestApplication app([&] {
    return ce::CodeEditor(editor, {.document = "head\nword tail"})
        .On<ce::EditorEvents::TextChanged>([&](const auto&) { ++events; });
  });
  UiTest ui(app.app);
  ui.TapAt({80, 12});
  REQUIRE(editor.SetCursorPosition({1, 4}));
  REQUIRE(editor.ShowCompletionItems({{
      .label = "conflict",
      .insert_text_format = snippet ? ce::InsertTextFormat::Snippet : ce::InsertTextFormat::PlainText,
      .text_edit = ce::TextEdit{{{1, 0}, {1, 4}}, snippet ? "fn(${1:value})$0" : "value"},
      .additional_text_edits = {{{{0, 0}, {0, 0}}, "import\n"}, {{{1, 2}, {1, 6}}, "overlap"}},
  }}));
  ui.PumpUntil([&] { return ui.Find(UiSelector::Text("conflict")).Exists(); });
  ui.PressKey(Key::Enter);
  ui.PumpUntil([&] { return !ui.Find(UiSelector::Text("conflict")).Exists(); });
  CHECK_FALSE(ui.Find(UiSelector::Text("conflict")).Exists());
  CHECK(editor.GetDocument()->GetText() == "head\nword tail");
  CHECK(editor.GetCursorPosition() == ce::TextPosition{1, 4});
  CHECK_FALSE(editor.IsInLinkedEditing());
  CHECK(events == 0);
  CHECK_FALSE(editor.CanUndo());
  CHECK_FALSE(editor.CanRedo());
}

TEST_CASE("Snippet completion shifts UTF-16 tab stops after an import and preserves the suffix",
          "[ui][completion][snippet]") {
  const ce::EditorController editor;
  const std::string smile = "\xF0\x9F\x99\x82";
  const std::string original = "head\n" + smile + " go;";
  const TestApplication app([&] { return ce::CodeEditor(editor, {.document = original}); });
  UiTest ui(app.app);
  ui.TapAt({80, 12});
  REQUIRE(editor.SetCursorPosition({1, 5}));
  REQUIRE(editor.ShowCompletionItems({{
      .label = "call",
      .insert_text_format = ce::InsertTextFormat::Snippet,
      .text_edit = ce::TextEdit{{{1, 3}, {1, 5}}, "call(${1:key}, ${2:value})$0"},
      .additional_text_edits = {{{{0, 0}, {0, 0}}, "import lib\n"}},
  }}));
  ui.PressKey(Key::Enter);
  const std::string expanded = "import lib\nhead\n" + smile + " call(key, value);";
  REQUIRE(editor.GetDocument()->GetText() == expanded);
  REQUIRE(editor.IsInLinkedEditing());
  REQUIRE(editor.GetSelection() == ce::TextRange{{2, 8}, {2, 11}});
  REQUIRE(editor.GetSelectedText() == "key");
  ui.PressKey(Key::Tab);
  REQUIRE(editor.GetSelection() == ce::TextRange{{2, 13}, {2, 18}});
  REQUIRE(editor.GetSelectedText() == "value");
  ui.PressKey(Key::Tab);
  REQUIRE(editor.GetCursorPosition() == ce::TextPosition{2, 19});
  REQUIRE_FALSE(editor.GetSelection());
  REQUIRE(editor.GetDocument()->GetText() == expanded);
}

TEST_CASE("A snippet completion replaces the typed prefix in one undo step with or without an import",
          "[ui][completion][snippet][undo]") {
  const bool add_import = GENERATE(false, true);
  CAPTURE(add_import);
  const ce::EditorController editor;
  const std::string original = "head\npr;";
  const std::string expanded = add_import ? "import print\nhead\nprint(value);" : "head\nprint(value);";
  std::vector<ce::TextChangedEvent> events;
  const TestApplication app([&] {
    return ce::CodeEditor(editor, {.document = original})
        .On<ce::EditorEvents::TextChanged>([&](const auto& event) { events.push_back(event); });
  });
  UiTest ui(app.app);
  ui.TapAt({80, 12});
  REQUIRE(editor.SetCursorPosition({1, 2}));
  ce::CompletionItem item{
      .label = "print",
      .insert_text_format = ce::InsertTextFormat::Snippet,
      .text_edit = ce::TextEdit{{{1, 0}, {1, 2}}, "print(${1:value})$0"},
  };
  if (add_import) item.additional_text_edits.push_back({{{0, 0}, {0, 0}}, "import print\n"});
  REQUIRE(editor.ShowCompletionItems({item}));
  ui.PressKey(Key::Enter);
  REQUIRE(editor.GetDocument()->GetText() == expanded);
  REQUIRE(editor.GetSelectedText() == "value");
  CHECK(events.size() == 1);
  std::vector<ce::TextChange> expected = {{{{1, 0}, {1, 2}}, "pr", "print(value)"}};
  if (add_import) expected.push_back({{{0, 0}, {0, 0}}, "", "import print\n"});
  REQUIRE_FALSE(events.empty());
  CHECK(events.front().changes == expected);
  REQUIRE(editor.Undo());
  CHECK_FALSE(editor.IsInLinkedEditing());
  CHECK(editor.GetDocument()->GetText() == original);
  CHECK(editor.GetCursorPosition() == ce::TextPosition{1, 2});
  CHECK_FALSE(editor.CanUndo());
  REQUIRE(editor.Redo());
  CHECK(editor.GetDocument()->GetText() == expanded);
  CHECK_FALSE(editor.IsInLinkedEditing());
}

TEST_CASE("A snippet insertion and an import are undone together even at the same position",
          "[ui][completion][snippet][undo]") {
  const bool empty_document = GENERATE(false, true);
  CAPTURE(empty_document);
  const ce::EditorController editor;
  const std::string original = empty_document ? "" : "x = ;";
  const std::string expanded = empty_document ? "import fn\nfn(arg)" : "import fn\nx = fn(arg);";
  const std::size_t column = empty_document ? 0 : 4;
  unsigned events = 0;
  const TestApplication app([&] {
    return ce::CodeEditor(editor, {.document = original})
        .On<ce::EditorEvents::TextChanged>([&](const auto&) { ++events; });
  });
  UiTest ui(app.app);
  ui.TapAt({80, 12});
  REQUIRE(editor.SetCursorPosition({0, column}));
  REQUIRE(editor.ShowCompletionItems({{
      .label = "fn",
      .insert_text = "fn(${1:arg})$0",
      .insert_text_format = ce::InsertTextFormat::Snippet,
      .additional_text_edits = {{{{0, 0}, {0, 0}}, "import fn\n"}},
  }}));
  ui.PressKey(Key::Enter);
  REQUIRE(editor.GetDocument()->GetText() == expanded);
  CHECK(events == 1);
  REQUIRE(editor.GetSelection() == ce::TextRange{{1, column + 3}, {1, column + 6}});
  REQUIRE(editor.GetSelectedText() == "arg");
  ui.PressKey(Key::Tab);
  REQUIRE(editor.GetCursorPosition() == ce::TextPosition{1, column + 7});
  REQUIRE_FALSE(editor.GetSelection());
  REQUIRE(editor.Undo());
  CHECK_FALSE(editor.IsInLinkedEditing());
  CHECK(editor.GetDocument()->GetText() == original);
  CHECK(editor.GetCursorPosition() == ce::TextPosition{0, column});
  CHECK_FALSE(editor.CanUndo());
  REQUIRE(editor.Redo());
  CHECK(editor.GetDocument()->GetText() == expanded);
}

TEST_CASE("Snippet completion cannot join CR and LF and select text on the following line",
          "[ui][completion][snippet][undo]") {
  const ce::EditorController editor;
  unsigned events = 0;
  const TestApplication app([&] {
    return ce::CodeEditor(editor, {.document = "a\rb\np\n123456789"})
        .On<ce::EditorEvents::TextChanged>([&](const auto&) { ++events; });
  });
  UiTest ui(app.app);
  ui.TapAt({80, 12});
  REQUIRE(editor.InsertTextAt({2, 1}, "r"));
  REQUIRE(editor.InsertTextAt({0, 0}, "!"));
  REQUIRE(editor.Undo());
  const ce::TextRange prefix{{2, 0}, {2, 2}};
  REQUIRE(editor.SetSelection(prefix));
  ui.Pump();
  REQUIRE(editor.CanUndo());
  REQUIRE(editor.CanRedo());
  REQUIRE(editor.GetDocument()->GetText() == "a\rb\npr\n123456789");
  const auto before = events;
  REQUIRE(editor.ShowCompletionItems({{
      .label = "fn",
      .insert_text_format = ce::InsertTextFormat::Snippet,
      .text_edit = ce::TextEdit{prefix, "fn(${1:VAL})$0"},
      .additional_text_edits = {{{{1, 0}, {1, 1}}, ""}},
  }}));
  ui.PressKey(Key::Enter);
  CHECK(events == before);
  CHECK_FALSE(editor.IsInLinkedEditing());
  CHECK(editor.GetSelection() == prefix);
  CHECK(editor.GetCursorPosition() == prefix.end);
  REQUIRE(editor.GetDocument()->GetText() == "a\rb\npr\n123456789");
  REQUIRE(editor.Redo());
  CHECK(editor.GetDocument()->GetText() == "!a\rb\npr\n123456789");
  REQUIRE(editor.Undo());
  REQUIRE(editor.Undo());
  CHECK(editor.GetDocument()->GetText() == "a\rb\np\n123456789");
}

TEST_CASE("Snippet completion rejects CRLF formed across edit boundaries", "[ui][completion][snippet]") {
  const auto check = [](const std::string& original, ce::TextEdit primary, std::vector<ce::TextEdit> extra = {}) {
    const ce::EditorController editor;
    const TestApplication app([&] { return ce::CodeEditor(editor, {.document = original}); });
    UiTest ui(app.app);
    ui.TapAt({80, 12});
    REQUIRE(editor.SetCursorPosition(primary.range.end));
    REQUIRE(editor.ShowCompletionItems({{
        .label = "fn",
        .insert_text_format = ce::InsertTextFormat::Snippet,
        .text_edit = primary,
        .additional_text_edits = extra,
    }}));
    ui.PressKey(Key::Tab);
    CHECK(editor.GetDocument()->GetText() == original);
    CHECK(editor.GetCursorPosition() == primary.range.end);
    CHECK_FALSE(editor.IsInLinkedEditing());
    CHECK_FALSE(editor.CanUndo());
  };
  SECTION("expanded snippet starts with LF after a standalone CR") {
    check("a\rpr", {{{1, 0}, {1, 2}}, "${1:\nvalue}$0"});
  }
  SECTION("insertion at the caret ends with CR before LF") {
    check("x\nnext", {{{0, 1}, {0, 1}}, "fn(${1:x})\r$0"});
  }
  SECTION("an import and a snippet share an insertion point") {
    check("", {{{0, 0}, {0, 0}}, "\nfn(${1:x})$0"}, {{{{0, 0}, {0, 0}}, "import fn\r"}});
  }
  SECTION("adjacent replacements supply the two halves of CRLF") {
    check("ab", {{{0, 1}, {0, 2}}, "\nfn(${1:x})$0"}, {{{{0, 0}, {0, 1}}, "import fn\r"}});
  }
  SECTION("adjacent deletions expose a standalone CR and LF") {
    check("a\rbc\npr", {{{2, 0}, {2, 2}}, "fn(${1:x})$0"},
          {{{{1, 0}, {1, 1}}, ""}, {{{1, 1}, {1, 2}}, ""}});
  }
  SECTION("undo would restore LF next to the snippet's trailing CR") {
    check("pr\nnext", {{{0, 0}, {0, 2}}, "fn(${1:x})\r"}, {{{{0, 2}, {1, 0}}, ";"}});
  }
}

TEST_CASE("Snippet completion accepts intact line endings and separated CR and LF",
          "[ui][completion][snippet][undo]") {
  const auto first_break = GENERATE("\n", "\r\n", "\r");
  CAPTURE(first_break);
  const std::string head = std::string("a") + first_break;
  const std::string original = head + "b\npr\n123456789";
  const ce::EditorController editor;
  const TestApplication app([&] { return ce::CodeEditor(editor, {.document = original}); });
  UiTest ui(app.app);
  ui.TapAt({80, 12});
  REQUIRE(editor.SetCursorPosition({2, 2}));
  const std::string middle = head == "a\r" ? "B" : "";
  REQUIRE(editor.ShowCompletionItems({{
      .label = "fn",
      .insert_text_format = ce::InsertTextFormat::Snippet,
      .text_edit = ce::TextEdit{{{2, 0}, {2, 2}}, "fn(\r\n${1:VAL})$0"},
      .additional_text_edits = {{{{1, 0}, {1, 1}}, middle}},
  }}));
  ui.PressKey(Key::Enter);
  REQUIRE(editor.GetSelectedText() == "VAL");
  const auto expanded = head + middle + "\nfn(\r\nVAL)\n123456789";
  REQUIRE(editor.GetDocument()->GetText() == expanded);
  REQUIRE(editor.Undo());
  CHECK(editor.GetDocument()->GetText() == original);
  REQUIRE(editor.Redo());
  CHECK(editor.GetDocument()->GetText() == expanded);
}

TEST_CASE("Snippet completion undoes adjacent deletions together with the expansion",
          "[ui][completion][snippet][undo][adjacent_delete]") {
  const ce::EditorController editor;
  const TestApplication app([&] { return ce::CodeEditor(editor, {.document = "obj.pr"}); });
  UiTest ui(app.app);
  ui.TapAt({80, 12});
  REQUIRE(editor.SetCursorPosition({0, 6}));
  REQUIRE(editor.ShowCompletionItems({{
      .label = "print",
      .insert_text_format = ce::InsertTextFormat::Snippet,
      .text_edit = ce::TextEdit{{{0, 4}, {0, 6}}, "print(${1:obj})$0"},
      .additional_text_edits = {{{{0, 3}, {0, 4}}, ""}, {{{0, 0}, {0, 3}}, ""}},
  }}));
  ui.PressKey(Key::Enter);
  REQUIRE(editor.GetDocument()->GetText() == "print(obj)");
  CHECK(editor.GetSelectedText() == "obj");
  REQUIRE(editor.Undo());
  REQUIRE(editor.GetDocument()->GetText() == "obj.pr");
  REQUIRE(editor.Redo());
  CHECK(editor.GetDocument()->GetText() == "print(obj)");
}

TEST_CASE("Adjacent snippet edits can keep CR and LF separated during both apply and undo",
          "[ui][completion][snippet][undo]") {
  const ce::EditorController editor;
  const TestApplication app([&] { return ce::CodeEditor(editor, {.document = "a\rb\npr"}); });
  UiTest ui(app.app);
  ui.TapAt({80, 12});
  REQUIRE(editor.SetCursorPosition({2, 2}));
  REQUIRE(editor.ShowCompletionItems({{
      .label = "fn",
      .insert_text_format = ce::InsertTextFormat::Snippet,
      .text_edit = ce::TextEdit{{{1, 1}, {2, 2}}, "fn(${1:x})$0"},
      .additional_text_edits = {{{{1, 0}, {1, 1}}, ""}, {{{1, 0}, {1, 0}}, "A"}},
  }}));
  ui.PressKey(Key::Enter);
  REQUIRE(editor.GetDocument()->GetText() == "a\rAfn(x)");
  CHECK(editor.GetSelectedText() == "x");
  REQUIRE(editor.Undo());
  CHECK(editor.GetDocument()->GetText() == "a\rb\npr");
}

TEST_CASE("Snippet completion at the caret preserves selection replacement and empty tab stops",
          "[ui][completion][snippet]") {
  const ce::EditorController editor;
  const TestApplication app([&] { return ce::CodeEditor(editor, {.document = "a\rpr\nnext"}); });
  UiTest ui(app.app);
  ui.TapAt({80, 12});
  const ce::TextRange prefix{{1, 0}, {1, 2}};
  SECTION("a nonempty snippet replaces the selection between CR and LF") {
    REQUIRE(editor.SetSelection(prefix));
    REQUIRE(editor.ShowCompletionItems({{
        .label = "fn", .insert_text = "fn(${1:x})$0", .insert_text_format = ce::InsertTextFormat::Snippet,
    }}));
    ui.PressKey(Key::Enter);
    REQUIRE(editor.GetDocument()->GetText() == "a\rfn(x)\nnext");
    CHECK(editor.GetSelectedText() == "x");
    REQUIRE(editor.Undo());
    CHECK(editor.GetDocument()->GetText() == "a\rpr\nnext");
    CHECK(editor.GetSelection() == prefix);
  }
  SECTION("a tab stop without text does not create history") {
    REQUIRE(editor.SetCursorPosition(prefix.end));
    REQUIRE(editor.ShowCompletionItems({{
        .label = "field", .insert_text = "$1$0", .insert_text_format = ce::InsertTextFormat::Snippet,
    }}));
    ui.PressKey(Key::Enter);
    CHECK(editor.IsInLinkedEditing());
    CHECK(editor.GetCursorPosition() == prefix.end);
    CHECK(editor.GetDocument()->GetText() == "a\rpr\nnext");
    CHECK_FALSE(editor.CanUndo());
  }
}

TEST_CASE("Invalid runtime settings leave the mounted editor and its history unchanged", "[ui][settings]") {
  const ce::EditorController editor;
  const TestApplication app([&] { return ce::CodeEditor(editor, {.document = "abc"}); });
  UiTest ui(app.app);
  ui.Pump();
  REQUIRE(editor.InsertText("prefix "));
  const auto handle = *editor.GetSettings();
  const auto original = *handle.Get();
  auto invalid = original;
  invalid.read_only = true;
  SECTION("Zero tab width") { invalid.tab_size = 0; }
  SECTION("Nonfinite scale") { invalid.scale = std::numeric_limits<float>::quiet_NaN(); }
  SECTION("Negative refresh interval") { invalid.decoration_scroll_refresh_min_interval_ms = -1; }
  REQUIRE_THROWS_AS(handle.Apply(invalid), std::invalid_argument);
  ui.Pump();
  REQUIRE(handle.Get() == original);
  REQUIRE(editor.GetDocument()->GetText() == "prefix abc");
  REQUIRE(editor.GetCursorPosition() == ce::TextPosition{0, 7});
  REQUIRE(editor.Undo());
  REQUIRE(editor.GetDocument()->GetText() == "abc");
  REQUIRE_FALSE(editor.CanUndo());
}

TEST_CASE("Language indentation overrides take precedence and fall back to editor settings", "[ui][settings]") {
  const ce::EditorController editor;
  const TestApplication app([&] {
    return ce::CodeEditor(editor, {.document = "x\nx\nx", .settings = {.tab_size = 4, .insert_spaces = true}});
  });
  UiTest ui(app.app);
  ui.TapAt({80, 12});
  ce::LanguageConfiguration language{.language_id = "custom", .tab_size = 2};
  REQUIRE(editor.SetLanguageConfiguration(language));
  REQUIRE(editor.SetCursorPosition({0, 1}));
  ui.PressKey(Key::Tab);
  REQUIRE(editor.GetDocument()->GetLineText(0) == "x ");

  language.insert_spaces = false;
  REQUIRE(editor.SetLanguageConfiguration(language));
  REQUIRE(editor.SetCursorPosition({1, 1}));
  ui.PressKey(Key::Tab);
  REQUIRE(editor.GetDocument()->GetLineText(1) == "x\t");

  REQUIRE(editor.SetLanguageConfiguration(std::nullopt));
  REQUIRE_FALSE(editor.GetLanguageConfiguration());
  REQUIRE(editor.SetCursorPosition({2, 1}));
  ui.PressKey(Key::Tab);
  REQUIRE(editor.GetDocument()->GetText() == "x \nx\t\nx   ");
  REQUIRE(editor.GetCursorPosition() == ce::TextPosition{2, 4});
}

TEST_CASE("Custom bracket matching and automatic closing can be toggled independently", "[ui][settings]") {
  const ce::EditorController editor;
  const TestApplication app([&] { return ce::CodeEditor(editor, {.document = ""}); });
  UiTest ui(app.app);
  ui.Pump();
  const std::vector<ce::BracketPair> angles{{U'<', U'>'}};
  ce::LanguageConfiguration language{.language_id = "markup", .brackets = angles, .auto_closing_pairs = angles};
  REQUIRE(editor.SetLanguageConfiguration(language));
  REQUIRE(editor.InsertText("<"));
  ui.Pump();
  REQUIRE(editor.GetDocument()->GetText() == "<>");
  REQUIRE(editor.GetCursorPosition() == ce::TextPosition{0, 1});
  const auto highlighted = ui.CaptureSnapshot();

  language.brackets = std::vector<ce::BracketPair>{};
  REQUIRE(editor.SetLanguageConfiguration(language));
  ui.Pump();
  REQUIRE(ui.CaptureSnapshot() != highlighted);
  language.brackets = angles;
  language.auto_closing_pairs = std::vector<ce::BracketPair>{};
  REQUIRE(editor.SetLanguageConfiguration(language));
  ui.Pump();
  REQUIRE(ui.CaptureSnapshot() == highlighted);
  REQUIRE(editor.SetCursorPosition({0, 2}));
  REQUIRE(editor.InsertText("<"));
  REQUIRE(editor.GetDocument()->GetText() == "<><");
  REQUIRE(editor.GetCursorPosition() == ce::TextPosition{0, 3});
}

TEST_CASE("ReplaceAll publishes only the net scroll change for a decoration family", "[ui][decoration][scroll]") {
  struct Provider final : ce::DecorationProvider {
    std::optional<ce::DecorationReceiver> latest;
    ce::IntRange last_visible;
    std::set<ce::DecorationType> GetCapabilities() const override {
      return {ce::DecorationType::CodeLens, ce::DecorationType::PhantomText, ce::DecorationType::Link};
    }
    Task<void> ProvideDecorations(ce::DecorationContext context, ce::DecorationReceiver receiver) override {
      latest = std::move(receiver);
      last_visible = context.visible_line_range;
      co_return;
    }
  };
  const auto provider = std::make_shared<Provider>();
  const bool lens = GENERATE(true, false);
  const ce::EditorController editor;
  std::vector<double> events;
  const TestApplication app([&] {
    return ce::CodeEditor(editor, {.document = "abc" + std::string(99, '\n'), .decoration_providers = {provider}})
        .On<ce::EditorEvents::ScrollChanged>([&](const auto& event) { events.push_back(event.scroll_y); });
  });
  UiTest ui(app.app, {.viewport = {360, 180}});
  ui.PumpUntil([&] { return provider->latest.has_value(); });
  {
    auto initial = LinkUpdate("initial");
    if (lens) {
      initial.code_lens_items.mode = ce::ApplyMode::ReplaceAll;
      initial.code_lens_items.values[0].push_back({0, "run", "Run"});
    } else {
      initial.phantom_texts.mode = ce::ApplyMode::ReplaceAll;
      initial.phantom_texts.values[0].push_back({0, "a\nb"});
    }
    REQUIRE(provider->latest->Accept(std::move(initial)));
    ui.PumpUntil([&] { return editor.GetLinkTargetAt({0, 0}) == "initial"; });
  }
  provider->latest.reset();
  REQUIRE(editor.ScrollToLine(50, ce::ScrollBehavior::GOTO_TOP));
  ui.PumpUntil([&] { return provider->latest.has_value() && provider->last_visible.contains(50); });
  const auto before = editor.GetScrollMetrics();
  const auto row = editor.GetPositionRect({50, 0});
  REQUIRE(before);
  REQUIRE(row);
  auto publish = [&](const std::string& name, std::initializer_list<size_t> lines) {
    events.clear();
    auto update = LinkUpdate(name);
    if (lens) {
      update.code_lens_items.mode = ce::ApplyMode::ReplaceAll;
      for (auto line : lines) update.code_lens_items.values[line].push_back({0, "run", "Run"});
    } else {
      update.phantom_texts.mode = ce::ApplyMode::ReplaceAll;
      for (auto line : lines) update.phantom_texts.values[line].push_back({0, "a\nb"});
    }
    REQUIRE(provider->latest->Accept(std::move(update)));
    ui.PumpUntil([&] { return editor.GetLinkTargetAt({0, 0}) == name; });
    CHECK(editor.GetPositionRect({50, 0})->y == Catch::Approx(row->y).margin(0.01));
  };
  publish("same", {0});
  CHECK(events.empty());
  publish("move", {4});
  CHECK(events.empty());
  publish("add", {4, 8});
  REQUIRE(events.size() == 1);
  CHECK(events.back() == Catch::Approx(before->scroll_y + row->height));
  publish("empty", {});
  REQUIRE(events.size() == 1);
  CHECK(events.back() == Catch::Approx(before->scroll_y - row->height));
}

TEST_CASE("CodeLens updates preserve visible text and report the adjusted scroll once", "[ui][layout][scroll]") {
  const ce::EditorController editor;
  const auto lenses = std::make_shared<ce::PushDecorationProvider>(
      std::set<ce::DecorationType>{ce::DecorationType::CodeLens});
  std::vector<double> events;
  const TestApplication app([&] {
    return ce::CodeEditor(editor, {.document = std::string(99, '\n'), .decoration_providers = {lenses}})
        .On<ce::EditorEvents::ScrollChanged>([&](const auto& event) { events.push_back(event.scroll_y); });
  });
  UiTest ui(app.app, {.viewport = {360, 180}});
  ui.Pump();
  REQUIRE(editor.ScrollToLine(50, ce::ScrollBehavior::GOTO_TOP));
  ui.Pump();
  const auto before = editor.GetScrollMetrics();
  const auto row = editor.GetPositionRect({50, 0});
  REQUIRE(before);
  REQUIRE(row);
  events.clear();
  ce::DecorationResult update;
  update.code_lens_items.values[5] = {{0, "test", "Test"}};
  lenses->Publish(std::move(update));
  ui.Pump();
  REQUIRE(events.size() == 1);
  CHECK(events.front() == Catch::Approx(before->scroll_y + row->height));
  CHECK(editor.GetPositionRect({50, 0})->y == Catch::Approx(row->y).margin(0.01));
  lenses->Clear();
  ui.Pump();
  ui.Pump();
  REQUIRE(events.size() == 2);
  CHECK(events.back() == Catch::Approx(before->scroll_y));
  CHECK(editor.GetScrollMetrics()->scroll_y == events.back());
}

TEST_CASE("A late wrap measurement publishes the corrected end position only once", "[ui][layout][scroll]") {
  const ce::EditorController editor;
  const auto decorations = std::make_shared<ce::PushDecorationProvider>(
      std::set<ce::DecorationType>{ce::DecorationType::FoldRegion, ce::DecorationType::IndentGuide});
  std::vector<double> events;
  std::string text;
  for (int i = 0; i < 20; ++i) text += std::string(400, 'W') + "\n";
  text += std::string(80, '\n');
  const TestApplication app([&] {
    return ce::CodeEditor(editor, {
        .document = text,
        .settings = {.fold_arrow_mode = ce::FoldArrowMode::AUTO, .wrap_mode = ce::WrapMode::CHAR_BREAK},
        .decoration_providers = {decorations},
    })
        .On<ce::EditorEvents::ScrollChanged>([&](const auto& event) { events.push_back(event.scroll_y); });
  });
  UiTest ui(app.app, {.viewport = {260, 180}});
  ui.Pump();
  ce::DecorationResult folds;
  folds.fold_regions.values = {{60, 70, false}};
  decorations->Publish(std::move(folds));
  for (size_t line = 0; line < 20; ++line) REQUIRE(editor.GetPositionRect({line, 0}));
  REQUIRE(editor.SetCursorPosition({99, 0}));
  const double end = editor.GetScrollMetrics()->max_scroll_y;
  REQUIRE(editor.SetScroll(0, end));
  ui.Pump();
  events.clear();
  decorations->Clear();
  ui.Pump();
  for (size_t line = 0; line < 20; ++line) REQUIRE(editor.GetPositionRect({line, 0}));
  REQUIRE(editor.GetScrollMetrics()->max_scroll_y < end);
  CHECK(events.empty());
  decorations->Clear();
  ui.Pump();
  ui.Pump();
  REQUIRE(events.size() == 1);
  // Force another model rebuild at the corrected limit.
  decorations->Clear();
  ui.Pump();
  ui.Pump();
  REQUIRE(events.size() == 1);
  CHECK(events.front() == editor.GetScrollMetrics()->max_scroll_y);
  CHECK(editor.GetScrollMetrics()->scroll_y == events.front());
  CHECK_FALSE(editor.GetVisibleLineRange().isEmpty());
}

TEST_CASE("ScrollToLine aligns a target row and clamps lines past the document end", "[ui][navigation]") {
  const ce::EditorController editor;
  std::string text = "row";
  for (int i = 1; i < 100; ++i) text += "\nrow";
  const TestApplication app([&] { return ce::CodeEditor(editor, {.document = text}); });
  UiTest ui(app.app, {.viewport = {360, 180}});
  ui.Pump();
  const auto align = [&](ce::ScrollBehavior behavior, float fraction) {
    REQUIRE(editor.ScrollToLine(50, behavior));
    ui.Pump();
    const auto rect = editor.GetPositionRect({50, 0});
    REQUIRE(rect);
    const float height = editor.GetScrollMetrics()->viewport_size.height;
    REQUIRE(rect->y == Catch::Approx((height - rect->height) * fraction).margin(0.1));
    REQUIRE(editor.GetVisibleLineRange().contains(50));
    REQUIRE(editor.GetCursorPosition() == ce::TextPosition{0, 0});
  };
  align(ce::ScrollBehavior::GOTO_TOP, 0.0F);
  align(ce::ScrollBehavior::GOTO_CENTER, 0.5F);
  align(ce::ScrollBehavior::GOTO_BOTTOM, 1.0F);
  REQUIRE(editor.ScrollToLine(999, ce::ScrollBehavior::GOTO_BOTTOM));
  ui.Pump();
  REQUIRE(editor.GetVisibleLineRange().contains(99));
  const auto last = editor.GetPositionRect({99, 0});
  REQUIRE(last);
  REQUIRE(last->y + last->height == Catch::Approx(editor.GetScrollMetrics()->viewport_size.height).margin(0.1));
}

TEST_CASE("A very large navigation column clamps to the line end without wrapping", "[ui][ide][navigation]") {
  const ce::EditorController editor;
  const TestApplication app([&] { return ce::CodeEditor(editor, {.document = "head\nfn();"}); });
  UiTest ui(app.app);
  ui.Pump();
  const auto column = std::numeric_limits<std::size_t>::max() / 2 + 1;
  REQUIRE(editor.GotoPosition({1, column}));
  CHECK(editor.GetCursorPosition() == ce::TextPosition{1, 5});
  REQUIRE(editor.InsertText("!"));
  CHECK(editor.GetDocument()->GetText() == "head\nfn();!");
  REQUIRE(editor.Undo());
  CHECK(editor.GetDocument()->GetText() == "head\nfn();");
}

TEST_CASE("GotoPosition clears the selection and reveals offscreen and clamped targets", "[ui][navigation]") {
  const ce::EditorController editor;
  const std::string text = "first" + std::string(100, '\n') + std::string(240, 'x');
  const TestApplication app([&] {
    return ce::CodeEditor(editor, {.document = text, .settings = {.gutter_sticky = true}});
  });
  UiTest ui(app.app, {.viewport = {320, 120}});
  ui.Pump();
  const float padding = editor.GetSettings()->Get()->content_start_padding;
  REQUIRE(editor.SetSelection({{0, 0}, {0, 3}}));
  const auto go = [&](ce::TextPosition requested, ce::TextPosition expected) {
    CAPTURE(requested.line, requested.column);
    REQUIRE(editor.GotoPosition(requested));
    ui.Pump();
    REQUIRE_FALSE(editor.GetSelection());
    REQUIRE(editor.GetCursorPosition() == expected);
    const auto rect = editor.GetCursorRect();
    const auto metrics = editor.GetScrollMetrics();
    REQUIRE(rect);
    REQUIRE(metrics);
    const float gutter_edge = metrics->text_area_x - padding;
    REQUIRE(rect->x >= gutter_edge - 0.1F);
    REQUIRE(rect->x + rect->width <= metrics->viewport_size.width + 0.1F);
    REQUIRE(rect->y >= -0.1F);
    REQUIRE(rect->y + rect->height <= metrics->viewport_size.height + 0.1F);
  };
  go({100, 200}, {100, 200});
  REQUIRE(editor.GetScrollMetrics()->scroll_x > 0);
  REQUIRE(editor.GetScrollMetrics()->scroll_y > 0);
  go({999, 999}, {100, 240});
  go({0, 0}, {0, 0});
}

TEST_CASE("Loading a document resets editing state but retains session settings and providers", "[ui][session]") {
  const ce::EditorController editor;
  const auto provider = std::make_shared<LinkProvider>();
  std::string original;
  for (int i = 0; i < 100; ++i) original += "line\n";
  const TestApplication app([&] {
    return ce::CodeEditor(editor, {.document = original, .decoration_providers = {provider}});
  });
  UiTest ui(app.app, {.viewport = {320, 120}});
  ui.PumpUntil([&] { return provider->latest.has_value(); });
  const auto settings = *editor.GetSettings();
  auto config = *settings.Get();
  config.tab_size = 8;
  REQUIRE(settings.Apply(config));
  REQUIRE(editor.ApplyTheme(ce::EditorTheme::Light()));
  REQUIRE(editor.GotoPosition({60, 0}));
  REQUIRE(editor.InsertSnippet("${1:word} $0"));
  REQUIRE(editor.Search({.pattern = "word"}));
  ui.Pump();
  REQUIRE(editor.GetSearchState()->match_count == 1);
  REQUIRE(editor.IsInLinkedEditing());
  REQUIRE(editor.GetSelectedText() == "word");
  REQUIRE(editor.GetScrollMetrics()->scroll_y > 0);
  REQUIRE(editor.CanUndo());

  provider->latest.reset();
  REQUIRE(editor.LoadDocument(ce::Document("fresh")));
  ui.PumpUntil([&] { return provider->latest.has_value(); });
  REQUIRE(provider->last_context.document.GetText() == "fresh");
  REQUIRE(settings.Get()->tab_size == 8);
  REQUIRE(editor.GetTheme() == ce::EditorTheme::Light());
  REQUIRE(editor.GetSearchState()->status == ce::SearchStatus::INACTIVE);
  REQUIRE_FALSE(editor.ReplaceAllSearchMatches("stale"));
  REQUIRE_FALSE(editor.IsInLinkedEditing());
  REQUIRE_FALSE(editor.GetSelection());
  REQUIRE(editor.GetCursorPosition() == ce::TextPosition{0, 0});
  REQUIRE(editor.GetScrollMetrics()->scroll_y == 0);
  REQUIRE_FALSE(editor.CanUndo());
  REQUIRE_FALSE(editor.CanRedo());
  REQUIRE(editor.GetDocument()->GetText() == "fresh");
}

TEST_CASE("Pending key chords do not cross a document or key map change", "[ui][session][keymap]") {
  const ce::EditorController editor;
  const ce::KeyBinding binding{{ce::KeyModifier::CTRL, ce::KeyCode::K}, {ce::KeyModifier::CTRL, ce::KeyCode::D}};
  const auto keys = std::make_shared<ce::EditorKeyMap>();
  keys->RegisterCommand(binding, [](const auto&, const auto& target) { target.InsertText("!"); });
  const TestApplication app([&] {
    return ce::CodeEditor(editor, {
        .document = "first", .core_options = {.key_chord_timeout_ms = 60000}, .key_map = keys,
    });
  });
  UiTest ui(app.app);
  ui.TapAt({80, 12});
  REQUIRE(editor.SetCursorPosition({0, 0}));
  ui.PressKey(Key::K, {.control = true});
  REQUIRE(editor.GetDocument()->GetText() == "first");
  std::string document = "first";
  std::string prefix = "!";
  SECTION("Load another document") {
    document = "second";
    REQUIRE(editor.LoadDocument(ce::Document(document)));
  }
  SECTION("Replace the key map") {
    ce::EditorKeyMap replacement;
    replacement.RegisterCommand(binding, [](const auto&, const auto& target) { target.InsertText("?"); });
    REQUIRE(editor.SetKeyMap(std::move(replacement)));
    prefix = "?";
  }
  ui.Pump();
  ui.PressKey(Key::D, {.control = true});
  const auto after_suffix = editor.GetDocument()->GetText();
  CHECK(after_suffix == document);
  CHECK_FALSE(editor.CanUndo());

  REQUIRE(editor.SetCursorPosition({0, 0}));
  ui.PressKey(Key::K, {.control = true});
  ui.PressKey(Key::D, {.control = true});
  REQUIRE(editor.GetDocument()->GetText() == prefix + after_suffix);
}

TEST_CASE("ClearSearch releases the active match but preserves an unrelated selection", "[ui][search]") {
  const bool manual = GENERATE(false, true);
  CAPTURE(manual);
  const ce::EditorController editor;
  std::vector<ce::SelectionChangedEvent> selections;
  const TestApplication app([&] {
    return ce::CodeEditor(editor, {.document = "foo x foo"})
        .On<ce::EditorEvents::SelectionChanged>([&](const auto& event) { selections.push_back(event); });
  });
  UiTest ui(app.app);
  ui.Pump();
  REQUIRE(editor.Search({.pattern = "foo"}));
  REQUIRE(editor.FindNextSearchMatch());
  REQUIRE(editor.GetSelection() == ce::TextRange{{0, 6}, {0, 9}});
  const ce::TextRange other{{0, 4}, {0, 5}};
  if (manual) REQUIRE(editor.SetSelection(other));
  const auto before = selections.size();
  REQUIRE(editor.ClearSearch());
  const auto state = *editor.GetSearchState();
  REQUIRE(state.status == ce::SearchStatus::INACTIVE);
  REQUIRE(state.match_count == 0);
  REQUIRE_FALSE(state.has_current_match);
  REQUIRE_FALSE(editor.FindNextSearchMatch());
  if (manual) {
    REQUIRE(editor.GetSelection() == other);
    REQUIRE(editor.GetSelectedText() == "x");
    REQUIRE(selections.size() == before);
  } else {
    REQUIRE_FALSE(editor.GetSelection());
    REQUIRE(selections.size() == before + 1);
    REQUIRE_FALSE(selections.back().has_selection);
    REQUIRE_FALSE(selections.back().selection);
  }
}

TEST_CASE("A newline provider can explicitly suppress inherited indentation", "[ui][newline]") {
  const ce::EditorController editor;
  const auto action = std::make_shared<NewLineSource>(ce::NewLineAction{"\n"});
  const TestApplication app([&] {
    return ce::CodeEditor(editor, {
        .document = "  end", .settings = {.auto_indent_mode = ce::AutoIndentMode::KEEP_INDENT},
        .newline_action_providers = {action},
    });
  });
  UiTest ui(app.app);
  ui.TapAt({80, 12});
  REQUIRE(editor.SetCursorPosition({0, 5}));
  ui.PressKey(Key::Enter);
  CHECK(editor.GetDocument()->GetText() == "  end\n");
  REQUIRE(editor.Undo());
  CHECK(editor.GetDocument()->GetText() == "  end");
}

TEST_CASE("CodeEditor routes custom chords, newline providers, folds and search through the mounted session") {
  const ce::EditorController editor;
  const auto skip = std::make_shared<NewLineSource>(std::nullopt);
  const auto action = std::make_shared<NewLineSource>(ce::NewLineAction{"\nextra"});
  const auto key_map = std::make_shared<ce::EditorKeyMap>(ce::EditorKeyMap::VSCode());
  unsigned invoked = 0;
  key_map->RegisterCommand({{ce::KeyModifier::CTRL, ce::KeyCode::K}, {ce::KeyModifier::CTRL, ce::KeyCode::C}},
                           [&](const auto&, const auto& controller) {
    ++invoked;
    controller.InsertText("!");
  });
  const TestApplication app([&] {
    return ce::CodeEditor(editor, {
        .document = "first\nword\nend", .key_map = key_map, .newline_action_providers = {skip, action},
    });
  });
  UiTest ui(app.app);
  ui.TapAt({80, 12});
  editor.SetCursorPosition({0, 0});
  ui.PressKey(Key::K, {.control = true});
  ui.PressKey(Key::C, {.control = true});
  REQUIRE(invoked == 1);
  REQUIRE(editor.GetDocument()->GetText() == "!first\nword\nend");

  ui.PressKey(Key::Enter);
  REQUIRE(skip->last_context->column == 1);
  REQUIRE(action->last_context->line_text == "!first");
  REQUIRE(editor.GetDocument()->GetText() == "!\nextrafirst\nword\nend");
  const auto folds = std::make_shared<ce::PushDecorationProvider>(
      std::set<ce::DecorationType>{ce::DecorationType::FoldRegion});
  REQUIRE(editor.AddDecorationProvider(folds));
  ce::DecorationResult fold_result;
  fold_result.fold_regions.values = {{1, 3}};
  folds->Publish(std::move(fold_result));
  REQUIRE(editor.FoldAt(1));
  REQUIRE_FALSE(editor.IsLineVisible(2));
  REQUIRE(editor.UnfoldAt(1));
  REQUIRE(editor.IsLineVisible(2));

  REQUIRE(editor.Search({.pattern = "word"}));
  REQUIRE(editor.FindNextSearchMatch());
  REQUIRE(editor.GetSelectedText() == "word");
  REQUIRE(editor.ReplaceCurrentSearchMatch("changed"));
  REQUIRE(editor.GetDocument()->GetLineText(2) == "changed");
}

TEST_CASE("CodeEditor reports wheel, inline suggestion and context menu actions on the mounted view") {
  const ce::EditorController editor;
  std::string text = "first";
  for (int i = 0; i < 60; ++i) text += "\nline";
  unsigned scroll_events = 0;
  unsigned accepted = 0;
  unsigned dismissed = 0;
  std::optional<ce::ContextMenuRequest> requested;
  std::optional<ce::ContextMenuItemClickEvent> selected;
  const TestApplication app([&] {
    return ce::CodeEditor(editor, {.document = text})
        .On<ce::EditorEvents::ScrollChanged>([&](const auto&) { ++scroll_events; })
        .On<ce::EditorEvents::InlineSuggestionAccepted>([&](const auto&) { ++accepted; })
        .On<ce::EditorEvents::InlineSuggestionDismissed>([&](const auto&) { ++dismissed; })
        .On<ce::EditorEvents::ContextMenuItemClicked>([&](const auto& event) { selected = event; });
  });
  UiTest ui(app.app, {.viewport = {400, 240}});
  ui.TapAt({80, 10}, {.device_kind = PointerDeviceKind::Mouse});
  REQUIRE(editor.SetCursorPosition({0, 5}));
  REQUIRE(editor.ShowInlineSuggestion({0, 5, " suffix"}));
  REQUIRE(ui.SendScroll({.position = {110, 40}, .delta_y = 120}).y > 0);
  ui.Pump();
  REQUIRE(scroll_events > 0);
  REQUIRE(editor.IsInlineSuggestionShowing());
  ui.PressKey(Key::Tab);
  REQUIRE(editor.GetDocument()->GetLineText(0) == "first suffix");
  REQUIRE(accepted == 1);
  REQUIRE(dismissed == 0);

  REQUIRE(editor.ShowInlineSuggestion({0, 12, " more"}));
  ui.PressKey(Key::Escape);
  REQUIRE_FALSE(editor.IsInlineSuggestionShowing());
  REQUIRE(accepted == 1);
  REQUIRE(dismissed == 1);

  REQUIRE(editor.SetContextMenuItemProvider([&](const ce::ContextMenuRequest& request) {
    requested = request;
    return std::vector<ce::ContextMenuSection>{{{{"custom", "Custom action"}}}};
  }));
  const Point location{100, 65};
  ui.SendPointer({.type = PointerEventType::Down, .pointer_id = 7, .position = location,
                  .changed_button = PointerButton::Secondary, .pressed_buttons = PointerButton::Secondary});
  ui.SendPointer({.type = PointerEventType::Up, .pointer_id = 7, .position = location,
                  .changed_button = PointerButton::Secondary});
  ui.Pump();
  REQUIRE(requested);
  REQUIRE(requested->trigger_kind == ce::ContextMenuTriggerKind::RightClick);
  REQUIRE(requested->location_in_editor == location);
  ui.Find(UiSelector::Text("Custom action")).Tap();
  REQUIRE(selected);
  REQUIRE(selected->item.id == "custom");
  REQUIRE(selected->request.location_in_editor == location);
}

TEST_CASE("CodeEditor draws hover underlines for links and CodeLens") {
  const ce::EditorController editor;
  auto theme = ce::EditorTheme::Light();
  theme.link_active_color = theme.link_color;
  theme.code_lens_active_color = theme.code_lens_color;
  const TestApplication app([&] {
    return ce::CodeEditor(editor, {.document = std::string("Link target\nCodeLens target"), .theme = theme});
  });
  UiTest ui(app.app, {.viewport = {400, 240}});
  const auto decorations = std::make_shared<ce::PushDecorationProvider>(
      std::set<ce::DecorationType>{ce::DecorationType::Link, ce::DecorationType::CodeLens});
  REQUIRE(editor.AddDecorationProvider(decorations));
  ce::DecorationResult result;
  result.links.values[0] = {{0, 4, "https://example.com"}};
  result.code_lens_items.values[1] = {{0, "run_target", "Run"}};
  decorations->Publish(std::move(result));
  ui.Pump();
  ui.TapAt({200, 100}, {.device_kind = PointerDeviceKind::Mouse});

  const auto link = editor.GetPositionRect({0, 0});
  const auto code = editor.GetPositionRect({1, 0});
  REQUIRE(link);
  REQUIRE(code);
  const auto hover = [&](Point point) {
    ui.SendPointer({.type = PointerEventType::Move, .pointer_id = 1,
                    .position = point, .device_kind = PointerDeviceKind::Mouse});
    ui.Pump();
  };
  hover({link->x + 2.0F, link->y + link->height * 0.5F});
  const auto idle = ui.CaptureSnapshot();
  ui.SendKey({.type = KeyEventType::Down, .key = Key::ControlLeft, .modifiers = {.control = true}});
  ui.Pump();
  REQUIRE(ui.CaptureSnapshot() != idle);
  ui.SendKey({.type = KeyEventType::Up, .key = Key::ControlLeft});
  ui.Pump();
  REQUIRE(ui.CaptureSnapshot() == idle);

  hover({code->x + 2.0F, code->y - code->height * 0.5F});
  REQUIRE(ui.CaptureSnapshot() != idle);
  hover({200.0F, 100.0F});
  REQUIRE(ui.CaptureSnapshot() == idle);
}

TEST_CASE("Read-only mode rejects edits without consuming either history stack", "[ui][session][undo]") {
  const ce::EditorController editor;
  unsigned changes = 0;
  const TestApplication app([&] {
    return ce::CodeEditor(editor, {.document = "end"})
        .On<ce::EditorEvents::TextChanged>([&](const auto&) { ++changes; });
  });
  UiTest ui(app.app);
  ui.Pump();
  REQUIRE(editor.InsertText("one "));
  REQUIRE(editor.InsertText("two "));
  REQUIRE(editor.Undo());
  REQUIRE(editor.CanUndo());
  REQUIRE(editor.CanRedo());
  const auto handle = *editor.GetSettings();
  auto settings = *handle.Get();
  settings.read_only = true;
  REQUIRE(handle.Apply(settings));
  const ce::TextRange selection{{0, 0}, {0, 3}};
  REQUIRE(editor.SetSelection(selection));
  const auto before = changes;
  CHECK_FALSE(editor.InsertText("x"));
  CHECK_FALSE(editor.ReplaceText(selection, "x"));
  CHECK_FALSE(editor.DeleteText(selection));
  CHECK_FALSE(editor.ApplyTextEdits({{selection, "x"}}));
  CHECK_FALSE(editor.InsertSnippet("${1:x}$0"));
  CHECK_FALSE(editor.Undo());
  CHECK_FALSE(editor.Redo());
  CHECK_FALSE(editor.IsInLinkedEditing());
  CHECK(editor.GetSelection() == selection);
  CHECK(editor.GetDocument()->GetText() == "one end");
  CHECK(changes == before);

  settings.read_only = false;
  REQUIRE(handle.Apply(settings));
  REQUIRE(editor.Redo());
  REQUIRE(editor.GetDocument()->GetText() == "one two end");
  REQUIRE(editor.Undo());
  REQUIRE(editor.Undo());
  REQUIRE(editor.GetDocument()->GetText() == "end");
}

TEST_CASE("Switching to read-only dismisses suggestions and cancels pending completions", "[ui][session][completion]") {
  const ce::EditorController editor;
  const auto source = std::make_shared<PendingCompletionSource>();
  unsigned dismissed = 0;
  const TestApplication app([&] {
    return ce::CodeEditor(editor, {.document = "ab", .completion_providers = {source}})
        .On<ce::EditorEvents::InlineSuggestionDismissed>([&](const auto&) { ++dismissed; });
  });
  UiTest ui(app.app);
  ui.TapAt({80, 12});
  REQUIRE(editor.SetCursorPosition({0, 2}));
  SECTION("Pending callback") {
    REQUIRE(editor.TriggerCompletion());
    ui.PumpUntil([&] { return source->requests.size() == 1; });
  }
  SECTION("Visible completion popup") {
    REQUIRE(editor.ShowCompletionItems({{.label = "candidate"}}));
    ui.PumpUntil([&] { return ui.Find(UiSelector::Text("candidate")).Exists(); });
  }
  SECTION("Inline suggestion") {
    REQUIRE(editor.ShowInlineSuggestion({0, 2, " suffix"}));
    REQUIRE(editor.IsInlineSuggestionShowing());
  }
  const auto was_inline = editor.IsInlineSuggestionShowing();
  const auto handle = *editor.GetSettings();
  auto settings = *handle.Get();
  settings.read_only = true;
  REQUIRE(handle.Apply(settings));
  if (!source->requests.empty()) source->requests.front().reply.Complete({.items = {{.label = "candidate"}}});
  ui.Pump();
  ui.Pump();
  ui.PumpUntil([&] { return !ui.Find(UiSelector::Text("candidate")).Exists(); });
  CHECK_FALSE(ui.Find(UiSelector::Text("candidate")).Exists());
  CHECK_FALSE(editor.IsInlineSuggestionShowing());
  CHECK(dismissed == (was_inline ? 1U : 0U));
  CHECK_FALSE(editor.TriggerCompletion());
  CHECK_FALSE(editor.ShowInlineSuggestion({0, 2, "late"}));
  ui.PressKey(Key::Tab);
  REQUIRE(editor.GetDocument()->GetText() == "ab");
  REQUIRE_FALSE(editor.CanUndo());
}

TEST_CASE("CodeEditor settles composition when settings switch to read-only") {
  const ce::EditorController editor;
  const TestApplication app([&] { return ce::CodeEditor(editor, {.document = "end"}); });
  UiTest ui(app.app);
  ui.TapAt({85, 12});
  const auto active = ui.ActiveTextInput();
  REQUIRE(active);
  const TextInputCommand update{.kind = TextInputCommandKind::UpdateComposition,
                                .target = huxerui::TextRange{0, 0}, .text = "pre"};
  REQUIRE(ui.SendTextInput({active->session_id, {update}}).result_code == TextInputResultCode::Ok);
  REQUIRE(ui.ActiveTextInput()->composition == huxerui::TextRange{0, 3});

  const auto handle = *editor.GetSettings();
  auto settings = *handle.Get();
  settings.read_only = true;
  REQUIRE(handle.Apply(settings));
  ui.Pump();
  REQUIRE_FALSE(ui.ActiveTextInput());
  REQUIRE(editor.GetDocument()->GetText() == "preend");
  REQUIRE_FALSE(editor.InsertText("x"));
  REQUIRE(ui.SendTextInput({active->session_id, {update}}).result_code == TextInputResultCode::SessionMismatch);

  settings.read_only = false;
  REQUIRE(handle.Apply(settings));
  ui.Pump();
  REQUIRE(ui.ActiveTextInput());
  REQUIRE(ui.ActiveTextInput()->session_id != active->session_id);
  REQUIRE_FALSE(ui.ActiveTextInput()->composition);
}

#if defined(_WIN32)
TEST_CASE("Desktop selection endpoints allow clicks on the next line") {
  const ce::EditorController editor;
  const TestApplication app([&] { return ce::CodeEditor(editor, {.document = "alpha beta\nsecond line"}); });
  UiTest ui(app.app);
  ui.Pump();

  REQUIRE(editor.SetSelection({{0, 0}, {0, 5}}));
  ui.Pump();
  REQUIRE(editor.GetSelectedText() == "alpha");
  const auto endpoint = editor.GetPositionRect({0, 5});
  const auto next_line = editor.GetPositionRect({1, 0});
  REQUIRE(endpoint);
  REQUIRE(next_line);

  ui.TapAt({endpoint->x + 2.0F, next_line->y + next_line->height / 2.0F}, {.device_kind = PointerDeviceKind::Mouse});
  REQUIRE_FALSE(editor.GetSelection());
  const auto caret = editor.GetCursorPosition();
  REQUIRE(caret);
  REQUIRE(caret->line == 1);
}
#endif

TEST_CASE("Touch selection shows an editor-owned menu and delivers custom actions") {
  const ce::EditorController editor;
  std::optional<ce::SelectionMenuItemClickEvent> selected;
  const TestApplication app([&] {
    return ce::CodeEditor(editor, {.document = "alpha beta"})
        .On<ce::EditorEvents::SelectionMenuItemClicked>([&](const auto& event) { selected = event; });
  });
  UiTest ui(app.app, {.viewport = {420, 250}});
  ui.Pump();
  REQUIRE(editor.SetSelectionMenuItemProvider([](const ce::TextRange&) {
    return std::vector<ce::SelectionMenuItem>{{"custom", "Touch action"}};
  }));
  const auto position = editor.GetPositionRect({0, 2});
  REQUIRE(position);
  const Point touch{position->x, position->y + position->height / 2};
  ui.TapAt(touch);
  ui.TapAt(touch);
  ui.PumpUntil([&] { return ui.Find(UiSelector::Text("Touch action")).Exists(); });
  REQUIRE(editor.GetSelectedText() == "alpha");
  ui.Find(UiSelector::Text("Touch action")).Tap();
  REQUIRE(selected);
  REQUIRE(selected->item.id == "custom");
  ui.PumpUntil([&] { return !ui.Find(UiSelector::Text("Touch action")).Exists(); });
  REQUIRE_FALSE(ui.Find(UiSelector::Text("Touch action")).Exists());
}

TEST_CASE("CodeEditor delivers string IDs for CodeLens clicks and updates inline diff rendering") {
  const ce::EditorController editor;
  std::optional<ce::CodeLensClickEvent> lens_clicked;
  const TestApplication app([&] {
    return ce::CodeEditor(editor, {.document = "alpha\nbeta\ngamma"})
        .On<ce::EditorEvents::CodeLensClicked>([&](const auto& event) { lens_clicked = event; });
  });
  UiTest ui(app.app, {.viewport = {420, 250}});
  const auto lenses = std::make_shared<ce::PushDecorationProvider>(
      std::set<ce::DecorationType>{ce::DecorationType::CodeLens});
  REQUIRE(editor.AddDecorationProvider(lenses));
  ce::DecorationResult lens_result;
  lens_result.code_lens_items.values[1] = {{0, "cmd.inspect", "Inspect"}};
  lenses->Publish(std::move(lens_result));
  ui.Pump();

  const auto line_rect = editor.GetPositionRect({1, 0});
  REQUIRE(line_rect);
  ui.TapAt({line_rect->x + 6.0F, line_rect->y - line_rect->height * 0.5F},
           {.device_kind = PointerDeviceKind::Mouse});
  ui.Pump();
  REQUIRE(lens_clicked);
  REQUIRE(lens_clicked->line == 1);
  REQUIRE(lens_clicked->command_id == "cmd.inspect");

  const auto without_diff = ui.CaptureSnapshot();
  REQUIRE(editor.SetDiffOriginal("alpha\nold_beta\ngamma"));
  ui.Pump();
  REQUIRE(ui.CaptureSnapshot() != without_diff);

  REQUIRE(editor.SetDiffOriginal(std::nullopt));
  ui.Pump();
  REQUIRE(ui.CaptureSnapshot() == without_diff);
}

TEST_CASE("A line slice from a nonzero column can request the rest of the line", "[document][slice]") {
  const ce::Document doc("skip \xf0\x9f\x99\x82 text\r\nnext");
  const auto snapshot = doc.CreateSnapshot();
  const auto check = [](const auto& source) {
    const std::string suffix = "\xf0\x9f\x99\x82 text";
    CHECK(source.GetLineSlice(0, 5, 0).empty());
    CHECK(source.GetLineSlice(0, 5, 100) == suffix);
    CHECK(source.GetLineSlice(0, 5, std::string::npos) == suffix);
    CHECK(source.GetLineSlice(0, source.GetLineColumns(0), std::string::npos).empty());
  };
  SECTION("live document") { check(doc); }
  SECTION("immutable snapshot") { check(snapshot); }
}

TEST_CASE("An empty buffer opens as an empty document", "[document][buffer]") {
  const auto doc = ce::Document::FromBuffer({});
  CHECK(doc.GetByteLength() == 0);
  CHECK(doc.GetLineCount() == 1);
  CHECK(doc.CreateSnapshot().GetText().empty());
}

TEST_CASE("A snapshot retains the selected buffer range after its document closes", "[document][buffer]") {
  const std::string text = std::string(70'000, 'x') + std::string("\0\xff\r\n", 4) + "\xf0\x9f\x99\x82";
  std::weak_ptr<std::string> owner;
  ce::DocumentSnapshot snapshot;
  {
    const auto storage = std::make_shared<std::string>("start" + text + "end");
    owner = storage;
    const BufferReference source(std::as_bytes(std::span(*storage)), storage);
    const auto doc = ce::Document::FromBuffer(source.Slice(5, text.size()));
    CHECK(doc.GetByteLength() == text.size());
    snapshot = doc.CreateSnapshot();
  }
  REQUIRE_FALSE(owner.expired());
  CHECK(snapshot.GetText() == text);
  CHECK(snapshot.GetLineCount() == 2);
  CHECK(snapshot.GetLineColumns(1) == 2);
  snapshot = {};
  CHECK(owner.expired());
}

TEST_CASE("Editing a shared buffer leaves its bytes and earlier snapshot intact", "[ui][document][buffer]") {
  const auto storage = std::make_shared<std::string>("head\r\ntail");
  const auto doc = ce::Document::FromBuffer(BufferReference(std::as_bytes(std::span(*storage)), storage));
  const auto snapshot = doc.CreateSnapshot();
  const ce::EditorController editor;
  const TestApplication app([&] { return ce::CodeEditor(editor, {.document = doc}); });
  UiTest ui(app.app);
  ui.Pump();
  REQUIRE(editor.ReplaceText({{1, 0}, {1, 4}}, "new"));
  CHECK(doc.GetText() == "head\r\nnew");
  CHECK(*storage == "head\r\ntail");
  CHECK(snapshot.GetText() == *storage);
  REQUIRE(editor.Undo());
  CHECK(doc.GetText() == *storage);
}

TEST_CASE("A UTF-8 file with an embedded NUL preserves text beyond the NUL", "[document][file][unicode]") {
  const TemporaryDocumentFile source;
  const std::string prefix("a\0b", 3);
  const std::string suffix = "\xe4\xb8\xad\xf0\x9f\x99\x82";
  const auto text = prefix + suffix + "\r\nnext\rlast\n";
  REQUIRE(source.file.WriteString(text));
  const auto doc = OpenDocument(source.file);
  const auto snapshot = doc.CreateSnapshot();
  REQUIRE(doc.GetByteLength() == text.size());
  REQUIRE(doc.GetLineCount() == 4);
  CHECK(doc.GetLineColumns(0) == 6);
  CHECK(doc.GetLineText(0) == prefix + suffix);
  CHECK(doc.GetLineSlice(0, 3, 3) == suffix);
  CHECK(snapshot.GetRangeText({{0, 0}, {1, 0}}) == prefix + suffix + "\r\n");
  CHECK(snapshot.GetText() == text);
}

TEST_CASE("Snapshots of successive revisions outlive undo, redo and the mounted document", "[document][snapshot]") {
  const std::string original = "old\r\ntail";
  const std::string renamed = "new\r\ntail";
  const std::string inserted = "new\r\nprefix tail";
  ce::DocumentSnapshot first, second, third;
  {
    const ce::EditorController editor;
    const TestApplication app([&] { return ce::CodeEditor(editor, {.document = original}); });
    UiTest ui(app.app);
    ui.Pump();
    const auto doc = editor.GetDocument();
    REQUIRE(doc);
    first = doc->CreateSnapshot();
    REQUIRE(editor.ReplaceText({{0, 0}, {0, 3}}, "new"));
    second = doc->CreateSnapshot();
    REQUIRE(editor.InsertTextAt({1, 0}, "prefix "));
    third = doc->CreateSnapshot();
    REQUIRE(editor.Undo());
    REQUIRE(doc->GetText() == renamed);
    REQUIRE(editor.Redo());
    REQUIRE(doc->GetText() == inserted);
    REQUIRE(editor.LoadDocument(ce::Document("other")));
  }
  CHECK(first.GetText() == original);
  CHECK(second.GetText() == renamed);
  CHECK(third.GetText() == inserted);
  CHECK(second.GetRangeText({{0, 1}, {1, 2}}) == "ew\r\nta");
  CHECK(third.GetRangeText({{0, 1}, {1, 2}}) == "ew\r\npr");
}

TEST_CASE("Opening a missing file or directory reports an error in every mode", "[document][file]") {
  const TemporaryDocumentFile source;
  for (const auto mode : {ce::FileLoadMode::Auto, ce::FileLoadMode::InMemory, ce::FileLoadMode::MemoryMapped}) {
    CAPTURE(mode);
    const auto missing = ce::Document::Open(source.file, mode);
    REQUIRE_FALSE(missing.Succeeded());
    CHECK(missing.Error().code == IoErrorCode::NotFound);
    const auto directory = ce::Document::Open(File(source.directory.u8string()), mode);
    REQUIRE_FALSE(directory.Succeeded());
    CHECK(directory.Error().code == IoErrorCode::IsDirectory);
  }
}

TEST_CASE("An async open owns its input and reads the file when awaited", "[document][file][async]") {
  const TemporaryDocumentFile source;
  auto task = ce::Document::OpenAsync(File(source.path.u8string()));
  const std::string original("a\0b\r\nc", 6);
  REQUIRE(source.file.WriteString(original));
  auto result = AwaitOpen(std::move(task));
  REQUIRE(result.Succeeded());
  REQUIRE(source.file.WriteString("replaced"));
  CHECK(result->GetText() == original);
  CHECK(result->GetLineText(1) == "c");
}

TEST_CASE("Async open propagates missing file errors", "[document][file][async]") {
  const TemporaryDocumentFile source;
  const auto result = AwaitOpen(ce::Document::OpenAsync(source.file));
  REQUIRE_FALSE(result.Succeeded());
  CHECK(result.Error().code == IoErrorCode::NotFound);
}

TEST_CASE("Async open preserves the requested storage mode", "[document][file][async]") {
  const TemporaryDocumentFile source;
  SECTION("large independent bytes outlive truncation") {
    const std::string text(4 * 1024 * 1024 + 1, 'x');
    REQUIRE(source.file.WriteString(text));
    const auto result = AwaitOpen(ce::Document::OpenAsync(source.file, ce::FileLoadMode::InMemory));
    REQUIRE(result.Succeeded());
    REQUIRE(source.file.WriteString(""));
    CHECK(result->GetText() == text);
  }
  SECTION("mapping of a small file outlives the task") {
    REQUIRE(source.file.WriteString("alpha\nbeta"));
    auto result = AwaitOpen(ce::Document::OpenAsync(source.file, ce::FileLoadMode::MemoryMapped));
    REQUIRE(result.Succeeded());
#if defined(_WIN32)
    std::fstream writer(source.path, std::ios::in | std::ios::out | std::ios::binary);
    CHECK_FALSE(writer.is_open());
#endif
    CHECK(result->GetLineText(1) == "beta");
  }
}

TEST_CASE("Document from a local file preserves empty and mixed-ending lines", "[document][file]") {
  const auto mode = GENERATE(ce::FileLoadMode::Auto, ce::FileLoadMode::InMemory, ce::FileLoadMode::MemoryMapped);
  CAPTURE(mode);
  const TemporaryDocumentFile source;
  SECTION("empty file") {
    REQUIRE(source.file.WriteString(""));
    const auto doc = OpenDocument(source.file, mode);
    REQUIRE(doc.GetByteLength() == 0);
    REQUIRE(doc.GetLineCount() == 1);
    REQUIRE(doc.GetLineText(0).empty());
    REQUIRE(doc.CreateSnapshot().IsValid());
  }
  SECTION("UTF-8 with a trailing line break") {
    const std::string text = "a\r\n\xe4\xb8\xad\xf0\x9f\x98\x80\rb\n";
    REQUIRE(source.file.WriteString(text));
    const auto doc = OpenDocument(source.file, mode);
    REQUIRE(doc.GetText() == text);
    REQUIRE(doc.GetByteLength() == text.size());
    REQUIRE(doc.GetLineCount() == 4);
    REQUIRE(doc.GetLineColumns(1) == 3);
    REQUIRE(doc.GetLineSlice(1, 1, 2) == "\xf0\x9f\x98\x80");
    REQUIRE(doc.GetLineText(2) == "b");
    REQUIRE(doc.GetLineText(3).empty());
  }
}

TEST_CASE("Document opens a local file with a Unicode name", "[document][file]") {
  const auto name = GENERATE(u8"\u6d4b\u8bd5.txt", u8"note-\U0001f642.txt");
  const TemporaryDocumentFile source(name);
  INFO(source.file.Path());
  const std::string text = "first\nsecond";
  REQUIRE(source.file.WriteString(text));
  const auto bytes = source.file.ReadString();
  REQUIRE(bytes.Succeeded());
  REQUIRE(bytes.Value() == text);
  const auto doc = OpenDocument(source.file);
  REQUIRE(doc.GetText() == text);
  REQUIRE(doc.GetLineText(1) == "second");
}

TEST_CASE("InMemory releases a file above the automatic mapping threshold", "[document][file][sharing]") {
  const TemporaryDocumentFile source;
  const std::string original = "head\r\n" + std::string(4 * 1024 * 1024, 'x');
  REQUIRE(source.file.WriteString(original));
  const auto snapshot = OpenDocument(source.file, ce::FileLoadMode::InMemory).CreateSnapshot();
  REQUIRE(source.file.WriteString("short"));
  CHECK(snapshot.GetLineCount() == 2);
  CHECK(snapshot.GetText() == original);
  CHECK(OpenDocument(source.file).GetText() == "short");
}

TEST_CASE("An explicit mapping preserves a multi-page document after a rename", "[document][file][sharing]") {
  const TemporaryDocumentFile source;
  const TemporaryDocumentFile renamed;
  const std::string original = std::string(155'000, 'x') + "\r\ntail";
  REQUIRE(source.file.WriteString(original));
  {
    const auto snapshot = OpenDocument(source.file, ce::FileLoadMode::MemoryMapped).CreateSnapshot();
#if defined(_WIN32)
    std::fstream writer(source.path, std::ios::in | std::ios::out | std::ios::binary);
    REQUIRE_FALSE(writer.is_open());
#endif
    std::filesystem::rename(source.path, renamed.path);
    REQUIRE(source.file.WriteString("other"));
    CHECK(snapshot.GetText() == original);
    CHECK(snapshot.GetLineText(1) == "tail");
  }
  CHECK(renamed.file.WriteString("released"));
}

TEST_CASE("Small files remain writable while the document and snapshots are alive", "[document][file][sharing]") {
  const TemporaryDocumentFile source;
  std::string original;
  SECTION("empty file") {
    original = "";
  }
  SECTION("BOM, invalid UTF-8 and embedded NUL") {
    constexpr char bytes[] = "\xef\xbb\xbf" "a\0\xff\r\nb";
    original.assign(bytes, sizeof(bytes) - 1);
  }
  SECTION("exactly 4 MiB") {
    original.assign(4 * 1024 * 1024, 'x');
    original[1] = '\n';
  }
  {
    std::ofstream out(source.path, std::ios::binary);
    out.write(original.data(), static_cast<std::streamsize>(original.size()));
    REQUIRE(out.good());
  }
  const auto doc = OpenDocument(source.file);
  const auto snapshot = doc.CreateSnapshot();
  REQUIRE(doc.GetText() == original);
  REQUIRE(source.file.WriteString("new"));
  CHECK(doc.GetText() == original);
  CHECK(snapshot.GetText() == original);
  CHECK(snapshot.GetLineCount() == (original.empty() ? 1 : 2));
  CHECK(OpenDocument(source.file).GetText() == "new");
}

TEST_CASE("A detached snapshot survives external writes to a small file", "[document][file][sharing]") {
  const TemporaryDocumentFile source;
  REQUIRE(source.file.WriteString("a\nb"));
  const auto snapshot = OpenDocument(source.file).CreateSnapshot();
  SECTION("equal-length overwrite changes the line count") {
    std::fstream writer(source.path, std::ios::in | std::ios::out | std::ios::binary);
    writer.write("abc", 3);
    writer.close();
    REQUIRE(writer.good());
  }
  SECTION("replace the path by renaming another file") {
    const TemporaryDocumentFile replacement;
    REQUIRE(replacement.file.WriteString("abc"));
    std::filesystem::rename(replacement.path, source.path);
  }
  CHECK(OpenDocument(source.file).GetText() == "abc");
  CHECK(snapshot.GetText() == "a\nb");
  CHECK(snapshot.GetLineCount() == 2);
  CHECK(snapshot.GetLineText(1) == "b");
}

#if defined(_WIN32)
TEST_CASE("A Windows mapping above 4 MiB permits rename but protects snapshot bytes", "[document][file][sharing]") {
  const TemporaryDocumentFile source;
  const TemporaryDocumentFile renamed;
  std::string original(4 * 1024 * 1024 + 1, 'x');
  original.replace(0, 5, "head\n");
  REQUIRE(source.file.WriteString(original));
  {
    const auto snapshot = OpenDocument(source.file).CreateSnapshot();
    REQUIRE(snapshot.GetByteLength() == original.size());
    // A non-truncating writer must be denied even when it would preserve the mapped file size.
    std::fstream writer(source.path, std::ios::in | std::ios::out | std::ios::binary);
    REQUIRE_FALSE(writer.is_open());
    std::filesystem::rename(source.path, renamed.path);
    REQUIRE(source.file.WriteString("replacement"));
    CHECK(snapshot.GetLineText(0) == "head");
    CHECK(snapshot.GetLineColumns(1) == original.size() - 5);
    CHECK(snapshot.GetText() == original);
    CHECK(OpenDocument(source.file).GetText() == "replacement");
  }
  CHECK(renamed.file.WriteString("released"));
}
#endif

TEST_CASE("Editing a document opened from a file keeps changes in memory across undo and redo", "[ui][document][file]") {
  const TemporaryDocumentFile source;
  const std::string text = "head\r\nold\r\ntail";
  REQUIRE(source.file.WriteString(text));
  {
    const auto doc = OpenDocument(source.file);
    const auto snapshot = doc.CreateSnapshot();
    const ce::EditorController editor;
    const TestApplication app([&] { return ce::CodeEditor(editor, {.document = doc}); });
    UiTest ui(app.app);
    ui.Pump();
    REQUIRE(editor.GetDocument() == doc);
    REQUIRE(editor.ReplaceText({{1, 0}, {1, 3}}, "new text"));
    REQUIRE(doc.GetText() == "head\r\nnew text\r\ntail");
    REQUIRE(editor.Undo());
    REQUIRE(doc.GetText() == text);
    REQUIRE(editor.Redo());
    REQUIRE(doc.GetText() == "head\r\nnew text\r\ntail");
    REQUIRE(snapshot.GetText() == text);
  }
  const auto disk = source.file.ReadString();
  REQUIRE(disk.Succeeded());
  REQUIRE(disk.Value() == text);
}

TEST_CASE("Editing past 4 MiB preserves mapped file contents and snapshots across undo and redo",
          "[ui][document][file][snapshot]") {
  const TemporaryDocumentFile source;
  constexpr std::size_t rows = 65'536;
  const std::string row = std::string(63, 'x') + '\n';
  std::string prefix;
  prefix.reserve(rows * row.size());
  for (std::size_t i = 0; i < rows; ++i) prefix += row;
  const auto original = prefix + "old value\ntail";
  const auto edited = prefix + "new\nsecond value\ntail";
  REQUIRE(source.file.WriteString(original));

  ce::DocumentSnapshot before, after;
  {
    const auto doc = OpenDocument(source.file);
    const ce::EditorController editor;
    const TestApplication app([&] { return ce::CodeEditor(editor, {.document = doc}); });
    UiTest ui(app.app);
    ui.Pump();
    REQUIRE(doc.GetLineText(rows) == "old value");
    before = doc.CreateSnapshot();
    REQUIRE(editor.ReplaceText({{rows, 0}, {rows, 3}}, "new\nsecond"));
    REQUIRE(doc.GetLineCount() == rows + 3);
    REQUIRE(doc.GetLineText(rows + 1) == "second value");
    after = doc.CreateSnapshot();

    REQUIRE(editor.Undo());
    CHECK(doc.GetText() == original);
    CHECK(after.GetLineText(rows) == "new");
    REQUIRE(editor.Redo());
    CHECK(doc.GetText() == edited);
  }
  CHECK(before.GetText() == original);
  CHECK(after.GetText() == edited);
  const auto disk = source.file.ReadString();
  REQUIRE(disk.Succeeded());
  CHECK(disk.Value() == original);
}

TEST_CASE("File and string documents agree through consecutive edits and history", "[ui][document][file]") {
  const TemporaryDocumentFile source;
  const std::string smile = "\xF0\x9F\x99\x82";
  const std::string original = "head\r\na" + smile + "b\ntail";
  REQUIRE(source.file.WriteString(original));
  const ce::EditorController editor;
  const TestApplication app([&] { return ce::CodeEditor(editor); });
  UiTest ui(app.app);
  ui.Pump();
  for (const bool from_file : {false, true}) {
    CAPTURE(from_file);
    const auto doc = from_file ? OpenDocument(source.file) : ce::Document(original);
    REQUIRE(editor.LoadDocument(doc));
    const auto before = doc.CreateSnapshot();
    const auto check = [&](const auto& document, const std::string& text, const std::string& middle,
                           std::size_t columns) {
      REQUIRE(document.GetText() == text);
      REQUIRE(document.GetByteLength() == text.size());
      REQUIRE(document.GetLineCount() == 3);
      CHECK(document.GetLineText(1) == middle);
      CHECK(document.GetLineColumns(1) == columns);
      CHECK(document.GetLineText(2) == "tail");
    };
    REQUIRE(editor.ReplaceText({{1, 1}, {1, 3}}, "XYZ"));
    const auto midway = doc.CreateSnapshot();
    check(doc, "head\r\naXYZb\ntail", "aXYZb", 5);
    REQUIRE(editor.ReplaceText({{0, 2}, {1, 3}}, "llo\n" + smile));
    const std::string edited = "hello\n" + smile + "Zb\ntail";
    check(doc, edited, smile + "Zb", 4);
    REQUIRE(editor.Undo());
    check(doc, "head\r\naXYZb\ntail", "aXYZb", 5);
    REQUIRE(editor.Undo());
    check(doc, original, "a" + smile + "b", 4);
    CHECK_FALSE(editor.CanUndo());
    REQUIRE(editor.Redo());
    REQUIRE(editor.Redo());
    check(doc, edited, smile + "Zb", 4);
    check(before, original, "a" + smile + "b", 4);
    check(midway, "head\r\naXYZb\ntail", "aXYZb", 5);
  }
  const auto disk = source.file.ReadString();
  REQUIRE(disk.Succeeded());
  CHECK(disk.Value() == original);
}

TEST_CASE("A snapshot of a file retains its text after the document is destroyed", "[document][file]") {
  const TemporaryDocumentFile source;
  const std::string prefix(65'535, 'a');
  const std::string emoji = "\xf0\x9f\x98\x80";
  const std::string text = prefix + emoji + "\r\nend";
  REQUIRE(source.file.WriteString(text));
  const auto snapshot = OpenDocument(source.file).CreateSnapshot();
  REQUIRE(snapshot.IsValid());
  REQUIRE(snapshot.GetByteLength() == text.size());
  REQUIRE(snapshot.GetLineCount() == 2);
  REQUIRE(snapshot.GetLineColumns(0) == prefix.size() + 2);
  REQUIRE(snapshot.GetLineSlice(0, prefix.size(), 2) == emoji);
  REQUIRE(snapshot.GetRangeText({{0, 65'534}, {1, 2}}) == "a" + emoji + "\r\nen");
  REQUIRE(snapshot.GetText() == text);
}

TEST_CASE("Editing across the semantics size limit switches between full text and a window",
          "[ui][semantics]") {
  const ce::EditorController editor;
  const std::string original(16 * 1024, 'a');
  const TestApplication app([&] { return ce::CodeEditor(editor, {.document = original}); });
  UiTest ui(app.app);
  const auto read = [&] {
    ui.Pump();
    return ui.FindSemantics(UiSemanticSelector::Role(SemanticRole::TextField)).One().value;
  };
  REQUIRE(read() == original);
  REQUIRE(editor.InsertText("b"));
  const auto window = read();
  REQUIRE_FALSE(window.empty());
  CHECK(window.size() <= 8 * 1024);
  CHECK(window == ("b" + original).substr(0, window.size()));
  REQUIRE(editor.Undo());
  CHECK(read() == original);
}

TEST_CASE("A semantics window ending inside a UTF-8 character keeps the complete prefix", "[ui][semantics]") {
  const ce::EditorController editor;
  std::string row;
  for (int i = 0; i < 500; ++i) row += "\xe4\xb8\xad";
  std::string prefix;
  for (int i = 0; i < 5; ++i) prefix += row + "\n";
  prefix += row.substr(0, 228 * 3) + "a";
  REQUIRE(prefix.size() == 8 * 1024 - 2);
  const std::string text = prefix + "\xf0\x9f\x99\x82\n" + std::string(10'000, 'x');
  const TestApplication app([&] { return ce::CodeEditor(editor, {.document = text}); });
  UiTest ui(app.app, {.viewport = {640, 480}});
  ui.Pump();
  REQUIRE(editor.GetVisibleLineRange().contains(5));
  const auto value = ui.FindSemantics(UiSemanticSelector::Role(SemanticRole::TextField)).One().value;
  CHECK(value == prefix);
}

TEST_CASE("DocumentSnapshot provides O(1) immutable views and large documents bound semantics") {
  const ce::Document doc("line0\nline1_hello\nline2");
  const ce::DocumentSnapshot snap = doc.CreateSnapshot();
  REQUIRE(snap.IsValid());
  REQUIRE(snap.GetLineCount() == 3);
  REQUIRE(snap.GetByteLength() == doc.GetByteLength());
  REQUIRE(snap.GetLineColumns(1) == 11);
  REQUIRE(snap.GetLineSlice(1, 6, 5) == "hello");
  REQUIRE(doc.GetLineSlice(1, 6, 5) == "hello");

  // Small document (<= 16 KB): semantics exposes full text.
  {
    const ce::EditorController editor;
    const TestApplication app([&] {
      return ce::CodeEditor(editor, {.document = doc});
    });
    UiTest ui(app.app, {.viewport = {420, 250}});
    ui.Pump();
    REQUIRE(editor.InsertText("PREFIX_"));
    ui.Pump();
    // Previously captured snapshot remains immutable after document mutation.
    REQUIRE(snap.GetText() == "line0\nline1_hello\nline2");
    REQUIRE(editor.GetDocument()->GetText() == "PREFIX_line0\nline1_hello\nline2");
    const auto semantic = ui.FindSemantics(UiSemanticSelector::Role(SemanticRole::TextField)).One();
    REQUIRE(semantic.value == "PREFIX_line0\nline1_hello\nline2");
  }

  // Large document (> 16 KB): semantics value is bounded to visible window (<= 8 KB),
  // and DecorationProvider receives an immutable O(1) DocumentSnapshot.
  {
    std::string large;
    large.reserve(40'000);
    for (int i = 0; i < 800; ++i) {
      large += "row_" + std::to_string(i) + "_0123456789_abcdefghijklmnopqrstuvwxyz\n";
    }
    REQUIRE(large.size() > 32 * 1024);

    class SnapshotInspectProvider final : public ce::DecorationProvider {
     public:
      std::set<ce::DecorationType> GetCapabilities() const override {
        return {ce::DecorationType::SyntaxHighlight};
      }
      Task<void> ProvideDecorations(ce::DecorationContext context, ce::DecorationReceiver receiver) override {
        last_snapshot = context.document;
        ce::DecorationResult result;
        result.syntax_spans.mode = ce::ApplyMode::Merge;
        receiver.Accept(std::move(result));
        co_return;
      }
      ce::DocumentSnapshot last_snapshot;
    };

    const ce::EditorController editor;
    const auto provider = std::make_shared<SnapshotInspectProvider>();
    const TestApplication app([&] {
      return ce::CodeEditor(editor, {.document = large, .decoration_providers = {provider}});
    });
    UiTest ui(app.app, {.viewport = {420, 250}});
    ui.PumpUntil([&] { return provider->last_snapshot.IsValid(); });

    REQUIRE(provider->last_snapshot.GetByteLength() == large.size());
    REQUIRE(provider->last_snapshot.GetLineText(0) == "row_0_0123456789_abcdefghijklmnopqrstuvwxyz");

    const auto semantic = ui.FindSemantics(UiSemanticSelector::Role(SemanticRole::TextField)).One();
    REQUIRE_FALSE(semantic.value.empty());
    REQUIRE(semantic.value.size() <= 8 * 1024);
    REQUIRE(semantic.value.find("row_0_") != std::string::npos);

    // Scrolling deep into the large document updates the bounded semantics window to the new viewport.
    REQUIRE(editor.ScrollToLine(500, ce::ScrollBehavior::GOTO_TOP));
    ui.Pump();
    const auto scrolled_semantic = ui.FindSemantics(UiSemanticSelector::Role(SemanticRole::TextField)).One();
    REQUIRE_FALSE(scrolled_semantic.value.empty());
    REQUIRE(scrolled_semantic.value.size() <= 8 * 1024);
    REQUIRE(scrolled_semantic.value.find("row_500_") != std::string::npos);
    REQUIRE(scrolled_semantic.value.find("row_0_") == std::string::npos);
  }
}

TEST_CASE("CodeEditor and DiffEditor sanitize ill-formed UTF-8 and binary bytes at UI boundaries",
          "[ui][unicode][semantics][diff]") {
  const std::string bad_line =
      std::string("hdr") + std::string("\0", 1) + "\xFF\xFE\x80\xC0\xAF\xED\xA0\x80\xE4\xB8" + "\xF0\x9F\x99\x82" + "tail";

  SECTION("Small document: storage lossless, semantics/clipboard/inlay/inline-suggestion valid UTF-8") {
    const ce::Document doc(bad_line + "\nsecond");
    REQUIRE(doc.GetText() == bad_line + "\nsecond");

    const ce::EditorController editor;
    std::shared_ptr<Clipboard> clipboard;
    const TestApplication app([&] {
      clipboard = UseApplication().Clipboard();
      return ce::CodeEditor(editor, {.document = doc});
    });
    UiTest ui(app.app, {.viewport = {640, 320}});
    ui.UpdateWindowLifecycleState(WindowLifecycleState::Active);
    ui.Pump();

    // Exercise inlay hints and inline suggestions carrying raw invalid UTF-8 / NULs.
    const auto hints = std::make_shared<ce::PushDecorationProvider>(
        std::set<ce::DecorationType>{ce::DecorationType::InlayHint});
    REQUIRE(editor.AddDecorationProvider(hints));
    ce::DecorationResult hint_result;
    hint_result.inlay_hints.values[0] = {ce::InlayHint::Text(1, std::string("bad\0\xFF", 5))};
    hints->Publish(std::move(hint_result));
    REQUIRE(editor.ShowInlineSuggestion({0, 1, std::string("ghost\0\xFE", 7)}));
    ui.Pump();

    // Semantics value must be valid, NUL-free UTF-8.
    const auto semantic = ui.FindSemantics(UiSemanticSelector::Role(SemanticRole::TextField)).One();
    REQUIRE(ce::StrUtil::isValidUTF8(semantic.value, false));
    REQUIRE(semantic.value.find('\0') == std::string::npos);
    REQUIRE(semantic.value.find("\xF0\x9F\x99\x82") != std::string::npos);

    // CopyToClipboard must also hand valid, NUL-free UTF-8 to the platform clipboard.
    REQUIRE(editor.SelectAll());
    REQUIRE(editor.CopyToClipboard());
    REQUIRE(clipboard);
    const auto copied = clipboard->ReadText();
    REQUIRE(copied.has_value());
    REQUIRE(ce::StrUtil::isValidUTF8(*copied, false));
    REQUIRE(copied->find('\0') == std::string::npos);
  }

  SECTION("Large file-backed document: bounded semantics window is valid UTF-8") {
    const TemporaryDocumentFile source;
    std::string large;
    large.reserve(24 * 1024);
    for (int i = 0; i < 600; ++i) {
      large += bad_line;
      large += "_row_";
      large += std::to_string(i);
      large.push_back('\n');
    }
    {
      std::ofstream out(source.path, std::ios::binary | std::ios::trunc);
      REQUIRE(out.is_open());
      out.write(large.data(), static_cast<std::streamsize>(large.size()));
      REQUIRE(out.good());
    }
    const auto doc = OpenDocument(source.file);
    REQUIRE(doc.GetByteLength() == large.size());
    REQUIRE(doc.GetText() == large);

    const ce::EditorController editor;
    const TestApplication app([&] { return ce::CodeEditor(editor, {.document = doc}); });
    UiTest ui(app.app, {.viewport = {640, 320}});
    ui.Pump();

    const auto semantic = ui.FindSemantics(UiSemanticSelector::Role(SemanticRole::TextField)).One();
    REQUIRE_FALSE(semantic.value.empty());
    REQUIRE(semantic.value.size() <= 8 * 1024);
    REQUIRE(ce::StrUtil::isValidUTF8(semantic.value, false));
    REQUIRE(semantic.value.find('\0') == std::string::npos);
  }

  SECTION("DiffEditor renders and diffs ill-formed UTF-8 bytes without failing") {
    const ce::DiffController diff;
    const TestApplication app([&] {
      ce::DiffOptions opts;
      opts.original.document = bad_line + "\nunchanged";
      opts.modified.document = bad_line + "_mod\nunchanged";
      opts.diff_settings.recompute_debounce_ms = 0;
      return ce::DiffEditor(diff, std::move(opts));
    });
    UiTest ui(app.app, {.viewport = {840, 320}});
    ui.UpdateWindowLifecycleState(WindowLifecycleState::Active);
    ui.Pump();
    ui.Pump();

    REQUIRE(diff.GetDiffResult().has_value());
    REQUIRE(diff.GetDiffResult()->hunks.size() == 1);
    REQUIRE(diff.GetOriginalDocument()->GetText() == bad_line + "\nunchanged");
    const auto fields = ui.FindSemantics(UiSemanticSelector::Role(SemanticRole::TextField)).All();
    REQUIRE(fields.size() == 2);
    for (const auto& field : fields) {
      REQUIRE(ce::StrUtil::isValidUTF8(field.value, false));
      REQUIRE(field.value.find('\0') == std::string::npos);
    }
  }
}

TEST_CASE("Shared DecorationType providers isolate fast and slow deliveries, edits, and removal without flicker",
          "[ui][ide][decoration]") {
  struct ManualSlotProvider final : ce::DecorationProvider {
    std::set<ce::DecorationType> caps;
    std::optional<ce::DecorationReceiver> latest;
    ce::DecorationContext last_context;
    int calls = 0;

    explicit ManualSlotProvider(std::set<ce::DecorationType> caps_arg) : caps(std::move(caps_arg)) {}

    std::set<ce::DecorationType> GetCapabilities() const override { return caps; }

    Task<void> ProvideDecorations(ce::DecorationContext context, ce::DecorationReceiver receiver) override {
      ++calls;
      last_context = std::move(context);
      latest = std::move(receiver);
      co_return;
    }
  };

  const ce::EditorController editor;
  const auto fast = std::make_shared<ManualSlotProvider>(
      std::set<ce::DecorationType>{ce::DecorationType::Link, ce::DecorationType::InlayHint});
  const auto slow = std::make_shared<ManualSlotProvider>(
      std::set<ce::DecorationType>{ce::DecorationType::Link, ce::DecorationType::InlayHint});

  const TestApplication app([&] {
    return ce::CodeEditor(editor, {
        .document = "header\nfast slow color\ntail",
        .decoration_providers = {fast, slow},
    });
  });
  UiTest ui(app.app, {.viewport = {420, 200}});
  ui.PumpUntil([&] { return fast->latest.has_value() && slow->latest.has_value(); });

  // 1) Initial delivery from both providers on line 1 (with reverse column order on InlayHint).
  {
    ce::DecorationResult f_res;
    f_res.links.mode = ce::ApplyMode::ReplaceRange;
    f_res.links.values[1].push_back({0, 4, "fast-v1"});
    f_res.inlay_hints.mode = ce::ApplyMode::ReplaceRange;
    f_res.inlay_hints.values[1].push_back(ce::InlayHint::Color(10, static_cast<int32_t>(0xFF38BDF8U)));
    REQUIRE(fast->latest->Accept(std::move(f_res)));

    ce::DecorationResult s_res;
    s_res.links.mode = ce::ApplyMode::ReplaceRange;
    s_res.links.values[1].push_back({5, 4, "slow-v1"});
    s_res.inlay_hints.mode = ce::ApplyMode::ReplaceRange;
    s_res.inlay_hints.values[1].push_back(ce::InlayHint::Text(5, "arg:"));
    REQUIRE(slow->latest->Accept(std::move(s_res)));
  }
  ui.PumpUntil([&] {
    return editor.GetLinkTargetAt({1, 0}) == "fast-v1" && editor.GetLinkTargetAt({1, 5}) == "slow-v1";
  });

  // 2) Refresh: fast provider submits ReplaceRange while slow provider has not returned yet (or skips on cache hit).
  // Slow provider's decorations on line 1 MUST remain visible with zero flicker.
  fast->latest.reset();
  slow->latest.reset();
  REQUIRE(editor.RequestDecorationRefresh());
  ui.PumpUntil([&] { return fast->latest.has_value() && slow->latest.has_value(); });
  {
    ce::DecorationResult f_res;
    f_res.links.mode = ce::ApplyMode::ReplaceRange;
    f_res.links.values[1].push_back({0, 4, "fast-v2"});
    f_res.inlay_hints.mode = ce::ApplyMode::ReplaceRange;
    f_res.inlay_hints.values[1].push_back(ce::InlayHint::Color(10, static_cast<int32_t>(0xFFA78BFAU)));
    REQUIRE(fast->latest->Accept(std::move(f_res)));
  }
  ui.PumpUntil([&] { return editor.GetLinkTargetAt({1, 0}) == "fast-v2"; });
  CHECK(editor.GetLinkTargetAt({1, 5}) == "slow-v1");

  // 3) Insert a newline above line 1: line 1 shifts to line 2.
  // Fast provider returns immediately for line 2 while slow provider is still in-flight:
  // slow provider's retained slot shifts cleanly to line 2 without jumping back to line 1 or disappearing.
  fast->latest.reset();
  slow->latest.reset();
  REQUIRE(editor.ReplaceText({{0, 0}, {0, 0}}, "prepended\n"));
  ui.PumpUntil([&] { return fast->latest.has_value() && slow->latest.has_value(); });
  {
    ce::DecorationResult f_res;
    f_res.links.mode = ce::ApplyMode::ReplaceRange;
    f_res.links.values[2].push_back({0, 4, "fast-v3"});
    REQUIRE(fast->latest->Accept(std::move(f_res)));
  }
  ui.PumpUntil([&] { return editor.GetLinkTargetAt({2, 0}) == "fast-v3"; });
  CHECK(editor.GetLinkTargetAt({1, 5}).empty());
  CHECK(editor.GetLinkTargetAt({2, 5}) == "slow-v1");

  // 4) Remove slow provider: removes only slow's decorations while fast stays intact and its receiver is NOT cancelled.
  const int fast_calls_before_remove = fast->calls;
  const auto fast_receiver = *fast->latest;
  REQUIRE(editor.RemoveDecorationProvider(slow));
  ui.Pump();
  CHECK(editor.GetLinkTargetAt({2, 5}).empty());
  CHECK(editor.GetLinkTargetAt({2, 0}) == "fast-v3");
  CHECK_FALSE(fast_receiver.IsCancelled());
  CHECK(fast->calls == fast_calls_before_remove);
}

TEST_CASE("DecorationTrigger and targeted RequestDecorationRefresh avoid cancelling unrelated providers",
          "[ui][ide][decoration]") {
  struct TriggeredProvider final : ce::DecorationProvider {
    std::set<ce::DecorationType> caps;
    ce::DecorationTrigger triggers;
    std::optional<ce::DecorationReceiver> latest;
    ce::DecorationContext last_context;
    int calls = 0;

    TriggeredProvider(std::set<ce::DecorationType> caps_arg, ce::DecorationTrigger triggers_arg)
        : caps(std::move(caps_arg)), triggers(triggers_arg) {}

    std::set<ce::DecorationType> GetCapabilities() const override { return caps; }

    ce::DecorationTrigger GetTriggers() const override { return triggers; }

    Task<void> ProvideDecorations(ce::DecorationContext context, ce::DecorationReceiver receiver) override {
      ++calls;
      last_context = std::move(context);
      latest = std::move(receiver);
      co_return;
    }
  };

  const ce::EditorController editor;
  // Default triggers (TextChange | ViewportChange) exclude CursorChange.
  const auto syntax = std::make_shared<LinkProvider>();
  const auto cursor = std::make_shared<TriggeredProvider>(
      std::set<ce::DecorationType>{ce::DecorationType::DocumentHighlight},
      ce::DecorationTrigger::TextChange | ce::DecorationTrigger::ViewportChange | ce::DecorationTrigger::CursorChange);
  const auto manual = std::make_shared<TriggeredProvider>(
      std::set<ce::DecorationType>{ce::DecorationType::GutterIcon}, ce::DecorationTrigger::None);
  const auto unregistered = std::make_shared<TriggeredProvider>(
      std::set<ce::DecorationType>{ce::DecorationType::CodeLens}, ce::DecorationTrigger::None);

  const TestApplication app([&] {
    return ce::CodeEditor(editor, {
        .document = "alpha beta\ngamma delta\n",
        .decoration_providers = {syntax, cursor, manual},
    });
  });
  UiTest ui(app.app, {.viewport = {420, 200}});
  ui.PumpUntil([&] { return syntax->latest.has_value() && cursor->calls == 1 && manual->calls == 1; });

  const auto syntax_recv = *syntax->latest;
  const auto cursor_recv = *cursor->latest;
  const auto manual_recv = *manual->latest;

  // 1) Moving caret / changing selection cancels and re-runs ONLY CursorChange providers.
  REQUIRE(editor.SetCursorPosition({0, 6}));
  REQUIRE(editor.SetSelection({{0, 6}, {0, 10}}));
  ui.PumpUntil([&] { return cursor->calls == 2; });
  CHECK(cursor_recv.IsCancelled());
  CHECK_FALSE(syntax_recv.IsCancelled());
  CHECK_FALSE(manual_recv.IsCancelled());
  CHECK(manual->calls == 1);
  // Original syntax receiver is still alive and can publish after cursor moves.
  REQUIRE(syntax_recv.Accept(LinkUpdate("still-alive")));
  ui.PumpUntil([&] { return editor.GetLinkTargetAt({0, 0}) == "still-alive"; });

  // 2) Targeted RequestDecorationRefresh(DecorationType) cancels & re-runs only matching providers.
  const auto cursor_recv_2 = *cursor->latest;
  CHECK_FALSE(editor.RequestDecorationRefresh(ce::DecorationType::CodeLens));
  REQUIRE(editor.RequestDecorationRefresh(ce::DecorationType::GutterIcon));
  ui.PumpUntil([&] { return manual->calls == 2; });
  CHECK(manual_recv.IsCancelled());
  CHECK_FALSE(syntax_recv.IsCancelled());
  CHECK_FALSE(cursor_recv_2.IsCancelled());
  CHECK(cursor->calls == 2);

  // 3) Targeted RequestDecorationRefresh(provider) cancels & re-runs only that provider.
  const auto manual_recv_2 = *manual->latest;
  CHECK_FALSE(editor.RequestDecorationRefresh(unregistered));
  syntax->latest.reset();
  REQUIRE(editor.RequestDecorationRefresh(syntax));
  ui.PumpUntil([&] { return syntax->latest.has_value(); });
  CHECK(syntax_recv.IsCancelled());
  CHECK_FALSE(cursor_recv_2.IsCancelled());
  CHECK_FALSE(manual_recv_2.IsCancelled());
  CHECK(cursor->calls == 2);
  CHECK(manual->calls == 2);

  // 4) Text edit schedules TextChange providers (syntax + cursor), skipping DecorationTrigger::None (manual).
  const auto syntax_recv_2 = *syntax->latest;
  syntax->latest.reset();
  REQUIRE(editor.ReplaceText({{0, 0}, {0, 0}}, "!"));
  ui.PumpUntil([&] { return syntax->latest.has_value() && cursor->calls == 3; });
  CHECK(syntax_recv_2.IsCancelled());
  CHECK(cursor_recv_2.IsCancelled());
  CHECK_FALSE(manual_recv_2.IsCancelled());
  CHECK(manual->calls == 2);

  // 5) Manual refresh after skipped edits gives empty text_changes with previous_text_revision == text_revision.
  const auto prior_manual_rev = manual->last_context.text_revision;
  REQUIRE(editor.RequestDecorationRefresh(manual));
  ui.PumpUntil([&] { return manual->calls == 3; });
  CHECK(manual->last_context.text_changes.empty());
  CHECK(manual->last_context.text_revision > prior_manual_rev);
  CHECK(manual->last_context.previous_text_revision == manual->last_context.text_revision);
}

TEST_CASE("PushDecorationProvider replays pre-mount snapshots, applies synchronously on UI thread, "
          "accepts background pushes, and isolates shared families",
          "[ui][ide][decoration][push]") {
  const ce::EditorController editor;
  const auto push = std::make_shared<ce::PushDecorationProvider>(
      std::set<ce::DecorationType>{ce::DecorationType::Link, ce::DecorationType::FoldRegion});
  const auto pull = std::make_shared<LinkProvider>();

  // Pre-mount Publish is retained and replayed as soon as the editor mounts.
  {
    ce::DecorationResult initial;
    initial.links.values[1] = {{0, 4, "push-premount"}};
    initial.fold_regions.values = {{1, 3}};
    push->Publish(std::move(initial));
  }

  const TestApplication app([&] {
    return ce::CodeEditor(editor, {
        .document = "top\nhead body\nmid\nend\n",
        .decoration_providers = {push, pull},
    });
  });
  UiTest ui(app.app, {.viewport = {420, 200}});
  ui.PumpUntil([&] { return pull->latest.has_value(); });
  CHECK(editor.GetLinkTargetAt({1, 1}) == "push-premount");
  REQUIRE(editor.FoldAt(1));
  CHECK_FALSE(editor.IsLineVisible(2));
  REQUIRE(editor.UnfoldAt(1));

  // Sibling pull provider shares DecorationType::Link without clobbering push.
  {
    ce::DecorationResult pull_result;
    pull_result.links.mode = ce::ApplyMode::ReplaceRange;
    pull_result.links.values[1] = {{5, 4, "pull-link"}};
    REQUIRE(pull->latest->Accept(std::move(pull_result)));
    ui.PumpUntil([&] { return editor.GetLinkTargetAt({1, 6}) == "pull-link"; });
  }
  CHECK(editor.GetLinkTargetAt({1, 1}) == "push-premount");

  // UI-thread Publish replaces push's own slot synchronously without touching pull's link.
  {
    ce::DecorationResult next;
    next.links.values[1] = {{0, 4, "push-sync"}};
    next.fold_regions.values = {{1, 2}};
    push->Publish(std::move(next));
  }
  CHECK(editor.GetLinkTargetAt({1, 1}) == "push-sync");
  CHECK(editor.GetLinkTargetAt({1, 6}) == "pull-link");
  REQUIRE(editor.FoldAt(1));
  CHECK_FALSE(editor.IsLineVisible(2));
  CHECK(editor.IsLineVisible(3));
  REQUIRE(editor.UnfoldAt(1));

  // Edits above shift push's decorations in place, and RequestDecorationRefresh() does not clobber them.
  REQUIRE(editor.InsertTextAt({0, 0}, "\n"));
  CHECK(editor.GetLinkTargetAt({2, 1}) == "push-sync");
  CHECK(editor.GetLinkTargetAt({2, 6}) == "pull-link");
  REQUIRE(editor.RequestDecorationRefresh());
  ui.Pump();
  CHECK(editor.GetLinkTargetAt({2, 1}) == "push-sync");

  // Off-thread Publish posts safely to the UI thread.
  std::thread worker([&] {
    ce::DecorationResult bg;
    bg.links.values[2] = {{0, 4, "push-bg"}};
    push->Publish(std::move(bg));
  });
  worker.join();
  ui.PumpUntil([&] { return editor.GetLinkTargetAt({2, 1}) == "push-bg"; });

  // Clear() clears only push's slot and preserves pull's contribution.
  push->Clear();
  CHECK(editor.GetLinkTargetAt({2, 1}).empty());
  CHECK(editor.GetLinkTargetAt({2, 6}) == "pull-link");
}

TEST_CASE("TextChanged publishes before completion triggers and respects listener re-entrancy",
          "[ui][completion][events]") {
  struct TracingProvider final : ce::CompletionProvider {
    std::vector<std::string>* trace = nullptr;
    int provided = 0;

    bool IsTriggerCharacter(std::string_view character) const override {
      if (character == ".") {
        trace->push_back("is-trigger");
        return true;
      }
      return false;
    }

    Task<ce::CompletionResult> ProvideCompletions(ce::CompletionContext) override {
      trace->push_back("provide-completions");
      ++provided;
      co_return ce::CompletionResult{.items = {{.label = "size"}}};
    }
  };

  std::vector<std::string> trace;
  const ce::EditorController editor;
  const auto provider = std::make_shared<TracingProvider>();
  provider->trace = &trace;
  bool hijack_in_listener = false;
  std::optional<TaskScope> app_tasks;

  const TestApplication app([&] {
    app_tasks = UseTaskScope();
    return ce::CodeEditor(editor, {.document = "obj", .completion_providers = {provider}})
        .On<ce::EditorEvents::TextChanged>([&](const ce::TextChangedEvent&) {
          trace.push_back("text-changed");
          if (hijack_in_listener) {
            REQUIRE(editor.SetCursorPosition({0, 0}));
            return;
          }
          app_tasks->Post([&] { trace.push_back("async-did-change"); });
        });
  });

  UiTest ui(app.app, {.viewport = {600, 300}});
  ui.TapAt({80, 12});
  REQUIRE(editor.SetCursorPosition({0, 3}));

  const auto type_text = [&](std::string text) {
    const auto input = ui.ActiveTextInput();
    REQUIRE(input);
    const TextInputCommand command{.kind = TextInputCommandKind::CommitText, .text = std::move(text)};
    REQUIRE(ui.SendTextInput({input->session_id, {command}}).result_code == TextInputResultCode::Ok);
  };

  // TextChanged runs synchronously first, and tasks queued inside it run in FIFO order before ProvideCompletions.
  type_text(".");
  ui.PumpUntil([&] { return provider->provided == 1; });
  REQUIRE(trace == std::vector<std::string>{
      "text-changed", "is-trigger", "async-did-change", "provide-completions"});

  // If a TextChanged listener moves the caret, outer Dispatch skips the stale trigger.
  trace.clear();
  hijack_in_listener = true;
  REQUIRE(editor.SetCursorPosition({0, 4}));
  type_text(".");
  ui.Pump();
  ui.Pump();
  CHECK(provider->provided == 1);
  CHECK(trace == std::vector<std::string>{"text-changed"});
}

TEST_CASE("CompletionPopupConfig controls visible rows and width and applies live updates",
          "[ui][completion][popup]") {
  const ce::EditorSettings defaults;
#if !defined(__ANDROID__) && !(defined(__APPLE__) && TARGET_OS_IOS)
  CHECK(defaults.completion_popup.panel_width == Catch::Approx(400.0F));
  CHECK(defaults.completion_popup.max_visible_items == 8);
  CHECK(defaults.completion_popup.show_documentation);
  CHECK(defaults.completion_popup.documentation_width == Catch::Approx(320.0F));
#endif

  const ce::EditorController editor;
  const TestApplication app([&] { return ce::CodeEditor(editor, {.document = "obj."}); });
  UiTest ui(app.app, {.viewport = {900, 520}});
  ui.TapAt({80, 12});
  REQUIRE(editor.SetCursorPosition({0, 4}));

  std::vector<ce::CompletionItem> items;
  items.reserve(12);
  for (int i = 0; i < 12; ++i) {
    const std::string idx = (i < 10 ? "0" : "") + std::to_string(i);
    items.push_back({.label = "item_" + idx, .detail = "int()", .sort_key = idx});
  }
  REQUIRE(editor.ShowCompletionItems(std::move(items)));
  ui.PumpUntil([&] { return ui.Find(UiSelector::Text("item_00")).Exists(); });
  ui.Pump(300ms);
  ui.Pump();

  const auto list_bounds = [&] {
    return ui.FindSemantics(UiSemanticSelector::Role(SemanticRole::List)).One().bounds;
  };
  const auto default_bounds = list_bounds();
  CHECK(default_bounds.width == Catch::Approx(392.0F).margin(4.0F));
  CHECK(default_bounds.height == Catch::Approx(8.0F * 32.0F).margin(4.0F));
  CHECK(ui.Find(UiSelector::Text("item_07")).One().in_viewport);

  // Live settings update expands width and visible rows immediately.
  auto settings = *editor.GetSettings()->Get();
  settings.completion_popup.panel_width = 440.0F;
  settings.completion_popup.max_visible_items = 10;
  REQUIRE(editor.GetSettings()->Apply(settings));
  ui.Pump();
  ui.Pump();
  const auto larger_bounds = list_bounds();
  CHECK(larger_bounds.width > default_bounds.width + 30.0F);
  CHECK(larger_bounds.height == Catch::Approx(10.0F * 32.0F).margin(4.0F));
  CHECK(ui.Find(UiSelector::Text("item_09")).One().in_viewport);

  // Shrinking settings clamps visible rows and panel width immediately.
  settings.completion_popup.panel_width = 260.0F;
  settings.completion_popup.max_visible_items = 3;
  REQUIRE(editor.GetSettings()->Apply(settings));
  ui.Pump();
  ui.Pump();
  const auto smaller_bounds = list_bounds();
  CHECK(smaller_bounds.width < default_bounds.width - 100.0F);
  CHECK(smaller_bounds.height == Catch::Approx(3.0F * 32.0F).margin(4.0F));
}

TEST_CASE("Completion documentation panel shows resolved docs, flips left near right edge without moving list, "
          "and supports custom renderer",
          "[ui][completion][documentation]") {
  const ce::EditorController editor;
  const std::string line = std::string(96, 'a');
  const TestApplication app([&] { return ce::CodeEditor(editor, {.document = line}); });
  UiTest ui(app.app, {.viewport = {900, 420}});
  ui.TapAt({80, 12});
  REQUIRE(editor.SetCursorPosition({0, 2}));

  auto make_items = [] {
    ce::CompletionItem resolved_item{
        .label = "gamma",
        .sort_key = "c",
        .resolve = []() -> Task<ce::CompletionDetails> {
          co_return ce::CompletionDetails{
              .detail = "void gamma(int count)",
              .documentation = "Resolved gamma documentation body",
          };
        },
    };
    return std::vector<ce::CompletionItem>{
        {.label = "alpha",
         .detail = "int alpha(int x)",
         .sort_key = "a",
         .documentation = "Alpha documentation body"},
        {.label = "beta", .detail = "void beta()", .sort_key = "b"},
        std::move(resolved_item),
    };
  };

  REQUIRE(editor.ShowCompletionItems(make_items()));
  ui.PumpUntil([&] { return ui.Find(UiSelector::Text("Alpha documentation body")).Exists(); });
  ui.Pump(300ms);
  ui.Pump();

  const auto list_bounds = [&] {
    return ui.FindSemantics(UiSemanticSelector::Role(SemanticRole::List)).One().bounds;
  };
  const auto right_list_x = list_bounds().x;
  const auto right_doc_bounds = ui.Find(UiSelector::Text("Alpha documentation body")).One().bounds;
  CHECK(right_doc_bounds.x > right_list_x);

  // Switching to an item without documentation hides the panel without shifting the list.
  ui.PressKey(Key::ArrowDown);
  ui.PumpUntil([&] { return !ui.Find(UiSelector::Text("Alpha documentation body")).Exists(); });
  ui.Pump();
  CHECK(list_bounds().x == Catch::Approx(right_list_x).margin(1.0F));

  // Switching to a deferred item triggers resolve() and populates the documentation panel.
  ui.PressKey(Key::ArrowDown);
  ui.PumpUntil([&] { return ui.Find(UiSelector::Text("Resolved gamma documentation body")).Exists(); });
  CHECK(ui.Find(UiSelector::Text("void gamma(int count)")).Exists());

  // Near the right viewport edge, the doc panel flips to the left while keeping the list x fixed.
  REQUIRE(editor.DismissCompletion());
  REQUIRE(editor.SetCursorPosition({0, 88}));
  ui.Pump();
  REQUIRE(editor.ShowCompletionItems(make_items()));
  ui.PumpUntil([&] { return ui.Find(UiSelector::Text("Alpha documentation body")).Exists(); });
  ui.Pump(300ms);
  ui.Pump();
  const auto flipped_list_bounds = list_bounds();
  const auto left_doc_bounds = ui.Find(UiSelector::Text("Alpha documentation body")).One().bounds;
  CHECK(left_doc_bounds.x < flipped_list_bounds.x);

  ui.PressKey(Key::ArrowDown);
  ui.PumpUntil([&] { return !ui.Find(UiSelector::Text("Alpha documentation body")).Exists(); });
  ui.Pump();
  CHECK(list_bounds().x == Catch::Approx(flipped_list_bounds.x).margin(1.0F));

  // Custom documentation renderer overrides built-in text and hides when returning an empty View.
  REQUIRE(editor.SetCompletionDocumentationRenderer([](const ce::CompletionItem& item) -> View {
    if (item.label == "alpha") return Text("CUSTOM:" + item.label);
    return {};
  }));
  ui.PressKey(Key::ArrowUp);
  ui.PumpUntil([&] { return ui.Find(UiSelector::Text("CUSTOM:alpha")).Exists(); });
  CHECK_FALSE(ui.Find(UiSelector::Text("Alpha documentation body")).Exists());

  ui.PressKey(Key::ArrowDown);
  ui.PumpUntil([&] { return !ui.Find(UiSelector::Text("CUSTOM:alpha")).Exists(); });

  // Clearing the custom renderer restores the built-in documentation preview; disabling hides it.
  REQUIRE(editor.SetCompletionDocumentationRenderer({}));
  ui.PressKey(Key::ArrowUp);
  ui.PumpUntil([&] { return ui.Find(UiSelector::Text("Alpha documentation body")).Exists(); });

  auto settings = *editor.GetSettings()->Get();
  settings.completion_popup.show_documentation = false;
  REQUIRE(editor.GetSettings()->Apply(settings));
  ui.PumpUntil([&] { return !ui.Find(UiSelector::Text("Alpha documentation body")).Exists(); });
}
