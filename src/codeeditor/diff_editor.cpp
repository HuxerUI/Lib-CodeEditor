#include <huxerui/codeeditor.h>
#include <huxerui/codeeditor/diff_editor.h>

#include "diff_bridge.h"

#include <huxerui/app.h>
#include <huxerui/event.h>
#include <huxerui/layout.h>
#include <huxerui/modifier.h>
#include <huxerui/paint.h>
#include <huxerui/semantics.h>
#include <huxerui/state.h>
#include <huxerui/task.h>
#include <huxerui/vector.h>

#include "core/diff.h"
#include "core/layout.h"

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace huxerui::codeeditor {
namespace {

#if defined(__ANDROID__) || (defined(__APPLE__) && TARGET_OS_IOS)
constexpr bool kDiffMobilePlatform = true;
#else
constexpr bool kDiffMobilePlatform = false;
#endif

Document ResolvePaneDocument(const std::variant<std::string, Document>& source) {
  return std::visit(
      [](const auto& value) -> Document {
        using T = std::decay_t<decltype(value)>;
        if constexpr (std::is_same_v<T, Document>) {
          if (value.GetLineCount() == 0) {
            throw std::invalid_argument("DiffEditor document handle is empty");
          }
          return value;
        } else {
          return Document(value);
        }
      },
      source);
}

void ValidateDiffSettings(const DiffSettings& settings) {
  if (!std::isfinite(settings.divider_width) || settings.divider_width <= 0.0F ||
      settings.recompute_debounce_ms < 0 ||
      settings.view_mode > DiffViewMode::Unified ||
      settings.alignment_mode > DiffAlignmentMode::AlignedSpacers ||
      settings.compare.algorithm > DiffAlgorithm::Myers ||
      settings.compare.whitespace > DiffWhitespaceMode::IgnoreAll ||
      settings.compare.inline_granularity > DiffInlineGranularity::Character) {
    throw std::invalid_argument("Invalid DiffEditor settings");
  }
}

bool CollapseSettingsChanged(const DiffSettings& current, const DiffSettings& next) {
  return current.collapse_unchanged_regions != next.collapse_unchanged_regions ||
         current.unchanged_context_lines != next.unchanged_context_lines ||
         current.min_collapse_lines != next.min_collapse_lines;
}

void ValidateSharedEditorSettings(const EditorSettings& settings) {
  const auto positive = [](float value) { return std::isfinite(value) && value > 0.0F; };
  const auto nonnegative = [](float value) { return std::isfinite(value) && value >= 0.0F; };
  if (!positive(settings.editor_text_size) || !positive(settings.scale) || !nonnegative(settings.line_spacing_mult) ||
      !std::isfinite(settings.line_spacing_add) || !nonnegative(settings.content_start_padding) ||
      !nonnegative(settings.line_number_margin) || settings.tab_size == 0 ||
      settings.wrap_mode < WrapMode::NONE || settings.wrap_mode > WrapMode::WORD_BREAK ||
      settings.fold_arrow_mode < FoldArrowMode::AUTO || settings.fold_arrow_mode > FoldArrowMode::HIDDEN ||
      settings.current_line_render_mode < CurrentLineRenderMode::BACKGROUND ||
      settings.current_line_render_mode > CurrentLineRenderMode::NONE ||
      settings.render_whitespace < WhitespaceRenderMode::NONE ||
      settings.render_whitespace > WhitespaceRenderMode::ALL ||
      settings.auto_indent_mode < AutoIndentMode::NONE ||
      settings.auto_indent_mode > AutoIndentMode::KEEP_INDENT ||
      settings.scrollbar.mode > ScrollbarMode::NEVER ||
      settings.scrollbar.track_tap_mode > ScrollbarTrackTapMode::DISABLED ||
      !nonnegative(settings.scrollbar.thickness) || !nonnegative(settings.scrollbar.min_thumb) ||
      !nonnegative(settings.scrollbar.thumb_hit_padding) ||
      settings.decoration_scroll_refresh_min_interval_ms < 0 ||
      !nonnegative(settings.decoration_overscan_viewport_multiplier)) {
    throw std::invalid_argument("Invalid DiffEditor editor settings");
  }
}

void ValidateTheme(const EditorTheme& theme) {
  if (!std::isfinite(theme.caret_width) || theme.caret_width <= 0.0F) {
    throw std::invalid_argument("DiffEditor caret width must be positive and finite");
  }
}

Color BoostAlpha(Color color, float min_alpha, float factor) {
  color.alpha = std::clamp(std::max(color.alpha * factor, min_alpha), 0.0F, 1.0F);
  return color;
}

}  // namespace

CoreOptions DiffOptions::DefaultCoreOptions() {
  return {.reveal_selection_end_on_select_all = kDiffMobilePlatform};
}

namespace detail {

struct DividerButtonHit {
  Rect bounds;
  std::size_t hunk_index = 0;
  DiffActionDirection direction = DiffActionDirection::OriginalToModified;
};

struct DividerRibbonHit {
  std::size_t hunk_index = 0;
  float left_top = 0.0F;
  float left_bottom = 0.0F;
  float right_top = 0.0F;
  float right_bottom = 0.0F;
};

struct ResolvedDiffFrame {
  Document original_document;
  Document modified_document;
  bool original_document_changed = false;
  bool modified_document_changed = false;
  bool original_read_only = true;
  bool modified_read_only = false;
  EditorSettings editor_settings;
  EditorTheme theme;
  std::shared_ptr<const EditorKeyMap> key_map;
  DiffViewMode view_mode = DiffViewMode::SideBySide;
  float divider_width = 32.0F;
  std::uint64_t original_pane_revision = 0;
  std::vector<std::shared_ptr<DecorationProvider>> original_decoration_providers;
  std::vector<std::shared_ptr<DecorationProvider>> modified_decoration_providers;
  bool original_factory_providers_rebuilt = false;
  bool modified_factory_providers_rebuilt = false;
};

class DiffSession : public std::enable_shared_from_this<DiffSession> {
 public:
  DiffSession(const DiffOptions& options,
              EventEmitter events,
              TaskScope tasks,
              State<std::uint64_t> layout_revision_state)
      : events_(std::move(events)),
        tasks_(std::move(tasks)),
        layout_revision_state_(std::move(layout_revision_state)),
        last_declarative_(options),
        core_options_(options.core_options),
        editor_settings_(options.editor_settings),
        diff_settings_(options.diff_settings),
        theme_(options.theme.value_or(EditorTheme::Dark())),
        key_map_(options.key_map),
        original_read_only_(options.original.read_only),
        modified_read_only_(options.modified.read_only),
        original_document_(ResolvePaneDocument(options.original.document)),
        modified_document_(ResolvePaneDocument(options.modified.document)),
        original_lines_(splitDiffLinesUtf8(original_document_.GetText())),
        modified_lines_(splitDiffLinesUtf8(modified_document_.GetText())) {
    diff_result_ = ComputeDiff(original_document_.GetText(), modified_document_.GetText(), diff_settings_.compare);
    if (!diff_result_.hunks.empty()) {
      active_hunk_index_ = 0;
    }
  }

  void Activate() {
    if (active_) return;
    active_ = true;
    TryEmitReady();
    PublishPendingEvents();
  }

  void Close() {
    active_ = false;
    CancelPendingRecompute();
    invalidate_divider_ = {};
    request_frame_ = {};
  }

  void SetDividerInvalidator(std::function<void()> invalidator) {
    invalidate_divider_ = std::move(invalidator);
  }

  void SetFrameRequester(std::function<void()> requester) {
    request_frame_ = std::move(requester);
  }

  void InvalidateDivider() {
    if (invalidate_divider_) invalidate_divider_();
  }

  void DeferEvents(bool defer) {
    defer_events_ = defer;
  }

  bool HasPendingEvents() const {
    return pending_ready_ || pending_view_mode_.has_value() ||
           pending_active_hunk_.has_value() || pending_diff_updated_.has_value();
  }

  void PublishPendingEvents() {
    if (!active_ || defer_events_) return;
    ApplyPresentations();
    if (std::exchange(pending_ready_, false)) {
      TryEmitReady();
    }
    if (auto mode = std::exchange(pending_view_mode_, std::nullopt)) {
      events_.Emit<DiffEvents::ViewModeChanged>(*mode);
    }
    if (auto hunk = std::exchange(pending_active_hunk_, std::nullopt)) {
      events_.Emit<DiffEvents::ActiveHunkChanged>(*hunk);
    }
    if (auto updated = std::exchange(pending_diff_updated_, std::nullopt)) {
      events_.Emit<DiffEvents::DiffUpdated>(*updated);
    }
  }

  // Purely computes the effective options for the current composition pass without mutating session state.
  // Any field changed relative to last_declarative_ takes the new declarative value immediately; unchanged
  // fields keep the session's live value so imperative DiffController updates survive unrelated recompositions.
  ResolvedDiffFrame ResolveComposition(const DiffOptions& declarative) const {
    ResolvedDiffFrame frame;
    frame.original_document_changed = (declarative.original.document != last_declarative_.original.document);
    frame.modified_document_changed = (declarative.modified.document != last_declarative_.modified.document);
    frame.original_document = frame.original_document_changed
        ? ResolvePaneDocument(declarative.original.document)
        : original_document_;
    frame.modified_document = frame.modified_document_changed
        ? ResolvePaneDocument(declarative.modified.document)
        : modified_document_;
    frame.original_read_only = (declarative.original.read_only != last_declarative_.original.read_only)
        ? declarative.original.read_only
        : original_read_only_;
    frame.modified_read_only = (declarative.modified.read_only != last_declarative_.modified.read_only)
        ? declarative.modified.read_only
        : modified_read_only_;
    frame.editor_settings = (declarative.editor_settings != last_declarative_.editor_settings)
        ? declarative.editor_settings
        : editor_settings_;
    frame.theme = (declarative.theme != last_declarative_.theme)
        ? declarative.theme.value_or(EditorTheme::Dark())
        : theme_;
    frame.key_map = (declarative.key_map != last_declarative_.key_map)
        ? declarative.key_map
        : key_map_;
    frame.view_mode = (declarative.diff_settings.view_mode != last_declarative_.diff_settings.view_mode)
        ? declarative.diff_settings.view_mode
        : diff_settings_.view_mode;
    frame.divider_width = (declarative.diff_settings.divider_width != last_declarative_.diff_settings.divider_width)
        ? declarative.diff_settings.divider_width
        : diff_settings_.divider_width;
    frame.original_pane_revision = pane_revision_;

    const auto resolve_providers = [&](DiffSide side,
                                       bool pane_active,
                                       bool doc_changed,
                                       const FactoryProviderCache& cache,
                                       bool& rebuilt_out) -> std::vector<std::shared_ptr<DecorationProvider>> {
      const DiffPaneOptions& pane = (side == DiffSide::Original) ? declarative.original : declarative.modified;
      const DiffPaneOptions& last_pane =
          (side == DiffSide::Original) ? last_declarative_.original : last_declarative_.modified;
      if (!pane.decoration_providers.empty()) {
        rebuilt_out = false;
        return pane.decoration_providers;
      }
      if (!declarative.decoration_provider_factory || !pane_active) {
        rebuilt_out = false;
        return {};
      }
      const auto lang = pane.language_configuration ? pane.language_configuration : declarative.language_configuration;
      const auto last_lang =
          last_pane.language_configuration ? last_pane.language_configuration : last_declarative_.language_configuration;
      const auto meta = pane.metadata ? pane.metadata : declarative.metadata;
      const auto last_meta = last_pane.metadata ? last_pane.metadata : last_declarative_.metadata;
      const bool revision_mismatch = (side == DiffSide::Original && cache.pane_revision != frame.original_pane_revision);
      const bool inputs_changed = doc_changed || lang != last_lang || meta != last_meta;
      if (!cache.valid || revision_mismatch || inputs_changed) {
        rebuilt_out = true;
        return declarative.decoration_provider_factory(side);
      }
      rebuilt_out = false;
      return cache.providers;
    };

    frame.original_decoration_providers = resolve_providers(
        DiffSide::Original, frame.view_mode == DiffViewMode::SideBySide, frame.original_document_changed,
        original_factory_cache_, frame.original_factory_providers_rebuilt);
    frame.modified_decoration_providers = resolve_providers(
        DiffSide::Modified, true, frame.modified_document_changed,
        modified_factory_cache_, frame.modified_factory_providers_rebuilt);
    return frame;
  }

  void CommitCompositionCaches(const DiffOptions& declarative, const ResolvedDiffFrame& frame) {
    if (!declarative.original.decoration_providers.empty() || !declarative.decoration_provider_factory ||
        frame.view_mode != DiffViewMode::SideBySide) {
      original_factory_cache_ = {};
    } else if (frame.original_factory_providers_rebuilt) {
      original_factory_cache_ = {true, frame.original_pane_revision, frame.original_decoration_providers};
    }

    if (!declarative.modified.decoration_providers.empty() || !declarative.decoration_provider_factory) {
      modified_factory_cache_ = {};
    } else if (frame.modified_factory_providers_rebuilt) {
      modified_factory_cache_ = {true, 0, frame.modified_decoration_providers};
    }
  }

  EditorOptions MakePaneEditorOptions(const DiffOptions& declarative,
                                      const ResolvedDiffFrame& frame,
                                      DiffSide side) const {
    const DiffPaneOptions& pane = (side == DiffSide::Original) ? declarative.original : declarative.modified;
    EditorOptions out;
    out.document = (side == DiffSide::Original) ? frame.original_document : frame.modified_document;
    out.core_options = core_options_;
    out.settings = frame.editor_settings;
    out.settings.read_only = (side == DiffSide::Original) ? frame.original_read_only : frame.modified_read_only;
    out.theme = frame.theme;
    out.key_map = frame.key_map;
    out.language_configuration = pane.language_configuration ? pane.language_configuration : declarative.language_configuration;
    out.metadata = pane.metadata ? pane.metadata : declarative.metadata;
    out.decoration_providers = (side == DiffSide::Original)
        ? frame.original_decoration_providers
        : frame.modified_decoration_providers;
    out.completion_providers = pane.completion_providers;
    out.newline_action_providers = pane.newline_action_providers;
    return out;
  }

  void SyncDeclarativeOptions(const DiffOptions& next, const ResolvedDiffFrame& frame) {
    ValidateSharedEditorSettings(next.editor_settings);
    ValidateDiffSettings(next.diff_settings);
    const EditorTheme resolved_theme = next.theme.value_or(EditorTheme::Dark());
    ValidateTheme(resolved_theme);

    const DiffOptions& previous = last_declarative_;
    const bool original_changed = frame.original_document_changed;
    const bool modified_changed = frame.modified_document_changed;
    const bool documents_changed = original_changed || modified_changed;
    const bool settings_changed = next.diff_settings != previous.diff_settings;
    const bool view_mode_declarative_changed =
        (next.diff_settings.view_mode != previous.diff_settings.view_mode);
    const bool divider_width_declarative_changed =
        (next.diff_settings.divider_width != previous.diff_settings.divider_width);
    const bool mode_changed =
        view_mode_declarative_changed && (next.diff_settings.view_mode != diff_settings_.view_mode);
    const bool compare_changed = settings_changed && (next.diff_settings.compare != diff_settings_.compare);

    if (documents_changed || (settings_changed && CollapseSettingsChanged(diff_settings_, next.diff_settings))) {
      expanded_regions_.clear();
    }

    if (mode_changed && next.diff_settings.view_mode == DiffViewMode::Unified) {
      if (!original_changed) {
        original_syntax_spans_ = EditorDiffBridge::ExtractSyntaxSpans(original_document_);
      }
      original_loaded_ = false;
      applied_original_doc_.reset();
      applied_original_pres_rev_ = 0;
      original_controller_ = EditorController{};
      ++pane_revision_;
    }

    if (original_changed) {
      original_document_ = frame.original_document;
      original_lines_ = splitDiffLinesUtf8(original_document_.GetText());
      original_syntax_spans_.clear();
      applied_original_doc_.reset();
      applied_original_pres_rev_ = 0;
      ++edit_revision_;
    }
    if (modified_changed) {
      modified_document_ = frame.modified_document;
      modified_lines_ = splitDiffLinesUtf8(modified_document_.GetText());
      applied_modified_doc_.reset();
      applied_modified_pres_rev_ = 0;
      ++edit_revision_;
    }
    if (next.original.read_only != previous.original.read_only) {
      original_read_only_ = next.original.read_only;
      InvalidateDivider();
    }
    if (next.modified.read_only != previous.modified.read_only) {
      modified_read_only_ = next.modified.read_only;
      InvalidateDivider();
    }
    if (next.editor_settings != previous.editor_settings) {
      editor_settings_ = next.editor_settings;
      InvalidateDivider();
    }
    if (next.theme != previous.theme) {
      theme_ = resolved_theme;
      InvalidateDivider();
    }
    if (next.key_map != previous.key_map) {
      key_map_ = next.key_map;
    }
    if (settings_changed) {
      const DiffViewMode preserved_mode = diff_settings_.view_mode;
      const float preserved_width = diff_settings_.divider_width;
      diff_settings_ = next.diff_settings;
      if (!view_mode_declarative_changed) {
        diff_settings_.view_mode = preserved_mode;
      }
      if (!divider_width_declarative_changed) {
        diff_settings_.divider_width = preserved_width;
      }
    }

    last_declarative_ = next;
    CommitCompositionCaches(next, frame);

    if (documents_changed || compare_changed) {
      RecomputeNow();
    } else if (settings_changed) {
      ++presentation_revision_;
      ApplyPresentations();
    }
  }

  EditorController OriginalController() const { return original_controller_; }
  EditorController ModifiedController() const { return modified_controller_; }
  Document OriginalDocument() const { return original_document_; }
  Document ModifiedDocument() const { return modified_document_; }
  const EditorTheme& Theme() const { return theme_; }
  const EditorSettings& SharedEditorSettings() const { return editor_settings_; }
  const DiffSettings& Settings() const { return diff_settings_; }
  const DiffResult& Result() const { return diff_result_; }
  std::optional<std::size_t> ActiveHunk() const { return active_hunk_index_; }
  bool IsOriginalReadOnly() const { return original_read_only_; }
  bool IsModifiedReadOnly() const { return modified_read_only_; }

  void OnOriginalLoaded() {
    original_loaded_ = true;
    auto weak = weak_from_this();
    EditorDiffBridge::SetCollapsedRegionClickHandler(original_controller_, [weak](std::size_t region_id) {
      if (const auto self = weak.lock()) self->ExpandUnchangedRegion(region_id);
    });
    EditorDiffBridge::SetGeometryChangeHandler(original_controller_, [weak]() {
      if (const auto self = weak.lock()) self->InvalidateDivider();
    });
    if (!in_batch_load_) {
      ApplyPresentations();
      TryEmitReady();
    }
  }

  void OnModifiedLoaded() {
    modified_loaded_ = true;
    auto weak = weak_from_this();
    EditorDiffBridge::SetCollapsedRegionClickHandler(modified_controller_, [weak](std::size_t region_id) {
      if (const auto self = weak.lock()) self->ExpandUnchangedRegion(region_id);
    });
    EditorDiffBridge::SetGeometryChangeHandler(modified_controller_, [weak]() {
      if (const auto self = weak.lock()) self->InvalidateDivider();
    });
    if (!in_batch_load_) {
      ApplyPresentations();
      TryEmitReady();
    }
  }

  void OnOriginalTextChanged(const TextChangedEvent& event) {
    ++edit_revision_;
    original_lines_ = EditorDiffBridge::ExtractLines(original_controller_);
    if (active_) {
      events_.Emit<DiffEvents::OriginalTextChanged>(event);
    }
    ScheduleRecompute();
  }

  void OnModifiedTextChanged(const TextChangedEvent& event) {
    ++edit_revision_;
    modified_lines_ = EditorDiffBridge::ExtractLines(modified_controller_);
    if (active_) {
      events_.Emit<DiffEvents::ModifiedTextChanged>(event);
    }
    ScheduleRecompute();
  }

  void OnPaneScrolled(DiffSide source_side, const ScrollChangedEvent& event) {
    InvalidateDivider();
    if (syncing_scroll_ || diff_settings_.view_mode != DiffViewMode::SideBySide || !diff_settings_.sync_scroll) {
      return;
    }
    if (!original_loaded_ || !modified_loaded_) return;
    SyncScrollFrom(source_side, event.scroll_x, event.scroll_y);
  }

  bool SetViewMode(DiffViewMode mode) {
    if (mode > DiffViewMode::Unified) return false;
    if (mode == diff_settings_.view_mode) return true;
    diff_settings_.view_mode = mode;
    TransitionViewModeImperative(mode);
    ++presentation_revision_;
    ApplyPresentations();
    EmitViewModeChanged(mode);
    return true;
  }

  bool ApplyDiffSettings(DiffSettings settings) {
    ValidateDiffSettings(settings);
    const bool mode_changed = settings.view_mode != diff_settings_.view_mode;
    const bool compare_changed = settings.compare != diff_settings_.compare;
    const bool collapse_reset = CollapseSettingsChanged(diff_settings_, settings);
    const bool width_changed = settings.divider_width != diff_settings_.divider_width;
    diff_settings_ = settings;
    if (collapse_reset) {
      expanded_regions_.clear();
    }
    if (mode_changed) {
      TransitionViewModeImperative(diff_settings_.view_mode);
      EmitViewModeChanged(diff_settings_.view_mode);
    } else if (width_changed) {
      BumpLayoutRevision();
    }
    if (compare_changed) {
      RecomputeNow();
    } else {
      ++presentation_revision_;
      ApplyPresentations();
    }
    return true;
  }

  bool ApplyEditorSettings(EditorSettings settings) {
    ValidateSharedEditorSettings(settings);
    editor_settings_ = std::move(settings);
    ApplySharedEditorSettingsToPanes();
    InvalidateDivider();
    return true;
  }

  bool ApplyTheme(EditorTheme theme) {
    ValidateTheme(theme);
    theme_ = std::move(theme);
    if (diff_settings_.view_mode == DiffViewMode::SideBySide && original_loaded_) {
      original_controller_.ApplyTheme(theme_);
    }
    if (modified_loaded_) {
      modified_controller_.ApplyTheme(theme_);
    }
    InvalidateDivider();
    return true;
  }

  bool SetReadOnly(DiffSide side, bool read_only) {
    if (side == DiffSide::Original) {
      original_read_only_ = read_only;
    } else {
      modified_read_only_ = read_only;
    }
    ApplyPaneReadOnly(side);
    InvalidateDivider();
    return true;
  }

  bool LoadOriginal(Document document) {
    if (document.GetLineCount() == 0) {
      throw std::invalid_argument("DiffEditor LoadOriginal requires a nonempty Document handle");
    }
    original_document_ = std::move(document);
    original_lines_ = splitDiffLinesUtf8(original_document_.GetText());
    original_syntax_spans_.clear();
    expanded_regions_.clear();
    applied_original_doc_.reset();
    applied_original_pres_rev_ = 0;
    ++edit_revision_;
    if (diff_settings_.view_mode == DiffViewMode::SideBySide && original_loaded_) {
      const bool prev = std::exchange(in_batch_load_, true);
      original_controller_.LoadDocument(original_document_);
      in_batch_load_ = prev;
    }
    RecomputeNow();
    return true;
  }

  bool LoadModified(Document document) {
    if (document.GetLineCount() == 0) {
      throw std::invalid_argument("DiffEditor LoadModified requires a nonempty Document handle");
    }
    modified_document_ = std::move(document);
    modified_lines_ = splitDiffLinesUtf8(modified_document_.GetText());
    expanded_regions_.clear();
    applied_modified_doc_.reset();
    applied_modified_pres_rev_ = 0;
    ++edit_revision_;
    if (modified_loaded_) {
      const bool prev = std::exchange(in_batch_load_, true);
      modified_controller_.LoadDocument(modified_document_);
      in_batch_load_ = prev;
    }
    RecomputeNow();
    return true;
  }

  bool LoadDocuments(Document original, Document modified) {
    if (original.GetLineCount() == 0 || modified.GetLineCount() == 0) {
      throw std::invalid_argument("DiffEditor LoadDocuments requires nonempty Document handles");
    }
    original_document_ = std::move(original);
    modified_document_ = std::move(modified);
    original_lines_ = splitDiffLinesUtf8(original_document_.GetText());
    modified_lines_ = splitDiffLinesUtf8(modified_document_.GetText());
    original_syntax_spans_.clear();
    expanded_regions_.clear();
    applied_original_doc_.reset();
    applied_original_pres_rev_ = 0;
    applied_modified_doc_.reset();
    applied_modified_pres_rev_ = 0;
    ++edit_revision_;
    const bool prev = std::exchange(in_batch_load_, true);
    if (diff_settings_.view_mode == DiffViewMode::SideBySide && original_loaded_) {
      original_controller_.LoadDocument(original_document_);
    }
    if (modified_loaded_) {
      modified_controller_.LoadDocument(modified_document_);
    }
    in_batch_load_ = prev;
    RecomputeNow();
    return true;
  }

  bool GoToHunk(std::size_t hunk_index) {
    if (hunk_index >= diff_result_.hunks.size()) return false;
    const DiffHunk& hunk = diff_result_.hunks[hunk_index];
    SetActiveHunk(hunk_index);

    const std::size_t mod_total = modified_document_.GetLineCount();
    const std::size_t mod_target = mod_total > 0 ? std::min(hunk.modified_range.start_line, mod_total - 1) : 0;

    if (diff_settings_.view_mode == DiffViewMode::SideBySide && original_loaded_ && modified_loaded_) {
      const std::size_t orig_total = original_document_.GetLineCount();
      const std::size_t orig_target = orig_total > 0 ? std::min(hunk.original_range.start_line, orig_total - 1) : 0;
      const bool prev_sync = std::exchange(syncing_scroll_, true);
      original_controller_.SetCursorPosition({orig_target, 0});
      original_controller_.ScrollToLine(orig_target, ScrollBehavior::GOTO_CENTER);
      modified_controller_.SetCursorPosition({mod_target, 0});
      modified_controller_.ScrollToLine(mod_target, ScrollBehavior::GOTO_CENTER);
      syncing_scroll_ = prev_sync;
    } else if (modified_loaded_) {
      modified_controller_.SetCursorPosition({mod_target, 0});
      modified_controller_.ScrollToLine(mod_target, ScrollBehavior::GOTO_CENTER);
    }
    InvalidateDivider();
    return true;
  }

  bool GoToNextHunk(bool wrap) {
    if (diff_result_.hunks.empty()) return false;
    std::optional<std::size_t> next;
    if (active_hunk_index_) {
      if (*active_hunk_index_ + 1 < diff_result_.hunks.size()) {
        next = *active_hunk_index_ + 1;
      } else if (wrap) {
        next = 0;
      }
    } else {
      const std::size_t line = modified_controller_.GetCursorPosition().value_or(TextPosition{}).line;
      next = diff_result_.NextHunkIndex(line, wrap);
    }
    return next ? GoToHunk(*next) : false;
  }

  bool GoToPreviousHunk(bool wrap) {
    if (diff_result_.hunks.empty()) return false;
    std::optional<std::size_t> prev;
    if (active_hunk_index_) {
      if (*active_hunk_index_ > 0) {
        prev = *active_hunk_index_ - 1;
      } else if (wrap) {
        prev = diff_result_.hunks.size() - 1;
      }
    } else {
      const std::size_t line = modified_controller_.GetCursorPosition().value_or(TextPosition{}).line;
      prev = diff_result_.PreviousHunkIndex(line, wrap);
    }
    return prev ? GoToHunk(*prev) : false;
  }

  bool ApplyHunk(std::size_t hunk_index, DiffActionDirection direction) {
    if (diff_revision_ != edit_revision_ || hunk_index >= diff_result_.hunks.size()) return false;
    const DiffHunk hunk = diff_result_.hunks[hunk_index];

    if (direction == DiffActionDirection::OriginalToModified) {
      if (modified_read_only_ || !modified_loaded_) return false;
      Vector<U8String> replacement;
      replacement.reserve(hunk.original_range.line_count);
      for (std::size_t off = 0; off < hunk.original_range.line_count; ++off) {
        const std::size_t idx = hunk.original_range.start_line + off;
        if (idx < original_lines_.size()) replacement.push_back(original_lines_[idx]);
      }
      const auto edit = EditorDiffBridge::BuildHunkEdit(modified_controller_, hunk.modified_range, replacement);
      if (!edit) return false;
      if (!modified_controller_.ReplaceText(edit->range, edit->new_text)) return false;
      modified_lines_ = EditorDiffBridge::ExtractLines(modified_controller_);
    } else {
      if (!CanApplyToOriginal()) return false;
      Vector<U8String> replacement;
      replacement.reserve(hunk.modified_range.line_count);
      for (std::size_t off = 0; off < hunk.modified_range.line_count; ++off) {
        const std::size_t idx = hunk.modified_range.start_line + off;
        if (idx < modified_lines_.size()) replacement.push_back(modified_lines_[idx]);
      }
      const auto edit = EditorDiffBridge::BuildHunkEdit(original_controller_, hunk.original_range, replacement);
      if (!edit) return false;
      if (!original_controller_.ReplaceText(edit->range, edit->new_text)) return false;
      original_lines_ = EditorDiffBridge::ExtractLines(original_controller_);
    }

    RecomputeNow();
    if (active_) {
      events_.Emit<DiffEvents::HunkActionApplied>(HunkActionEvent{hunk_index, direction, hunk});
    }
    return true;
  }

  bool ApplyAllHunks(DiffActionDirection direction) {
    if (diff_result_.IsEmpty()) return false;
    if (direction == DiffActionDirection::OriginalToModified) {
      if (modified_read_only_ || !modified_loaded_) return false;
      const std::size_t total = modified_document_.GetLineCount();
      if (total == 0) return false;
      const std::size_t last = total - 1;
      const std::string last_text = modified_document_.GetLineText(last);
      U16String last_u16;
      StrUtil::convertUTF8ToUTF16(last_text, last_u16);
      const TextRange full_range{{0, 0}, {last, last_u16.size()}};
      if (!modified_controller_.ReplaceText(full_range, original_document_.GetText())) return false;
      modified_lines_ = EditorDiffBridge::ExtractLines(modified_controller_);
      RecomputeNow();
      return true;
    }

    if (!CanApplyToOriginal()) return false;
    const std::size_t total = original_document_.GetLineCount();
    if (total == 0) return false;
    const std::size_t last = total - 1;
    const std::string last_text = original_document_.GetLineText(last);
    U16String last_u16;
    StrUtil::convertUTF8ToUTF16(last_text, last_u16);
    const TextRange full_range{{0, 0}, {last, last_u16.size()}};
    if (!original_controller_.ReplaceText(full_range, modified_document_.GetText())) return false;
    original_lines_ = EditorDiffBridge::ExtractLines(original_controller_);
    RecomputeNow();
    return true;
  }

  bool ExpandUnchangedRegion(std::size_t region_id) {
    if (!EditorDiffBridge::HasCollapsedRegion(modified_controller_, region_id)) return false;
    if (!expanded_regions_.insert(region_id).second) return false;
    ++presentation_revision_;
    ApplyPresentations();
    return true;
  }

  bool CollapseAllUnchangedRegions() {
    diff_settings_.collapse_unchanged_regions = true;
    expanded_regions_.clear();
    ++presentation_revision_;
    ApplyPresentations();
    return true;
  }

  bool ExpandAllUnchangedRegions() {
    const auto regions = diff_result_.ComputeUnchangedRegions(
        diff_settings_.unchanged_context_lines, diff_settings_.min_collapse_lines);
    for (const auto& region : regions) {
      expanded_regions_.insert(region.id);
    }
    ++presentation_revision_;
    ApplyPresentations();
    return true;
  }

  // Divider rendering and interaction (JetBrains Bezier connectors + >> / << buttons).
  void PaintDivider(PaintContext& paint, Size size) {
    divider_buttons_.clear();
    divider_ribbons_.clear();

    const float w = size.width;
    const float h = size.height;
    if (w <= 0.0F || h <= 0.0F) return;

    paint.DrawRect(Rect{0.0F, 0.0F, w, h}, theme_.diff_divider_background);
    paint.DrawLine({0.5F, 0.0F}, {0.5F, h}, theme_.diff_divider_border_color, StrokeStyle{1.0F});
    paint.DrawLine({w - 0.5F, 0.0F}, {w - 0.5F, h}, theme_.diff_divider_border_color, StrokeStyle{1.0F});

    if (diff_settings_.view_mode != DiffViewMode::SideBySide || !original_loaded_ || !modified_loaded_) {
      return;
    }

    const float c1x = w * 0.44F;
    const float c2x = w * 0.56F;
    const float btn_size = std::clamp(w * 0.42F, 10.0F, 15.0F);

    for (const DiffHunk& hunk : diff_result_.hunks) {
      const auto left_opt = EditorDiffBridge::GetLineBandRange(
          original_controller_, hunk.original_range.start_line, hunk.original_range.line_count, true);
      const auto right_opt = EditorDiffBridge::GetLineBandRange(
          modified_controller_, hunk.modified_range.start_line, hunk.modified_range.line_count, true);
      if (!left_opt || !right_opt) continue;

      float ly0 = static_cast<float>(left_opt->top_y);
      float ly1 = static_cast<float>(left_opt->bottom_y);
      float ry0 = static_cast<float>(right_opt->top_y);
      float ry1 = static_cast<float>(right_opt->bottom_y);

      if (ly1 < -24.0F && ry1 < -24.0F) continue;
      if (ly0 > h + 24.0F && ry0 > h + 24.0F) continue;

      if (ly1 - ly0 < 2.0F) {
        const float mid = (ly0 + ly1) * 0.5F;
        ly0 = mid - 1.0F;
        ly1 = mid + 1.0F;
      }
      if (ry1 - ry0 < 2.0F) {
        const float mid = (ry0 + ry1) * 0.5F;
        ry0 = mid - 1.0F;
        ry1 = mid + 1.0F;
      }

      const bool is_active = active_hunk_index_ && *active_hunk_index_ == hunk.index;
      const bool is_hovered = hovered_hunk_ && *hovered_hunk_ == hunk.index;

      Color base_fill;
      Color edge_color;
      switch (hunk.type) {
      case DiffChangeType::Insert:
        base_fill = theme_.diff_added_gutter;
        edge_color = theme_.diff_added_overview_color;
        break;
      case DiffChangeType::Delete:
        base_fill = theme_.diff_removed_gutter;
        edge_color = theme_.diff_removed_overview_color;
        break;
      case DiffChangeType::Modify:
        base_fill = theme_.diff_modified_gutter;
        edge_color = theme_.diff_modified_overview_color;
        break;
      }

      const Color fill = (is_active || is_hovered)
          ? BoostAlpha(base_fill, 0.55F, 1.35F)
          : BoostAlpha(base_fill, 0.35F, 1.0F);
      const Color stroke = is_active ? theme_.diff_hunk_active_border_color : BoostAlpha(edge_color, 0.45F, 0.7F);

      Path ribbon;
      ribbon.MoveTo({0.0F, ly0})
          .CubicTo({c1x, ly0}, {c2x, ry0}, {w, ry0})
          .LineTo({w, ry1})
          .CubicTo({c2x, ry1}, {c1x, ly1}, {0.0F, ly1})
          .Close();
      paint.FillPath(ribbon, fill);

      Path top_edge;
      top_edge.MoveTo({0.0F, ly0}).CubicTo({c1x, ly0}, {c2x, ry0}, {w, ry0});
      Path bottom_edge;
      bottom_edge.MoveTo({0.0F, ly1}).CubicTo({c1x, ly1}, {c2x, ry1}, {w, ry1});
      const float edge_w = is_active ? 1.5F : 1.0F;
      paint.StrokePath(top_edge, stroke, StrokeStyle{.width = edge_w});
      paint.StrokePath(bottom_edge, stroke, StrokeStyle{.width = edge_w});

      divider_ribbons_.push_back({hunk.index, ly0, ly1, ry0, ry1});

      if (!diff_settings_.show_hunk_actions) continue;

      // '>>' revert button (Original -> Modified) anchored near left edge when right is editable.
      if (!modified_read_only_ && ly1 >= 0.0F && ly0 <= h) {
        const float by = std::clamp(ly0 + 2.0F, 2.0F, std::max(2.0F, h - btn_size - 2.0F));
        const Rect rect{2.0F, by, btn_size, btn_size};
        const bool btn_hot = hovered_button_ && hovered_button_->first == hunk.index &&
                             hovered_button_->second == DiffActionDirection::OriginalToModified;
        DrawActionArrow(paint, rect, true, btn_hot, edge_color);
        divider_buttons_.push_back({rect, hunk.index, DiffActionDirection::OriginalToModified});
      }

      // '<<' apply button (Modified -> Original) anchored near right edge when left is editable.
      if (!original_read_only_ && ry1 >= 0.0F && ry0 <= h) {
        const float by = std::clamp(ry0 + 2.0F, 2.0F, std::max(2.0F, h - btn_size - 2.0F));
        const Rect rect{w - btn_size - 2.0F, by, btn_size, btn_size};
        const bool btn_hot = hovered_button_ && hovered_button_->first == hunk.index &&
                             hovered_button_->second == DiffActionDirection::ModifiedToOriginal;
        DrawActionArrow(paint, rect, false, btn_hot, edge_color);
        divider_buttons_.push_back({rect, hunk.index, DiffActionDirection::ModifiedToOriginal});
      }
    }
  }

  bool HandleDividerHover(Point point, PointerCursorKind& out_cursor) {
    std::optional<std::pair<std::size_t, DiffActionDirection>> next_button;
    for (const auto& btn : divider_buttons_) {
      if (point.x >= btn.bounds.x && point.x <= btn.bounds.x + btn.bounds.width &&
          point.y >= btn.bounds.y && point.y <= btn.bounds.y + btn.bounds.height) {
        next_button = {btn.hunk_index, btn.direction};
        break;
      }
    }

    std::optional<std::size_t> next_hunk;
    if (next_button) {
      next_hunk = next_button->first;
    } else {
      for (const auto& rib : divider_ribbons_) {
        const float min_y = std::min(rib.left_top, rib.right_top);
        const float max_y = std::max(rib.left_bottom, rib.right_bottom);
        if (point.y >= min_y && point.y <= max_y) {
          next_hunk = rib.hunk_index;
          break;
        }
      }
    }

    out_cursor = (next_button || next_hunk) ? PointerCursorKind::Hand : PointerCursorKind::Default;
    const bool changed = (next_button != hovered_button_) || (next_hunk != hovered_hunk_);
    hovered_button_ = next_button;
    hovered_hunk_ = next_hunk;
    return changed;
  }

  bool ClearDividerHover() {
    const bool changed = hovered_button_.has_value() || hovered_hunk_.has_value();
    hovered_button_.reset();
    hovered_hunk_.reset();
    return changed;
  }

  bool HandleDividerClick(Point point) {
    for (const auto& btn : divider_buttons_) {
      if (point.x >= btn.bounds.x && point.x <= btn.bounds.x + btn.bounds.width &&
          point.y >= btn.bounds.y && point.y <= btn.bounds.y + btn.bounds.height) {
        return ApplyHunk(btn.hunk_index, btn.direction);
      }
    }
    for (const auto& rib : divider_ribbons_) {
      const float min_y = std::min(rib.left_top, rib.right_top);
      const float max_y = std::max(rib.left_bottom, rib.right_bottom);
      if (point.y >= min_y && point.y <= max_y) {
        return GoToHunk(rib.hunk_index);
      }
    }
    return false;
  }

 private:
  bool CanApplyToOriginal() const {
    return diff_settings_.view_mode == DiffViewMode::SideBySide && original_loaded_ && !original_read_only_;
  }

  void DrawActionArrow(PaintContext& paint, const Rect& rect, bool point_right, bool hot, Color accent) {
    Color bg = hot ? BoostAlpha(accent, 0.42F, 0.55F) : theme_.diff_divider_background;
    if (!hot) bg.alpha = std::min(bg.alpha, 0.85F);
    paint.DrawRect(rect, bg, CornerRadii(3.0F));
    paint.DrawBorder(rect, hot ? accent : theme_.diff_divider_border_color, StrokeStyle{1.0F}, CornerRadii(3.0F));

    const float cx = rect.x + rect.width * 0.5F;
    const float cy = rect.y + rect.height * 0.5F;
    const float dx = rect.width * 0.16F;
    const float dy = rect.height * 0.24F;
    const float dir = point_right ? 1.0F : -1.0F;

    Path chevrons;
    // First chevron
    chevrons.MoveTo({cx - dir * dx * 1.4F, cy - dy})
        .LineTo({cx - dir * dx * 0.2F, cy})
        .LineTo({cx - dir * dx * 1.4F, cy + dy});
    // Second chevron
    chevrons.MoveTo({cx + dir * dx * 0.2F, cy - dy})
        .LineTo({cx + dir * dx * 1.4F, cy})
        .LineTo({cx + dir * dx * 0.2F, cy + dy});

    const Color fg = hot ? theme_.text_color : BoostAlpha(accent, 0.90F, 1.0F);
    paint.StrokePath(chevrons, fg, StrokeStyle{.width = 1.3F, .cap = StrokeCap::Round, .join = StrokeJoin::Round});
  }

  void BumpLayoutRevision() {
    layout_revision_state_ = layout_revision_state_.Get() + 1;
  }

  void TransitionViewModeImperative(DiffViewMode target_mode) {
    if (target_mode == DiffViewMode::Unified) {
      original_syntax_spans_ = EditorDiffBridge::ExtractSyntaxSpans(original_document_);
      if (original_loaded_) {
        original_lines_ = EditorDiffBridge::ExtractLines(original_controller_);
      }
      original_loaded_ = false;
      applied_original_doc_.reset();
      applied_original_pres_rev_ = 0;
      original_controller_ = EditorController{};
      original_factory_cache_ = {};
      ++pane_revision_;
    } else if (original_loaded_) {
      original_loaded_ = false;
      applied_original_doc_.reset();
      applied_original_pres_rev_ = 0;
      original_controller_ = EditorController{};
      original_factory_cache_ = {};
      ++pane_revision_;
    }
    BumpLayoutRevision();
  }

  void RequestFrame() {
    if (request_frame_) request_frame_();
  }

  void EmitViewModeChanged(DiffViewMode mode) {
    if (!active_) return;
    if (defer_events_) {
      pending_view_mode_ = mode;
      RequestFrame();
      return;
    }
    events_.Emit<DiffEvents::ViewModeChanged>(mode);
  }

  void TryEmitReady() {
    if (!active_ || ready_emitted_) return;
    const bool ready = (diff_settings_.view_mode == DiffViewMode::Unified)
        ? modified_loaded_
        : (original_loaded_ && modified_loaded_);
    if (!ready) return;
    if (defer_events_) {
      pending_ready_ = true;
      RequestFrame();
      return;
    }
    ready_emitted_ = true;
    pending_ready_ = false;
    pending_diff_updated_.reset();
    pending_active_hunk_.reset();
    events_.Emit<DiffEvents::Ready>();
    events_.Emit<DiffEvents::DiffUpdated>(DiffUpdatedEvent{diff_result_, active_hunk_index_});
  }

  void SetActiveHunk(std::optional<std::size_t> next) {
    if (next == active_hunk_index_) return;
    active_hunk_index_ = next;
    if (active_) {
      std::optional<DiffHunk> snapshot;
      if (next && *next < diff_result_.hunks.size()) {
        snapshot = diff_result_.hunks[*next];
      }
      ActiveHunkChangedEvent event{next, std::move(snapshot)};
      if (defer_events_) {
        pending_active_hunk_ = std::move(event);
        RequestFrame();
        return;
      }
      events_.Emit<DiffEvents::ActiveHunkChanged>(event);
    }
  }

  void ApplyPaneReadOnly(DiffSide side) {
    EditorController target = (side == DiffSide::Original) ? original_controller_ : modified_controller_;
    const bool loaded = (side == DiffSide::Original)
        ? (diff_settings_.view_mode == DiffViewMode::SideBySide && original_loaded_)
        : modified_loaded_;
    if (!loaded) return;
    if (auto handle = target.GetSettings()) {
      if (auto current = handle->Get()) {
        current->read_only = (side == DiffSide::Original) ? original_read_only_ : modified_read_only_;
        handle->Apply(*current);
      }
    }
  }

  void ApplySharedEditorSettingsToPanes() {
    if (diff_settings_.view_mode == DiffViewMode::SideBySide && original_loaded_) {
      EditorSettings left = editor_settings_;
      left.read_only = original_read_only_;
      if (auto handle = original_controller_.GetSettings()) handle->Apply(left);
    }
    if (modified_loaded_) {
      EditorSettings right = editor_settings_;
      right.read_only = modified_read_only_;
      if (auto handle = modified_controller_.GetSettings()) handle->Apply(right);
    }
  }

  void CancelPendingRecompute() {
    ++recompute_generation_;
    if (recompute_task_) {
      recompute_task_->Cancel();
      recompute_task_.reset();
    }
  }

  void RecomputeNow() {
    CancelPendingRecompute();
    const std::string orig_text = original_document_.GetText();
    const std::string mod_text = modified_document_.GetText();
    original_lines_ = splitDiffLinesUtf8(orig_text);
    modified_lines_ = splitDiffLinesUtf8(mod_text);
    ApplyComputedDiff(ComputeDiff(orig_text, mod_text, diff_settings_.compare));
  }

  static Task<void> RecomputeAsync(std::weak_ptr<DiffSession> weak,
                                   DocumentSnapshot orig_snap,
                                   DocumentSnapshot mod_snap,
                                   DiffCompareOptions compare,
                                   std::int32_t debounce_ms,
                                   std::uint64_t generation,
                                   std::uint64_t edit_revision) {
    if (debounce_ms > 0) {
      co_await Delay(std::chrono::milliseconds(debounce_ms));
    }
    const auto alive = weak.lock();
    if (!alive || !alive->active_ || alive->recompute_generation_ != generation ||
        alive->edit_revision_ != edit_revision) {
      co_return;
    }
    DiffResult computed = co_await RunWorker(
        [o = std::move(orig_snap), m = std::move(mod_snap), c = compare]() {
          return ComputeDiff(o.GetText(), m.GetText(), c);
        });
    const auto self = weak.lock();
    if (!self || !self->active_ || self->recompute_generation_ != generation ||
        self->edit_revision_ != edit_revision) {
      co_return;
    }
    self->recompute_task_.reset();
    self->ApplyComputedDiff(std::move(computed));
  }

  void ScheduleRecompute() {
    if (diff_settings_.recompute_debounce_ms <= 0 || !active_) {
      RecomputeNow();
      return;
    }
    CancelPendingRecompute();
    const std::uint64_t gen = recompute_generation_;
    recompute_task_ = tasks_.Launch([weak = weak_from_this(),
                                     orig = original_document_.CreateSnapshot(),
                                     mod = modified_document_.CreateSnapshot(),
                                     compare = diff_settings_.compare,
                                     debounce = diff_settings_.recompute_debounce_ms,
                                     gen,
                                     rev = edit_revision_]() {
      return RecomputeAsync(weak, std::move(orig), std::move(mod), compare, debounce, gen, rev);
    });
  }

  void ApplyComputedDiff(DiffResult next_result) {
    diff_result_ = std::move(next_result);
    diff_revision_ = edit_revision_;
    ++presentation_revision_;
    if (diff_result_.hunks.empty()) {
      SetActiveHunk(std::nullopt);
    } else if (!active_hunk_index_ || *active_hunk_index_ >= diff_result_.hunks.size()) {
      SetActiveHunk(std::min<std::size_t>(active_hunk_index_.value_or(0), diff_result_.hunks.size() - 1));
    }
    ApplyPresentations();
    if (active_) {
      DiffUpdatedEvent event{diff_result_, active_hunk_index_};
      if (defer_events_) {
        pending_diff_updated_ = std::move(event);
        RequestFrame();
        return;
      }
      events_.Emit<DiffEvents::DiffUpdated>(event);
    }
  }

  void ApplyPresentations() {
    if (diff_settings_.view_mode == DiffViewMode::Unified) {
      if (!modified_loaded_) return;
      const auto mod_doc = modified_controller_.GetDocument();
      if (!mod_doc || *mod_doc != modified_document_) return;
      if (applied_modified_doc_ && *applied_modified_doc_ == *mod_doc &&
          applied_modified_pres_rev_ == presentation_revision_) {
        return;
      }
      InlineDiffOptions inline_opts;
      inline_opts.compare = diff_settings_.compare;
      inline_opts.show_inline_changes = diff_settings_.show_inline_changes;
      inline_opts.show_dual_line_numbers = diff_settings_.show_dual_line_numbers;
      inline_opts.show_gutter_markers = diff_settings_.show_gutter_markers;
      inline_opts.show_overview_markers = diff_settings_.show_overview_markers;
      inline_opts.collapse_unchanged_regions = diff_settings_.collapse_unchanged_regions;
      inline_opts.unchanged_context_lines = diff_settings_.unchanged_context_lines;
      inline_opts.min_collapse_lines = diff_settings_.min_collapse_lines;
      inline_opts.recompute_debounce_ms = diff_settings_.recompute_debounce_ms;

      DiffPresentation pres = buildUnifiedDiffPresentation(
          diff_result_, original_lines_, modified_document_.GetLineCount(), inline_opts,
          expanded_regions_, original_syntax_spans_);
      if (EditorDiffBridge::SetDiffPresentation(modified_controller_, std::move(pres), diff_revision_ == edit_revision_)) {
        applied_modified_doc_ = *mod_doc;
        applied_modified_pres_rev_ = presentation_revision_;
      }
      return;
    }

    const bool aligned_spacers = (diff_settings_.alignment_mode == DiffAlignmentMode::AlignedSpacers);
    bool updated = false;
    if (original_loaded_) {
      const auto orig_doc = original_controller_.GetDocument();
      if (orig_doc && *orig_doc == original_document_ &&
          (!applied_original_doc_ || *applied_original_doc_ != *orig_doc ||
           applied_original_pres_rev_ != presentation_revision_)) {
        DiffPresentation left_pres = buildSideBySidePanePresentation(
            diff_result_, true, diff_settings_.show_inline_changes, diff_settings_.show_gutter_markers,
            diff_settings_.show_overview_markers, aligned_spacers, diff_settings_.collapse_unchanged_regions,
            diff_settings_.unchanged_context_lines, diff_settings_.min_collapse_lines, expanded_regions_);
        if (EditorDiffBridge::SetDiffPresentation(original_controller_, std::move(left_pres))) {
          applied_original_doc_ = *orig_doc;
          applied_original_pres_rev_ = presentation_revision_;
          updated = true;
        }
      }
    }
    if (modified_loaded_) {
      const auto mod_doc = modified_controller_.GetDocument();
      if (mod_doc && *mod_doc == modified_document_ &&
          (!applied_modified_doc_ || *applied_modified_doc_ != *mod_doc ||
           applied_modified_pres_rev_ != presentation_revision_)) {
        DiffPresentation right_pres = buildSideBySidePanePresentation(
            diff_result_, false, diff_settings_.show_inline_changes, diff_settings_.show_gutter_markers,
            diff_settings_.show_overview_markers, aligned_spacers, diff_settings_.collapse_unchanged_regions,
            diff_settings_.unchanged_context_lines, diff_settings_.min_collapse_lines, expanded_regions_);
        if (EditorDiffBridge::SetDiffPresentation(modified_controller_, std::move(right_pres))) {
          applied_modified_doc_ = *mod_doc;
          applied_modified_pres_rev_ = presentation_revision_;
          updated = true;
        }
      }
    }
    if (updated) {
      InvalidateDivider();
    }
  }

  void SyncScrollFrom(DiffSide source_side, double source_scroll_x, double source_scroll_y) {
    struct SyncGuard {
      bool& flag;
      explicit SyncGuard(bool& f) : flag(f) { flag = true; }
      ~SyncGuard() { flag = false; }
    } guard(syncing_scroll_);

    const bool src_is_orig = (source_side == DiffSide::Original);
    const EditorController src_ctrl = src_is_orig ? original_controller_ : modified_controller_;
    const EditorController dst_ctrl = src_is_orig ? modified_controller_ : original_controller_;

    const auto src_metrics = src_ctrl.GetScrollMetrics();
    const auto dst_metrics = dst_ctrl.GetScrollMetrics();
    if (!src_metrics || !dst_metrics) return;

    const double target_x = diff_settings_.sync_horizontal_scroll
        ? std::clamp(source_scroll_x, 0.0, dst_metrics->max_scroll_x)
        : dst_metrics->scroll_x;

    double target_y = 0.0;
    if (diff_settings_.alignment_mode == DiffAlignmentMode::AlignedSpacers || diff_result_.hunks.empty()) {
      target_y = std::clamp(source_scroll_y, 0.0, dst_metrics->max_scroll_y);
    } else {
      // JetBrains piecewise-linear anchor mapping across hunk boundaries.
      struct AnchorPair {
        double src_y = 0.0;
        double dst_y = 0.0;
      };
      std::vector<AnchorPair> anchors;
      anchors.reserve(diff_result_.hunks.size() * 2 + 2);
      anchors.push_back({0.0, 0.0});

      auto push_monotonic = [&](double sy, double dy) {
        const auto& last = anchors.back();
        const double clamped_s = std::max(last.src_y, sy);
        const double clamped_d = std::max(last.dst_y, dy);
        if (clamped_s > last.src_y || clamped_d > last.dst_y) {
          anchors.push_back({clamped_s, clamped_d});
        }
      };

      for (const DiffHunk& hunk : diff_result_.hunks) {
        const DiffLineRange& src_range = src_is_orig ? hunk.original_range : hunk.modified_range;
        const DiffLineRange& dst_range = src_is_orig ? hunk.modified_range : hunk.original_range;
        const auto src_band = EditorDiffBridge::GetLineBandRange(src_ctrl, src_range.start_line, src_range.line_count, false);
        const auto dst_band = EditorDiffBridge::GetLineBandRange(dst_ctrl, dst_range.start_line, dst_range.line_count, false);
        if (!src_band || !dst_band) continue;
        push_monotonic(src_band->top_y, dst_band->top_y);
        push_monotonic(src_band->bottom_y, dst_band->bottom_y);
      }

      const double src_total_h = std::max(src_metrics->content_height, anchors.back().src_y);
      const double dst_total_h = std::max(dst_metrics->content_height, anchors.back().dst_y);
      push_monotonic(src_total_h, dst_total_h);

      const double progress = src_metrics->max_scroll_y > 0.0
          ? std::clamp(source_scroll_y / src_metrics->max_scroll_y, 0.0, 1.0)
          : 0.0;
      double ref_ratio = 0.35;
      if (progress < 0.15) {
        ref_ratio = (progress / 0.15) * 0.35;
      } else if (progress > 0.85) {
        ref_ratio = 0.35 + ((progress - 0.85) / 0.15) * 0.65;
      }

      const double src_ref_y = source_scroll_y + ref_ratio * static_cast<double>(src_metrics->viewport_size.height);
      double dst_ref_y = src_ref_y;

      for (std::size_t i = 0; i + 1 < anchors.size(); ++i) {
        const AnchorPair& a0 = anchors[i];
        const AnchorPair& a1 = anchors[i + 1];
        if (src_ref_y <= a1.src_y || i + 2 == anchors.size()) {
          const double span = a1.src_y - a0.src_y;
          const double frac = span > 1e-4 ? std::clamp((src_ref_y - a0.src_y) / span, 0.0, 1.0) : 0.0;
          dst_ref_y = a0.dst_y + frac * (a1.dst_y - a0.dst_y);
          break;
        }
      }

      target_y = std::clamp(dst_ref_y - ref_ratio * static_cast<double>(dst_metrics->viewport_size.height),
                            0.0, dst_metrics->max_scroll_y);
    }

    EditorDiffBridge::SetScrollSilent(dst_ctrl, target_x, target_y);
    InvalidateDivider();
  }

  struct FactoryProviderCache {
    bool valid = false;
    std::uint64_t pane_revision = 0;
    std::vector<std::shared_ptr<DecorationProvider>> providers;
  };

  EventEmitter events_;
  TaskScope tasks_;
  State<std::uint64_t> layout_revision_state_;
  DiffOptions last_declarative_;

  CoreOptions core_options_;
  EditorSettings editor_settings_;
  DiffSettings diff_settings_;
  EditorTheme theme_;
  std::shared_ptr<const EditorKeyMap> key_map_;
  bool original_read_only_ = true;
  bool modified_read_only_ = false;

  Document original_document_;
  Document modified_document_;
  Vector<U8String> original_lines_;
  Vector<U8String> modified_lines_;
  HashMap<size_t, Vector<StyleSpan>> original_syntax_spans_;
  DiffResult diff_result_;
  HashSet<size_t> expanded_regions_;
  std::optional<std::size_t> active_hunk_index_;

  EditorController original_controller_;
  EditorController modified_controller_;
  FactoryProviderCache original_factory_cache_;
  FactoryProviderCache modified_factory_cache_;
  std::optional<Document> applied_original_doc_;
  std::optional<Document> applied_modified_doc_;
  std::uint64_t applied_original_pres_rev_ = 0;
  std::uint64_t applied_modified_pres_rev_ = 0;
  std::uint64_t presentation_revision_ = 1;
  std::uint64_t pane_revision_ = 0;
  bool original_loaded_ = false;
  bool modified_loaded_ = false;
  bool active_ = false;
  bool defer_events_ = false;
  bool in_batch_load_ = false;
  bool ready_emitted_ = false;
  bool pending_ready_ = false;
  bool syncing_scroll_ = false;

  std::optional<DiffViewMode> pending_view_mode_;
  std::optional<ActiveHunkChangedEvent> pending_active_hunk_;
  std::optional<DiffUpdatedEvent> pending_diff_updated_;

  std::uint64_t edit_revision_ = 0;
  std::uint64_t diff_revision_ = 0;
  std::uint64_t recompute_generation_ = 0;
  std::optional<TaskHandle> recompute_task_;

  std::function<void()> invalidate_divider_;
  std::function<void()> request_frame_;
  std::vector<DividerButtonHit> divider_buttons_;
  std::vector<DividerRibbonHit> divider_ribbons_;
  std::optional<std::size_t> hovered_hunk_;
  std::optional<std::pair<std::size_t, DiffActionDirection>> hovered_button_;
};

struct DiffControllerState {
  enum class Phase { Unbound, Attached, Active, Detached };
  Phase phase = Phase::Unbound;
  std::weak_ptr<DiffSession> session;

  template <class F>
  auto Invoke(F&& action) const -> std::invoke_result_t<F, DiffSession&> {
    if (phase == Phase::Active) {
      if (const auto mounted = session.lock()) return std::invoke(std::forward<F>(action), *mounted);
    }
    return {};
  }
};

struct DiffControllerAccess {
  static const std::shared_ptr<DiffControllerState>& State(const DiffController& controller) {
    return controller.state_;
  }

  static void Attach(const DiffController& controller, const std::shared_ptr<DiffSession>& session) {
    auto& state = *State(controller);
    if (state.phase != DiffControllerState::Phase::Unbound) {
      throw std::logic_error("A DiffEditor controller can only be attached once");
    }
    state.session = session;
    state.phase = DiffControllerState::Phase::Attached;
  }

  static void Activate(const DiffController& controller, DiffSession& session) {
    auto& state = *State(controller);
    if (state.phase != DiffControllerState::Phase::Attached) return;
    state.phase = DiffControllerState::Phase::Active;
    session.Activate();
  }

  static void Detach(const DiffController& controller) {
    auto& state = *State(controller);
    state.phase = DiffControllerState::Phase::Detached;
    state.session.reset();
  }
};

}  // namespace detail

using detail::DiffSession;

DiffController::DiffController() : state_(std::make_shared<detail::DiffControllerState>()) {}

DiffController UseDiffEditor(const std::source_location& location) {
  return UseState(DiffController{}, location).Get();
}

bool DiffController::SetViewMode(DiffViewMode mode) const {
  return state_->Invoke([&](DiffSession& session) { return session.SetViewMode(mode); });
}

std::optional<DiffViewMode> DiffController::GetViewMode() const {
  return state_->Invoke([](DiffSession& session) { return std::optional(session.Settings().view_mode); });
}

bool DiffController::ApplyDiffSettings(DiffSettings settings) const {
  ValidateDiffSettings(settings);
  return state_->Invoke([&](DiffSession& session) { return session.ApplyDiffSettings(std::move(settings)); });
}

std::optional<DiffSettings> DiffController::GetDiffSettings() const {
  return state_->Invoke([](DiffSession& session) { return std::optional(session.Settings()); });
}

bool DiffController::ApplyEditorSettings(EditorSettings settings) const {
  ValidateSharedEditorSettings(settings);
  return state_->Invoke([&](DiffSession& session) { return session.ApplyEditorSettings(std::move(settings)); });
}

bool DiffController::ApplyTheme(EditorTheme theme) const {
  ValidateTheme(theme);
  return state_->Invoke([&](DiffSession& session) { return session.ApplyTheme(std::move(theme)); });
}

bool DiffController::SetReadOnly(DiffSide side, bool read_only) const {
  return state_->Invoke([&](DiffSession& session) { return session.SetReadOnly(side, read_only); });
}

bool DiffController::LoadOriginal(Document document) const {
  if (document.GetLineCount() == 0) {
    throw std::invalid_argument("DiffEditor LoadOriginal requires a nonempty Document handle");
  }
  return state_->Invoke([&](DiffSession& session) { return session.LoadOriginal(std::move(document)); });
}

bool DiffController::LoadModified(Document document) const {
  if (document.GetLineCount() == 0) {
    throw std::invalid_argument("DiffEditor LoadModified requires a nonempty Document handle");
  }
  return state_->Invoke([&](DiffSession& session) { return session.LoadModified(std::move(document)); });
}

bool DiffController::LoadDocuments(Document original, Document modified) const {
  if (original.GetLineCount() == 0 || modified.GetLineCount() == 0) {
    throw std::invalid_argument("DiffEditor LoadDocuments requires nonempty Document handles");
  }
  return state_->Invoke([&](DiffSession& session) {
    return session.LoadDocuments(std::move(original), std::move(modified));
  });
}

std::optional<Document> DiffController::GetOriginalDocument() const {
  return state_->Invoke([](DiffSession& session) { return std::optional(session.OriginalDocument()); });
}

std::optional<Document> DiffController::GetModifiedDocument() const {
  return state_->Invoke([](DiffSession& session) { return std::optional(session.ModifiedDocument()); });
}

EditorController DiffController::GetOriginalEditor() const {
  return state_->Invoke([](DiffSession& session) { return session.OriginalController(); });
}

EditorController DiffController::GetModifiedEditor() const {
  return state_->Invoke([](DiffSession& session) { return session.ModifiedController(); });
}

std::optional<DiffResult> DiffController::GetDiffResult() const {
  return state_->Invoke([](DiffSession& session) { return std::optional(session.Result()); });
}

std::optional<std::size_t> DiffController::GetActiveHunkIndex() const {
  return state_->Invoke([](DiffSession& session) { return session.ActiveHunk(); });
}

bool DiffController::GoToHunk(std::size_t hunk_index) const {
  return state_->Invoke([&](DiffSession& session) { return session.GoToHunk(hunk_index); });
}

bool DiffController::GoToNextHunk(bool wrap) const {
  return state_->Invoke([&](DiffSession& session) { return session.GoToNextHunk(wrap); });
}

bool DiffController::GoToPreviousHunk(bool wrap) const {
  return state_->Invoke([&](DiffSession& session) { return session.GoToPreviousHunk(wrap); });
}

bool DiffController::ApplyHunk(std::size_t hunk_index, DiffActionDirection direction) const {
  return state_->Invoke([&](DiffSession& session) { return session.ApplyHunk(hunk_index, direction); });
}

bool DiffController::RevertHunk(std::size_t hunk_index) const {
  return ApplyHunk(hunk_index, DiffActionDirection::OriginalToModified);
}

bool DiffController::ApplyAllHunks(DiffActionDirection direction) const {
  return state_->Invoke([&](DiffSession& session) { return session.ApplyAllHunks(direction); });
}

bool DiffController::RevertAllHunks() const {
  return ApplyAllHunks(DiffActionDirection::OriginalToModified);
}

bool DiffController::ExpandUnchangedRegion(std::size_t region_id) const {
  return state_->Invoke([&](DiffSession& session) { return session.ExpandUnchangedRegion(region_id); });
}

bool DiffController::CollapseAllUnchangedRegions() const {
  return state_->Invoke([](DiffSession& session) { return session.CollapseAllUnchangedRegions(); });
}

bool DiffController::ExpandAllUnchangedRegions() const {
  return state_->Invoke([](DiffSession& session) { return session.ExpandAllUnchangedRegions(); });
}

namespace {

struct DiffHostBehavior {
  DiffController controller;
  std::shared_ptr<DiffSession> session;
  DiffOptions options;
  detail::ResolvedDiffFrame frame;

  class Extension final : public NodeExtension {
   public:
    Extension(ViewNode&, const DiffHostBehavior& behavior)
        : controller_(behavior.controller), session_(behavior.session) {
      session_->CommitCompositionCaches(behavior.options, behavior.frame);
      session_->SetFrameRequester([this] { InvalidatePaint(); });
      detail::DiffControllerAccess::Attach(controller_, session_);
    }

    ~Extension() override {
      session_->SetFrameRequester({});
      detail::DiffControllerAccess::Detach(controller_);
      session_->Close();
    }

    void Update(ViewNode&, const DiffHostBehavior& behavior) {
      if (controller_ != behavior.controller) {
        throw std::logic_error("A mounted DiffEditor keeps its original controller");
      }
      session_->DeferEvents(true);
      session_->SyncDeclarativeOptions(behavior.options, behavior.frame);
      session_->DeferEvents(false);
      if (session_->HasPendingEvents()) {
        InvalidatePaint();
      }
    }

    FrameResult OnFrame(ViewNode&, const FrameInfo&) override {
      detail::DiffControllerAccess::Activate(controller_, *session_);
      session_->PublishPendingEvents();
      return session_->HasPendingEvents() ? FrameResult{.needs_frame = true} : FrameResult{};
    }

   private:
    DiffController controller_;
    std::shared_ptr<DiffSession> session_;
  };
};

struct DiffDividerBehavior {
  std::shared_ptr<DiffSession> session;
  State<PointerCursorKind> cursor;

  class Extension final : public NodeExtension {
   public:
    Extension(ViewNode&, const DiffDividerBehavior& behavior)
        : session_(behavior.session), cursor_(behavior.cursor) {
      session_->SetDividerInvalidator([this] { InvalidatePaint(); });
    }

    ~Extension() override {
      session_->SetDividerInvalidator({});
    }

    void Update(ViewNode&, const DiffDividerBehavior& behavior) {
      session_ = behavior.session;
      cursor_ = behavior.cursor;
      session_->SetDividerInvalidator([this] { InvalidatePaint(); });
    }

    void PaintAboveContent(const ViewNode& node, PaintContext& paint) const override {
      const Size size = node.LayoutSize();
      paint.PushClip({0.0F, 0.0F, size.width, size.height});
      session_->PaintDivider(paint, size);
      paint.PopClip();
    }

    PointerResult OnPointer(ViewNode&, const PointerEvent& event) override {
      if (event.type == PointerEventType::Down && event.changed_button == PointerButton::Primary) {
        if (session_->HandleDividerClick(event.position)) {
          InvalidatePaint();
          return PointerResult::Handled;
        }
      }
      return PointerResult::Ignored;
    }

    void OnHover(ViewNode&, const HoverEvent& event) override {
      if (event.type == HoverEventType::Leave) {
        if (session_->ClearDividerHover()) InvalidatePaint();
        if (cursor_.Get() != PointerCursorKind::Default) cursor_ = PointerCursorKind::Default;
        return;
      }
      PointerCursorKind next_cursor = PointerCursorKind::Default;
      if (session_->HandleDividerHover(event.position, next_cursor)) {
        InvalidatePaint();
      }
      if (cursor_.Get() != next_cursor) {
        cursor_ = next_cursor;
      }
    }

    bool HitTest(ViewNode& node, Point point) const override {
      const auto size = node.LayoutSize();
      return point.x >= 0.0F && point.x < size.width && point.y >= 0.0F && point.y < size.height;
    }

    bool HoverHitTest(ViewNode& node, Point point) const override { return HitTest(node, point); }

    void BuildSemantics(SemanticBuilder& builder) const override {
      Semantics semantics;
      semantics.role = SemanticRole::Generic;
      semantics.label = "Diff connector divider";
      builder.SetOwner(std::move(semantics));
    }

   private:
    std::shared_ptr<DiffSession> session_;
    State<PointerCursorKind> cursor_;
  };
};

[[huxerui::composable]]
View DiffDividerView(std::shared_ptr<DiffSession> session, float divider_width) {
  const auto cursor = UseState(PointerCursorKind::Default);
  return Canvas([](PaintContext&, Size) {})
      .With(DiffDividerBehavior{std::move(session), cursor},
            huxerui::Frame{.width = divider_width},
            PointerCursor(cursor.Get()));
}

struct DiffSessionSlot {
  std::shared_ptr<DiffSession> value;
};

[[huxerui::composable]]
View DiffEditorView(DiffController controller, DiffOptions options) {
  auto layout_revision_state = UseState<std::uint64_t>(0);
  auto events = UseEvents();
  auto tasks = UseTaskScope();

  auto session_slot = UseState(std::make_shared<DiffSessionSlot>()).Get();
  if (!session_slot->value) {
    session_slot->value = std::make_shared<DiffSession>(options, events, tasks, layout_revision_state);
  }
  std::shared_ptr<DiffSession> session = session_slot->value;

  // Subscribe to imperative layout changes (SetViewMode / ApplyDiffSettings divider width).
  (void)layout_revision_state.Get();
  detail::ResolvedDiffFrame frame = session->ResolveComposition(options);

  View left_pane;
  View center_divider;
  if (frame.view_mode == DiffViewMode::SideBySide) {
    const EditorController orig_ctrl = session->OriginalController();
    EditorOptions left_opts = session->MakePaneEditorOptions(options, frame, DiffSide::Original);
    left_pane = CodeEditor(orig_ctrl, std::move(left_opts))
                    .On<EditorEvents::DocumentLoaded>([session] { session->OnOriginalLoaded(); })
                    .On<EditorEvents::TextChanged>([session](const TextChangedEvent& event) {
                      session->OnOriginalTextChanged(event);
                    })
                    .On<EditorEvents::ScrollChanged>([session](const ScrollChangedEvent& event) {
                      session->OnPaneScrolled(DiffSide::Original, event);
                    })
                    .With(Grow(1.0F))
                    .Key("diff-original-" + std::to_string(frame.original_pane_revision));
    center_divider = DiffDividerView(session, frame.divider_width).Key("diff-divider");
  }

  const EditorController mod_ctrl = session->ModifiedController();
  EditorOptions right_opts = session->MakePaneEditorOptions(options, frame, DiffSide::Modified);
  View right_pane = CodeEditor(mod_ctrl, std::move(right_opts))
                        .On<EditorEvents::DocumentLoaded>([session] { session->OnModifiedLoaded(); })
                        .On<EditorEvents::TextChanged>([session](const TextChangedEvent& event) {
                          session->OnModifiedTextChanged(event);
                        })
                        .On<EditorEvents::ScrollChanged>([session](const ScrollChangedEvent& event) {
                          session->OnPaneScrolled(DiffSide::Modified, event);
                        })
                        .With(Grow(1.0F))
                        .Key("diff-modified");

  return Row {std::move(left_pane), std::move(center_divider), std::move(right_pane)}.With(
      CrossAlign(CrossAxisAlignment::Stretch),
      DiffHostBehavior{std::move(controller), std::move(session), std::move(options), std::move(frame)});
}

}  // namespace

View DiffEditor(DiffController controller, DiffOptions options) {
  ValidateSharedEditorSettings(options.editor_settings);
  ValidateDiffSettings(options.diff_settings);
  if (options.theme) {
    ValidateTheme(*options.theme);
  }
  if (const auto* document = std::get_if<Document>(&options.original.document);
      document && document->GetLineCount() == 0) {
    throw std::invalid_argument("DiffEditor document handle is empty");
  }
  if (const auto* document = std::get_if<Document>(&options.modified.document);
      document && document->GetLineCount() == 0) {
    throw std::invalid_argument("DiffEditor document handle is empty");
  }
  return DiffEditorView(std::move(controller), std::move(options));
}

}  // namespace huxerui::codeeditor
