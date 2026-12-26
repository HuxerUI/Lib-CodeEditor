# CodeEditor

An embeddable C++20 code editor and diff viewer for HuxerUI. Use it on its own or connect a language server for completion, diagnostics and navigation.

[Quick start](#quick-start) · [Showcase](#showcase) · [100 million lines](#editing-100-million-lines) · [API reference](docs/codeeditor.md)

![C++ in CodeEditor with the active parameter highlighted in a clangd signature, inferred types and references to origin](docs/showcase/overview.png)

## Features

- Edit UTF-8 documents with undo and redo, snippets, linked editing, regex search and replace.
- Compare revisions side by side or inline and apply individual changes.
- Supply syntax highlighting, gutter icons and inline hints through [providers](include/huxerui/codeeditor/providers.h).
- Connect [language servers](docs/lsp.md) over asynchronous streams or launch a local server over stdio on desktop.

## Showcase

Select a screenshot to see it at full size.

| CodeLens and color previews | Code folding |
| :---: | :---: |
| [![Inspect and Run actions with color swatches beside hex literals](docs/showcase/codelens.png)](docs/showcase/codelens.png) | [![Three folded methods in a C++ struct](docs/showcase/folding.png)](docs/showcase/folding.png) |
| **Semantic highlighting and inlay hints** | **Member completion** |
| [![clangd shows the inferred Point type and parameter names in a function call](docs/showcase/inlay-hints.png)](docs/showcase/inlay-hints.png) | [![Member suggestions with types and function signatures for a buffer](docs/showcase/completion.png)](docs/showcase/completion.png) |
| **Hover information** | **Diagnostics and quick fixes** |
| [![Hovering over area shows its return type and declaration](docs/showcase/hover.png)](docs/showcase/hover.png) | [![A missing semicolon diagnostic with the suggested fix](docs/showcase/quick-fix.png)](docs/showcase/quick-fix.png) |
| **Find references** | **Unicode and word wrap** |
| [![Two references to size with line and column numbers](docs/showcase/references.png)](docs/showcase/references.png) | [![Kotlin strings in Chinese, Japanese, Korean and English with a wrapped line](docs/showcase/unicode-wrap.png)](docs/showcase/unicode-wrap.png) |
| **Unified diff** | **Find and replace** |
| [![Inline additions, deletions and changed words with original and modified line numbers](docs/showcase/unified-diff.png)](docs/showcase/unified-diff.png) | [![Four matches for padding with inset as the replacement](docs/showcase/find-replace.png)](docs/showcase/find-replace.png) |

## Large file performance

### Editing 100 million lines

SweetLine highlights the visible code in this **2.71 GB C++ file** as you scroll and edit. At line 50,000,000 the demo edits a string, inserts a call to `canvas.label`, then undoes and redoes the insertion. It ends by adding a comment on line 100,000,000.

![Editing syntax-highlighted C++ at lines 50,000,000 and 100,000,000 with undo and redo](docs/showcase/100-million-lines.gif)

### Editing a single 2 MiB line

With word wrap on, this entire JSON array occupies one logical line. The recording shows edits near the start and beyond column 1,000,000, followed by a jump to the last few records.

![Editing two values and undoing each replacement in a wrapped single-line JSON file](docs/showcase/single-line-json.gif)

<details>
<summary>How the recordings were made</summary>

Both recordings start after the files opened on Windows. A script used the public editor controller to perform the edits. The GIFs play at the original speed, including the pauses between actions.

| Generated file on disk | Bytes | Logical lines |
| --- | ---: | ---: |
| C++ source | 2,706,729,117 | 100,000,000 |
| JSON array | 2,097,152 | 1 |

The preview memory-mapped both files with `Document::FromFile`. The C++ file had 99,999,999 LF separators and no trailing newline. Inserting the function call raised the line count to 100,000,001. Undo restored the original count.

The preview highlights only the beginning of very long lines. The rest of the JSON remains editable as plain text.

</details>

## Quick start

Set `LIB_CODEEDITOR_COMMIT` in your application's CMake cache to the full 40-character SHA of the Lib-CodeEditor revision you want to use. Link `HuxerUI::CodeEditor` in your HuxerUI SDK 0.4 application.

```cmake
huxerui_use_library(your_app
    TARGET HuxerUI::CodeEditor
    URL "https://github.com/HuxerUI/Lib-CodeEditor.git"
    COMMIT "${LIB_CODEEDITOR_COMMIT}"
)
```

Keep the controller across recompositions and pass it to the editor.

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

## Integration

The library ID is `org.huxerui.lib.codeeditor`. The [editing core](src/core) is independent of the [HuxerUI view and session](src/codeeditor). For language services, enable the optional [`HuxerUI::CodeEditorLSP` target](docs/lsp.md#build) before importing the library.

### Run the preview

From [`examples/preview`](examples/preview), run `huxerui build <platform>` or `huxerui package <platform>`. Open `showcase.cpp` for decorations, `unicode_wrap.kt` for wrapping, or `language_server.cpp` for clangd. The built-in large-file samples go up to one million lines. Use **Open file** to try a larger local document.

<details>
<summary>Try clangd in the desktop preview</summary>

Opening `language_server.cpp` starts a locally installed clangd. Select its status in the bottom bar to configure a trusted executable, restart or stop the server, or format code. Clearing the saved path restores system lookup. Switching samples disconnects clangd.

| Action | Shortcut |
| --- | --- |
| Visit the misspelled member and then the missing semicolon | F8 |
| Request completion after typing `squ` | Ctrl+Space |
| Show quick fixes | Ctrl+. |
| Rename a symbol | F2 |
| Find references | Shift+F12 |
| Filter document symbols | Ctrl+Shift+O |
| Show parameter hints inside a call | Ctrl+Shift+Space |
| Cycle overloads | Alt+Up / Alt+Down |
| Go to definition | F12 |

Choose **Go to type definition** from the clangd menu to inspect the type of an inferred variable. Navigation and edits stay in the sample buffer. To build the preview without LSP, configure it with `-DHUXERUI_CODEEDITOR_BUILD_LSP=OFF`.

</details>

<details>
<summary>Run tests and benchmarks</summary>

Standalone desktop builds enable the Catch2 v3 test and benchmark suites by default. Use an SDK with `HuxerUI::testing` and build `codeeditor_core_tests`, `codeeditor_ui_tests` and `codeeditor_benchmarks`. See [LSP tests](docs/lsp.md#tests) for the optional stream, TCP and clangd scenarios.

Run these commands from the build directory.

```sh
ctest --output-on-failure
./codeeditor_benchmarks
```

CTest includes a small, fixed-seed sample of editing and undo/redo scenarios. Run the extended checks and the editing benchmarks separately. The `[editing]` filter includes the hidden million-line and 10 MiB single-line benchmarks.

```sh
./codeeditor_core_tests "[.stress]"
./codeeditor_benchmarks "[editing]"
```

</details>

## Documentation

- [API reference](docs/codeeditor.md)
- [Custom syntax highlighting](docs/highlighting-without-sweetline.md)
- [Language servers](docs/lsp.md)

## Dependencies

The `HuxerUI::CodeEditor` library is self-contained and has no external dependencies or submodules. The preview app fetches [SweetLine](https://github.com/FinalScave/SweetLine) via CMake `FetchContent` and registers its [decoration provider](examples/preview/src/sweetline_provider.cpp) alongside the demo completion provider.

## License

CodeEditor is distributed under the [MIT License](LICENSE). SweetLine follows its upstream license.
