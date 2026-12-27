# CodeEditor API

The component returns a HuxerUI View. The mounted node owns the Core, platform text-input bridge, providers, and presentation. Use the public [controller](../include/huxerui/codeeditor/controller.h), [diff engine](../include/huxerui/codeeditor/diff.h), [diff editor](../include/huxerui/codeeditor/diff_editor.h), [models](../include/huxerui/codeeditor/model.h), [providers](../include/huxerui/codeeditor/providers.h), and [events](../include/huxerui/codeeditor/events.h) from the UI thread. Lines and columns are zero-based. Columns and platform text offsets count UTF-16 code units. Strings are UTF-8. Text ranges are half-open. Decoration viewport line ranges are inclusive.

For completion, diagnostics, navigation, formatting and rename through a language server, see [the optional CodeEditorLSP target](lsp.md).

## Mounting and documents

Create a controller with `UseCodeEditor()` during composition and pass it to `CodeEditor(controller, options)`. The controller and its copies share one binding. The editor accepts commands from the first `DocumentLoaded` event. Before that event and after unmounting, mutations return false and queries return empty values. Create a new controller for a new mount.

`EditorOptions::document` accepts a UTF-8 string or a shared `Document` handle and defaults to empty text. The editor creates an in-memory document when it mounts with text or receives a different text value. Equal text inputs and copies of the same handle reuse the active document and its editing history. A different handle or a call to `LoadDocument` replaces the document and publishes `DocumentLoaded`. The mounted session keeps its settings, theme, keymap, metadata, and providers.

Create a document with `Document(std::move(text))` for owned text or `Document::FromBuffer(buffer)` to index a retained SDK `BufferReference` or slice without copying. Keep the referenced bytes unchanged until the last document or snapshot releases them. All documents use a copy-on-write B-tree piece tree and keep edits in memory.

### Opening files

`Document::Open` accepts a local `File` or a picker `FileReference` and returns `IoResult<Document>`. It reads raw bytes, preserving the BOM, embedded NULs, malformed UTF-8 and line endings. An empty file opens successfully. Check `Succeeded()` before accessing the document.

Use `co_await Document::OpenAsync(file, mode)` from a HuxerUI task for large files and asynchronous providers. The task owns its input and builds the index on a worker where available. On single-threaded Web builds, indexing runs on the calling thread.

| `FileLoadMode` | Storage |
| --- | --- |
| `Auto` (default) | Copies files up to and including 4 MiB into memory. Larger files require a read-only mapping. |
| `InMemory` | Copies all bytes into independent memory. Use this when other tools might overwrite or truncate the file. |
| `MemoryMapped` | Maps nonempty files directly, regardless of size. Use only for stable sources. |

When a provider does not report a size, `Auto` reads at most 4 MiB plus one byte to decide whether a mapping is required. If mapping is unavailable, opening a larger file fails. The editor never imports a temporary copy or silently switches to an unbounded read.

Keep mapped files unchanged until all documents and snapshots release them. On Windows, local mappings allow rename sharing but block in-place writes and may prevent some replacement operations. On POSIX, modifying the underlying file can invalidate the editor's indexes and truncation can crash the process. File change notifications cannot protect a mapping. The application decides when to reload a document.

`GetDocument()` returns the current shared handle. Read it with `GetText()`, `GetLineText()`, `GetLineSlice()`, `GetLineColumns()`, `GetByteLength()`, and `GetLineCount()`, or capture an O(1) immutable, thread-safe `DocumentSnapshot` via `CreateSnapshot()`. The document handle remains readable on the UI thread after the editor is unmounted.

## Settings, theme, and shortcuts

Set initial settings with `EditorOptions::settings`. To update them imperatively, read `GetSettings()->Get()`, change the desired fields, and call `Apply(settings)` on the settings handle. Common fields include `editor_text_size`, `font_family`, `scale`, `wrap_mode`, `gutter_sticky`, `tab_size`, and `read_only`. Handle hit regions, scrollbar geometry, and decoration request interval and overscan use the same settings object. `EditorOptions::core_options` supplies construction-time gesture thresholds, fling physics, undo capacity, and chord timeout.

Desktop scrollbars are 6 logical units thick and remain visible while content overflows. Android and iOS use a 5-unit bar with an expanded thumb hit region. The mobile bar fades in over 300 ms on scroll and fades out over 300 ms after 700 ms of inactivity. Override `EditorSettings::scrollbar` to set a different policy.

On Android and iOS, the gutter scrolls horizontally with the document by default and Select All reveals the end of the selection. Desktop and Web pin the gutter and keep the current viewport on Select All. Each side of the line-number area has a margin of 10 logical units. Text begins 3 logical units beyond the gutter, and the default row height is 1.2 times the font height.

CodeEditor defaults to `EditorTheme::Dark()`. Use `Light()`, `Everforest()`, or `EditorTheme::FromThemeSpec()` to select or derive a palette. Apply themes declaratively or through `ApplyTheme`. `DefineTextStyle` configures a theme's syntax palette. `RegisterTextStyle` and `RegisterBatchTextStyles` register styles for the mounted session. IDs 1 through 12 identify the standard syntax styles. IDs starting at 100 are available for custom styles. `SetEditorIconProvider` resolves string icon IDs for gutter, inlay, and selection-menu icons. CodeLens commands also use string `command_id` values.

`EditorKeyMap::DefaultKeyMap()` uses the Core's VS Code-style bindings. Configure one or two `KeyChord` values per `KeyBinding`. `RegisterCommand` associates a custom command ID with a handler receiving the binding and controller. `SetKeyMap` applies the map to the session.

## Editing and navigation

| Capability | Controller methods |
| --- | --- |
| Text and undo | `InsertText`, `InsertTextAt`, `ReplaceText`, `DeleteText`, `ApplyTextEdits`, line move/copy/insert/delete, `Undo`, `Redo`, `CanUndo`, `CanRedo` |
| Cursor and selection | `SetCursorPosition`, `SetSelection`, `SelectAll`, `GetCursorPosition`, `GetSelection`, `GetSelectedText`, `GetWordRangeAtCursor`, `GetWordAtCursor` |
| Scrolling | `GotoPosition`, `ScrollToLine`, `SetScroll`, `GetScrollMetrics`, `GetPositionRect`, `GetCursorRect` |
| Folding | `FoldAt`, `UnfoldAt`, `ToggleFold`, `FoldAll`, `UnfoldAll`, `IsLineVisible` (publish regions via `DecorationProvider` / `PushDecorationProvider`) |
| Search | `Search(SearchRequest)`, `GetSearchState`, `FindNextSearchMatch`, `FindPreviousSearchMatch`, `ReplaceCurrentSearchMatch`, `ReplaceAllSearchMatches`, `ClearSearch` |
| Clipboard | `CopyToClipboard`, `CutToClipboard`, `PasteFromClipboard` use the HuxerUI platform clipboard |
| Snippets and diff | `InsertSnippet`, linked-editing tab stops, `SetDiffOriginal`, `GetDiffResult`, `GoToDiffHunk`, `GoToNextDiffHunk`, `GoToPreviousDiffHunk`, `RevertDiffHunk`, unchanged-region expand/collapse |

Pass original document coordinates to `ApplyTextEdits`. The Core checks for conflicting edits and applies the batch as one history operation. Build search UI around the search methods and inspect `SearchState` for matches, errors, and result status. Clipboard operations report the platform service's availability and result.

## Diff engine, inline diff, and side-by-side DiffEditor

`ComputeDiff()` provides a thread-safe headless diff engine combining Histogram anchoring, linear-space Myers `O((N+M)D)`, indent-boundary smoothing, whitespace/EOL normalization, and UTF-16 word/character intra-line diff spans.

- **Single-pane inline diff (`CodeEditor`)**: Call `SetDiffOriginal(original, InlineDiffOptions{})` to enable added/removed/modified line tinting, intra-line word highlights, dual line numbers, `+/-` gutter markers, scrollbar overview markers, collapsible unchanged regions, hunk navigation (`GoToNextDiffHunk` / `GoToPreviousDiffHunk`), single-undo hunk revert (`RevertDiffHunk`), context-menu copy on removed lines, and debounced worker recomputation. Pass `std::nullopt` to clear.
- **Side-by-side and unified `DiffEditor`**: Create a handle with `UseDiffEditor()` and mount `DiffEditor(controller, DiffOptions{})`. `DiffViewMode::SideBySide` pairs left (default read-only) and right (default editable) `CodeEditor` panes with a JetBrains-style center Bezier connector divider (`>>` / `<<` hunk apply/revert actions) and piecewise-linear bidirectional synchronized scrolling, plus an optional `DiffAlignmentMode::AlignedSpacers` layout. Switch seamlessly to `DiffViewMode::Unified` via `SetViewMode()` while retaining modified document edits and undo history. Supply isolated stateful syntax highlighters per side via `DiffPaneOptions::decoration_providers` or `DiffOptions::decoration_provider_factory`.

## Providers

Register provider instances in `EditorOptions` or through the controller. `LanguageConfiguration` supplies a language ID and optional bracket, auto-closing, and indentation settings. `EditorMetadata` is host-owned `std::any` data copied into each context.

### Decorations

`DecorationProvider::GetCapabilities` declares the families a provider supplies, and `GetTriggers` selects which editor state changes automatically schedule it (`TextChange | ViewportChange` by default, excluding `CursorChange`; `DecorationTrigger::None` for push-driven providers). `ProvideDecorations` receives the visible and requested line ranges, an owned text snapshot, the document generation, incremental changes, and the language and metadata. `requested_line_range` adds overscan for analysis. Each `DecorationReceiver` can deliver multiple results from any thread. Delivery is queued on the UI thread. `IsCancelled` becomes true when that provider's request is superseded, the provider is removed, the document is replaced, or the editor unmounts.

A result can update syntax, semantic and overlay spans, hints, diagnostics, document highlights, fold regions, four guide families, gutter icons, line backgrounds, phantom text, code lens, and links. Multiple providers can safely share the same `DecorationType`: each provider owns an isolated slot, so fast `ReplaceRange` / `ReplaceAll` updates or removing one provider never clear sibling providers' decorations. For each family within a provider's slot, `Merge` appends, `ReplaceRange` replaces entries in the visible line range, and `ReplaceAll` replaces that provider's full slot. Providers can replay changes if their analyzed revision matches `previous_text_revision`, or read visible slices / full text directly from the O(1) immutable `context.document` (`DocumentSnapshot`) on any worker thread.

All document decorations are supplied through `DecorationProvider`s. For external host state (such as breakpoints, debugger execution lines, build diagnostics, or fold snapshots), register a `PushDecorationProvider` and call `Publish(result)` or `Clear()` from any thread (UI-thread calls apply immediately; off-thread calls post to the UI thread). Use `RequestDecorationRefresh()`, `RequestDecorationRefresh(DecorationType)`, or `RequestDecorationRefresh(provider)` when pull-based providers need a targeted refresh. See [custom highlighting](highlighting-without-sweetline.md) for a small provider.

### Completion and newline

`CompletionProvider::ProvideCompletions` returns `Task<CompletionResult>`. Results from current providers merge by `sort_key` or label. Set `is_incomplete` when a provider needs to refine the list on more input. `IsTriggerCharacter` handles automatic triggers after `EditorEvents::TextChanged` fires, so hosts synchronizing edits in `TextChanged` (synchronously or by launching a UI task) enqueue document updates before completion requests start. Use `TriggerCompletion` to focus the editor and request candidates, `ShowCompletionItems` to display supplied items, and `DismissCompletion` to close the popup.

Configure popup width, visible row count, and side documentation preview through `EditorSettings::completion_popup` (`CompletionPopupConfig`: desktop defaults to 400×8 rows with documentation enabled; Android and iOS default to 300×4 rows without a side panel). `SetCompletionItemRenderer` customizes candidate rows, and `SetCompletionDocumentationRenderer` customizes the side documentation panel for the selected item (return an empty `View` to hide the panel for an item, or pass an empty factory to restore the built-in preview). Use non-focusable content so keyboard input stays on the editor. The editor supplies row selection, activation, scrolling, and left/right caret-aligned placement.

A completion commits `text_edit` first, followed in priority by `insert_text` and `label`. Only `text_edit` supplies a replacement range. Plain-text completion and `additional_text_edits` share a Core edit batch. `InsertTextFormat::Snippet` delegates expansion and tab stops to Core linked editing.

`NewLineActionProvider` is synchronous. Providers run in registration order and the first returned action supplies the text for the Enter command. An empty optional continues to the next provider or the default indentation behavior.

## Events and presentation

Bind events with `.On<EditorEvents::...>(handler)` on the returned View. `TextChanged` carries incremental edits, change kind, and action source. Cursor, selection, scroll, and scale events carry their current values. Fold, gutter icon, inlay, code lens, link, long-press, double-tap, and context menu events include editor-local coordinates where applicable.

Right click opens a HuxerUI context menu. Touch selection opens a horizontal toolbar centered on the visible selection. Use `SetContextMenuItemProvider` and `SetSelectionMenuItemProvider` to supply complete action lists for each show cycle. Custom actions emit typed item-click events. The built-in Open Link action emits `LinkClicked` for the host to open the target.

Use `ShowInlineSuggestion` to preview text at a document position. Tab accepts it and Escape dismisses it. Text changes and cursor movement also dismiss it. The View reports acceptance and dismissal through `EditorEvents`.

The HuxerUI text-input bridge submits each platform text-input command batch to Core in one transaction. The retained node consumes the Core result to update platform text-input state, schedule animation, dispatch events, and invalidate paint. Geometry queries use node-local layout coordinates, and HuxerUI applies the window transform.
