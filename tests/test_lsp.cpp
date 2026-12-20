#include <catch2/catch_amalgamated.hpp>

#include <huxerui/codeeditor.h>
#include <huxerui/codeeditor/lsp.h>
#include <huxerui/huxerui.h>
#include <huxerui/testing/ui_test.h>

#include <filesystem>
#include <thread>

#include "lsp/session.h"

namespace {

using namespace huxerui;
using namespace std::chrono_literals;
namespace ce = huxerui::codeeditor;

struct Editor {
  ce::EditorController controller;
  std::optional<ce::LspEditorBinding> binding;
  std::function<void(testing::UiTest&)> input;

  View Build() {
    return ce::CodeEditor(controller).On<ce::EditorEvents::TextChanged>([this](const auto& event) {
      if (binding) binding->OnTextChanged(event);
    });
  }

  Task<void> ExpectDiagnostic(std::string message) {
    for (int i = 0; i < 500; ++i) {
      const auto& diagnostics = binding->GetDiagnostics();
      if (!diagnostics.empty() && diagnostics.front().message == message) break;
      co_await Delay(5ms);
    }
    REQUIRE(binding->GetDiagnostics().size() == 1);
    CHECK(binding->GetDiagnostics().front().message == message);
    CHECK(binding->GetDiagnostics().front().severity == ce::DiagnosticSeverity::DIAG_WARNING);
  }
};

thread_local Editor* mounted = nullptr;

void Run(std::function<Task<void>()> scenario, Editor* editor = nullptr) {
  bool done = false;
  std::exception_ptr failure;
  mounted = editor;
  Application app{[]() -> View {
    if (mounted) return mounted->Build();
    return Text("LSP");
  }, {.application_hooks = {[&](ApplicationContext&) {
    UseApplicationTaskScope().Launch([&]() -> Task<void> {
      try {
        co_await scenario();
      } catch (...) {
        failure = std::current_exception();
      }
      done = true;
    });
  }}}};
  testing::UiTest ui(app);
  const auto deadline = std::chrono::steady_clock::now() + 20s;
  while (!done && std::chrono::steady_clock::now() < deadline) {
    ui.Pump(2ms);
    if (editor && editor->input) std::exchange(editor->input, {})(ui);
    std::this_thread::sleep_for(2ms);
  }
  mounted = nullptr;
  REQUIRE(done);
  if (failure) std::rethrow_exception(failure);
}

TEST_CASE("LSP frames use byte lengths and survive fragmented and adjacent reads", "[lsp]") {
  const auto chunk = GENERATE(1u, 19u, 8192u);
  const std::string body = "\"\xF0\x9F\x99\x82\"";
  const std::string frames = ce::detail::MessageHeader(body.size()) + body +
      "Content-Type: application/vscode-jsonrpc; charset=utf-8\r\nContent-Length: 2\r\n\r\n{}";
  REQUIRE(frames.starts_with("Content-Length: 6\r\n\r\n"));
  ce::detail::MessageReader reader;
  std::vector<std::string> messages;
  for (std::size_t pos = 0; pos < frames.size(); pos += chunk) {
    reader.Append(std::string_view(frames).substr(pos, chunk));
    while (auto message = reader.Next()) messages.push_back(std::move(*message));
  }
  CHECK(messages == std::vector<std::string>{body, "{}"});
}

TEST_CASE("LSP rejects invalid lengths before reading a body", "[lsp]") {
  const auto bytes = GENERATE("Content-Length: -1\r\n\r\n", "Content-Length: 2x\r\n\r\n{}",
                              "Content-Length: 2\r\nContent-Length: 2\r\n\r\n{}",
                              "Content-Length: 999999999\r\n\r\n", "Content-Length: 0\r\n\r\n",
                              "Content-Type: text/plain\r\n\r\n{}");
  ce::detail::MessageReader reader;
  reader.Append(bytes);
  REQUIRE_THROWS_AS(reader.Next(), std::runtime_error);
}

TEST_CASE("LSP retains an incomplete frame after a complete one and rejects EOF", "[lsp]") {
  ce::detail::MessageReader reader;
  reader.Append("Content-Length: 2\r\n\r\n{}Content-Length: 3\r\n\r\n{}");
  REQUIRE(reader.Next() == "{}");
  CHECK_FALSE(reader.Next());
  CHECK_THROWS_AS(reader.Append({}), std::runtime_error);
}

TEST_CASE("LSP header limits are independent of delimiter fragmentation", "[lsp]") {
  std::string header = "Content-Length: 2\r\nX: ";
  header.resize(8192, 'x');
  ce::detail::MessageReader reader;
  reader.Append(header + "\r\n\r");
  CHECK_FALSE(reader.Next());
  reader.Append("\n{}");
  CHECK(reader.Next() == "{}");
  reader.Append(header + "x\r\n\r\n{}");
  CHECK_THROWS_AS(reader.Next(), std::runtime_error);
}

TEST_CASE("Semantic tokens use the server legend and document-relative UTF-16 offsets", "[lsp][semantic]") {
  using ce::detail::DecodeSemanticTokens;
  using ce::detail::Json;
  const auto document = ce::Document("zero\r\n\xF0\x9F\x99\x82" "foo(x)\r\nint").CreateSnapshot();
  const Json types = {"variable", "custom", "function", "keyword"};
  const Json reply = {{"data", {1, 2, 3, 2, 0, 0, 3, 1, 1, 0, 0, 1, 1, 0, 0,
                                1, 0, 9, 3, 0, 0, 1, 2, 7, 0, 1, 0, 1, 0, 0}}};
  const auto spans = DecodeSemanticTokens(document, types, reply);
  REQUIRE(spans.size() == 2);
  CHECK(spans.at(1) == std::vector<ce::StyleSpan>{{2, 3, static_cast<unsigned>(ce::EditorStyle::Function)},
                                                {6, 1, static_cast<unsigned>(ce::EditorStyle::Variable)}});
  CHECK(spans.at(2) == std::vector<ce::StyleSpan>{{0, 3, static_cast<unsigned>(ce::EditorStyle::Keyword)}});
  CHECK(DecodeSemanticTokens(document, types, nullptr).empty());
  CHECK_THROWS_AS(DecodeSemanticTokens(document, types, {{"data", {0, 0, 1}}}), std::runtime_error);
  CHECK_THROWS_AS(DecodeSemanticTokens(document, types, {{"data", {0, -1, 1, 0, 0}}}), std::runtime_error);
}

TEST_CASE("Inlay hints preserve same-column order, composite labels and padding", "[lsp][inlay]") {
  using ce::detail::Json;
  const auto document = ce::Document("\xF0\x9F\x99\x82x\r\n").CreateSnapshot();
  const auto at = ce::detail::Position({0, 2});
  const Json hints = {
      {{"position", at}, {"label", {{{"value", ":"}}, {{"value", "int"}}}}, {"paddingLeft", true}},
      {{"position", ce::detail::Position({0, 0})}, {"label", "first"}, {"paddingRight", true}},
      {{"position", at}, {"label", "second"}},
      {{"position", ce::detail::Position({0, 4})}, {"label", "past end"}},
      {{"position", ce::detail::Position({2, 0})}, {"label", "missing line"}}};
  const auto lines = ce::detail::DecodeInlayHints(document, hints);
  REQUIRE(lines.size() == 1);
  CHECK(lines.at(0) == std::vector<ce::InlayHint>{ce::InlayHint::Text(0, "first "),
        ce::InlayHint::Text(2, " :int"), ce::InlayHint::Text(2, "second")});
  CHECK(ce::detail::DecodeInlayHints(document, nullptr).empty());
}

TEST_CASE("A failed language server launch leaves the client stopped", "[lsp]") {
  Run([]() -> Task<void> {
    ce::LspClient client({.executable = "nonexistent-codeeditor-test-server-4ec1d"});
    bool failed = false;
    try {
      co_await client.StartAsync();
    } catch (const std::exception&) {
      failed = true;
    }
    REQUIRE(failed);
    CHECK_FALSE(client.IsRunning());
    co_await client.StopAsync();
  });
}

#ifdef CODEEDITOR_PYTHON
void WithDocument(std::string mode, std::string text,
                  std::function<Task<void>(ce::LspEditorBinding&, const ce::EditorController&)> check) {
  Editor view;
  Run([&]() -> Task<void> {
    ce::LspClient client({.executable = CODEEDITOR_PYTHON, .arguments = {CODEEDITOR_LSP_SERVER, mode}});
    co_await client.StartAsync();
    REQUIRE(view.controller.LoadDocument(ce::Document(text)));
    auto& binding = view.binding.emplace(client, view.controller);
    REQUIRE(binding.OpenDocument(Uri("file:///test.cpp"), "cpp"));
    co_await check(binding, view.controller);
    co_await client.StopAsync();
  }, &view);
}

TEST_CASE("Document symbols preserve nested and flat responses and reject stale results", "[lsp][outline]") {
  WithDocument("outline", "C f\n}", [](auto& binding, const auto& editor) -> Task<void> {
    auto symbols = co_await binding.DocumentSymbolsAsync();
    REQUIRE(symbols.size() == 1);
    CHECK(symbols[0].kind == ce::LspSymbolKind::Class);
    CHECK(symbols[0].detail == "type");
    CHECK(symbols[0].range.end == ce::TextPosition{1, 1});
    CHECK(symbols[0].selection_range.end == ce::TextPosition{0, 1});
    REQUIRE(symbols[0].children.size() == 1);
    CHECK(symbols[0].children.front().name == "f");
    auto stale = binding.DocumentSymbolsAsync();
    REQUIRE(editor.InsertText("flat"));
    auto old = co_await std::move(stale);
    CHECK(old.empty());
    auto flat = co_await binding.DocumentSymbolsAsync();
    REQUIRE(flat.size() == 1);
    CHECK(flat[0].kind == ce::LspSymbolKind::Unknown);
    CHECK(flat[0].container_name == "scope");
    CHECK(flat[0].selection_range == flat[0].range);
    CHECK(flat[0].children.empty());
  });
}

TEST_CASE("Folding refresh keeps nested collapse state and ignores obsolete requests", "[lsp][folds]") {
  WithDocument("folds", "{\n{\nx\n}\n}\nend", [](auto& binding, const auto& editor) -> Task<void> {
    auto updated = co_await binding.RefreshFoldingRangesAsync();
    REQUIRE(updated);
    CHECK_FALSE(editor.FoldAt(4));
    CHECK_FALSE(editor.FoldAt(5));
    REQUIRE(editor.FoldAt(1));
    CHECK_FALSE(editor.IsLineVisible(2));
    updated = co_await binding.RefreshFoldingRangesAsync();
    REQUIRE(updated);
    CHECK_FALSE(editor.IsLineVisible(2));
    REQUIRE(editor.FoldAt(0));
    CHECK_FALSE(editor.IsLineVisible(3));
    REQUIRE(editor.UnfoldAt(0));
    CHECK_FALSE(editor.IsLineVisible(2));
    auto stale = binding.RefreshFoldingRangesAsync();
    REQUIRE(editor.InsertTextAt({0, 0}, "clear"));
    updated = co_await std::move(stale);
    CHECK_FALSE(updated);
    CHECK_FALSE(editor.IsLineVisible(2));
    updated = co_await binding.RefreshFoldingRangesAsync();
    CHECK(updated);
    CHECK(editor.IsLineVisible(2));
    CHECK_FALSE(editor.FoldAt(1));
  });
}

TEST_CASE("Unsupported folding leaves application folds alone", "[lsp][folds]") {
  WithDocument("incremental", "a\nb", [](auto& binding, const auto& editor) -> Task<void> {
    REQUIRE(editor.SetFoldRegions({{0, 1}}));
    REQUIRE(editor.FoldAt(0));
    auto updated = co_await binding.RefreshFoldingRangesAsync();
    CHECK_FALSE(updated);
    CHECK_FALSE(editor.IsLineVisible(1));
  });
}

TEST_CASE("Only selected completions resolve and pending acceptance can be dismissed", "[lsp][completion][resolve]") {
  const bool cancel = GENERATE(false, true);
  std::optional<ce::CompletionItem> shown;
  Editor view;
  Run([&]() -> Task<void> {
    ce::LspClient client({.executable = CODEEDITOR_PYTHON, .arguments = {CODEEDITOR_LSP_SERVER, "resolve"}});
    co_await client.StartAsync();
    REQUIRE(view.controller.LoadDocument(ce::Document("header\npr")));
    view.binding.emplace(client, view.controller);
    REQUIRE(view.binding->OpenDocument(Uri("file:///test.cpp"), "cpp"));
    REQUIRE(view.controller.SetCompletionItemRenderer([&](const ce::CompletionItem& item, bool selected) -> View {
      if (selected) shown = item;
      return Text(item.label);
    }));
    view.input = [&](testing::UiTest& ui) {
      ui.TapAt({80, 12});
      REQUIRE(view.controller.SetCursorPosition({1, 2}));
      REQUIRE(view.controller.TriggerCompletion());
    };
    for (int i = 0; i < 500 && (!shown || shown->resolve); ++i) co_await Delay(5ms);
    REQUIRE(shown);
    CHECK(shown->label == "print");
    CHECK(shown->detail == "function");
    CHECK(shown->documentation == "**docs**");
    view.input = [](testing::UiTest& ui) { ui.PressKey(Key::ArrowDown); };
    co_await view.ExpectDiagnostic("pending");
    view.input = [](testing::UiTest& ui) { ui.PressKey(Key::Enter); };
    while (view.input) co_await Delay(5ms);
    CHECK(view.controller.GetDocument()->GetText() == "header\npr");
    if (cancel) {
      view.input = [](testing::UiTest& ui) { ui.PressKey(Key::Escape); };
      co_await view.ExpectDiagnostic("cancelled");
    } else {
      co_await view.binding->HoverAsync({1, 2});
      for (int i = 0; i < 500 && view.controller.GetDocument()->GetLineCount() == 2; ++i) co_await Delay(5ms);
      REQUIRE(view.controller.GetDocument()->GetText() == "import\nheader\nprompt");
      REQUIRE(view.controller.Undo());
    }
    CHECK(view.controller.GetDocument()->GetText() == "header\npr");
    co_await client.StopAsync();
  }, &view);
}

TEST_CASE("Workspace symbol search is independent of open editors", "[lsp][workspace]") {
  Run([]() -> Task<void> {
    ce::LspClient client({.executable = CODEEDITOR_PYTHON, .arguments = {CODEEDITOR_LSP_SERVER, "workspace"}});
    auto symbols = co_await client.WorkspaceSymbolsAsync("Foo");
    CHECK(symbols.empty());
    co_await client.StartAsync();
    symbols = co_await client.WorkspaceSymbolsAsync("Foo");
    REQUIRE(symbols.size() == 2);
    CHECK(symbols[0].name == "Foo");
    CHECK(symbols[0].kind == ce::LspSymbolKind::Class);
    CHECK(symbols[0].container_name == "Lib");
    CHECK(symbols[0].location.uri.ToString() == "file:///type.h");
    CHECK(symbols[0].location.range.end.column == 3);
    CHECK(symbols[1].kind == ce::LspSymbolKind::Unknown);
    CHECK(symbols[1].location.uri.ToString() == "file:///impl.cpp");
    symbols = co_await client.WorkspaceSymbolsAsync("");
    CHECK(symbols.empty());
    co_await client.StopAsync();
    symbols = co_await client.WorkspaceSymbolsAsync("Foo");
    CHECK(symbols.empty());
  });
}

TEST_CASE("Type and implementation navigation preserve targets and leave the caret alone", "[lsp][navigation]") {
  WithDocument("navigation", "abc", [](auto& binding, const auto& editor) -> Task<void> {
    REQUIRE(editor.SetCursorPosition({0, 2}));
    auto types = co_await binding.TypeDefinitionAsync({0, 1});
    REQUIRE(types.size() == 1);
    CHECK(types.front().uri.ToString() == "file:///type.h");
    CHECK(types.front().range.end.column == 3);
    auto targets = co_await binding.ImplementationAsync({0, 1});
    REQUIRE(targets.size() == 2);
    CHECK(targets[0].uri.ToString() == "file:///foo.cpp");
    CHECK(targets[1].uri.ToString() == "file:///bar.cpp");
    CHECK(targets[1].range == ce::TextRange{{0, 0}, {0, 1}});
    targets = co_await binding.ImplementationAsync({0, 0});
    CHECK(targets.empty());
    CHECK(editor.GetCursorPosition() == ce::TextPosition{0, 2});
    auto pending = binding.TypeDefinitionAsync({0, 1});
    REQUIRE(editor.InsertText("x"));
    types = co_await std::move(pending);
    CHECK(types.empty());
  });
}

TEST_CASE("Range formatting validates both UTF-16 endpoints and applies a single batch", "[lsp][format]") {
  WithDocument("range-format", "\xF0\x9F\x99\x82  a b!", [](auto& binding, const auto& editor) -> Task<void> {
    const auto original = editor.GetDocument()->GetText();
    for (const ce::TextRange range : {ce::TextRange{{0, 1}, {0, 7}}, {{0, 2}, {0, 9}}, {{0, 2}, {0, 2}},
                                      {{0, 2}, {0, 6}}}) {
      const auto applied = co_await binding.FormatRangeAsync(range, 2, false);
      CHECK_FALSE(applied);
      CHECK_FALSE(editor.CanUndo());
      CHECK(editor.GetDocument()->GetText() == original);
    }
    const auto applied = co_await binding.FormatRangeAsync({{0, 7}, {0, 2}}, 2, false);
    REQUIRE(applied);
    CHECK(editor.GetDocument()->GetText() == "\xF0\x9F\x99\x82\tab!");
    REQUIRE(editor.Undo());
    CHECK(editor.GetDocument()->GetText() == original);
    auto pending = binding.FormatRangeAsync({{0, 2}, {0, 7}}, 2, false);
    REQUIRE(editor.InsertText("!"));
    const auto stale = co_await std::move(pending);
    CHECK_FALSE(stale);
    CHECK(editor.GetDocument()->GetText() == "!" + original);
  });
}

TEST_CASE("CodeLens queries preserve arguments and resolve only requested current targets", "[lsp][lens]") {
  WithDocument("lens", "int f();\n", [](auto& binding, const auto& editor) -> Task<void> {
    auto lenses = co_await binding.CodeLensesAsync();
    REQUIRE(lenses.size() == 3);
    REQUIRE(lenses[0].item);
    CHECK(lenses[0].item->command_id == "test.run");
    CHECK(lenses[0].item->text == "Run");
    CHECK(lenses[0].arguments_json.empty());
    CHECK_FALSE(lenses[1].item);
    auto resolved = co_await binding.ResolveCodeLensAsync(lenses[1]);
    REQUIRE(resolved);
    REQUIRE(resolved->item);
    CHECK(resolved->range == lenses[1].range);
    CHECK(resolved->item->column == 4);
    CHECK(resolved->item->command_id == "refs");
    CHECK(resolved->item->text == "2 references");
    CHECK(resolved->arguments_json == R"([42,{"line":0}])");
    REQUIRE(editor.SetBatchLineCodeLens({{0, {*lenses[0].item, *resolved->item}}}));
    auto changed = co_await binding.ResolveCodeLensAsync(lenses[2]);
    CHECK_FALSE(changed);
    CHECK_FALSE(editor.CanUndo());
    REQUIRE(editor.InsertText("x"));
    for (const auto& lens : lenses) {
      auto stale = co_await binding.ResolveCodeLensAsync(lens);
      CHECK_FALSE(stale);
    }
  });
}

TEST_CASE("CodeLens skips deferred entries when the server cannot resolve them", "[lsp][lens]") {
  WithDocument("lens-ready", "int f();\n", [](auto& binding, const auto&) -> Task<void> {
    auto lenses = co_await binding.CodeLensesAsync();
    REQUIRE(lenses.size() == 1);
    auto ready = co_await binding.ResolveCodeLensAsync(lenses.front());
    REQUIRE(ready);
    REQUIRE(ready->item);
    CHECK(ready->item->text == "Run");
  });
}

TEST_CASE("Prepare rename distinguishes a suggested name, a default identifier and refusal", "[lsp][rename]") {
  WithDocument("prepare", "abc def", [](auto& binding, const auto& editor) -> Task<void> {
    REQUIRE(binding.SupportsPrepareRename());
    auto result = co_await binding.PrepareRenameAsync({0, 0});
    REQUIRE(result);
    REQUIRE(result->range);
    CHECK(*result->range == ce::TextRange{{0, 0}, {0, 3}});
    CHECK_FALSE(result->placeholder);
    result = co_await binding.PrepareRenameAsync({0, 1});
    REQUIRE(result);
    REQUIRE(result->range);
    CHECK(*result->range == ce::TextRange{{0, 0}, {0, 3}});
    CHECK(result->placeholder == "new_name");
    result = co_await binding.PrepareRenameAsync({0, 2});
    REQUIRE(result);
    CHECK_FALSE(result->range);
    CHECK_FALSE(result->placeholder);
    for (const auto column : {3u, 4u, 9u}) {
      result = co_await binding.PrepareRenameAsync({0, column});
      CHECK_FALSE(result);
    }
    CHECK_FALSE(editor.CanUndo());
    auto stale = binding.PrepareRenameAsync({0, 0});
    REQUIRE(editor.InsertText("x"));
    result = co_await std::move(stale);
    CHECK_FALSE(result);
  });
}

TEST_CASE("Direct rename remains available without prepare support", "[lsp][rename]") {
  WithDocument("features", "x", [](auto& binding, const auto& editor) -> Task<void> {
    CHECK_FALSE(binding.SupportsPrepareRename());
    const auto result = co_await binding.PrepareRenameAsync({0, 0});
    CHECK_FALSE(result);
    const auto files = co_await binding.RenameAsync({0, 0}, "simple");
    REQUIRE(files.size() == 1);
    CHECK(editor.GetDocument()->GetText() == "x");
  });
}

TEST_CASE("Server text matches Unicode batch edits and history in both sync modes", "[lsp][sync]") {
  const std::string mode = GENERATE("incremental", "full");
  CAPTURE(mode);
  Editor view;
  Run([&]() -> Task<void> {
    ce::LspClient client({.executable = CODEEDITOR_PYTHON, .arguments = {CODEEDITOR_LSP_SERVER, mode}});
    co_await client.StartAsync();
    const std::string original = "x\xF0\x9F\x99\x82y\r\nfoo";
    REQUIRE(view.controller.LoadDocument(ce::Document(original)));
    view.binding.emplace(client, view.controller);
    const Uri uri("file:///test.cpp");
    REQUIRE(view.binding->OpenDocument(uri, "cpp"));
    co_await view.ExpectDiagnostic(original);
    REQUIRE(view.controller.ApplyTextEdits({{{{0, 3}, {0, 4}}, "abc"}, {{{1, 0}, {1, 3}}, "bar\nbaz"}}));
    const std::string updated = "x\xF0\x9F\x99\x82" "abc\r\nbar\nbaz";
    CHECK(view.binding->GetDiagnostics().empty());
    co_await view.ExpectDiagnostic(updated);
    REQUIRE(view.controller.Undo());
    co_await view.ExpectDiagnostic(original);
    REQUIRE(view.controller.Redo());
    co_await view.ExpectDiagnostic(updated);
    co_await Delay(40ms);
    co_await view.ExpectDiagnostic(updated);
    REQUIRE(view.controller.LoadDocument(ce::Document("replacement")));
    CHECK_FALSE(view.binding->IsOpen());
    REQUIRE(view.binding->OpenDocument(uri, "cpp"));
    co_await view.ExpectDiagnostic("replacement");
    view.binding->CloseDocument();
    CHECK(view.binding->GetDiagnostics().empty());
    co_await client.StopAsync();
  }, &view);
}

TEST_CASE("Save notifications use the negotiated payload and the version written to disk", "[lsp][sync]") {
  const std::string mode = GENERATE("save-uri", "save-text", "save-off");
  const bool enabled = mode != "save-off";
  CAPTURE(mode);
  Editor view;
  Run([&]() -> Task<void> {
    ce::LspClient client({.executable = CODEEDITOR_PYTHON, .arguments = {CODEEDITOR_LSP_SERVER, mode}});
    co_await client.StartAsync();
    const Uri uri("file:///save.cpp");
    const std::string text = "x\xF0\x9F\x99\x82\r\n";
    REQUIRE(view.controller.LoadDocument(ce::Document(text)));
    auto& binding = view.binding.emplace(client, view.controller);
    REQUIRE(binding.OpenDocument(uri, "cpp"));
    const int initial = binding.GetVersion();
    CHECK(binding.OnDocumentSaved(initial) == enabled);
    REQUIRE(view.controller.InsertText("!"));
    CHECK_FALSE(binding.OnDocumentSaved(initial));
    const int current = binding.GetVersion();
    CHECK(binding.OnDocumentSaved(current) == enabled);
    CHECK(binding.GetVersion() == current);
    co_await view.ExpectDiagnostic(enabled ? "saved " + text + "|!" + text : "!" + text);
    REQUIRE(binding.OpenDocument(uri, "cpp"));
    CHECK_FALSE(binding.OnDocumentSaved(current));
    binding.CloseDocument();
    CHECK_FALSE(binding.OnDocumentSaved(0));
    co_await client.StopAsync();
  }, &view);
}

TEST_CASE("Semantic requests follow viewport coverage and edit versions", "[lsp][semantic]") {
  const std::string mode = GENERATE("tokens-range", "tokens-full");
  const bool range = mode == "tokens-range";
  CAPTURE(mode);
  Editor view;
  Run([&]() -> Task<void> {
    ce::LspClient client({.executable = CODEEDITOR_PYTHON, .arguments = {CODEEDITOR_LSP_SERVER, mode}});
    co_await client.StartAsync();
    std::string text;
    for (int i = 0; i < 1000; ++i) text += "int x;\n";
    REQUIRE(view.controller.LoadDocument(ce::Document(text)));
    auto& binding = view.binding.emplace(client, view.controller,
        ce::LspEditorOptions{.semantic_highlighting = true, .max_full_semantic_bytes = range ? 0u : 7001u});
    REQUIRE(binding.OpenDocument(Uri("file:///tokens.cpp"), "cpp"));
    co_await view.ExpectDiagnostic("tokens 1");
    co_await Delay(40ms);
    REQUIRE(view.controller.SetCursorPosition({0, 1}));
    REQUIRE(view.controller.RequestDecorationRefresh());
    co_await Delay(40ms);
    REQUIRE(view.controller.GotoPosition({800, 2}));
    if (range) co_await view.ExpectDiagnostic("tokens 2");
    co_await Delay(40ms);
    REQUIRE(view.controller.InsertText("a"));
    co_await view.ExpectDiagnostic(range ? "tokens 3" : "tokens 2");
    if (!range) {
      REQUIRE(view.controller.InsertText("over budget"));
      co_await Delay(60ms);
      REQUIRE(view.controller.Undo());
      co_await view.ExpectDiagnostic("tokens 3");
    }
    CHECK(binding.IsOpen());
    co_await client.StopAsync();
  }, &view);
}

TEST_CASE("Inlay hints move layout without changing text and clear on empty results or close", "[lsp][inlay]") {
  Editor view;
  Run([&]() -> Task<void> {
    ce::LspClient client({.executable = CODEEDITOR_PYTHON, .arguments = {CODEEDITOR_LSP_SERVER, "hints"}});
    co_await client.StartAsync();
    REQUIRE(view.controller.LoadDocument(ce::Document("func(x)")));
    const auto position = [&] { return view.controller.GetPositionRect({0, 6}).value().x; };
    const auto before = position();
    auto& binding = view.binding.emplace(client, view.controller, ce::LspEditorOptions{.inlay_hints = true});
    REQUIRE(binding.OpenDocument(Uri("file:///hints.cpp"), "cpp"));
    co_await view.ExpectDiagnostic("hints func(x)");
    for (int i = 0; i < 500 && position() <= before; ++i) co_await Delay(5ms);
    REQUIRE(position() > before);
    CHECK(view.controller.GetDocument()->GetText() == "func(x)");
    CHECK_FALSE(view.controller.CanUndo());
    REQUIRE(view.controller.InsertTextAt({0, 7}, ";"));
    co_await view.ExpectDiagnostic("hints func(x);");
    for (int i = 0; i < 500 && position() > before; ++i) co_await Delay(5ms);
    CHECK(position() == Catch::Approx(before));
    REQUIRE(view.controller.Undo());
    co_await view.ExpectDiagnostic("hints func(x)");
    for (int i = 0; i < 500 && position() <= before; ++i) co_await Delay(5ms);
    REQUIRE(position() > before);
    binding.CloseDocument();
    CHECK(position() == Catch::Approx(before));
    CHECK(view.controller.GetDocument()->GetText() == "func(x)");
    co_await client.StopAsync();
  }, &view);
}

TEST_CASE("Server refresh invalidates only the requested family without editing the document", "[lsp][decorations]") {
  Editor view;
  Run([&]() -> Task<void> {
    ce::LspClient client({.executable = CODEEDITOR_PYTHON, .arguments = {CODEEDITOR_LSP_SERVER, "refresh"}});
    co_await client.StartAsync();
    REQUIRE(view.controller.LoadDocument(ce::Document("func(x)")));
    const auto position = [&] { return view.controller.GetPositionRect({0, 6}).value().x; };
    const auto before = position();
    auto& binding = view.binding.emplace(client, view.controller,
        ce::LspEditorOptions{.semantic_highlighting = true, .inlay_hints = true});
    REQUIRE(binding.OpenDocument(Uri("file:///refresh.cpp"), "cpp"));
    const int version = binding.GetVersion();
    co_await view.ExpectDiagnostic("1/1");
    for (int i = 0; i < 500 && position() <= before; ++i) co_await Delay(5ms);
    REQUIRE(position() > before);
    // The test server initiates a refresh before answering the concurrent hover.
    auto hint = co_await binding.HoverAsync({0, 1});
    CHECK(hint == "inlayHint");
    co_await view.ExpectDiagnostic("1/2");
    for (int i = 0; i < 500 && position() > before; ++i) co_await Delay(5ms);
    CHECK(position() == Catch::Approx(before));
    auto semantic = co_await binding.HoverAsync({0, 2});
    CHECK(semantic == "semanticTokens");
    co_await view.ExpectDiagnostic("2/2");
    CHECK(binding.GetVersion() == version);
    CHECK_FALSE(view.controller.CanUndo());
    co_await client.StopAsync();
  }, &view);
}

TEST_CASE("Occurrences split UTF-16 ranges at line endings and preserve read and write roles", "[lsp][highlight]") {
  Editor view;
  Run([&]() -> Task<void> {
    ce::LspClient client({.executable = CODEEDITOR_PYTHON, .arguments = {CODEEDITOR_LSP_SERVER, "highlights"}});
    co_await client.StartAsync();
    REQUIRE(view.controller.LoadDocument(ce::Document("a\xF0\x9F\x99\x82z\r\nx y")));
    auto& binding = view.binding.emplace(client, view.controller);
    REQUIRE(binding.OpenDocument(Uri("file:///symbols.cpp"), "cpp"));
    auto lines = co_await binding.DocumentHighlightsAsync({0, 3});
    using Kind = ce::DocumentHighlightKind;
    REQUIRE(lines.size() == 2);
    CHECK(lines.at(0) == std::vector<ce::DocumentHighlight>{{0, 1, Kind::WRITE}, {3, 1, Kind::READ}});
    CHECK(lines.at(1) == std::vector<ce::DocumentHighlight>{{0, 1, Kind::READ}, {2, 1, Kind::TEXT}});
    auto empty = co_await binding.DocumentHighlightsAsync({0, 0});
    CHECK(empty.empty());
    CHECK(view.controller.GetCursorPosition() == ce::TextPosition{0, 0});
    co_await client.StopAsync();
  }, &view);
}

TEST_CASE("Automatic highlights cancel obsolete requests and reuse results for the same caret", "[lsp][highlight]") {
  Editor view;
  Run([&]() -> Task<void> {
    ce::LspClient client({.executable = CODEEDITOR_PYTHON, .arguments = {CODEEDITOR_LSP_SERVER, "highlights"}});
    co_await client.StartAsync();
    REQUIRE(view.controller.LoadDocument(ce::Document("abcd\nx y")));
    auto& binding = view.binding.emplace(client, view.controller, ce::LspEditorOptions{.document_highlights = true});
    REQUIRE(binding.OpenDocument(Uri("file:///symbols.cpp"), "cpp"));
    REQUIRE(view.controller.SetCursorPosition({0, 1}));
    co_await view.ExpectDiagnostic("pending");
    REQUIRE(view.controller.SetCursorPosition({0, 2}));
    REQUIRE(view.controller.SetCursorPosition({0, 3}));
    co_await view.ExpectDiagnostic("highlights 2 at 3");
    co_await Delay(40ms);
    REQUIRE(view.controller.RequestDecorationRefresh());
    co_await Delay(200ms);
    REQUIRE(view.controller.SetCursorPosition({0, 0}));
    co_await view.ExpectDiagnostic("highlights 3 at 0");
    REQUIRE(view.controller.InsertText("q"));
    REQUIRE(view.controller.SetCursorPosition({0, 0}));
    co_await view.ExpectDiagnostic("highlights 4 at 0");
    co_await client.StopAsync();
  }, &view);
}

TEST_CASE("Signature help preserves overloads, parameter offsets and retrigger context", "[lsp][signature]") {
  Editor view;
  Run([&]() -> Task<void> {
    ce::LspClient client({.executable = CODEEDITOR_PYTHON, .arguments = {CODEEDITOR_LSP_SERVER, "signatures"}});
    co_await client.StartAsync();
    REQUIRE(view.controller.LoadDocument(ce::Document("f(1,")));
    auto& binding = view.binding.emplace(client, view.controller);
    REQUIRE(binding.OpenDocument(Uri("file:///call.cpp"), "cpp"));
    CHECK(binding.IsSignatureHelpTrigger("("));
    CHECK(binding.IsSignatureHelpTrigger("(", true));
    CHECK_FALSE(binding.IsSignatureHelpTrigger(","));
    CHECK(binding.IsSignatureHelpTrigger(",", true));
    CHECK_FALSE(binding.IsSignatureHelpTrigger("x", true));
    auto first = co_await binding.SignatureHelpAsync({0, 2}, "(");
    REQUIRE(first);
    REQUIRE(first->signatures.size() == 2);
    CHECK(first->active_signature == 1);
    CHECK_FALSE(first->signatures[0].active_parameter);
    const auto& second = first->signatures[1];
    CHECK(second.label == "f(\xF0\x9F\x99\x82, n)");
    CHECK(second.documentation == "**call**");
    REQUIRE(second.parameters.size() == 2);
    CHECK(second.active_parameter == 1);
    const auto offsets = std::get<ce::LspParameterOffsets>(second.parameters[0].label);
    CHECK(offsets.start == 2);
    CHECK(offsets.end == 4);
    CHECK(std::get<std::string>(second.parameters[1].label) == "n");
    CHECK(second.parameters[1].documentation == "count");
    auto retriggered = co_await binding.SignatureHelpAsync({0, 4}, ",", true);
    REQUIRE(retriggered);
    auto changed = co_await binding.SignatureHelpAsync({0, 4}, {}, true);
    CHECK_FALSE(changed);
    auto invoked = co_await binding.SignatureHelpAsync({0, 4});
    REQUIRE(invoked);
    CHECK(invoked->active_signature == 0);
    CHECK(invoked->signatures.at(0).active_parameter == 0);
    auto stale = binding.SignatureHelpAsync({0, 4});
    REQUIRE(view.controller.InsertText("x"));
    auto obsolete = co_await std::move(stale);
    CHECK_FALSE(obsolete);
    binding.CloseDocument();
    CHECK_FALSE(binding.IsSignatureHelpTrigger("("));
    co_await client.StopAsync();
  }, &view);
}

TEST_CASE("Quick fixes preserve diagnostic data, resolve on demand and apply in one undo", "[lsp][actions]") {
  Editor view;
  Run([&]() -> Task<void> {
    ce::LspClient client({.executable = CODEEDITOR_PYTHON, .arguments = {CODEEDITOR_LSP_SERVER, "actions"}});
    co_await client.StartAsync();
    REQUIRE(view.controller.LoadDocument(ce::Document("bad(x)")));
    auto& binding = view.binding.emplace(client, view.controller);
    const Uri uri("file:///a.cpp");
    REQUIRE(binding.OpenDocument(uri, "cpp"));
    for (int i = 0; i < 500 && binding.GetDiagnostics().empty(); ++i) co_await Delay(5ms);
    REQUIRE(binding.GetDiagnostics().size() == 2);
    auto fixes = co_await binding.CodeActionsAsync({{0, 3}, {0, 3}}, "quickfix");
    REQUIRE(fixes.size() == 2);
    CHECK(fixes[0].title == "Replace");
    CHECK(fixes[0].is_preferred);
    CHECK_FALSE(fixes[0].NeedsResolve());
    CHECK(fixes[1].kind == "quickfix.import");
    CHECK(fixes[1].NeedsResolve());
    CHECK_FALSE(binding.ApplyCodeAction(fixes[1]));
    auto resolved = co_await binding.ResolveCodeActionAsync(fixes[1]);
    REQUIRE(resolved);
    CHECK_FALSE(resolved->NeedsResolve());
    REQUIRE(resolved->edits.size() == 1);
    REQUIRE(resolved->edits.front().edits.size() == 1);
    CHECK(resolved->edits.front().edits.front().new_text == "resolved");
    CHECK_FALSE(view.controller.CanUndo());
    REQUIRE(binding.ApplyCodeAction(fixes[0]));
    CHECK(view.controller.GetDocument()->GetText() == "good(y)");
    co_await view.ExpectDiagnostic("good(y)");
    REQUIRE(view.controller.Undo());
    CHECK(view.controller.GetDocument()->GetText() == "bad(x)");
    CHECK_FALSE(binding.ApplyCodeAction(fixes[0]));
    CHECK_FALSE(binding.ApplyCodeAction(*resolved));
    auto stale = co_await binding.ResolveCodeActionAsync(fixes[1]);
    CHECK_FALSE(stale);
    REQUIRE(binding.OpenDocument(uri, "cpp"));
    CHECK_FALSE(binding.ApplyCodeAction(fixes[0]));
    for (int i = 0; i < 500 && binding.GetDiagnostics().size() != 2; ++i) co_await Delay(5ms);
    auto fresh = co_await binding.CodeActionsAsync({{0, 3}, {0, 3}}, "quickfix");
    REQUIRE(fresh.size() == 2);
    auto selected = co_await binding.ResolveCodeActionAsync(fresh[1]);
    REQUIRE(selected);
    REQUIRE(binding.ApplyCodeAction(*selected));
    CHECK(view.controller.GetDocument()->GetText() == "resolved(x)");
    co_await client.StopAsync();
  }, &view);
}

TEST_CASE("Unsafe code actions cannot partially modify the active document", "[lsp][actions]") {
  Editor view;
  Run([&]() -> Task<void> {
    ce::LspClient client({.executable = CODEEDITOR_PYTHON, .arguments = {CODEEDITOR_LSP_SERVER, "actions"}});
    co_await client.StartAsync();
    REQUIRE(view.controller.LoadDocument(ce::Document("bad(x)")));
    auto& binding = view.binding.emplace(client, view.controller);
    REQUIRE(binding.OpenDocument(Uri("file:///a.cpp"), "cpp"));
    for (int i = 0; i < 500 && binding.GetDiagnostics().empty(); ++i) co_await Delay(5ms);
    auto actions = co_await binding.CodeActionsAsync({{0, 3}, {0, 0}});
    REQUIRE(actions.size() == 7);
    CHECK(actions[0].disabled_reason == "Unavailable");
    CHECK(actions[1].command == "mock.run");
    CHECK(actions[2].command == "mock.run");
    CHECK(actions[3].edits.size() == 2);
    CHECK(actions[4].disabled_reason.has_value());
    for (const auto& action : actions) {
      CAPTURE(action.title);
      CHECK_FALSE(binding.ApplyCodeAction(action));
    }
    CHECK_FALSE(view.controller.CanUndo());
    CHECK(view.controller.GetDocument()->GetText() == "bad(x)");
    co_await client.StopAsync();
  }, &view);
}

TEST_CASE("An oversized document stays editable without language services", "[lsp][sync]") {
  Editor view;
  Run([&]() -> Task<void> {
    ce::LspClient client({.executable = CODEEDITOR_PYTHON, .arguments = {CODEEDITOR_LSP_SERVER, "incremental"},
                          .max_document_bytes = 3});
    co_await client.StartAsync();
    REQUIRE(view.controller.LoadDocument(ce::Document("abc")));
    view.binding.emplace(client, view.controller);
    REQUIRE(view.binding->OpenDocument(Uri("file:///test.cpp"), "cpp"));
    REQUIRE(view.controller.InsertText("z"));
    CHECK_FALSE(view.binding->IsOpen());
    CHECK_FALSE(view.binding->OpenDocument(Uri("file:///test.cpp"), "cpp"));
    CHECK(view.controller.GetDocument()->GetText() == "zabc");
    co_await client.StopAsync();
  }, &view);
}

TEST_CASE("LSP completions respect trigger characters, typed prefixes and single-step undo", "[lsp][completion]") {
  const bool automatic = GENERATE(false, true);
  Editor view;
  std::optional<ce::CompletionItem> shown;
  Run([&]() -> Task<void> {
    ce::LspClient client({.executable = CODEEDITOR_PYTHON, .arguments = {CODEEDITOR_LSP_SERVER, "features"}});
    co_await client.StartAsync();
    REQUIRE(view.controller.LoadDocument(ce::Document(automatic ? "obj" : "header\npr")));
    view.binding.emplace(client, view.controller);
    REQUIRE(view.binding->OpenDocument(Uri("file:///test.cpp"), "cpp"));
    REQUIRE(view.controller.SetCompletionItemRenderer([&](const ce::CompletionItem& item, bool) -> View {
      shown = item;
      return Text(item.label);
    }));
    view.input = [&](testing::UiTest& ui) {
      ui.TapAt({80, 12});
      if (automatic) {
        REQUIRE(view.controller.SetCursorPosition({0, 3}));
        const auto input = ui.ActiveTextInput();
        REQUIRE(input);
        const TextInputCommand dot{.kind = TextInputCommandKind::CommitText, .text = "."};
        REQUIRE(ui.SendTextInput({input->session_id, {dot}}).result_code == TextInputResultCode::Ok);
      } else {
        REQUIRE(view.controller.SetCursorPosition({1, 2}));
        REQUIRE(view.controller.TriggerCompletion());
      }
    };
    for (int i = 0; i < 500 && !shown; ++i) co_await Delay(5ms);
    REQUIRE(shown);
    CHECK(shown->kind == (automatic ? ce::CompletionItemKind::Property : ce::CompletionItemKind::Function));
    view.input = [](testing::UiTest& ui) { ui.PressKey(Key::Enter); };
    for (int i = 0; i < 500 && view.input; ++i) co_await Delay(5ms);
    CHECK(view.controller.GetDocument()->GetText() == (automatic ? "obj.field" : "import\nheader\nprint()"));
    REQUIRE(view.controller.Undo());
    CHECK(view.controller.GetDocument()->GetText() == (automatic ? "obj." : "header\npr"));
    view.binding->CloseDocument();
    CHECK_FALSE(view.controller.TriggerCompletion());
    co_await client.StopAsync();
  }, &view);
}

TEST_CASE("Navigation preserves selection and hover rejects old versions of the same URI", "[lsp][navigation]") {
  Editor view;
  Run([&]() -> Task<void> {
    ce::LspClient client({.executable = CODEEDITOR_PYTHON, .arguments = {CODEEDITOR_LSP_SERVER, "features"}});
    co_await client.StartAsync();
    const Uri uri("file:///test.cpp");
    REQUIRE(view.controller.LoadDocument(ce::Document("old")));
    view.binding.emplace(client, view.controller);
    REQUIRE(view.binding->OpenDocument(uri, "cpp"));
    REQUIRE(view.controller.SetCursorPosition({0, 2}));
    auto locations = co_await view.binding->DefinitionAsync({0, 1});
    CHECK(view.controller.GetCursorPosition() == ce::TextPosition{0, 2});
    REQUIRE(locations.size() == 1);
    CHECK(locations.front().uri.ToString() == "file:///header.h");
    CHECK(locations.front().range == ce::TextRange{{0, 0}, {0, 0}});
    auto references = co_await view.binding->ReferencesAsync({0, 0});
    REQUIRE(references.size() == 2);
    CHECK(references[1].uri.ToString() == "file:///header.h");
    auto uses = co_await view.binding->ReferencesAsync({0, 0}, false);
    REQUIRE(uses.size() == 1);
    CHECK(uses.front().uri.ToString() == uri.ToString());
    CHECK(uses.front().range == ce::TextRange{{0, 0}, {0, 1}});
    auto deferred = view.binding->HoverAsync({0, 1});
    UseApplicationTaskScope().Launch([&]() -> Task<void> {
      co_await Delay(10ms);
      view.controller.LoadDocument(ce::Document("new"));
      view.binding->OpenDocument(uri, "cpp");
    });
    auto old = co_await view.binding->HoverAsync({0, 0});
    CHECK(old.empty());
    auto late = co_await std::move(deferred);
    CHECK(late.empty());
    auto current = co_await view.binding->HoverAsync({0, 1});
    CHECK(current == "new");
    co_await client.StopAsync();
  }, &view);
}

TEST_CASE("Formatting is one undoable edit and rejects stale or invalid batches", "[lsp][format]") {
  Editor view;
  Run([&]() -> Task<void> {
    ce::LspClient client({.executable = CODEEDITOR_PYTHON, .arguments = {CODEEDITOR_LSP_SERVER, "features"}});
    co_await client.StartAsync();
    view.binding.emplace(client, view.controller);
    const auto open = [&](const std::string& text) {
      REQUIRE(view.controller.LoadDocument(ce::Document(text)));
      REQUIRE(view.binding->OpenDocument(Uri("file:///test.cpp"), "cpp"));
    };
    open(" ab");
    auto applied = co_await view.binding->FormatAsync(2, false);
    REQUIRE(applied);
    CHECK(view.controller.GetDocument()->GetText() == "\ta b");
    co_await view.ExpectDiagnostic("\ta b");
    REQUIRE(view.controller.Undo());
    CHECK(view.controller.GetDocument()->GetText() == " ab");
    for (const auto* text : {"outside", "a\xF0\x9F\x99\x82"}) {
      open(text);
      applied = co_await view.binding->FormatAsync(2, false);
      CHECK_FALSE(applied);
      CHECK(view.controller.GetDocument()->GetText() == text);
      CHECK_FALSE(view.controller.CanUndo());
    }
    open("late");
    UseApplicationTaskScope().Launch([&]() -> Task<void> {
      co_await Delay(10ms);
      view.controller.InsertText("!");
    });
    applied = co_await view.binding->FormatAsync(2, false);
    CHECK_FALSE(applied);
    CHECK(view.controller.GetDocument()->GetText() == "!late");
    co_await client.StopAsync();
  }, &view);
}

TEST_CASE("Rename returns complete workspace proposals without touching documents", "[lsp][rename]") {
  Editor view;
  Run([&]() -> Task<void> {
    ce::LspClient client({.executable = CODEEDITOR_PYTHON, .arguments = {CODEEDITOR_LSP_SERVER, "features"}});
    co_await client.StartAsync();
    REQUIRE(view.controller.LoadDocument(ce::Document("x")));
    view.binding.emplace(client, view.controller);
    REQUIRE(view.binding->OpenDocument(Uri("file:///test.cpp"), "cpp"));
    auto changes = co_await view.binding->RenameAsync({0, 0}, "simple");
    REQUIRE(changes.size() == 1);
    CHECK_FALSE(changes.front().version);
    CHECK(changes.front().edits == std::vector<ce::TextEdit>{{{{0, 0}, {0, 1}}, "simple"}});
    auto files = co_await view.binding->RenameAsync({0, 0}, "replacement");
    REQUIRE(files.size() == 2);
    CHECK(files[0].uri.ToString() == "file:///test.cpp");
    CHECK(files[0].version == view.binding->GetVersion());
    CHECK(files[1].uri.ToString() == "file:///header.h");
    CHECK_FALSE(files[1].version);
    CHECK(files[1].edits == std::vector<ce::TextEdit>{{{{0, 0}, {0, 1}}, "replacement"}});
    bool rejected = false;
    try {
      co_await view.binding->RenameAsync({0, 0}, "resource");
    } catch (const std::runtime_error&) {
      rejected = true;
    }
    CHECK(rejected);
    CHECK(view.controller.GetDocument()->GetText() == "x");
    CHECK_FALSE(view.controller.CanUndo());
    REQUIRE(view.controller.InsertText("!"));
    CHECK(files[0].version != view.binding->GetVersion());
    co_await client.StopAsync();
    CHECK(view.binding->GetVersion() == 0);
  }, &view);
}

TEST_CASE("Cancelling a pending request ignores its late reply and keeps the connection usable", "[lsp]") {
  Editor view;
  Run([&]() -> Task<void> {
    ce::LspClient client({.executable = CODEEDITOR_PYTHON, .arguments = {CODEEDITOR_LSP_SERVER, "features"}});
    co_await client.StartAsync();
    REQUIRE(view.controller.LoadDocument(ce::Document("cancel")));
    view.binding.emplace(client, view.controller);
    REQUIRE(view.binding->OpenDocument(Uri("file:///test.cpp"), "cpp"));
    co_await view.ExpectDiagnostic("cancel");
    bool resumed = false;
    auto task = UseApplicationTaskScope().Launch([&]() -> Task<void> {
      co_await view.binding->HoverAsync({0, 0});
      resumed = true;
    });
    co_await view.ExpectDiagnostic("pending");
    task.Cancel();
    auto next = co_await view.binding->HoverAsync({0, 1});
    co_await view.ExpectDiagnostic("cancelled");
    CHECK(next == "cancel");
    CHECK_FALSE(resumed);
    co_await client.StopAsync();
  }, &view);
}

TEST_CASE("An application closing without StopAsync releases its active server and binding", "[lsp]") {
  ce::LspClient client({.executable = CODEEDITOR_PYTHON, .arguments = {CODEEDITOR_LSP_SERVER, "features"}});
  Editor view;
  Run([&]() -> Task<void> {
    co_await client.StartAsync();
    REQUIRE(view.controller.LoadDocument(ce::Document("closing")));
    view.binding.emplace(client, view.controller);
    REQUIRE(view.binding->OpenDocument(Uri("file:///test.cpp"), "cpp"));
    co_await view.ExpectDiagnostic("closing");
  }, &view);
  CHECK_FALSE(client.IsRunning());
  CHECK_NOTHROW(view.binding->CloseDocument());
  CHECK(view.binding->GetDiagnostics().empty());
}

TEST_CASE("Initialization cannot hang on a stalled or disconnected language server", "[lsp]") {
  const std::string mode = GENERATE("stall", "disconnect", "encoding");
  CAPTURE(mode);
  Run([&]() -> Task<void> {
    ce::LspClient client({.executable = CODEEDITOR_PYTHON, .arguments = {CODEEDITOR_LSP_SERVER, mode},
                          .request_timeout = mode == "stall" ? 200ms : 5s});
    std::string error;
    try {
      co_await client.StartAsync();
    } catch (const std::exception& e) {
      error = e.what();
    }
    CHECK_FALSE(error.empty());
    if (mode == "stall") CHECK(error.find("timed out") != std::string::npos);
    if (mode == "encoding") CHECK(error.find("UTF-16") != std::string::npos);
    CHECK_FALSE(client.IsRunning());
  });
}
#endif

#ifdef CODEEDITOR_CLANGD
TEST_CASE("clangd diagnoses and resolves symbols in an unsaved buffer", "[lsp][clangd]") {
  Editor view;
  Run([&]() -> Task<void> {
    ce::LspClient client({.executable = CODEEDITOR_CLANGD, .arguments = {"--background-index=false", "--clang-tidy=false"}});
    co_await client.StartAsync();
    REQUIRE(view.controller.LoadDocument(ce::Document("int x = missing_symbol;\nint foo = 1;\nint bar = foo;\n"
                                                       "int sum(int a, int b);\nint value = sum(1, 2);\n")));
    const auto uri = File((std::filesystem::temp_directory_path() / "codeeditor_lsp_test.cpp").u8string()).ToUri();
    view.binding.emplace(client, view.controller, ce::LspEditorOptions{.semantic_highlighting = true, .inlay_hints = true});
    REQUIRE(view.binding->OpenDocument(uri, "cpp"));
    for (int i = 0; i < 1000 && view.binding->GetDiagnostics().empty(); ++i) co_await Delay(5ms);
    CAPTURE(uri.ToString(), client.IsRunning());
    const auto& diagnostics = view.binding->GetDiagnostics();
    REQUIRE(std::ranges::any_of(diagnostics, [](const auto& item) {
      return item.range.start == ce::TextPosition{0, 8} && item.message.find("missing_symbol") != std::string::npos;
    }));
    auto symbols = co_await view.binding->DocumentSymbolsAsync();
    CHECK(std::ranges::any_of(symbols, [](const auto& symbol) {
      return symbol.name == "foo" && symbol.selection_range.start == ce::TextPosition{1, 4};
    }));
    if (view.binding->SupportsPrepareRename()) {
      auto prepared = co_await view.binding->PrepareRenameAsync({1, 5});
      REQUIRE(prepared);
      REQUIRE(prepared->range);
      CHECK(*prepared->range == ce::TextRange{{1, 4}, {1, 7}});
    }
    auto definitions = co_await view.binding->DefinitionAsync({2, 11});
    auto highlights = co_await view.binding->DocumentHighlightsAsync({2, 11});
    REQUIRE(highlights.contains(1));
    REQUIRE(highlights.contains(2));
    CHECK(highlights.at(2).front().column == 10);
    auto help = co_await view.binding->SignatureHelpAsync({4, 19});
    REQUIRE(help);
    const auto& signature = help->signatures.at(help->active_signature);
    CHECK(signature.label.find("sum") != std::string::npos);
    CHECK(signature.active_parameter == 1);
    REQUIRE(definitions.size() == 1);
    CHECK(definitions.front().range == ce::TextRange{{1, 4}, {1, 7}});
    auto hover = co_await view.binding->HoverAsync({2, 11});
    CHECK(hover.find("foo") != std::string::npos);
    auto uses = co_await view.binding->ReferencesAsync({1, 5}, false);
    CHECK(std::ranges::any_of(uses, [](const auto& item) {
      return item.range == ce::TextRange{{2, 10}, {2, 13}};
    }));
    auto rename = co_await view.binding->RenameAsync({1, 5}, "renamed");
    REQUIRE(rename.size() == 1);
    CHECK(rename.front().edits.size() == 2);
    CHECK(view.controller.GetDocument()->GetLineText(1) == "int foo = 1;");
    co_await client.StopAsync();
    CHECK_FALSE(view.binding->IsOpen());
  }, &view);
}

TEST_CASE("clangd repairs a missing semicolon in an unsaved document", "[lsp][clangd][actions]") {
  Editor view;
  Run([&]() -> Task<void> {
    ce::LspClient client({.executable = CODEEDITOR_CLANGD, .arguments = {"--background-index=false", "--clang-tidy=false"}});
    co_await client.StartAsync();
    const auto uri = File((std::filesystem::temp_directory_path() / "codeeditor_lsp_fix.cpp").u8string()).ToUri();
    REQUIRE(view.controller.LoadDocument(ce::Document("int number = 42\n")));
    auto& binding = view.binding.emplace(client, view.controller);
    REQUIRE(binding.OpenDocument(uri, "cpp"));
    for (int i = 0; i < 1000 && binding.GetDiagnostics().empty(); ++i) co_await Delay(5ms);
    REQUIRE_FALSE(binding.GetDiagnostics().empty());
    auto fixes = co_await binding.CodeActionsAsync(binding.GetDiagnostics().front().range, "quickfix");
    REQUIRE_FALSE(fixes.empty());
    auto fix = co_await binding.ResolveCodeActionAsync(fixes.front());
    REQUIRE(fix);
    REQUIRE(binding.ApplyCodeAction(*fix));
    CHECK(view.controller.GetDocument()->GetText() == "int number = 42;\n");
    REQUIRE(view.controller.Undo());
    CHECK(view.controller.GetDocument()->GetText() == "int number = 42\n");
    co_await client.StopAsync();
  }, &view);
}

TEST_CASE("A real clangd session initializes and exits cleanly", "[lsp][clangd]") {
  Run([]() -> Task<void> {
    ce::LspClient client({.executable = CODEEDITOR_CLANGD, .arguments = {"--background-index=false"}});
    for (int i = 0; i < 2; ++i) {
      co_await client.StartAsync();
      REQUIRE(client.IsRunning());
      co_await client.StopAsync();
      CHECK_FALSE(client.IsRunning());
    }
  });
}
#endif

}  // namespace
