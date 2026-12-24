#pragma once

/// @file
/// @brief Declarative side-by-side and unified diff viewer and editor for HuxerUI.
///
/// Include <huxerui/codeeditor/diff_editor.h> or <huxerui/codeeditor.h> and link HuxerUI::CodeEditor.
/// Create a controller with UseDiffEditor(), pass it to DiffEditor(), and bind DiffEvents on the returned View.
/// SideBySide mode pairs two full CodeEditor panes with a JetBrains-style Bezier connector divider and synchronized
/// scrolling. Unified mode displays removed lines inline while preserving controller state and modified edits.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <source_location>
#include <string>
#include <variant>
#include <vector>

#include <huxerui/codeeditor/controller.h>
#include <huxerui/codeeditor/diff.h>
#include <huxerui/view.h>

namespace huxerui::codeeditor {

namespace detail {
struct DiffControllerState;
struct DiffControllerAccess;
}  // namespace detail

/// @brief Visual layout mode of a DiffEditor View.
enum class DiffViewMode : std::uint8_t {
  /// Two full CodeEditor panes side by side separated by a connector divider.
  SideBySide = 0,
  /// Single unified editor displaying removed lines inline above corresponding modified lines.
  Unified = 1,
};

/// @brief Vertical alignment strategy used in SideBySide mode.
enum class DiffAlignmentMode : std::uint8_t {
  /// Keeps both panes compact without blank spacer blocks, linking hunks via Bezier ribbons and piecewise-linear sync scroll.
  JetBrains = 0,
  /// Inserts virtual spacer rows on the shorter side of each hunk so corresponding lines align horizontally.
  AlignedSpacers = 1,
};

/// @brief Identifies one side of a two-way diff session.
enum class DiffSide : std::uint8_t {
  /// Left (baseline / original) document pane.
  Original = 0,
  /// Right (target / modified) document pane.
  Modified = 1,
};

/// @brief Direction for transferring one or all hunks between panes.
enum class DiffActionDirection : std::uint8_t {
  /// Copies original (left) lines into the modified (right) document, reverting the change.
  OriginalToModified = 0,
  /// Copies modified lines into the original document in SideBySide mode with an editable, mounted original pane.
  ModifiedToOriginal = 1,
};

/// @brief Document, editability, and provider inputs for one side of a DiffEditor.
struct DiffPaneOptions {
  /// UTF-8 text or a shared Document handle. Defaults to empty text.
  std::variant<std::string, Document> document;
  /// Whether editing commands and platform text input are disabled in this pane.
  bool read_only = true;
  /// Optional language configuration overriding DiffOptions::language_configuration for this side.
  std::shared_ptr<const LanguageConfiguration> language_configuration;
  /// Optional provider metadata overriding DiffOptions::metadata for this side.
  std::shared_ptr<const EditorMetadata> metadata;
  /// Decoration providers registered on this side. Overrides DiffOptions::decoration_provider_factory when nonempty.
  std::vector<std::shared_ptr<DecorationProvider>> decoration_providers;
  /// Completion providers registered on this side.
  std::vector<std::shared_ptr<CompletionProvider>> completion_providers;
  /// Newline action providers registered on this side.
  std::vector<std::shared_ptr<NewLineActionProvider>> newline_action_providers;
};

/// @brief Diff-specific presentation, synchronization, and comparison settings.
struct DiffSettings {
  /// Active view layout (SideBySide or Unified).
  DiffViewMode view_mode = DiffViewMode::SideBySide;
  /// Alignment strategy in SideBySide mode (JetBrains Bezier sync or AlignedSpacers).
  DiffAlignmentMode alignment_mode = DiffAlignmentMode::JetBrains;
  /// Line-level and intra-line comparison options.
  DiffCompareOptions compare;
  /// Whether vertical scrolling is synchronized between left and right panes in SideBySide mode.
  bool sync_scroll = true;
  /// Whether horizontal scrolling is synchronized between left and right panes in SideBySide mode.
  bool sync_horizontal_scroll = true;
  /// Whether intra-line word or character diffs are highlighted inside modified hunks.
  bool show_inline_changes = true;
  /// Whether Unified mode renders paired original and modified line numbers in the gutter.
  bool show_dual_line_numbers = true;
  /// Whether gutter '+' / '-' / '~' change markers are drawn.
  bool show_gutter_markers = true;
  /// Whether vertical scrollbar tracks paint diff overview markers.
  bool show_overview_markers = true;
  /// Whether interactive hunk apply/revert buttons ('>>' / '<<') appear in the center divider.
  bool show_hunk_actions = true;
  /// Whether unchanged regions outside unchanged_context_lines start collapsed.
  bool collapse_unchanged_regions = false;
  /// Number of unchanged lines kept visible around each hunk when collapsing is enabled.
  std::size_t unchanged_context_lines = 3;
  /// Minimum hidden line count required to form a collapsed unchanged region.
  std::size_t min_collapse_lines = 4;
  /// Positive finite width in logical layout units of the center connector divider in SideBySide mode.
  float divider_width = 32.0F;
  /// Nonnegative debounce delay in milliseconds before recomputing diff after a live document edit.
  std::int32_t recompute_debounce_ms = 80;

  bool operator==(const DiffSettings&) const = default;
};

/// @brief Declarative inputs for one DiffEditor View.
///
/// Defaults to an editable modified (right) pane compared against a read-only original (left) pane.
/// Keep provider instances and factories stable across composition until their inputs change.
/// @see DiffEditor(), DiffController, UseDiffEditor()
struct DiffOptions {
  /// Left (baseline) pane inputs; read-only by default.
  DiffPaneOptions original = {.read_only = true};
  /// Right (comparison) pane inputs; editable by default.
  DiffPaneOptions modified = {.read_only = false};
  /// Construction-time editor core options shared by both panes.
  CoreOptions core_options = DefaultCoreOptions();
  /// Shared typography, wrapping, tab, and interaction settings; each pane's read_only overrides editor_settings.read_only.
  EditorSettings editor_settings;
  /// Diff layout, comparison, synchronization, and divider settings.
  DiffSettings diff_settings;
  /// Explicit palette shared by both panes and the center divider. An empty value selects EditorTheme::Dark().
  std::optional<EditorTheme> theme;
  /// Shared keyboard bindings and custom commands. An empty pointer selects EditorKeyMap::DefaultKeyMap().
  std::shared_ptr<const EditorKeyMap> key_map;
  /// Default language configuration used by panes that do not specify their own.
  std::shared_ptr<const LanguageConfiguration> language_configuration;
  /// Default provider metadata used by panes that do not specify their own.
  std::shared_ptr<const EditorMetadata> metadata;
  /// Optional factory invoked per active side to construct isolated stateful decoration providers (such as syntax
  /// highlighters). Invoked when a pane mounts or remounts, when factory/explicit-provider mode changes, or when
  /// that side's document, language configuration, or metadata changes declaratively. To swap providers independently
  /// of those inputs, supply stable shared_ptr instances via DiffPaneOptions::decoration_providers.
  std::function<std::vector<std::shared_ptr<DecorationProvider>>(DiffSide)> decoration_provider_factory;

 private:
  static CoreOptions DefaultCoreOptions();
};

/// @brief Notification emitted when the focused diff hunk changes.
struct ActiveHunkChangedEvent {
  /// Active hunk index, or std::nullopt when no hunk is selected.
  std::optional<std::size_t> hunk_index;
  /// Snapshot of the active hunk when present.
  std::optional<DiffHunk> hunk;
};

/// @brief Notification emitted after a hunk is transferred between panes.
struct HunkActionEvent {
  /// Zero-based index of the hunk prior to recomputation.
  std::size_t hunk_index = 0;
  /// Direction of the transfer that was executed.
  DiffActionDirection direction = DiffActionDirection::OriginalToModified;
  /// Snapshot of the transferred hunk prior to editing.
  DiffHunk hunk;
};

/// @brief Event keys accepted by the View returned from DiffEditor().
struct DiffEvents {
  /// The DiffEditor session and its active pane(s) are mounted and ready to accept controller commands.
  struct Ready : Event<void()> {};
  /// The diff comparison finished or was cleared.
  struct DiffUpdated : Event<void(const DiffUpdatedEvent&)> {};
  /// The focused hunk changed through navigation or user interaction.
  struct ActiveHunkChanged : Event<void(const ActiveHunkChangedEvent&)> {};
  /// A hunk was transferred via ApplyHunk(), RevertHunk(), or a divider action button.
  struct HunkActionApplied : Event<void(const HunkActionEvent&)> {};
  /// The layout switched between SideBySide and Unified modes.
  struct ViewModeChanged : Event<void(DiffViewMode)> {};
  /// The original (left) document text changed.
  struct OriginalTextChanged : Event<void(const TextChangedEvent&)> {};
  /// The modified (right) document text changed.
  struct ModifiedTextChanged : Event<void(const TextChangedEvent&)> {};
};

/// @brief UI-thread handle to one mounted DiffEditor View.
///
/// Copies share the same binding. Commands take effect once DiffEvents::Ready fires and return false before mount
/// or after unmount. All calls must occur on the owning UI thread.
/// @see UseDiffEditor(), DiffEditor()
class DiffController {
 public:
  /// @brief Creates an unbound handle for one DiffEditor View. Use UseDiffEditor() to retain across composition.
  DiffController();
  DiffController(const DiffController&) = default;
  DiffController(DiffController&&) noexcept = default;
  DiffController& operator=(const DiffController&) = default;
  DiffController& operator=(DiffController&&) noexcept = default;
  ~DiffController() = default;

  /// @brief Switches between SideBySide and Unified modes while preserving current document contents and modified undo history.
  /// @param mode Target layout mode.
  /// @return True if accepted by the mounted session, otherwise false.
  bool SetViewMode(DiffViewMode mode) const;

  /// @brief Returns the active layout mode of the mounted session.
  /// @return Active mode, or std::nullopt outside the mounted session.
  std::optional<DiffViewMode> GetViewMode() const;

  /// @brief Replaces diff layout, synchronization, and comparison settings on the mounted session.
  /// @param settings Updated diff settings.
  /// @return True if applied, otherwise false.
  /// @throws std::invalid_argument If divider_width is nonpositive or nonfinite, or recompute_debounce_ms is negative.
  bool ApplyDiffSettings(DiffSettings settings) const;

  /// @brief Returns a copy of the active diff settings.
  /// @return Active settings, or std::nullopt outside the mounted session.
  std::optional<DiffSettings> GetDiffSettings() const;

  /// @brief Applies shared editor settings to active panes while preserving per-pane read-only flags.
  /// @param settings Shared typography, wrapping, and interaction settings.
  /// @return True if applied, otherwise false.
  /// @throws std::invalid_argument If settings violate EditorSettings validation rules.
  bool ApplyEditorSettings(EditorSettings settings) const;

  /// @brief Applies a visual theme to both panes and the center connector divider.
  /// @param theme Palette and registered syntax styles.
  /// @return True if applied, otherwise false.
  /// @throws std::invalid_argument If theme.caret_width is nonpositive or nonfinite.
  bool ApplyTheme(EditorTheme theme) const;

  /// @brief Updates editability of one diff pane without reloading its document.
  /// @param side Pane to update.
  /// @param read_only True to disallow edits in that pane; false to allow editing.
  /// @return True if applied, otherwise false.
  bool SetReadOnly(DiffSide side, bool read_only) const;

  /// @brief Replaces the original (left) document and triggers a diff recomputation.
  /// @param document Nonempty replacement document handle.
  /// @return True if applied, otherwise false.
  /// @throws std::invalid_argument If document is empty.
  bool LoadOriginal(Document document) const;

  /// @brief Replaces the modified (right) document and triggers a diff recomputation.
  /// @param document Nonempty replacement document handle.
  /// @return True if applied, otherwise false.
  /// @throws std::invalid_argument If document is empty.
  bool LoadModified(Document document) const;

  /// @brief Replaces both original and modified documents atomically and triggers one diff recomputation.
  /// @param original Nonempty baseline document handle.
  /// @param modified Nonempty comparison document handle.
  /// @return True if applied, otherwise false.
  /// @throws std::invalid_argument If either document handle is empty.
  bool LoadDocuments(Document original, Document modified) const;

  /// @brief Reads the active original (left) document snapshot.
  /// @return Document handle, or std::nullopt outside the mounted session.
  std::optional<Document> GetOriginalDocument() const;

  /// @brief Reads the active modified (right) document snapshot.
  /// @return Document handle, or std::nullopt outside the mounted session.
  std::optional<Document> GetModifiedDocument() const;

  /// @brief Returns the controller for the original (left) CodeEditor pane.
  /// @return Bound EditorController in SideBySide mode; an inactive handle in Unified mode or when unmounted.
  EditorController GetOriginalEditor() const;

  /// @brief Returns the controller for the modified (right or unified) CodeEditor pane.
  /// @return Bound EditorController while mounted; an inactive handle when unmounted.
  EditorController GetModifiedEditor() const;

  /// @brief Returns the latest computed DiffResult snapshot.
  /// @return Current diff result, or std::nullopt outside the mounted session.
  std::optional<DiffResult> GetDiffResult() const;

  /// @brief Returns the zero-based index of the currently focused hunk.
  /// @return Active hunk index, or std::nullopt when no hunk is selected.
  std::optional<std::size_t> GetActiveHunkIndex() const;

  /// @brief Scrolls both panes (or the unified pane) to reveal and focus one hunk.
  /// @param hunk_index Zero-based index into GetDiffResult()->hunks.
  /// @return True if the hunk exists and was focused, otherwise false.
  bool GoToHunk(std::size_t hunk_index) const;

  /// @brief Navigates to the next hunk after the current active hunk or caret position.
  /// @param wrap True to wrap from the last hunk to hunk 0.
  /// @return True if a hunk was focused, otherwise false.
  bool GoToNextHunk(bool wrap = true) const;

  /// @brief Navigates to the previous hunk before the current active hunk or caret position.
  /// @param wrap True to wrap from hunk 0 to the last hunk.
  /// @return True if a hunk was focused, otherwise false.
  bool GoToPreviousHunk(bool wrap = true) const;

  /// @brief Transfers one hunk's text across panes as a single undoable edit on the destination document.
  /// @param hunk_index Zero-based index into GetDiffResult()->hunks.
  /// @param direction Transfer direction (OriginalToModified or ModifiedToOriginal).
  /// @return True if applied. Returns false for a stale diff, a read-only or unmounted destination, or an invalid index.
  bool ApplyHunk(std::size_t hunk_index, DiffActionDirection direction) const;

  /// @brief Reverts one hunk in the modified document back to its original lines.
  /// @param hunk_index Zero-based index into GetDiffResult()->hunks.
  /// @return True if applied; equivalent to ApplyHunk(hunk_index, DiffActionDirection::OriginalToModified).
  bool RevertHunk(std::size_t hunk_index) const;

  /// @brief Transfers every hunk in one direction as a single undoable edit on the destination document.
  /// @param direction Transfer direction (OriginalToModified or ModifiedToOriginal).
  /// @return True if applied. Returns false if there are no hunks or the destination pane is read-only or unmounted.
  bool ApplyAllHunks(DiffActionDirection direction) const;

  /// @brief Reverts every hunk in the modified document back to match the original document.
  /// @return True if applied; equivalent to ApplyAllHunks(DiffActionDirection::OriginalToModified).
  bool RevertAllHunks() const;

  /// @brief Expands one collapsed unchanged region on both panes (or the unified pane).
  /// @param region_id Identifier from DiffResult::ComputeUnchangedRegions().
  /// @return True if the region was expanded, otherwise false.
  bool ExpandUnchangedRegion(std::size_t region_id) const;

  /// @brief Collapses all eligible unchanged regions according to DiffSettings.
  /// @return True if handled by the mounted session, otherwise false.
  bool CollapseAllUnchangedRegions() const;

  /// @brief Expands every currently collapsed unchanged region.
  /// @return True if handled by the mounted session, otherwise false.
  bool ExpandAllUnchangedRegions() const;

  bool operator==(const DiffController&) const = default;

 private:
  std::shared_ptr<detail::DiffControllerState> state_;
  friend struct detail::DiffControllerAccess;
};

/// @brief Retains a DiffController in the current composition scope.
/// @param location Call site identifying the retained handle. Usually supplied by the default argument.
/// @pre Call during composition on the UI thread.
/// @return A controller handle to pass as the first argument of DiffEditor().
DiffController UseDiffEditor(const std::source_location& location = std::source_location::current());

/// @brief Declares a two-way diff viewer and editor supporting JetBrains-style side-by-side and unified modes.
///
/// Place the View in a bounded viewport. DiffEvents::Ready fires once the mounted session can accept commands.
/// @code{.cpp}
/// using namespace huxerui::codeeditor;
/// auto diff = UseDiffEditor();
/// DiffOptions options;
/// options.original.document = "int x = 1;\n";
/// options.modified.document = "int x = 2;\n";
/// return DiffEditor(diff, std::move(options));
/// @endcode
/// @param controller Handle bound to this View for its mounted lifetime. Use one controller per mounted DiffEditor.
/// @param options Initial documents, per-pane permissions, theme, providers, and diff settings.
/// @pre Declare on the UI thread.
/// @return A View rendering paired side-by-side editors with a Bezier connector divider or a unified diff editor.
/// @throws std::invalid_argument If editor settings, diff settings, or supplied Document handles are invalid.
View DiffEditor(DiffController controller, DiffOptions options = {});

}  // namespace huxerui::codeeditor
