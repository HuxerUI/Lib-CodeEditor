# CodeEditor

CodeEditor is a self-contained HuxerUI View with a separated headless core (`src/core`) and HuxerUI presentation/session layer (`src/codeeditor`). The component exposes a mounted editor session, document handles, typed settings and events, and providers for decorations, completion, and newline actions.

- Library ID is `org.huxerui.lib.codeeditor`.
- Include `<huxerui/codeeditor.h>` and use the `huxerui::codeeditor` namespace.
- Link the `HuxerUI::CodeEditor` CMake target.
- For language servers over SDK streams or desktop stdio, enable the optional [`HuxerUI::CodeEditorLSP` target](docs/lsp.md).

## Quick start

```cpp
#include <huxerui/codeeditor.h>
#include <huxerui/huxerui.h>

using namespace huxerui;
namespace ce = huxerui::codeeditor;

[[huxerui::composable]]
View EditorPane() {
  const auto editor = ce::UseCodeEditor();
  return ce::CodeEditor(editor, {
      .document = "int main() {\n  return 0;\n}\n",
  })
      .On<ce::EditorEvents::CursorChanged>([](const ce::CursorChangedEvent& event) {
        // event.cursor_position contains the zero-based line and UTF-16 column.
      })
      .With(Grow{});
}
```

Use `EditorEvents::DocumentLoaded` to send commands when the first document is available or when it is replaced. Supply UTF-8 text or a shared `Document` as `EditorOptions::document`. A new text value or document handle replaces the active document. Use `LoadDocument` to switch documents from an application command.

## Build

Configure your app with HuxerUI SDK 0.4 and initialize the repository's dependencies.

```sh
git submodule update --init --recursive
```

```cmake
huxerui_use_library(your_app
        TARGET HuxerUI::CodeEditor
        PATH "/path/to/Lib-CodeEditor"
)
```

Run `huxerui build <platform>` or `huxerui package <platform>` from `examples/preview`.

The desktop preview enables [language services](docs/lsp.md) by default. Open `language_server.cpp` to start a locally installed clangd. Select its status in the bottom bar to configure a trusted executable, restart or stop the server, or format code. Clearing the saved path restores system lookup. Switching samples disconnects clangd. To build the preview without LSP, configure it with `-DHUXERUI_CODEEDITOR_BUILD_LSP=OFF`.

In the sample, press F8 to visit the misspelled member and again to find the missing semicolon. Use Ctrl+. to pick a quick fix, F2 to rename a symbol, Shift+F12 to browse references, and Ctrl+Shift+O to filter document symbols. Inside a call, Ctrl+Shift+Space shows parameter hints and Alt+Up/Down cycles overloads. F12 jumps to a definition. Choose **Go to type definition** in the clangd menu to inspect the type of an inferred variable. Navigation and edits stay in the sample buffer.

Standalone desktop builds enable the Catch2 v3 test and benchmark suites by default (`codeeditor_core_tests`, `codeeditor_ui_tests`, and `codeeditor_benchmarks`). Use an SDK with `HuxerUI::testing`, run `ctest --test-dir <build-dir> --output-on-failure` for core and windowless UI tests, and run `<build-dir>/codeeditor_benchmarks` for performance benchmarks.

CTest includes a small, fixed-seed sample of editing and undo/redo scenarios. Run the extended checks and editing benchmarks separately from the build directory.

```sh
./codeeditor_core_tests "[.stress]"
./codeeditor_benchmarks "[editing]"
```

The `[editing]` filter includes the hidden million-line and 10 MiB single-line benchmarks.

## Documentation

- [API reference](docs/codeeditor.md)
- [中文 API 参考](docs/codeeditor_zh.md)
- [Custom syntax highlighting](docs/highlighting-without-sweetline.md)
- [Language servers](docs/lsp.md)

## Dependencies

The `HuxerUI::CodeEditor` library is self-contained and has no external dependencies or submodules. The preview app fetches [SweetLine](https://github.com/FinalScave/SweetLine) via CMake `FetchContent` and registers its [decoration provider](examples/preview/src/sweetline_provider.cpp) alongside the demo completion provider.

## License

Component code license is pending. SweetLine follows its upstream license.
