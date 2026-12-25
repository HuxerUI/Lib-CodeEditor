# Language servers

The optional [LSP API](../include/huxerui/codeeditor/lsp.h) connects CodeEditor to a trusted language server. Launch a local executable over stdio or supply an already connected pair of SDK asynchronous byte streams.

## Build

Set `LIB_CODEEDITOR_COMMIT` in your application's CMake cache to the full 40-character SHA of a Lib-CodeEditor revision that includes LSP. Enable LSP before importing the library. The target links `HuxerUI::CodeEditor` publicly. The default build keeps LSP disabled and does not need a JSON dependency.

```cmake
set(HUXERUI_CODEEDITOR_BUILD_LSP ON)
huxerui_use_library(your_app
    TARGET HuxerUI::CodeEditorLSP
    URL "https://github.com/HuxerUI/Lib-CodeEditor.git"
    COMMIT "${LIB_CODEEDITOR_COMMIT}"
)
```

CMake uses an existing `nlohmann_json::nlohmann_json` target, looks for nlohmann_json 3.12, or downloads the pinned 3.12.0 release. The JSON types stay private to the implementation.

The stream API is available on desktop and mobile. Windows, Linux and macOS also support launching a local process by default. Set `HUXERUI_CODEEDITOR_LSP_STDIO=OFF` to build only the stream transport on desktop. On a streams-only build, awaiting the no-argument `StartAsync()` with a configured executable throws `std::logic_error`.

## Start with asynchronous streams

For a host-managed transport, leave `executable` and `arguments` empty. Pass two independent SDK handles by value, or move a whole connection into `FromConnection` when it owns the streams. The application opens the connection and retains the client.

These examples use `namespace ce = huxerui::codeeditor` and `using namespace huxerui`.

```cpp
Task<void> StartWithStreams(ce::LspClient& client, AsyncInputStream input, AsyncOutputStream output) {
  co_await client.StartAsync(ce::LspStreams(std::move(input), std::move(output)));
}
```

Use a dedicated channel carrying LSP messages with `Content-Length` framing. One read and one write may overlap. Custom `FromReader` and `FromWriter` callbacks must yield during waits, honor cancellation and deliver each write without waiting for the final close. A successful empty read signals EOF.

The session owns both directions. Await `StopAsync()` for the shutdown handshake, final exit message and output close. Starting again requires fresh streams. Constructing a client without a program is valid. Calling the no-argument `StartAsync()` still requires an executable.

### Use an existing connection

Applications using Lib-LocalNetwork can link `HuxerUI::LocalNetwork` and include `<huxerui/local_network_tcp.h>`. Dialing and its timeout belong to the application. The server must speak LSP over this connection.

```cpp
Task<void> Connect(ce::LspClient& client, localnetwork::Endpoint endpoint) {
  auto connection = co_await localnetwork::DialTcpAsync(std::move(endpoint));
  if (!connection.Succeeded()) throw std::runtime_error(connection.Error().message);
  co_await client.StartAsync(ce::LspStreams::FromConnection(std::move(connection).Value()));
}
```

Pass an idle connection with `Input()`, `Output()` and a nonblocking `Close() noexcept`. This also works with the same interface on a TLS connection. The client retains the connection at a stable address until its borrowed streams are released. CodeEditorLSP has no link dependency on Lib-LocalNetwork.

## Connect an editor

Keep the client alive for the workspace. Bind each mounted editor to the running session with a distinct URI. A single-file application can keep this state together for the lifetime of the pane.

```cpp
#include <huxerui/codeeditor.h>
#include <huxerui/codeeditor/lsp.h>
#include <huxerui/huxerui.h>
#include <optional>

namespace ce = huxerui::codeeditor;
using namespace huxerui;

struct CppPane {
  ce::EditorController editor;
  ce::LspClient client{ce::LspClientOptions{.executable = "clangd"}};
  std::optional<ce::LspEditorBinding> binding;

  Task<void> Start(Uri uri) {
    co_await client.StartAsync();
    binding.emplace(client, editor, ce::LspEditorOptions{
        .semantic_highlighting = true, .inlay_hints = true, .document_highlights = true});
    if (!binding->OpenDocument(uri, "cpp")) binding.reset();
  }

  View Build() {
    return ce::CodeEditor(editor).On<ce::EditorEvents::TextChanged>(
        [this](const ce::TextChangedEvent& event) {
          if (binding) binding->OnTextChanged(event);
        });
  }

  Task<void> Stop() {
    binding.reset();
    co_await client.StopAsync();
  }
};
```

Use a stable pane instance that outlives its callbacks. Launch `Start(file.ToUri())` from a task scope after the editor's first `DocumentLoaded` event. Await `Stop()` before releasing the pane. Handle exceptions from startup, queries and shutdown in the calling task. A client can restart after stopping. Create fresh bindings for the new session.

When a pane changes files, call `OpenDocument(new_uri, language_id)` on the current binding after `DocumentLoaded`, or call `CloseDocument()` if the new buffer should stay local. Forward each `TextChanged` event exactly once, including programmatic edits and undo. Keep UI calls on the application thread. The client queues messages in order and performs blocking I/O, JSON parsing, serialization and full snapshot reads on workers.

## Editor behavior

Semantic highlighting and inlay hints are disabled by default. Enable either with `LspEditorOptions` as shown above. The binding owns the enabled decoration families while open. Keep syntax highlighting in its own layer. The semantic provider maps the server's token legend to the current theme's standard `EditorStyle` IDs.

Inlay hints show text labels, including composite labels and padding. They affect layout without changing the text or undo history. The binding does not execute label commands or apply hint edits.

Range requests cover the viewport and its overscan. The binding reuses the last window while it covers the viewport and the document version is unchanged. A server refresh invalidates only the requested decoration family across open bindings in the workspace.

For servers that only support full semantic tokens, the binding caches one revision and limits requests to 1 MiB by default. Set `max_full_semantic_bytes` to zero to disable the fallback.

| Feature | Integration |
| --- | --- |
| Saving | Capture `binding.GetVersion()` alongside the snapshot you write. After a successful write, call `binding.OnDocumentSaved(saved_version)` on the application thread. A stale save is ignored. The server receives text only when requested. |
| Diagnostics | The binding owns the editor's diagnostic decorations while open. Read messages from `GetDiagnostics()`. Each publication replaces the previous one. |
| Completion | The binding installs a provider if the server supports it. Use server trigger characters or `editor.TriggerCompletion()`. The editor handles snippets, additional edits and undo. |
| Hover | Await `HoverAsync(position)` and display the returned text. Markdown remains source text. |
| Signature help | Check `IsSignatureHelpTrigger(input, popup_open)` after forwarding the edit. Await `SignatureHelpAsync(caret, input, popup_open)` or use `SignatureHelpAsync(caret)` for a manual request. Close the popup on an empty result. |
| Document highlights | Enable `document_highlights` to highlight reads, writes and other occurrences after the caret settles for 150 ms. Use `DocumentHighlightsAsync(position)` for a query without changing decorations. |
| Navigation | Await `DefinitionAsync(position)` or `ReferencesAsync(position, include_declaration)`. The host chooses a location, opens its URI and moves the caret. |
| Formatting | Await `FormatAsync(tab_size, insert_spaces)` to apply the current result as one undoable edit. |
| Rename | Await `RenameAsync(position, new_name)` to preview changes. Check each supplied version against the corresponding binding's `GetVersion()` in the same session. Review unversioned files and apply approved changes in the host. File operations are unsupported. |
| Outline | Await `DocumentSymbolsAsync()` for the symbol tree. Use `range` for breadcrumbs and `selection_range` for navigation. Flat responses preserve `container_name`. |
| Folding | Await `RefreshFoldingRangesAsync()` to replace editor folds on demand. The editor preserves matching collapsed regions. A current empty reply clears the fold set. |
| Completion details | The editor requests `completionItem/resolve` for the selected candidate. Render `detail` and `documentation` with `SetCompletionItemRenderer`. Acceptance waits for additional edits. Escape cancels it. |
| Workspace symbols | Call `client.WorkspaceSymbolsAsync(query)` without opening an editor. Results preserve server order and include a URI and range. Entries without ranges are skipped. |
| Type and implementation | `TypeDefinitionAsync(position)` and `ImplementationAsync(position)` return navigation targets. For links the range selects the target name. |
| Range formatting | `FormatRangeAsync(range, tab_size, insert_spaces)` accepts either selection direction. Empty or invalid selections are ignored. A formatter may also adjust surrounding lines. |
| CodeLens | `CodeLensesAsync()` returns all single-line lenses. For visible entries without an `item`, await `ResolveCodeLensAsync(lens)`. Publish grouped items by `range.start.line` through a `DecorationProvider` or `PushDecorationProvider`. The host owns these decorations and handles `CodeLensClicked`. Commands are never run automatically. |
| Rename preparation | When `SupportsPrepareRename()` is true, await `PrepareRenameAsync(position)` before prompting. An empty result cancels the prompt. A successful result without a range asks the host to select the identifier. Use `placeholder` when supplied. Otherwise retain the current spelling. |
| Code actions | Await `CodeActionsAsync(range)` for all actions or `CodeActionsAsync(range, "quickfix")` for fixes. A collapsed range queries the caret. The binding includes relevant server diagnostics. |

### Reviewing a quick fix

Show the returned titles in the host's menu. Use `is_preferred` to identify the server's recommendation and `disabled_reason` to explain unavailable actions. Once the user selects an action, call `ResolveCodeActionAsync` to fetch any deferred edits. An action that already contains its edits needs no extra server request.

```cpp
Task<bool> ApplySelectedFix(ce::LspEditorBinding& binding, ce::LspCodeAction selected) {
  auto action = co_await binding.ResolveCodeActionAsync(std::move(selected));
  co_return action && binding.ApplyCodeAction(*action);
}
```

The binding checks the originating editor and document version again at application time. It applies a single local edit batch with one undo step. Inspect `edits` in the host for cross-file proposals. Actions that also require a server command are identified by `command` and cannot be partially applied through this API. The client does not run commands or create, rename or delete files.

### Result handling

Use `signatures[active_signature]` to show the active overload. Its optional `active_parameter` identifies the argument. A parameter label is either a string or a pair of half-open UTF-16 offsets in the signature label. Convert offsets before slicing UTF-8 text.

Positions use zero-based UTF-16 columns. The client accepts full or incremental document sync. Queries return empty results when unsupported or superseded by a document change. Cancel an obsolete task if the caret moves without editing the document. Versioned diagnostics for old revisions are ignored. The client cannot identify a stale publication when the server omits its version.

The default request timeout is 15 seconds. The same deadline bounds the final exit write and output close after the shutdown reply. Canceling a single query sends `$/cancelRequest` without canceling the underlying reader or writer. A transport error or EOF terminates the session and releases outstanding requests. The default document limit is 8 MiB of UTF-8. An oversized file stays editable locally. Crossing the limit closes its binding. Call `OpenDocument` again after shrinking the file, or configure `max_document_bytes` before starting the client. Zero removes this limit. Prefer incremental servers for large buffers because full synchronization sends the entire document after each action.

## Tests

Configure a standalone desktop build with `-DHUXERUI_CODEEDITOR_BUILD_LSP=ON`. Build `codeeditor_lsp_tests` and run `ctest --test-dir <build-dir> -R codeeditor_lsp_tests --output-on-failure`. The stream tests run without a server installation. When stdio is enabled, CMake adds deterministic scenarios if it finds Python 3 and live C++ integration tests if it finds clangd.

To include the TCP loopback scenarios, set `-DHUXERUI_CODEEDITOR_TEST_LOCALNETWORK_PATH=/path/to/Lib-LocalNetwork` when configuring the tests. The `[tcp]` tests use an ephemeral port on 127.0.0.1.
