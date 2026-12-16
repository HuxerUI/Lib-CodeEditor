#include <catch2/catch_amalgamated.hpp>

#include <huxerui/codeeditor.h>
#include <huxerui/huxerui.h>
#include <huxerui/testing/ui_test.h>

#include <chrono>
#include <optional>
#include <string>
#include <vector>

namespace {

using namespace huxerui;
using namespace huxerui::testing;
using namespace std::chrono_literals;
namespace ce = huxerui::codeeditor;

thread_local std::function<View()> diff_ui_root;

class DiffUiTestApp {
 public:
  explicit DiffUiTestApp(std::function<View()> view) { diff_ui_root = std::move(view); }
  ~DiffUiTestApp() { diff_ui_root = {}; }

  const Application app{[] { return diff_ui_root(); }, {.show_debug_overlay = false}};
};

std::string MakeNumberedDoc(std::size_t line_count, std::string_view prefix = "item_") {
  std::string out;
  out.reserve(line_count * 16);
  for (std::size_t i = 0; i < line_count; ++i) {
    if (i > 0) out.push_back('\n');
    out.append(prefix);
    out += std::to_string(i);
  }
  return out;
}

}  // namespace

TEST_CASE("CodeEditor upgraded single-pane inline diff supports navigation, revert, and collapse",
          "[ui][diff][inline]") {
  const ce::EditorController editor;
  std::vector<ce::DiffUpdatedEvent> updates;

  const std::string original = MakeNumberedDoc(20);
  std::string modified = original;
  modified.replace(modified.find("item_1\n"), 7, "changed_1\n");
  modified.replace(modified.find("item_18"), 7, "changed_18");

  const DiffUiTestApp app([&] {
    return ce::CodeEditor(editor, {.document = modified})
        .On<ce::EditorEvents::DiffUpdated>([&](const ce::DiffUpdatedEvent& event) { updates.push_back(event); });
  });

  UiTest ui(app.app, {.viewport = {640, 360}});
  ui.UpdateWindowLifecycleState(WindowLifecycleState::Active);
  ui.Pump();

  ce::InlineDiffOptions opts;
  opts.recompute_debounce_ms = 0;
  opts.collapse_unchanged_regions = true;
  opts.unchanged_context_lines = 2;
  opts.min_collapse_lines = 4;
  REQUIRE(editor.SetDiffOriginal(original, opts));
  ui.Pump();

  const auto result = editor.GetDiffResult();
  REQUIRE(result);
  REQUIRE(result->hunks.size() == 2);
  REQUIRE_FALSE(updates.empty());

  // Navigate forward and backward between hunks.
  REQUIRE(editor.GoToDiffHunk(0));
  REQUIRE(editor.GetCursorPosition()->line == 1);
  REQUIRE(editor.GoToNextDiffHunk());
  REQUIRE(editor.GetCursorPosition()->line == 18);
  REQUIRE(editor.GoToPreviousDiffHunk());
  REQUIRE(editor.GetCursorPosition()->line == 1);

  // Revert hunk 0 and confirm Undo restores it.
  REQUIRE(editor.RevertDiffHunk(0));
  ui.Pump();
  REQUIRE(editor.GetDocument()->GetLineText(1) == "item_1");
  REQUIRE(editor.GetDiffResult()->hunks.size() == 1);

  REQUIRE(editor.Undo());
  ui.Pump();
  REQUIRE(editor.GetDocument()->GetLineText(1) == "changed_1");
  REQUIRE(editor.GetDiffResult()->hunks.size() == 2);

  // Expand / collapse unchanged regions cleanly.
  REQUIRE(editor.ExpandAllDiffUnchangedRegions());
  REQUIRE(editor.CollapseAllDiffUnchangedRegions());

  // Negative debounce throws invalid_argument.
  ce::InlineDiffOptions bad_opts;
  bad_opts.recompute_debounce_ms = -5;
  REQUIRE_THROWS_AS(editor.SetDiffOriginal(original, bad_opts), std::invalid_argument);
}

TEST_CASE("DiffEditor validates options before mounting", "[ui][diff][validation]") {
  ce::DiffOptions bad_width;
  bad_width.diff_settings.divider_width = 0.0F;
  REQUIRE_THROWS_AS(ce::DiffEditor(ce::DiffController{}, bad_width), std::invalid_argument);

  ce::DiffOptions bad_debounce;
  bad_debounce.diff_settings.recompute_debounce_ms = -1;
  REQUIRE_THROWS_AS(ce::DiffEditor(ce::DiffController{}, bad_debounce), std::invalid_argument);

  ce::DiffOptions bad_editor_settings;
  bad_editor_settings.editor_settings.tab_size = 0;
  REQUIRE_THROWS_AS(ce::DiffEditor(ce::DiffController{}, bad_editor_settings), std::invalid_argument);
}

TEST_CASE("DiffEditor supports JetBrains side-by-side editing, hunk apply/revert, and mode switching",
          "[ui][diff][side_by_side]") {
  const ce::DiffController diff;
  bool ready_fired = false;
  std::vector<ce::DiffViewMode> mode_events;
  std::vector<ce::HunkActionEvent> action_events;

  const std::string original = "alpha\nbeta_old\ngamma\ndelta_old\nepsilon";
  const std::string modified = "alpha\nbeta_new\ngamma\ndelta_new\nepsilon";

  const DiffUiTestApp app([&] {
    ce::DiffOptions opts;
    opts.original.document = original;
    opts.original.read_only = true;
    opts.modified.document = modified;
    opts.modified.read_only = false;
    opts.diff_settings.recompute_debounce_ms = 0;
    return ce::DiffEditor(diff, std::move(opts))
        .On<ce::DiffEvents::Ready>([&] { ready_fired = true; })
        .On<ce::DiffEvents::ViewModeChanged>([&](ce::DiffViewMode mode) { mode_events.push_back(mode); })
        .On<ce::DiffEvents::HunkActionApplied>([&](const ce::HunkActionEvent& ev) { action_events.push_back(ev); });
  });

  UiTest ui(app.app, {.viewport = {900, 480}});
  ui.UpdateWindowLifecycleState(WindowLifecycleState::Active);
  ui.Pump();
  ui.Pump();

  REQUIRE(ready_fired);
  REQUIRE(diff.GetViewMode() == ce::DiffViewMode::SideBySide);
  const auto initial_diff = diff.GetDiffResult();
  REQUIRE(initial_diff);
  REQUIRE(initial_diff->hunks.size() == 2);

  // Left pane is read-only by default; ModifiedToOriginal is rejected until enabled.
  REQUIRE_FALSE(diff.ApplyHunk(0, ce::DiffActionDirection::ModifiedToOriginal));

  // Revert hunk 0 (OriginalToModified) updates modified document in a single undoable step.
  REQUIRE(diff.RevertHunk(0));
  ui.Pump();
  REQUIRE(diff.GetModifiedDocument()->GetLineText(1) == "beta_old");
  REQUIRE(diff.GetDiffResult()->hunks.size() == 1);
  REQUIRE(action_events.size() == 1);

  // Undo on modified pane restores hunk 0 and updates diff.
  REQUIRE(diff.GetModifiedEditor().Undo());
  ui.Pump();
  REQUIRE(diff.GetModifiedDocument()->GetLineText(1) == "beta_new");
  REQUIRE(diff.GetDiffResult()->hunks.size() == 2);

  // Enable editing on original pane and apply hunk 1 Modified -> Original.
  REQUIRE(diff.SetReadOnly(ce::DiffSide::Original, false));
  REQUIRE(diff.ApplyHunk(1, ce::DiffActionDirection::ModifiedToOriginal));
  ui.Pump();
  REQUIRE(diff.GetOriginalDocument()->GetLineText(3) == "delta_new");
  REQUIRE(diff.GetDiffResult()->hunks.size() == 1);

  // Switch to Unified mode: modified editor preserves its document and undo stack.
  REQUIRE(diff.SetViewMode(ce::DiffViewMode::Unified));
  ui.Pump();
  ui.Pump();
  REQUIRE(diff.GetViewMode() == ce::DiffViewMode::Unified);
  REQUIRE(mode_events.size() == 1);
  REQUIRE(mode_events.back() == ce::DiffViewMode::Unified);
  REQUIRE(diff.GetModifiedDocument()->GetLineText(1) == "beta_new");
  REQUIRE(diff.GetDiffResult()->hunks.size() == 1);

  // Switch back to SideBySide mode and verify left pane remounts cleanly with updated original document.
  REQUIRE(diff.SetViewMode(ce::DiffViewMode::SideBySide));
  ui.Pump();
  ui.Pump();
  REQUIRE(diff.GetViewMode() == ce::DiffViewMode::SideBySide);
  REQUIRE(diff.GetOriginalDocument()->GetLineText(3) == "delta_new");
  REQUIRE(diff.GetDiffResult()->hunks.size() == 1);

  // RevertAllHunks brings both sides to equality.
  REQUIRE(diff.RevertAllHunks());
  ui.Pump();
  REQUIRE(diff.GetDiffResult()->IsEmpty());
}

TEST_CASE("DiffEditor synchronizes scroll bidirectionally in JetBrains and AlignedSpacers modes",
          "[ui][diff][scroll]") {
  const ce::DiffController diff;
  const std::string original = MakeNumberedDoc(80, "orig_");
  std::string modified;
  for (std::size_t i = 0; i < 80; ++i) {
    if (i > 0) modified.push_back('\n');
    modified += "orig_" + std::to_string(i);
    if (i == 20) {
      for (int extra = 0; extra < 15; ++extra) {
        modified += "\ninserted_block_" + std::to_string(extra);
      }
    }
  }

  const DiffUiTestApp app([&] {
    ce::DiffOptions opts;
    opts.original.document = original;
    opts.modified.document = modified;
    opts.diff_settings.recompute_debounce_ms = 0;
    opts.diff_settings.alignment_mode = ce::DiffAlignmentMode::JetBrains;
    return ce::DiffEditor(diff, std::move(opts));
  });

  UiTest ui(app.app, {.viewport = {900, 360}});
  ui.UpdateWindowLifecycleState(WindowLifecycleState::Active);
  ui.Pump();
  ui.Pump();

  // Scroll left pane via mouse wheel -> right pane should follow smoothly.
  ui.SendScroll({.position = {180.0F, 180.0F}, .delta_y = 240.0F});
  ui.Pump();
  ui.Pump();
  const auto left_metrics = diff.GetOriginalEditor().GetScrollMetrics();
  const auto right_metrics = diff.GetModifiedEditor().GetScrollMetrics();
  REQUIRE(left_metrics);
  REQUIRE(right_metrics);
  REQUIRE(left_metrics->scroll_y > 0.0F);
  REQUIRE(right_metrics->scroll_y > 0.0F);

  // Switch to AlignedSpacers mode and verify scroll sync keeps both sides aligned.
  auto settings = diff.GetDiffSettings();
  REQUIRE(settings);
  settings->alignment_mode = ce::DiffAlignmentMode::AlignedSpacers;
  REQUIRE(diff.ApplyDiffSettings(*settings));
  ui.Pump();

  ui.SendScroll({.position = {700.0F, 180.0F}, .delta_y = 180.0F});
  ui.Pump();
  ui.Pump();
  const auto left_after = diff.GetOriginalEditor().GetScrollMetrics();
  const auto right_after = diff.GetModifiedEditor().GetScrollMetrics();
  REQUIRE(left_after);
  REQUIRE(right_after);
  REQUIRE(std::abs(left_after->scroll_y - right_after->scroll_y) < 2.0F);
}

TEST_CASE("DiffEditor center divider button reverts hunk on pointer click", "[ui][diff][divider]") {
  const ce::DiffController diff;
  const DiffUiTestApp app([&] {
    ce::DiffOptions opts;
    opts.original.document = "line0\nold_line\nline2";
    opts.modified.document = "line0\nnew_line\nline2";
    opts.diff_settings.recompute_debounce_ms = 0;
    opts.diff_settings.divider_width = 32.0F;
    return ce::DiffEditor(diff, std::move(opts));
  });

  UiTest ui(app.app, {.viewport = {832, 320}});
  ui.UpdateWindowLifecycleState(WindowLifecycleState::Active);
  ui.Pump();
  ui.Pump();

  REQUIRE(diff.GetDiffResult()->hunks.size() == 1);

  // Center divider spans x in [400, 432]. Line 1 is at y ~ row_height; query exact rect from right editor.
  const auto line1_rect = diff.GetModifiedEditor().GetPositionRect({1, 0});
  REQUIRE(line1_rect);
  const Point revert_btn_pt{400.0F + 8.0F, line1_rect->y + 8.0F};
  ui.TapAt(revert_btn_pt, {.device_kind = PointerDeviceKind::Mouse});
  ui.Pump();

  REQUIRE(diff.GetModifiedDocument()->GetLineText(1) == "old_line");
  REQUIRE(diff.GetDiffResult()->IsEmpty());
}
