#pragma once

/// @file
/// @brief Shared document handles, settings, and input models for CodeEditor.
///
/// The document model uses UTF-8 text, zero-based logical lines, and UTF-16
/// code-unit columns. Editor geometry uses logical layout units.

#include <any>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <huxerui/codeeditor/types.h>
#include <huxerui/color.h>
#include <huxerui/data.h>
#include <huxerui/file.h>
#include <huxerui/geometry.h>
#include <huxerui/resource.h>
#include <huxerui/text.h>

namespace huxerui::codeeditor {

class CoreDocument;
class DocumentSnapshot;

/// @brief Decorations grouped by zero-based logical line.
/// @tparam T Decoration type stored on each line.
template <class T>
using LineDecorations = std::map<std::size_t, std::vector<T>>;

/// @brief Full-row background colors applied to one logical line.
///
/// Transparent channels leave the corresponding region (text area or gutter)
/// unchanged so underlying diff or theme backgrounds remain visible.
struct LineBackground {
  /// Background fill across the text area for every visual row of the logical line.
  Color line_color = Color::Transparent();
  /// Optional background fill across the gutter for every visual row of the logical line.
  Color gutter_color = Color::Transparent();

  bool operator==(const LineBackground&) const = default;
};

/// Application-defined data copied into decoration, completion, and newline requests.
using EditorMetadata = std::any;
/// Resolves a string icon ID to a HuxerUI image on the UI thread. Return an empty value
/// to use the editor's fallback presentation.
using EditorIconProvider = std::function<std::optional<ImageAsset>(std::string_view)>;

/// @brief Language identity and optional editing overrides.
///
/// Empty indentation overrides use the editor settings. Omitted bracket
/// lists use the editor's current rules.
struct LanguageConfiguration {
  /// Language identifier passed to providers.
  std::string language_id;
  /// Bracket pairs used for matching. An engaged value replaces the current rules.
  std::optional<std::vector<BracketPair>> brackets;
  /// Bracket pairs inserted by automatic closing. An engaged empty list disables it.
  std::optional<std::vector<BracketPair>> auto_closing_pairs;
  /// Positive tab width in columns. An empty value uses EditorSettings::tab_size.
  std::optional<std::uint32_t> tab_size;
  /// Whether indentation uses spaces. An empty value uses EditorSettings::insert_spaces.
  std::optional<bool> insert_spaces;
};

namespace detail {
struct DocumentAccess;
struct DocumentSnapshotData;
struct EditorControllerState;
}  // namespace detail

/// Selects the original byte storage. Edits always stay in memory.
enum class FileLoadMode {
  /// Copy up to and including 4 MiB. Larger files require a read-only mapping.
  Auto,
  /// Read all bytes into independent storage, even for large files.
  InMemory,
  /// Map the source directly. The underlying file must remain unchanged.
  MemoryMapped,
};

/// @brief Shared handle to editable document storage.
///
/// Documents are expected to contain UTF-8 text; callers opening binary files
/// should handle them at the application layer if text display is not desired.
/// Storage retains raw bytes losslessly (supporting zero-copy memory mapping and
/// preserving embedded NULs), while CodeEditor and DiffEditor sanitize any
/// ill-formed UTF-8 bytes or NULs to U+FFFD at HuxerUI measurement, painting,
/// clipboard, semantics, and IME boundaries.
///
/// Copies observe edits to the same document. Access a document on its editor's
/// UI thread once it is loaded. Use CreateSnapshot() for an O(1) thread-safe
/// immutable snapshot, or GetText() to materialize a full UTF-8 copy.
class Document {
 public:
  /// @brief Creates an in-memory document.
  /// @param text Initial UTF-8 text contents. Ill-formed UTF-8 bytes are retained in storage and displayed as U+FFFD.
  explicit Document(std::string text = {});

  /// @brief Indexes the selected byte range without copying it.
  /// The document and its snapshots retain the buffer. Its owner must keep the
  /// bytes unchanged until the last reference is released.
  static Document FromBuffer(BufferReference buffer);

  /// @brief Opens a local file and indexes its raw bytes on the calling thread.
  /// @return A document (including empty files) or an I/O error. Explicit modes never fall back.
  /// Keep mapped files unchanged until all documents and snapshots release them.
  /// Windows permits rename sharing but blocks in-place writes to mapped local files.
  static IoResult<Document> Open(const File& file, FileLoadMode mode = FileLoadMode::Auto);

  /// @brief Opens a selected file using the same storage policy as a local file.
  /// Returns Unsupported when the provider lacks the required synchronous access or mapping.
  static IoResult<Document> Open(const FileReference& reference, FileLoadMode mode = FileLoadMode::Auto);

  /// @brief Opens and indexes a local file on a worker where available.
  /// Await the returned task from a running HuxerUI task scope.
  static Task<IoResult<Document>> OpenAsync(File file, FileLoadMode mode = FileLoadMode::Auto);

  /// @brief Opens a selected file, including providers that only support asynchronous reads.
  /// The task retains the reference. Auto still requires mapping above 4 MiB.
  static Task<IoResult<Document>> OpenAsync(FileReference reference, FileLoadMode mode = FileLoadMode::Auto);

  /// Captures an O(1), immutable, thread-safe snapshot of the current document revision.
  DocumentSnapshot CreateSnapshot() const;

  /// Returns the number of logical lines, including an empty trailing line.
  std::size_t GetLineCount() const;

  /// Returns the total UTF-8 byte length of the document.
  std::size_t GetByteLength() const;

  /// @brief Returns the UTF-16 column count of a logical line without its line ending.
  /// @param line Zero-based line index. Values past the end use the last line.
  std::size_t GetLineColumns(std::size_t line) const;

  /// @brief Copies a logical line as UTF-8 without its line ending.
  /// @param line Zero-based line index. Values past the end use the last line.
  std::string GetLineText(std::size_t line) const;

  /// @brief Copies a UTF-16 column slice of a logical line as UTF-8.
  /// @param line Zero-based line index. Values past the end use the last line.
  /// @param start_column Zero-based starting UTF-16 column.
  /// @param max_columns Maximum UTF-16 code units to extract.
  std::string GetLineSlice(std::size_t line, std::size_t start_column, std::size_t max_columns) const;

  /// Returns an owned UTF-8 copy of the entire document.
  std::string GetText() const;

  bool operator==(const Document&) const = default;

 private:
  explicit Document(std::shared_ptr<CoreDocument> core);

  std::shared_ptr<CoreDocument> core_;

  friend struct detail::DocumentAccess;
};

/// @brief Immutable, thread-safe snapshot of a document revision.
///
/// Capturing a snapshot is O(1) and shares unchanged storage blocks with the
/// live document through copy-on-write trees. Snapshots can be read safely on
/// worker threads without synchronizing with UI-thread edits.
class DocumentSnapshot {
 public:
  DocumentSnapshot() = default;
  DocumentSnapshot(const DocumentSnapshot&) = default;
  DocumentSnapshot(DocumentSnapshot&&) noexcept = default;
  DocumentSnapshot& operator=(const DocumentSnapshot&) = default;
  DocumentSnapshot& operator=(DocumentSnapshot&&) noexcept = default;
  ~DocumentSnapshot() = default;

  /// Reports whether this snapshot references a valid document revision.
  bool IsValid() const noexcept;

  /// Returns the number of logical lines, including an empty trailing line.
  std::size_t GetLineCount() const;

  /// Returns the total UTF-8 byte length of this snapshot.
  std::size_t GetByteLength() const;

  /// @brief Returns the UTF-16 column count of a logical line without its line ending.
  /// @param line Zero-based line index. Values past the end use the last line.
  std::size_t GetLineColumns(std::size_t line) const;

  /// @brief Copies a logical line as UTF-8 without its line ending.
  /// @param line Zero-based line index. Values past the end use the last line.
  std::string GetLineText(std::size_t line) const;

  /// @brief Copies a UTF-16 column slice of a logical line as UTF-8.
  /// @param line Zero-based line index. Values past the end use the last line.
  /// @param start_column Zero-based starting UTF-16 column.
  /// @param max_columns Maximum UTF-16 code units to extract.
  std::string GetLineSlice(std::size_t line, std::size_t start_column, std::size_t max_columns) const;

  /// @brief Copies a text range across one or more lines as UTF-8.
  /// @param range Inclusive start and exclusive end positions.
  std::string GetRangeText(const TextRange& range) const;

  /// Returns an owned UTF-8 copy of the entire snapshot.
  std::string GetText() const;

  bool operator==(const DocumentSnapshot&) const = default;

 private:
  explicit DocumentSnapshot(std::shared_ptr<const detail::DocumentSnapshotData> data);

  std::shared_ptr<const detail::DocumentSnapshotData> data_;

  friend class Document;
};

/// @brief Dimensions and documentation preview settings for the completion popup.
struct CompletionPopupConfig {
  /// Preferred width of the completion candidate list in logical layout units.
  /// Clamped to the available viewport width when smaller.
  float panel_width = 400.0F;
  /// Maximum number of candidate rows shown before scrolling.
  /// Clamped to the available vertical space around the caret.
  std::size_t max_visible_items = 8;
  /// Whether to show a side documentation panel when the selected item supplies
  /// documentation or a custom documentation renderer returns content.
  bool show_documentation = true;
  /// Preferred width of the side documentation panel in logical layout units.
  /// Shrinks gracefully or hides when the viewport lacks horizontal space.
  float documentation_width = 320.0F;

  bool operator==(const CompletionPopupConfig&) const = default;
};

/// @brief Value snapshot of the editor's layout, editing, and interaction settings.
struct EditorSettings {
  /// Positive base font size in logical layout units before applying scale.
  float editor_text_size = 14.0F;
  /// Font family for document text and gutter line numbers.
  FontFamily font_family = FontFamily::Monospace();
  /// Positive scale factor applied to the editor's base font size.
  float scale = 1.0F;
  /// Visibility policy for the gutter's fold arrows.
  FoldArrowMode fold_arrow_mode = FoldArrowMode::ALWAYS;
  /// Visual wrapping policy for logical lines.
  WrapMode wrap_mode = WrapMode::NONE;
  /// Fixed addition to line height in logical layout units.
  float line_spacing_add = 0.0F;
  /// Nonnegative multiplier applied to font height before line_spacing_add.
  float line_spacing_mult = 1.2F;
  /// Nonnegative inset between the gutter and text in logical layout units.
  float content_start_padding = 3.0F;
  /// Nonnegative line-number margin in logical layout units.
  float line_number_margin = 10.0F;
  /// Whether to draw a vertical line between the gutter and text.
  bool show_split_line = true;
  /// Whether the gutter remains pinned during horizontal scrolling.
  /// Defaults to false on Android and iOS, and true on desktop and Web.
  bool gutter_sticky = DefaultGutterSticky();
  /// Whether to display the gutter and its decorations.
  bool gutter_visible = true;
  /// Presentation of the logical line containing the caret.
  CurrentLineRenderMode current_line_render_mode = CurrentLineRenderMode::BACKGROUND;
  /// Policy for visible whitespace markers.
  WhitespaceRenderMode render_whitespace = WhitespaceRenderMode::NONE;
  /// Whether to display line-ending markers.
  bool render_line_breaks = false;
  /// Indentation applied by the default newline action.
  AutoIndentMode auto_indent_mode = AutoIndentMode::KEEP_INDENT;
  /// Whether Backspace in leading whitespace removes indentation by a tab stop.
  bool backspace_unindent = true;
  /// Whether document editing and platform text input are disabled.
  bool read_only = false;
  /// Positive default tab width in columns. Language rules may override it.
  std::uint32_t tab_size = 4;
  /// Whether indentation uses spaces by default. Language rules may override it.
  bool insert_spaces = true;
  /// Dedicated gutter icon capacity per line. Zero uses one icon in the line-number lane.
  std::uint32_t max_gutter_icons = 0;
  /// Hit areas in logical layout units on platforms that display selection handles.
  HandleConfig handles;
  /// Scrollbar geometry, visibility, and input policy in logical layout units.
  /// Defaults to a 6-unit persistent bar on desktop and a 5-unit transient bar on Android and iOS.
  ScrollbarConfig scrollbar = DefaultScrollbarConfig();
  /// Minimum interval in milliseconds between decoration requests during viewport motion.
  std::int64_t decoration_scroll_refresh_min_interval_ms = 16;
  /// Extra decoration analysis range on each side, measured in visible line counts.
  float decoration_overscan_viewport_multiplier = 1.5F;
  /// Dimensions and documentation preview policy for the code completion popup.
  /// Defaults to 400x8 rows with documentation enabled on desktop and Web, and
  /// 300x4 rows without a side documentation panel on Android and iOS.
  CompletionPopupConfig completion_popup = DefaultCompletionPopupConfig();

  bool operator==(const EditorSettings&) const = default;

 private:
  static bool DefaultGutterSticky();
  static ScrollbarConfig DefaultScrollbarConfig();
  static CompletionPopupConfig DefaultCompletionPopupConfig();
};

/// @brief UI-thread access to settings for one mounted editor.
///
/// Obtain this handle with EditorController::GetSettings(). Copies refer to
/// the same session for its mounted lifetime.
class EditorSettingsHandle {
 public:
  /// Returns a settings snapshot, or an empty value after the session unmounts.
  std::optional<EditorSettings> Get() const;
  /// @brief Applies a settings snapshot to the mounted session.
  /// @param settings Desired layout, editing, and interaction settings.
  /// @return True if applied, or false after the session unmounts.
  /// @throws std::invalid_argument If a value violates its setting constraints.
  bool Apply(EditorSettings settings) const;

 private:
  explicit EditorSettingsHandle(std::weak_ptr<detail::EditorControllerState> state);
  std::weak_ptr<detail::EditorControllerState> state_;
  friend class EditorController;
};

class EditorController;

/// @brief Value map of keyboard bindings and custom commands.
class EditorKeyMap {
 public:
  /// Invoked on the UI thread with the binding and the mounted controller.
  using CommandHandler = std::function<void(const KeyBinding&, const EditorController&)>;

  /// @brief Adds a binding or replaces a conflicting chord sequence.
  /// @param binding One or two key chords and their command ID.
  /// @throws std::invalid_argument If the first chord is empty.
  void AddBinding(KeyBinding binding);
  /// @brief Associates a custom command handler with a key binding.
  /// @param binding Binding with a custom command ID. The NONE ID requests allocation.
  /// @param handler Callback to invoke for the command.
  /// @return Assigned custom command ID.
  /// @throws std::invalid_argument If the handler or first chord is empty, or the ID is reserved.
  /// @throws std::overflow_error If no custom command ID can be allocated.
  EditorCommandId RegisterCommand(KeyBinding binding, CommandHandler handler);
  /// Returns the bindings owned by this map. Mutating the map may invalidate the reference.
  const std::vector<KeyBinding>& Bindings() const noexcept { return bindings_; }
  /// @brief Looks up a custom command callback.
  /// @param command Command ID to look up.
  /// @return An owned callback, or an empty callback for an unregistered command.
  CommandHandler GetCommand(EditorCommandId command) const;

  /// Returns the default bindings for editing, navigation, and completion.
  static EditorKeyMap DefaultKeyMap();
  /// Returns a preset with VS Code-style editing and navigation shortcuts.
  static EditorKeyMap VSCode();

 private:
  std::vector<KeyBinding> bindings_;
  std::map<EditorCommandId, CommandHandler> commands_;
  EditorCommandId next_custom_command_ = EDITOR_BUILTIN_COMMAND_MAX + 1;
};

}  // namespace huxerui::codeeditor
