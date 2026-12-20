#pragma once

#include <catch2/catch_amalgamated.hpp>

#include <huxerui/codeeditor.h>
#include <huxerui/codeeditor/lsp.h>
#include <huxerui/huxerui.h>
#include <huxerui/testing/ui_test.h>

#include <thread>

namespace lsp_test {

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

inline thread_local Editor* mounted = nullptr;

inline void Run(std::function<Task<void>()> scenario, Editor* editor = nullptr, std::chrono::milliseconds tick = 2ms) {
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
    ui.Pump(tick);
    if (editor && editor->input) std::exchange(editor->input, {})(ui);
    std::this_thread::sleep_for(2ms);
  }
  mounted = nullptr;
  REQUIRE(done);
  if (failure) std::rethrow_exception(failure);
}

}  // namespace lsp_test
