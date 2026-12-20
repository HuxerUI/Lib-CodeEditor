#pragma once

/// @file
/// @brief Optional language server integration for CodeEditor.

#include <huxerui/codeeditor/controller.h>
#include <huxerui/data.h>
#include <huxerui/stream.h>
#include <huxerui/task.h>

#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace huxerui::codeeditor {

/// @brief Session settings. Only the stdio overload uses executable and arguments.
struct LspClientOptions {
  /// Program to launch directly, without a shell.
  std::string executable;
  /// Separate arguments, excluding the program name.
  std::vector<std::string> arguments;
  /// Workspace root, or no root for single-file operation.
  std::optional<Uri> root_uri;
  /// Deadline for individual requests, including initialization and shutdown.
  std::chrono::milliseconds request_timeout{15000};
  /// Skip language services above this UTF-8 size. Zero disables the limit.
  std::size_t max_document_bytes = 8 * 1024 * 1024;
};

namespace detail {
class LspSession;
class LspDocument;
struct CodeLensState;
struct CodeActionState;
}

struct LspWorkspaceSymbol;

/// @brief Exclusive, move-only endpoints for one LSP session. Supply fresh streams for each start.
/// Readers and writers must support concurrent directions and cooperate with Task cancellation.
class LspStreams {
 public:
  /// Takes ownership of independent SDK streams. Writes must reach the peer before CloseAsync().
  LspStreams(AsyncInputStream input, AsyncOutputStream output);

  /// Takes an idle connection by value and keeps it at a stable address while either stream is in use.
  /// Input() and Output() must return borrowed SDK stream references. Close() must be immediate and idempotent.
  template<class Connection>
  static LspStreams FromConnection(Connection connection) {
    return LspStreams(std::make_shared<Connection>(std::move(connection)));
  }

  LspStreams(LspStreams&&) noexcept = default;
  LspStreams& operator=(LspStreams&&) noexcept = default;
  LspStreams(const LspStreams&) = delete;
  LspStreams& operator=(const LspStreams&) = delete;

 private:
  friend class detail::LspSession;

  // Aliasing pointers retain the whole connection even while a cancelled task is unwinding.
  template<class Connection>
  explicit LspStreams(std::shared_ptr<Connection> connection)
      : input_(connection, &connection->Input()), output_(connection, &connection->Output()),
        close_([connection] { connection->Close(); }) {
    static_assert(noexcept(connection->Close()), "Connection::Close must not throw");
  }

  std::shared_ptr<AsyncInputStream> input_;
  std::shared_ptr<AsyncOutputStream> output_;
  std::function<void()> close_;
};

/// @brief One workspace connection. Use on the HuxerUI application thread.
/// Await StopAsync before releasing the client for graceful shutdown.
/// Launch, transport and protocol errors propagate as exceptions at co_await.
class LspClient {
 public:
  explicit LspClient(LspClientOptions options = {});
  ~LspClient();
  LspClient(const LspClient&) = delete;
  LspClient& operator=(const LspClient&) = delete;

  /// Launches the configured executable over stdio on Windows, Linux or macOS.
  /// Throws std::logic_error on a streams-only build. Only one start may be pending.
  Task<void> StartAsync();

  /// Negotiates LSP on an already connected byte stream. Leave executable and arguments empty.
  /// The session owns both directions through shutdown, disconnect or cancellation.
  Task<void> StartAsync(LspStreams streams);

  /// Search the workspace even when no document is open. An empty query asks for all symbols.
  Task<std::vector<LspWorkspaceSymbol>> WorkspaceSymbolsAsync(std::string query) const;

  /// Performs the shutdown handshake, or aborts an unfinished start.
  Task<void> StopAsync();

  /// Whether the initialized session currently accepts document changes and requests.
  bool IsRunning() const noexcept;

 private:
  friend class LspEditorBinding;
  Task<void> Start(std::optional<LspStreams> streams);

  LspClientOptions options_;
  std::shared_ptr<detail::LspSession> session_;
};

/// @brief A server diagnostic before splitting it into line-local editor decorations.
struct LspDiagnostic {
  TextRange range;
  DiagnosticSeverity severity;
  std::string message;
};

/// @brief A navigation target with a zero-based UTF-16 range.
struct LspLocation {
  Uri uri;
  TextRange range;
};

/// Symbol categories use the numeric values from the language server protocol.
enum class LspSymbolKind {
  Unknown = 0, File, Module, Namespace, Package, Class, Method, Property, Field, Constructor,
  Enum, Interface, Function, Variable, Constant, String, Number, Boolean, Array, Object, Key,
  Null, EnumMember, Struct, Event, Operator, TypeParameter
};

/// A workspace search result with a navigation target in any document.
struct LspWorkspaceSymbol {
  std::string name;
  LspSymbolKind kind;
  std::string container_name;
  LspLocation location;
};

/// A document outline entry. Flat responses supply a container name instead of children.
struct LspDocumentSymbol {
  std::string name;
  LspSymbolKind kind = LspSymbolKind::Unknown;
  std::string detail;
  std::string container_name;
  TextRange range;
  TextRange selection_range;
  std::vector<LspDocumentSymbol> children;
};

/// Half-open UTF-16 offsets within a signature label, independent of the document.
struct LspParameterOffsets {
  std::size_t start;
  std::size_t end;
};

struct LspParameter {
  /// Preserve the server's exact offsets when two parameters have identical text.
  std::variant<std::string, LspParameterOffsets> label;
  std::string documentation;
};

struct LspSignature {
  std::string label;
  std::string documentation;
  std::vector<LspParameter> parameters;
  /// Zero-based parameter index for this overload, absent for a parameterless call.
  std::optional<std::size_t> active_parameter;
};

struct LspSignatureHelp {
  std::vector<LspSignature> signatures;
  std::size_t active_signature = 0;
};

/// A single-line lens. Resolve only visible entries with no item before displaying them.
struct LspCodeLens {
  TextRange range;
  std::optional<CodeLensItem> item;
  /// Opaque command arguments for host review. Empty when omitted by the server.
  std::string arguments_json;

 private:
  friend struct detail::CodeLensState;
  std::shared_ptr<const detail::CodeLensState> state_;
};

/// Information for opening a rename prompt without editing the document.
struct LspRenamePreparation {
  /// An absent range asks the host to select the identifier using the language's rules.
  std::optional<TextRange> range;
  /// Suggested initial text. When absent, use the identifier's current spelling.
  std::optional<std::string> placeholder;
};

/// @brief A proposed batch for one file. The server may omit its document version.
struct LspFileEdits {
  Uri uri;
  std::optional<int> version;
  std::vector<TextEdit> edits;
};

/// @brief One proposed code action. Inspect edits before applying. Commands are never executed.
struct LspCodeAction {
  std::string title;
  std::string kind;
  bool is_preferred = false;
  std::optional<std::string> disabled_reason;
  /// Server command identifier, if this action requires a command.
  std::optional<std::string> command;
  std::vector<LspFileEdits> edits;

  /// Whether the server deferred computing this action's edits.
  bool NeedsResolve() const;

 private:
  friend struct detail::CodeActionState;
  friend class LspEditorBinding;
  std::shared_ptr<const detail::CodeActionState> state_;
};

/// @brief Optional decoration families owned by this binding while a document is open.
struct LspEditorOptions {
  /// Use the editor's semantic layer and standard theme styles. Syntax spans remain independent.
  bool semantic_highlighting = false;
  /// Display text labels such as inferred types and parameter names on visible lines.
  bool inlay_hints = false;
  /// Limit the fallback for servers that only support full semantic tokens. Zero disables that fallback.
  std::size_t max_full_semantic_bytes = 1024 * 1024;
  /// Automatically highlight reads, writes and other occurrences at the settled caret.
  bool document_highlights = false;
};

/// @brief Binds one mounted editor to an initialized client session on the application thread.
/// The binding owns the editor's diagnostics while open. Keep one binding per open URI.
/// Opening registers a completion provider when supported. Closing removes it.
/// Forward EditorEvents::TextChanged in order and reopen on DocumentLoaded with the new URI.
/// Queries return empty results for unsupported features or a changed document.
class LspEditorBinding {
 public:
  LspEditorBinding(LspClient& client, EditorController editor, LspEditorOptions options = {});
  ~LspEditorBinding();
  LspEditorBinding(const LspEditorBinding&) = delete;
  LspEditorBinding& operator=(const LspEditorBinding&) = delete;

  /// Opens the active document. Returns false if unavailable, already claimed or over the size limit.
  bool OpenDocument(Uri uri, std::string language_id);

  /// Forwards one action, including undo, redo and batch edits.
  void OnTextChanged(const TextChangedEvent& event);

  /// Notify the server after a successful save. Capture GetVersion() with the saved snapshot.
  /// Returns false if the server did not request saves or the document has since changed.
  bool OnDocumentSaved(int saved_version);

  /// Releases the current URI and its decorations. Safe to repeat.
  void CloseDocument();

  /// Whether this binding still matches the mounted document and the server is running.
  bool IsOpen() const;

  /// Version sent to this session, or zero while the document is closed.
  int GetVersion() const;

  /// Latest diagnostics for this document, invalidated by edits and subsequent publications.
  const std::vector<LspDiagnostic>& GetDiagnostics() const;

  /// Returns the hover text for presentation by the host. Markdown is preserved as source.
  Task<std::string> HoverAsync(TextPosition position) const;

  /// Queries occurrences without changing the editor. Also available when automatic highlighting is off.
  Task<LineDecorations<DocumentHighlight>> DocumentHighlightsAsync(TextPosition position) const;

  /// Query the outline in server order. Use selection_range for navigation.
  Task<std::vector<LspDocumentSymbol>> DocumentSymbolsAsync() const;

  /// Replace the active document's fold regions on demand. A current empty response clears them.
  /// Unsupported or stale requests leave existing folds untouched and return false.
  Task<bool> RefreshFoldingRangesAsync() const;

  /// Query lenses without changing the editor or running any commands.
  Task<std::vector<LspCodeLens>> CodeLensesAsync() const;

  /// Fetch the display item for a deferred lens. Rejects a stale or foreign lens.
  Task<std::optional<LspCodeLens>> ResolveCodeLensAsync(LspCodeLens lens) const;

  /// Whether this input triggers signature help. Include retrigger characters when the popup is open.
  bool IsSignatureHelpTrigger(std::string_view input, bool retrigger = false) const;

  /// Query call signatures at the caret. Omit the character for explicit invocation or a content change.
  Task<std::optional<LspSignatureHelp>> SignatureHelpAsync(TextPosition position,
                                                          std::string trigger_character = {},
                                                          bool retrigger = false) const;

  /// Returns possible definitions without changing the selection or opening files.
  Task<std::vector<LspLocation>> DefinitionAsync(TextPosition position) const;

  /// Returns definitions of the type of the symbol at the given position.
  Task<std::vector<LspLocation>> TypeDefinitionAsync(TextPosition position) const;

  /// Returns implementations of the symbol without moving the caret.
  Task<std::vector<LspLocation>> ImplementationAsync(TextPosition position) const;

  /// Finds workspace references, optionally including the symbol's declaration.
  Task<std::vector<LspLocation>> ReferencesAsync(TextPosition position, bool include_declaration = true) const;

  /// Formats the active document in one undoable batch. Returns false if no edits were applied.
  Task<bool> FormatAsync(unsigned tab_size = 4, bool insert_spaces = true) const;

  /// Format a nonempty selection in one undoable batch. Servers may extend edits to surrounding lines.
  Task<bool> FormatRangeAsync(TextRange range, unsigned tab_size = 4, bool insert_spaces = true) const;

  /// Whether the server can validate a rename before the host prompts for a new name.
  bool SupportsPrepareRename() const;

  /// An empty result means unsupported, invalid, declined or stale. Server errors propagate.
  Task<std::optional<LspRenamePreparation>> PrepareRenameAsync(TextPosition position) const;

  /// Returns proposed edits without modifying buffers or files.
  /// Preserves the order of versioned document changes.
  /// Check versions and review unversioned changes before applying a workspace edit.
  Task<std::vector<LspFileEdits>> RenameAsync(TextPosition position, std::string new_name) const;

  /// Query a selection or collapsed caret range. Pass "quickfix" to request only fixes.
  Task<std::vector<LspCodeAction>> CodeActionsAsync(TextRange range, std::string only = {}) const;

  /// Fetch a deferred edit for review. Returns no action if the document changed.
  Task<std::optional<LspCodeAction>> ResolveCodeActionAsync(LspCodeAction action) const;

  /// Apply a selected local text edit in one undo step. Rejects stale, disabled, unresolved,
  /// command-bearing and cross-file actions without applying any part of them.
  bool ApplyCodeAction(const LspCodeAction& action) const;

 private:
  std::shared_ptr<detail::LspDocument> document_;
};

}  // namespace huxerui::codeeditor
