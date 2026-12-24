#include <catch2/catch_amalgamated.hpp>

#include <huxerui/codeeditor.h>
#include <huxerui/huxerui.h>
#include <huxerui/testing/ui_test.h>

#include <chrono>
#include <functional>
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

struct LiveDiff {
  ce::DiffController diff;
  std::vector<ce::DiffResult> updates;
  std::function<void()> unmount;
  DiffUiTestApp app{[this] {
    const auto visible = UseState(true);
    unmount = [visible] { visible = false; };
    if (!visible.Get()) return View{};
    ce::DiffOptions options;
    options.original.document = "head\nold\ntail";
    options.modified.document = "head\nnew\ntail";
    options.diff_settings.recompute_debounce_ms = 80;
    return ce::DiffEditor(diff, std::move(options))
        .On<ce::DiffEvents::DiffUpdated>([this](const auto& event) { updates.push_back(event.result); });
  }};
  UiTest ui{app.app, {.viewport = {800, 320}}};

  LiveDiff() {
    ui.UpdateWindowLifecycleState(WindowLifecycleState::Active);
    ui.PumpUntil([&] { return !updates.empty(); });
    REQUIRE(updates.back().hunks.size() == 1);
    updates.clear();
  }
};

}  // namespace

TEST_CASE("Live inline diff coalesces rapid edits and publishes the latest revision", "[ui][diff][async]") {
  const ce::EditorController editor;
  std::vector<ce::DiffResult> updates;
  const DiffUiTestApp app([&] {
    return ce::CodeEditor(editor, {.document = "head\nold\ntail"})
        .On<ce::EditorEvents::DiffUpdated>([&](const auto& event) { updates.push_back(event.result); });
  });
  UiTest ui(app.app);
  ui.UpdateWindowLifecycleState(WindowLifecycleState::Active);
  ui.Pump();
  REQUIRE(editor.SetDiffOriginal("head\nold\ntail", {.recompute_debounce_ms = 80}));
  updates.clear();
  REQUIRE(editor.InsertTextAt({0, 0}, "intro\n"));
  ui.Pump(50ms);
  REQUIRE(editor.ReplaceText({{2, 0}, {2, 3}}, "changed"));
  ui.Pump(50ms);
  REQUIRE(editor.InsertTextAt({3, 4}, "\nend"));
  ui.Pump(79ms);
  REQUIRE(updates.empty());
  ui.PumpUntil([&] { return !updates.empty(); }, {.timeout = 5s, .step = 1ms});
  ui.Pump(200ms);
  const auto expected = ce::ComputeDiff("head\nold\ntail", "intro\nhead\nchanged\ntail\nend");
  REQUIRE(updates.size() == 1);
  REQUIRE(updates.front() == expected);
  REQUIRE(editor.GetDiffResult() == expected);
}

TEST_CASE("Reverting during debounce never overwrites a line shifted into a stale hunk", "[ui][diff][async]") {
  const auto check_revert = [](UiTest& ui, const ce::EditorController& editor, auto revert) {
    REQUIRE(editor.GetDocument());
    REQUIRE(editor.GetDocument()->GetText() == "head\nnew\ntail");
    REQUIRE(editor.InsertTextAt({0, 0}, "intro\n"));
    const auto edited = editor.GetDocument()->GetText();
    REQUIRE(edited == "intro\nhead\nnew\ntail");
    REQUIRE_FALSE(revert(0));
    REQUIRE(editor.GetDocument()->GetText() == edited);

    const auto expected = ce::ComputeDiff("head\nold\ntail", edited);
    REQUIRE(expected.hunks.size() == 2);
    ui.PumpUntil([&] { return editor.GetDiffResult() == expected; }, {.timeout = 5s, .step = 1ms});
    REQUIRE(revert(1));
    REQUIRE(editor.GetDocument()->GetText() == "intro\nhead\nold\ntail");
    REQUIRE(editor.Undo());
    REQUIRE(editor.GetDocument()->GetText() == edited);
  };
  SECTION("inline") {
    const ce::EditorController editor;
    const DiffUiTestApp app([&] { return ce::CodeEditor(editor, {.document = "head\nnew\ntail"}); });
    UiTest ui(app.app);
    ui.Pump();
    REQUIRE(editor.SetDiffOriginal("head\nold\ntail", {.recompute_debounce_ms = 80}));
    REQUIRE(editor.GetDiffResult() == ce::ComputeDiff("head\nold\ntail", "head\nnew\ntail"));
    check_revert(ui, editor, [&](std::size_t index) { return editor.RevertDiffHunk(index); });
  }
  SECTION("side by side") {
    LiveDiff live;
    check_revert(live.ui, live.diff.GetModifiedEditor(), [&](std::size_t index) { return live.diff.RevertHunk(index); });
  }
  SECTION("editing the original invalidates transfers in both directions") {
    LiveDiff live;
    REQUIRE(live.diff.SetReadOnly(ce::DiffSide::Original, false));
    REQUIRE(live.diff.GetOriginalEditor().InsertTextAt({0, 0}, "intro\n"));
    REQUIRE_FALSE(live.diff.ApplyHunk(0, ce::DiffActionDirection::ModifiedToOriginal));
    REQUIRE_FALSE(live.diff.RevertHunk(0));
    REQUIRE(live.diff.GetOriginalDocument()->GetText() == "intro\nhead\nold\ntail");
    REQUIRE(live.diff.GetModifiedDocument()->GetText() == "head\nnew\ntail");
    REQUIRE(live.diff.SetViewMode(ce::DiffViewMode::Unified));
    const auto right = live.diff.GetModifiedEditor();
    REQUIRE_FALSE(right.RevertDiffHunk(0));
    REQUIRE(live.diff.GetModifiedDocument()->GetText() == "head\nnew\ntail");
    live.ui.PumpUntil([&] { return !live.updates.empty(); }, {.timeout = 5s, .step = 1ms});
    REQUIRE(right.RevertDiffHunk(1));
    REQUIRE(live.diff.GetModifiedDocument()->GetText() == "head\nold\ntail");
    REQUIRE(right.Undo());
    REQUIRE(live.diff.GetModifiedDocument()->GetText() == "head\nnew\ntail");
  }
}

TEST_CASE("Applying all changes during debounce uses live text and preserves pending edits on undo",
          "[ui][diff][async][undo]") {
  const bool reverse = GENERATE(false, true);
  CAPTURE(reverse);
  LiveDiff live;
  REQUIRE(live.diff.SetReadOnly(ce::DiffSide::Original, false));
  const auto left = live.diff.GetOriginalEditor();
  const auto right = live.diff.GetModifiedEditor();
  const auto before = live.diff.GetDiffResult();
  REQUIRE(before);
  REQUIRE(left.InsertTextAt({0, 0}, "left edit\n"));
  REQUIRE(right.InsertTextAt({0, 0}, "right edit\n"));
  const auto source = reverse ? right : left;
  const auto target = reverse ? left : right;
  const auto source_text = source.GetDocument()->GetText();
  const auto target_text = target.GetDocument()->GetText();
  const auto pending = ce::ComputeDiff(left.GetDocument()->GetText(), right.GetDocument()->GetText());
  REQUIRE(before != pending);
  REQUIRE(live.diff.GetDiffResult() == before);

  const auto apply = [&] {
    return reverse ? live.diff.ApplyAllHunks(ce::DiffActionDirection::ModifiedToOriginal)
                   : live.diff.RevertAllHunks();
  };
  if (!apply()) {
    REQUIRE(target.GetDocument()->GetText() == target_text);
    live.ui.PumpUntil([&] { return live.diff.GetDiffResult() == pending; }, {.timeout = 5s, .step = 1ms});
    REQUIRE(apply());
  }
  live.ui.Pump(200ms);
  REQUIRE(live.diff.GetDiffResult());
  REQUIRE(live.diff.GetDiffResult()->IsEmpty());
  CHECK(target.GetDocument()->GetText() == source_text);
  REQUIRE(target.Undo());
  CHECK(target.GetDocument()->GetText() == target_text);
  CHECK(source.GetDocument()->GetText() == source_text);
  live.ui.PumpUntil([&] { return live.diff.GetDiffResult() == pending; }, {.timeout = 5s, .step = 1ms});
}

TEST_CASE("Side-by-side hunk navigation moves both cursors and respects wrap", "[ui][diff][navigation]") {
  LiveDiff live;
  REQUIRE(live.diff.LoadDocuments(ce::Document("head\nmiddle\nstable\nold\ntail"),
                                  ce::Document("head\ninserted\nmiddle\nstable\nnew\ntail")));
  live.ui.Pump();
  REQUIRE(live.diff.GetDiffResult()->hunks.size() == 2);
  const auto check = [&](std::size_t index, std::size_t left, std::size_t right) {
    CHECK(live.diff.GetActiveHunkIndex() == index);
    CHECK(live.diff.GetOriginalEditor().GetCursorPosition() == ce::TextPosition{left, 0});
    CHECK(live.diff.GetModifiedEditor().GetCursorPosition() == ce::TextPosition{right, 0});
  };
  REQUIRE(live.diff.GoToHunk(0));
  check(0, 1, 1);
  CHECK_FALSE(live.diff.GoToPreviousHunk(false));
  check(0, 1, 1);
  REQUIRE(live.diff.GoToPreviousHunk(true));
  check(1, 3, 4);
  CHECK_FALSE(live.diff.GoToNextHunk(false));
  check(1, 3, 4);
  REQUIRE(live.diff.GoToNextHunk(true));
  check(0, 1, 1);
  REQUIRE(live.diff.GoToNextHunk(false));
  check(1, 3, 4);
  REQUIRE(live.diff.GoToPreviousHunk(false));
  check(0, 1, 1);
}

TEST_CASE("Only currently collapsed unchanged regions can be expanded", "[ui][diff][collapse]") {
  const bool collapse = GENERATE(true, false);
  CAPTURE(collapse);
  const auto original = MakeNumberedDoc(100);
  auto modified = original;
  modified.replace(modified.find("item_25"), 7, "first");
  modified.replace(modified.find("item_75"), 7, "second");
  const auto check = [&](UiTest& ui, const ce::EditorController& pane, const ce::DiffResult& result, auto expand) {
    const auto regions = result.ComputeUnchangedRegions(2, 4);
    REQUIRE(regions.size() == 3);
    REQUIRE(pane.GetScrollMetrics());
    const auto height = [&] { return pane.GetScrollMetrics()->content_height; };
    const double initial = height();
    if (!collapse) {
      CHECK_FALSE(expand(regions.front().id));
      ui.Pump();
      CHECK(height() == Catch::Approx(initial));
      return;
    }
    CHECK_FALSE(expand(regions.back().id + 1));
    ui.Pump();
    CHECK(height() == Catch::Approx(initial));

    // Expanding the middle region leaves a gap in the remaining IDs.
    REQUIRE(expand(regions[1].id));
    ui.Pump();
    const double expanded = height();
    REQUIRE(expanded > initial);
    CHECK_FALSE(expand(regions[1].id));
    ui.Pump();
    CHECK(height() == Catch::Approx(expanded));
    REQUIRE(expand(regions.back().id));
    ui.Pump();
    const double last_expanded = height();
    REQUIRE(last_expanded > expanded);
    REQUIRE(expand(regions.front().id));
    ui.Pump();
    CHECK(height() > last_expanded);
  };

  SECTION("Inline editor") {
    const ce::EditorController editor;
    const DiffUiTestApp app([&] { return ce::CodeEditor(editor, {.document = modified}); });
    UiTest ui(app.app);
    ui.Pump();
    ce::InlineDiffOptions options;
    options.collapse_unchanged_regions = collapse;
    options.unchanged_context_lines = 2;
    options.min_collapse_lines = 4;
    REQUIRE(editor.SetDiffOriginal(original, options));
    ui.Pump();
    const auto result = editor.GetDiffResult();
    REQUIRE(result);
    check(ui, editor, *result, [&](auto id) { return editor.ExpandDiffUnchangedRegion(id); });
  }
  SECTION("Diff editor") {
    const auto mode = GENERATE(ce::DiffViewMode::SideBySide, ce::DiffViewMode::Unified);
    CAPTURE(mode);
    LiveDiff live;
    REQUIRE(live.diff.LoadDocuments(ce::Document(original), ce::Document(modified)));
    auto settings = *live.diff.GetDiffSettings();
    settings.view_mode = mode;
    settings.collapse_unchanged_regions = collapse;
    settings.unchanged_context_lines = 2;
    settings.min_collapse_lines = 4;
    REQUIRE(live.diff.ApplyDiffSettings(settings));
    live.ui.Pump();
    REQUIRE(live.diff.GetViewMode() == mode);
    const auto result = live.diff.GetDiffResult();
    REQUIRE(result);
    check(live.ui, live.diff.GetModifiedEditor(), *result,
          [&](auto id) { return live.diff.ExpandUnchangedRegion(id); });
  }
}

TEST_CASE("Expanding and collapsing all regions resets individual expansion on both panes", "[ui][diff][collapse]") {
  LiveDiff live;
  const auto original = MakeNumberedDoc(100);
  auto modified = original;
  modified.replace(modified.find("item_50"), 7, "changed");
  REQUIRE(live.diff.LoadDocuments(ce::Document(original), ce::Document(modified)));
  live.ui.Pump();
  const auto left = live.diff.GetOriginalEditor();
  const auto right = live.diff.GetModifiedEditor();
  const auto settings = *live.diff.GetDiffSettings();
  const auto result = live.diff.GetDiffResult();
  REQUIRE(result);
  const auto regions = result->ComputeUnchangedRegions(settings.unchanged_context_lines, settings.min_collapse_lines);
  REQUIRE(regions.size() == 2);
  REQUIRE(live.diff.CollapseAllUnchangedRegions());
  live.ui.Pump();
  const auto collapsed = right.GetScrollMetrics()->content_height;
  REQUIRE(live.diff.ExpandUnchangedRegion(regions.front().id));
  live.ui.Pump();
  const auto partial = right.GetScrollMetrics()->content_height;
  REQUIRE(partial > collapsed);
  CHECK(left.GetScrollMetrics()->content_height == Catch::Approx(partial));
  REQUIRE(live.diff.ExpandAllUnchangedRegions());
  live.ui.Pump();
  CHECK_FALSE(live.diff.ExpandUnchangedRegion(regions.back().id));
  CHECK(right.GetScrollMetrics()->content_height > partial);
  REQUIRE(live.diff.CollapseAllUnchangedRegions());
  live.ui.Pump();
  CHECK(left.GetScrollMetrics()->content_height == Catch::Approx(collapsed));
  CHECK(right.GetScrollMetrics()->content_height == Catch::Approx(collapsed));
  REQUIRE(live.diff.ExpandUnchangedRegion(regions.front().id));
  live.ui.Pump();
  CHECK(right.GetScrollMetrics()->content_height == Catch::Approx(partial));
}

TEST_CASE("New diff documents do not inherit expanded regions with reused IDs", "[ui][diff][collapse][document]") {
  const bool declarative = GENERATE(false, true);
  const auto mode = GENERATE(ce::DiffViewMode::SideBySide, ce::DiffViewMode::Unified);
  CAPTURE(declarative, mode);
  const auto original = MakeNumberedDoc(100);
  auto modified = original;
  modified.replace(modified.find("item_25"), 7, "changed");
  auto next_original = original;
  auto next_modified = modified;
  SECTION("Original only") {
    next_original = modified;
    next_original.replace(next_original.find("item_75"), 7, "updated");
  }
  SECTION("Modified only") {
    next_modified = original;
    next_modified.replace(next_modified.find("item_75"), 7, "updated");
  }
  SECTION("Both documents") {
    next_original = MakeNumberedDoc(100, "next_");
    next_modified = next_original;
    next_modified.replace(next_modified.find("next_75"), 7, "updated");
  }
  const ce::DiffController diff;
  std::function<void()> switch_files;
  const DiffUiTestApp app([&] {
    const auto next = UseState(false);
    switch_files = [next] { next = true; };
    ce::DiffOptions options;
    options.original.document = next.Get() ? next_original : original;
    options.modified.document = next.Get() ? next_modified : modified;
    options.diff_settings.view_mode = mode;
    options.diff_settings.collapse_unchanged_regions = true;
    options.diff_settings.unchanged_context_lines = 2;
    options.diff_settings.min_collapse_lines = 4;
    return ce::DiffEditor(diff, std::move(options));
  });
  UiTest ui(app.app, {.viewport = {800, 320}});
  ui.Pump();
  const auto initial = diff.GetDiffResult();
  REQUIRE(initial);
  const auto first = initial->ComputeUnchangedRegions(2, 4);
  REQUIRE(first.size() == 2);
  const auto initial_height = diff.GetModifiedEditor().GetScrollMetrics()->content_height;
  REQUIRE(diff.ExpandUnchangedRegion(first.front().id));
  ui.Pump();
  REQUIRE(diff.GetModifiedEditor().GetScrollMetrics()->content_height > initial_height);
  if (declarative) {
    switch_files();
  } else if (next_modified == modified) {
    REQUIRE(diff.LoadOriginal(ce::Document(next_original)));
  } else if (next_original == original) {
    REQUIRE(diff.LoadModified(ce::Document(next_modified)));
  } else {
    REQUIRE(diff.LoadDocuments(ce::Document(next_original), ce::Document(next_modified)));
  }
  ui.Pump();
  REQUIRE(diff.GetDiffResult() == ce::ComputeDiff(next_original, next_modified));
  const auto second = diff.GetDiffResult()->ComputeUnchangedRegions(2, 4);
  REQUIRE(second.size() == 2);
  REQUIRE(second.front().id == first.front().id);
  REQUIRE(second.front().modified_range != first.front().modified_range);
  const auto pane = diff.GetModifiedEditor();
  const auto collapsed = pane.GetScrollMetrics()->content_height;
  CHECK(collapsed == Catch::Approx(initial_height));
  REQUIRE(diff.ExpandUnchangedRegion(second.front().id));
  ui.Pump();
  CHECK(pane.GetScrollMetrics()->content_height > collapsed);
}

TEST_CASE("Changing diff collapse settings resets expanded regions through either API", "[ui][diff][collapse][settings]") {
  const bool declarative = GENERATE(false, true);
  CAPTURE(declarative);
  const auto original = MakeNumberedDoc(100);
  auto modified = original;
  modified.replace(modified.find("item_10"), 7, "changed");
  const ce::DiffSettings initial{.collapse_unchanged_regions = true, .unchanged_context_lines = 2,
                                 .min_collapse_lines = 4};
  const ce::DiffController diff;
  std::function<void(ce::DiffSettings)> update;
  const DiffUiTestApp app([&] {
    const auto settings = UseState(initial);
    update = [settings](ce::DiffSettings next) { settings = next; };
    ce::DiffOptions options;
    options.original.document = original;
    options.modified.document = modified;
    options.diff_settings = settings.Get();
    return ce::DiffEditor(diff, std::move(options));
  });
  UiTest ui(app.app, {.viewport = {800, 320}});
  ui.Pump();
  const auto result = diff.GetDiffResult();
  REQUIRE(result);
  const auto regions = result->ComputeUnchangedRegions(initial.unchanged_context_lines, initial.min_collapse_lines);
  REQUIRE(regions.size() == 2);
  const auto id = regions.front().id;
  REQUIRE(diff.ExpandUnchangedRegion(id));
  ui.Pump();

  auto next = initial;
  const auto apply = [&] {
    if (declarative) {
      update(next);
    } else {
      REQUIRE(diff.ApplyDiffSettings(next));
    }
    ui.Pump();
    REQUIRE(diff.GetDiffSettings() == next);
  };
  SECTION("Disable and re-enable collapsing") {
    next.collapse_unchanged_regions = false;
    apply();
    CHECK_FALSE(diff.ExpandUnchangedRegion(id));
    next.collapse_unchanged_regions = true;
  }
  SECTION("More context makes the first region too short to collapse") {
    next.unchanged_context_lines = 7;
  }
  SECTION("A higher minimum removes the first region") {
    next.min_collapse_lines = 9;
  }
  apply();
  if (next != initial) {
    const auto remaining = result->ComputeUnchangedRegions(next.unchanged_context_lines, next.min_collapse_lines);
    REQUIRE(remaining.size() == 1);
    REQUIRE(remaining.front().id == id);
    REQUIRE(remaining.front().modified_range != regions.front().modified_range);
  }
  const auto pane = diff.GetModifiedEditor();
  const auto collapsed = pane.GetScrollMetrics()->content_height;
  REQUIRE(diff.ExpandUnchangedRegion(id));
  ui.Pump();
  CHECK(pane.GetScrollMetrics()->content_height > collapsed);
  CHECK_FALSE(diff.ExpandUnchangedRegion(id));
}

TEST_CASE("Diff expansion survives recomposition, display changes and live edits", "[ui][diff][collapse][settings]") {
  const auto original = MakeNumberedDoc(100);
  auto modified = original;
  modified.replace(modified.find("item_50"), 7, "changed");
  const ce::DiffController diff;
  unsigned updates = 0;
  std::function<void()> recompose;
  const DiffUiTestApp app([&] {
    const auto show_markers = UseState(true);
    recompose = [show_markers] { show_markers = false; };
    ce::DiffOptions options;
    options.original.document = original;
    options.modified.document = modified;
    options.diff_settings.collapse_unchanged_regions = true;
    options.diff_settings.show_gutter_markers = show_markers.Get();
    return ce::DiffEditor(diff, std::move(options))
        .On<ce::DiffEvents::DiffUpdated>([&](const auto&) { ++updates; });
  });
  UiTest ui(app.app, {.viewport = {800, 320}});
  ui.Pump();
  const auto settings = *diff.GetDiffSettings();
  const auto result = diff.GetDiffResult();
  REQUIRE(result);
  const auto regions = result->ComputeUnchangedRegions(settings.unchanged_context_lines, settings.min_collapse_lines);
  REQUIRE(regions.size() == 2);
  const auto id = regions.front().id;
  REQUIRE(diff.ExpandUnchangedRegion(id));
  ui.Pump();
  const auto expanded = diff.GetModifiedEditor().GetScrollMetrics()->content_height;
  recompose();
  ui.Pump();
  REQUIRE_FALSE(diff.GetDiffSettings()->show_gutter_markers);
  CHECK_FALSE(diff.ExpandUnchangedRegion(id));
  auto unified = *diff.GetDiffSettings();
  unified.view_mode = ce::DiffViewMode::Unified;
  REQUIRE(diff.ApplyDiffSettings(unified));
  ui.Pump();
  REQUIRE(diff.GetViewMode() == ce::DiffViewMode::Unified);
  CHECK_FALSE(diff.ExpandUnchangedRegion(id));
  REQUIRE(diff.SetViewMode(ce::DiffViewMode::SideBySide));
  ui.Pump();
  const auto pane = diff.GetModifiedEditor();
  CHECK(pane.GetScrollMetrics()->content_height == Catch::Approx(expanded));
  const auto before_edit = updates;
  REQUIRE(pane.InsertTextAt({50, 0}, "edited "));
  ui.PumpUntil([&] { return updates > before_edit; }, {.timeout = 5s, .step = 1ms});
  CHECK(pane.GetDocument()->GetLineText(50) == "edited changed");
  CHECK_FALSE(diff.ExpandUnchangedRegion(id));
  CHECK(pane.GetScrollMetrics()->content_height == Catch::Approx(expanded));
  CHECK(diff.ExpandUnchangedRegion(regions.back().id));
}

TEST_CASE("Reloading one diff pane preserves the other document and its undo history", "[ui][diff][document]") {
  const bool load_original = GENERATE(false, true);
  CAPTURE(load_original);
  LiveDiff live;
  REQUIRE(live.diff.SetReadOnly(ce::DiffSide::Original, false));
  const auto other = load_original ? live.diff.GetModifiedEditor() : live.diff.GetOriginalEditor();
  const auto retained = other.GetDocument();
  REQUIRE(retained);
  const std::string before = retained->GetText();
  REQUIRE(other.InsertTextAt({0, 0}, "kept\n"));
  REQUIRE(other.CanUndo());
  const ce::Document replacement("fresh\nhead\nreplacement\ntail");
  REQUIRE((load_original ? live.diff.LoadOriginal(replacement) : live.diff.LoadModified(replacement)));
  live.ui.Pump(200ms);
  const auto left = load_original ? replacement : *retained;
  const auto right = load_original ? *retained : replacement;
  CHECK(live.diff.GetOriginalDocument() == left);
  CHECK(live.diff.GetModifiedDocument() == right);
  CHECK(live.diff.GetOriginalEditor().GetDocument() == left);
  CHECK(live.diff.GetModifiedEditor().GetDocument() == right);
  CHECK(retained->GetText() == "kept\n" + before);
  CHECK(live.diff.GetDiffResult() == ce::ComputeDiff(left, right));
  REQUIRE(other.CanUndo());
  REQUIRE(other.Undo());
  REQUIRE(retained->GetText() == before);
  CHECK(replacement.GetText() == "fresh\nhead\nreplacement\ntail");
  const auto expected = ce::ComputeDiff(left, right);
  live.ui.PumpUntil([&] { return live.diff.GetDiffResult() == expected; }, {.timeout = 5s, .step = 1ms});
  CHECK(other.CanRedo());
}

TEST_CASE("Shared settings and view switches respect each diff pane's read-only state", "[ui][diff][settings]") {
  const bool original_locked = GENERATE(false, true);
  CAPTURE(original_locked);
  LiveDiff live;
  REQUIRE(live.diff.SetReadOnly(ce::DiffSide::Original, original_locked));
  REQUIRE(live.diff.SetReadOnly(ce::DiffSide::Modified, !original_locked));
  const auto direction = original_locked ? ce::DiffActionDirection::ModifiedToOriginal
                                         : ce::DiffActionDirection::OriginalToModified;
  const auto check = [&](const ce::EditorController& pane, bool locked) {
    const auto settings = pane.GetSettings();
    REQUIRE(settings);
    const auto current = settings->Get();
    REQUIRE(current);
    CHECK(current->tab_size == 7);
    CHECK(current->read_only == locked);
  };
  const auto reject = [&] {
    CHECK_FALSE(live.diff.ApplyHunk(0, direction));
    CHECK_FALSE(live.diff.ApplyAllHunks(direction));
    CHECK(live.diff.GetOriginalDocument()->GetText() == "head\nold\ntail");
    CHECK(live.diff.GetModifiedDocument()->GetText() == "head\nnew\ntail");
  };
  ce::EditorSettings shared;
  shared.tab_size = 7;
  shared.read_only = false;
  REQUIRE(live.diff.ApplyEditorSettings(shared));
  check(live.diff.GetOriginalEditor(), original_locked);
  check(live.diff.GetModifiedEditor(), !original_locked);
  reject();

  REQUIRE(live.diff.SetViewMode(ce::DiffViewMode::Unified));
  live.ui.PumpUntil([&] { return !live.diff.GetOriginalEditor().GetDocument(); });
  shared.read_only = true;
  REQUIRE(live.diff.ApplyEditorSettings(shared));
  check(live.diff.GetModifiedEditor(), !original_locked);
  reject();
  REQUIRE(live.diff.SetViewMode(ce::DiffViewMode::SideBySide));
  live.ui.PumpUntil([&] { return live.diff.GetOriginalEditor().GetDocument().has_value(); });
  check(live.diff.GetOriginalEditor(), original_locked);
  check(live.diff.GetModifiedEditor(), !original_locked);
  reject();
  CHECK_FALSE(live.diff.GetOriginalEditor().CanUndo());
  CHECK_FALSE(live.diff.GetModifiedEditor().CanUndo());
  const auto allowed = original_locked ? ce::DiffActionDirection::OriginalToModified
                                       : ce::DiffActionDirection::ModifiedToOriginal;
  REQUIRE(live.diff.ApplyHunk(0, allowed));
  CHECK(live.diff.GetDiffResult()->IsEmpty());
}

TEST_CASE("Changing whitespace policy retires pending diff results", "[ui][diff][async]") {
  const auto elapsed = GENERATE(40ms, 80ms);
  CAPTURE(elapsed);
  LiveDiff live;
  const auto right = live.diff.GetModifiedEditor();
  REQUIRE(right.ReplaceText({{1, 0}, {1, 3}}, "  old  "));
  live.ui.Pump();
  // Switch either during debounce or as the timer expires, before the next UI callback batch.
  live.ui.Pump(elapsed);
  REQUIRE(live.updates.empty());
  auto settings = *live.diff.GetDiffSettings();
  REQUIRE(settings.compare.whitespace == ce::DiffWhitespaceMode::Exact);
  const auto left_doc = *live.diff.GetOriginalDocument();
  const auto right_doc = *live.diff.GetModifiedDocument();
  REQUIRE_FALSE(ce::ComputeDiff(left_doc, right_doc, settings.compare).IsEmpty());
  settings.compare.whitespace = ce::DiffWhitespaceMode::IgnoreLeadingTrailing;
  REQUIRE(live.diff.ApplyDiffSettings(settings));
  live.ui.Pump(200ms);
  live.ui.Pump();
  const auto expected = ce::ComputeDiff(left_doc, right_doc, settings.compare);
  REQUIRE(expected.IsEmpty());
  REQUIRE(live.updates.size() == 1);
  CHECK(live.updates.front() == expected);
  CHECK(live.diff.GetDiffResult() == expected);
  CHECK_FALSE(live.diff.GetActiveHunkIndex());

  REQUIRE(right.InsertTextAt({2, 4}, "!"));
  live.ui.PumpUntil([&] { return live.updates.size() >= 2; }, {.timeout = 5s, .step = 1ms});
  live.ui.Pump(200ms);
  const auto latest = ce::ComputeDiff(left_doc, right_doc, settings.compare);
  REQUIRE(latest.hunks.size() == 1);
  CHECK(live.updates.size() == 2);
  CHECK(live.updates.back() == latest);
  CHECK(live.diff.GetDiffResult() == latest);
}

TEST_CASE("Loading another document pair retires queued diff results", "[ui][diff][async]") {
  LiveDiff live;
  REQUIRE(live.diff.GetModifiedEditor().InsertTextAt({0, 0}, "stale\n"));
  live.ui.Pump(40ms);
  const ce::Document left("fresh\nleft");
  const ce::Document right("fresh\nleft\nextra");
  REQUIRE(live.diff.LoadDocuments(left, right));
  live.ui.Pump(200ms);
  live.ui.Pump();
  REQUIRE(live.diff.GetOriginalEditor().GetDocument() == left);
  REQUIRE(live.diff.GetModifiedEditor().GetDocument() == right);
  REQUIRE(live.updates.size() == 1);
  REQUIRE(live.updates.front() == ce::ComputeDiff(left, right));
  REQUIRE(live.diff.GetDiffResult() == live.updates.front());
}

TEST_CASE("Disabling inline diff cancels a pending update", "[ui][diff][async]") {
  const ce::EditorController editor;
  std::vector<ce::DiffResult> updates;
  const DiffUiTestApp app([&] {
    return ce::CodeEditor(editor, {.document = "new"})
        .On<ce::EditorEvents::DiffUpdated>([&](const auto& event) { updates.push_back(event.result); });
  });
  UiTest ui(app.app);
  ui.Pump();
  REQUIRE(editor.SetDiffOriginal("old", {.recompute_debounce_ms = 80}));
  REQUIRE(editor.InsertTextAt({0, 0}, "prefix\n"));
  ui.Pump(40ms);
  REQUIRE(editor.SetDiffOriginal(std::nullopt));
  REQUIRE_FALSE(editor.GetDiffResult());
  const auto count = updates.size();
  ui.Pump(200ms);
  ui.Pump();
  REQUIRE(updates.size() == count);
  REQUIRE_FALSE(editor.GetDiffResult());
  REQUIRE_FALSE(editor.RevertDiffHunk(0));
  REQUIRE(editor.GetDocument()->GetText() == "prefix\nnew");
}

TEST_CASE("Unmounting a live diff retires both panes and pending updates", "[ui][diff][async]") {
  LiveDiff live;
  const auto right = live.diff.GetModifiedEditor();
  const auto left = live.diff.GetOriginalEditor();
  REQUIRE(right.InsertTextAt({0, 0}, "pending\n"));
  live.ui.Pump(40ms);
  live.unmount();
  live.ui.Pump();
  REQUIRE_FALSE(right.GetDocument());
  REQUIRE_FALSE(left.GetDocument());
  live.ui.Pump(200ms);
  live.ui.Pump();
  REQUIRE(live.updates.empty());
  REQUIRE_FALSE(live.diff.GetDiffResult());
  REQUIRE_FALSE(live.diff.RevertHunk(0));
}

TEST_CASE("A pending diff follows the modified document across view mode changes", "[ui][diff][async]") {
  LiveDiff live;
  const auto right = live.diff.GetModifiedEditor();
  const auto document = right.GetDocument();
  REQUIRE(document);
  REQUIRE(right.ReplaceText({{1, 0}, {1, 3}}, "old"));
  live.ui.Pump(40ms);
  REQUIRE(live.diff.SetViewMode(ce::DiffViewMode::Unified));
  live.ui.PumpUntil([&] { return !live.updates.empty(); }, {.timeout = 5s, .step = 1ms});
  REQUIRE(live.updates.back().IsEmpty());
  REQUIRE(right.GetDocument() == document);
  REQUIRE(right.Undo());
  live.ui.Pump(40ms);
  REQUIRE(live.diff.SetViewMode(ce::DiffViewMode::SideBySide));
  live.ui.PumpUntil([&] { return live.updates.size() >= 2; }, {.timeout = 5s, .step = 1ms});
  REQUIRE(live.updates.size() == 2);
  REQUIRE(live.updates.back() == ce::ComputeDiff("head\nold\ntail", "head\nnew\ntail"));
  REQUIRE(live.diff.GetModifiedEditor() == right);
  REQUIRE(right.GetDocument() == document);
  REQUIRE(right.GetDocument()->GetText() == "head\nnew\ntail");
}

static void CheckStrictEolRoundTrip(auto restore) {
  const ce::EditorController editor;
  const DiffUiTestApp app([&] { return ce::CodeEditor(editor); });
  UiTest ui(app.app);
  ui.Pump();
  ce::InlineDiffOptions options;
  options.compare.ignore_eol = false;
  options.recompute_debounce_ms = 0;
  const auto check_change = [&](const std::string& original_eol, const std::string& modified_eol) {
    const std::string original = "first" + original_eol + "last";
    const std::string modified = "first" + modified_eol + "last";
    const ce::Document document(modified);
    REQUIRE(editor.LoadDocument(document));
    REQUIRE(editor.SetDiffOriginal(original, options));
    const auto before = editor.GetDiffResult();
    REQUIRE(before);
    REQUIRE(before->hunks.size() == 1);
    CHECK(before->hunks.front().original_range == ce::DiffLineRange{0, 1});
    CHECK(before->hunks.front().modified_range == ce::DiffLineRange{0, 1});
    const bool applied = restore(editor, original_eol);
    CHECK(document.GetText() == original);
    REQUIRE(applied);
    REQUIRE(editor.GetDiffResult());
    REQUIRE(editor.GetDiffResult()->IsEmpty());
    REQUIRE(editor.Undo());
    REQUIRE(document.GetText() == modified);
    REQUIRE(editor.GetDiffResult() == before);
  };
  SECTION("restore CRLF") { check_change("\r\n", "\n"); }
  SECTION("restore CR") { check_change("\r", "\n"); }
  SECTION("restore LF") { check_change("\n", "\r"); }
}

TEST_CASE("Strict inline diff tracks line terminator edits and undo", "[ui][diff][roundtrip]") {
  CheckStrictEolRoundTrip([](const ce::EditorController& editor, const std::string& eol) {
    return editor.ReplaceText({{0, 5}, {1, 0}}, eol);
  });
}

// Hunk replacement currently keeps the target line terminator even in strict mode.
TEST_CASE("Reverting a strict EOL diff restores the original line terminators", "[ui][diff][roundtrip][!shouldfail]") {
  CheckStrictEolRoundTrip([](const ce::EditorController& editor, const std::string&) {
    return editor.RevertDiffHunk(0);
  });
}

TEST_CASE("Hunk transfers require a mounted destination and preserve shared documents", "[ui][diff][roundtrip]") {
  const ce::DiffController diff;
  const std::string original_text = "head\r\nold\r\nmiddle\r\nbefore";
  const std::string modified_text = "head\r\nnew\r\nmiddle\r\nafter";
  const ce::Document original(original_text);
  const ce::Document modified(modified_text);
  const auto reverse = ce::DiffActionDirection::ModifiedToOriginal;
  const DiffUiTestApp app([&] {
    ce::DiffOptions options;
    options.original.document = original;
    options.original.read_only = false;
    options.modified.document = modified;
    options.diff_settings.view_mode = ce::DiffViewMode::Unified;
    return ce::DiffEditor(diff, std::move(options));
  });
  UiTest ui(app.app);
  ui.Pump();
  REQUIRE_FALSE(diff.GetOriginalEditor().GetDocument());
  const auto initial = diff.GetDiffResult();
  REQUIRE(initial);
  REQUIRE(initial->hunks.size() == 2);
  SECTION("Unified rejects transfers to the unmounted original") {
    SECTION("one hunk") { CHECK_FALSE(diff.ApplyHunk(0, reverse)); }
    SECTION("all hunks") { CHECK_FALSE(diff.ApplyAllHunks(reverse)); }
    CHECK(diff.GetDiffResult() == initial);
  }
  SECTION("Unified still allows reverting changes in the modified pane") {
    SECTION("one hunk") {
      REQUIRE(diff.RevertHunk(0));
      REQUIRE(modified.GetText() == "head\r\nold\r\nmiddle\r\nafter");
    }
    SECTION("all hunks") {
      REQUIRE(diff.RevertAllHunks());
      REQUIRE(modified.GetText() == original_text);
    }
    REQUIRE(diff.GetModifiedEditor().Undo());
  }
  SECTION("SideBySide accepts reverse transfers after the original remounts") {
    REQUIRE(diff.SetViewMode(ce::DiffViewMode::SideBySide));
    ui.PumpUntil([&] { return diff.GetOriginalEditor().GetDocument().has_value(); });
    SECTION("one hunk") {
      REQUIRE(diff.ApplyHunk(0, reverse));
      REQUIRE(original.GetText() == "head\r\nnew\r\nmiddle\r\nbefore");
    }
    SECTION("all hunks") {
      REQUIRE(diff.ApplyAllHunks(reverse));
      REQUIRE(original.GetText() == modified_text);
    }
    REQUIRE(diff.GetOriginalEditor().Undo());
  }
  CHECK(diff.GetOriginalDocument() == original);
  CHECK(diff.GetModifiedDocument() == modified);
  CHECK(original.GetText() == original_text);
  CHECK(modified.GetText() == modified_text);
}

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

  const auto collapsed_height = editor.GetScrollMetrics()->content_height;
  REQUIRE(editor.ExpandAllDiffUnchangedRegions());
  ui.Pump();
  REQUIRE(editor.GetScrollMetrics()->content_height > collapsed_height);
  REQUIRE(editor.CollapseAllDiffUnchangedRegions());
  ui.Pump();
  REQUIRE(editor.GetScrollMetrics()->content_height == Catch::Approx(collapsed_height));
  REQUIRE(editor.GetDocument()->GetText() == modified);
  REQUIRE(editor.GetDiffResult() == result);

  opts.recompute_debounce_ms = 80;
  REQUIRE(editor.SetDiffOriginal(original, opts));
  REQUIRE(editor.InsertTextAt({0, 0}, "intro\n"));
  REQUIRE(editor.ExpandAllDiffUnchangedRegions());
  REQUIRE_FALSE(editor.RevertDiffHunk(0));
  REQUIRE(editor.GetDocument()->GetText() == "intro\n" + modified);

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

  const auto right = diff.GetModifiedEditor();
  const auto right_document = diff.GetModifiedDocument();
  REQUIRE(right.InsertTextAt({0, 0}, "prefix "));
  // Switch to Unified mode: modified editor preserves its document and undo stack.
  REQUIRE(diff.SetViewMode(ce::DiffViewMode::Unified));
  ui.Pump();
  ui.Pump();
  REQUIRE(diff.GetViewMode() == ce::DiffViewMode::Unified);
  REQUIRE(mode_events.size() == 1);
  REQUIRE(mode_events.back() == ce::DiffViewMode::Unified);
  REQUIRE(diff.GetModifiedEditor() == right);
  REQUIRE(diff.GetModifiedDocument() == right_document);
  REQUIRE(right.GetDocument()->GetText() == "prefix " + modified);
  REQUIRE(right.Undo());
  REQUIRE(right.GetDocument()->GetText() == modified);
  REQUIRE(diff.GetDiffResult()->hunks.size() == 1);

  // Switch back to SideBySide mode and verify left pane remounts cleanly with updated original document.
  REQUIRE(diff.SetViewMode(ce::DiffViewMode::SideBySide));
  ui.Pump();
  ui.Pump();
  REQUIRE(diff.GetViewMode() == ce::DiffViewMode::SideBySide);
  REQUIRE(diff.GetModifiedEditor() == right);
  REQUIRE(right.Redo());
  REQUIRE(right.GetDocument()->GetText() == "prefix " + modified);
  REQUIRE(right.Undo());
  REQUIRE(right.GetDocument()->GetText() == modified);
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

TEST_CASE("DiffEditor declarative updates defer events, tolerate State writes, and avoid double reload",
          "[ui][diff][declarative]") {
  const bool use_string_input = GENERATE(false, true);
  const auto mode = GENERATE(ce::DiffViewMode::SideBySide, ce::DiffViewMode::Unified);
  CAPTURE(use_string_input, mode);

  const ce::DiffController diff;
  std::function<void(int)> select_pair;
  std::function<void()> bump_unrelated;
  std::size_t diff_updated_count = 0;
  std::size_t active_hunk_count = 0;
  std::size_t observed_hunks = 0;
  int composition_count = 0;

  const ce::Document orig_doc_0("a\nold_0\nz");
  const ce::Document mod_doc_0("a\nnew_0\nz");
  const ce::Document orig_doc_1("a\nold_1\nmid\nold_2\nz");
  const ce::Document mod_doc_1("a\nnew_1\nmid\nnew_2\nz");

  const DiffUiTestApp app([&] {
    ++composition_count;
    const auto pair = UseState(0);
    const auto unrelated = UseState(0);
    const auto reported_hunks = UseState<std::size_t>(0);
    const auto reported_active = UseState<std::optional<std::size_t>>(std::nullopt);
    select_pair = [pair](int next) { pair = next; };
    bump_unrelated = [unrelated] { unrelated = unrelated.Get() + 1; };
    (void)unrelated.Get();
    observed_hunks = reported_hunks.Get();

    ce::DiffOptions opts;
    if (use_string_input) {
      opts.original.document = pair.Get() == 0 ? "a\nold_0\nz" : "a\nold_1\nmid\nold_2\nz";
      opts.modified.document = pair.Get() == 0 ? "a\nnew_0\nz" : "a\nnew_1\nmid\nnew_2\nz";
    } else {
      opts.original.document = pair.Get() == 0 ? orig_doc_0 : orig_doc_1;
      opts.modified.document = pair.Get() == 0 ? mod_doc_0 : mod_doc_1;
    }
    opts.diff_settings.view_mode = mode;
    opts.diff_settings.recompute_debounce_ms = 0;

    return ce::DiffEditor(diff, std::move(opts))
        .On<ce::DiffEvents::DiffUpdated>([&, reported_hunks](const ce::DiffUpdatedEvent& event) {
          ++diff_updated_count;
          reported_hunks = event.result.hunks.size();
        })
        .On<ce::DiffEvents::ActiveHunkChanged>([&, reported_active](const ce::ActiveHunkChangedEvent& event) {
          ++active_hunk_count;
          reported_active = event.hunk_index;
        });
  });

  UiTest ui(app.app, {.viewport = {840, 360}});
  ui.UpdateWindowLifecycleState(WindowLifecycleState::Active);
  ui.Pump();
  ui.Pump();

  REQUIRE(diff_updated_count == 1);
  REQUIRE(observed_hunks == 1);
  REQUIRE(diff.GetDiffResult()->hunks.size() == 1);

  // Switch documents declaratively while DiffUpdated writes parent State<T> (triggering Pass N+1).
  select_pair(1);
  ui.Pump();
  ui.Pump();

  REQUIRE(diff_updated_count == 2);
  REQUIRE(observed_hunks == 2);
  REQUIRE(diff.GetDiffResult()->hunks.size() == 2);
  REQUIRE(diff.GetModifiedDocument()->GetLineText(1) == "new_1");
  REQUIRE(diff.GetModifiedEditor().GetDocument() == diff.GetModifiedDocument());
  if (mode == ce::DiffViewMode::SideBySide) {
    REQUIRE(diff.GetOriginalDocument()->GetLineText(1) == "old_1");
    REQUIRE(diff.GetOriginalEditor().GetDocument() == diff.GetOriginalDocument());
  }

  // Verify Pass N+1 and subsequent unrelated recompositions do NOT reload the document or reset cursor/undo.
  REQUIRE(diff.GetModifiedEditor().SetCursorPosition({2, 2}));
  REQUIRE(diff.GetModifiedEditor().InsertText("X"));
  REQUIRE(diff.GetModifiedEditor().CanUndo());
  const auto updates_before_recompose = diff_updated_count;
  bump_unrelated();
  ui.Pump();
  ui.Pump();

  CHECK(diff_updated_count == updates_before_recompose);
  CHECK(diff.GetModifiedEditor().GetDocument() == diff.GetModifiedDocument());
  CHECK(diff.GetModifiedEditor().GetCursorPosition() == ce::TextPosition{2, 3});
  CHECK(diff.GetModifiedEditor().CanUndo());
  CHECK(diff.GetModifiedDocument()->GetLineText(2) == "miXd");
}

TEST_CASE("DiffEditor declarative updates sync language, metadata, key_map, mode, and cache provider factory",
          "[ui][diff][declarative][providers]") {
  struct InspectProvider final : ce::DecorationProvider {
    explicit InspectProvider(ce::DiffSide side_arg, std::string tag_arg,
                             std::vector<std::tuple<ce::DiffSide, std::string, std::string, std::string>>& log_arg)
        : side(side_arg), tag(std::move(tag_arg)), log(log_arg) {}

    std::set<ce::DecorationType> GetCapabilities() const override {
      return {ce::DecorationType::SyntaxHighlight};
    }

    Task<void> ProvideDecorations(ce::DecorationContext context, ce::DecorationReceiver receiver) override {
      const std::string lang = context.language_configuration ? context.language_configuration->language_id : "";
      const std::string meta = context.editor_metadata.has_value() ? std::any_cast<std::string>(context.editor_metadata) : "";
      log.emplace_back(side, tag, lang + ":" + meta, context.document.GetLineText(0));
      ce::DecorationResult res;
      res.syntax_spans.mode = ce::ApplyMode::Merge;
      receiver.Accept(std::move(res));
      co_return;
    }

    ce::DiffSide side;
    std::string tag;
    std::vector<std::tuple<ce::DiffSide, std::string, std::string, std::string>>& log;
  };

  const ce::DiffController diff;
  std::vector<std::tuple<ce::DiffSide, std::string, std::string, std::string>> deco_log;
  int factory_calls = 0;
  int custom_command_calls = 0;
  std::function<void(int)> set_stage;
  std::function<void()> bump_unrelated;

  auto lang_cpp = std::make_shared<ce::LanguageConfiguration>(ce::LanguageConfiguration{.language_id = "cpp"});
  auto lang_py = std::make_shared<ce::LanguageConfiguration>(ce::LanguageConfiguration{.language_id = "python"});
  auto meta_cpp = std::make_shared<ce::EditorMetadata>(std::string("a.cpp"));
  auto meta_py = std::make_shared<ce::EditorMetadata>(std::string("b.py"));

  auto key_map_v1 = std::make_shared<ce::EditorKeyMap>(ce::EditorKeyMap::DefaultKeyMap());
  auto key_map_v2 = std::make_shared<ce::EditorKeyMap>(ce::EditorKeyMap::DefaultKeyMap());
  key_map_v2->RegisterCommand(
      {{ce::KeyModifier::CTRL, ce::KeyCode::K}},
      [&](const ce::KeyBinding&, const ce::EditorController&) { ++custom_command_calls; });

  const DiffUiTestApp app([&] {
    const auto stage = UseState(0);
    const auto unrelated = UseState(0);
    set_stage = [stage](int next) { stage = next; };
    bump_unrelated = [unrelated] { unrelated = unrelated.Get() + 1; };
    (void)unrelated.Get();

    ce::DiffOptions opts;
    opts.diff_settings.recompute_debounce_ms = 0;
    if (stage.Get() == 0) {
      opts.original.document = "int old_fn();";
      opts.modified.document = "int new_fn();";
      opts.language_configuration = lang_cpp;
      opts.metadata = meta_cpp;
      opts.key_map = key_map_v1;
      opts.diff_settings.view_mode = ce::DiffViewMode::SideBySide;
    } else if (stage.Get() == 1) {
      opts.original.document = "def old_fn(): pass";
      opts.modified.document = "def new_fn(): pass";
      opts.language_configuration = lang_py;
      opts.metadata = meta_py;
      opts.key_map = key_map_v2;
      opts.diff_settings.view_mode = ce::DiffViewMode::SideBySide;
    } else if (stage.Get() == 2) {
      opts.original.document = "def old_fn(): pass";
      opts.modified.document = "def new_fn(): pass";
      opts.language_configuration = lang_py;
      opts.metadata = meta_py;
      opts.key_map = key_map_v2;
      opts.diff_settings.view_mode = ce::DiffViewMode::Unified;
    } else {
      opts.original.document = "def old_fn(): pass";
      opts.modified.document = "def new_fn(): pass";
      opts.language_configuration = lang_py;
      opts.metadata = meta_py;
      opts.key_map = key_map_v2;
      opts.diff_settings.view_mode = ce::DiffViewMode::Unified;
      opts.diff_settings.show_gutter_markers = false;
    }
    const std::string tag = stage.Get() == 0 ? "cpp" : "py";
    opts.decoration_provider_factory = [&, tag](ce::DiffSide side) {
      ++factory_calls;
      return std::vector<std::shared_ptr<ce::DecorationProvider>>{
          std::make_shared<InspectProvider>(side, tag, deco_log)};
    };
    return ce::DiffEditor(diff, std::move(opts));
  });

  UiTest ui(app.app, {.viewport = {840, 360}});
  ui.UpdateWindowLifecycleState(WindowLifecycleState::Active);
  ui.PumpUntil([&] { return deco_log.size() >= 2; });
  REQUIRE(factory_calls == 2);

  // Unrelated parent recompositions must not re-invoke decoration_provider_factory.
  bump_unrelated();
  ui.Pump();
  bump_unrelated();
  ui.Pump();
  REQUIRE(factory_calls == 2);

  // Declaratively switch documents + language + metadata + key_map on the mounted DiffEditor.
  deco_log.clear();
  set_stage(1);
  ui.PumpUntil([&] { return deco_log.size() >= 2; });
  REQUIRE(factory_calls == 4);

  // Every post-switch decoration request must pair the new language/metadata with the NEW document, never the old one.
  for (const auto& [side, tag, lang_meta, first_line] : deco_log) {
    CHECK(tag == "py");
    CHECK(lang_meta == "python:b.py");
    CHECK(first_line == (side == ce::DiffSide::Original ? "def old_fn(): pass" : "def new_fn(): pass"));
  }

  // Declaratively updated key_map must be active on the right pane.
  ui.TapAt({650.0F, 40.0F}, {.device_kind = PointerDeviceKind::Mouse});
  ui.Pump();
  ui.SendKey({.type = KeyEventType::Down, .key = Key::K, .modifiers = {.control = true}});
  ui.Pump();
  REQUIRE(custom_command_calls == 1);

  // Declarative SideBySide -> Unified must take effect in Pass N and stay Unified across unrelated recompositions.
  set_stage(2);
  ui.Pump();
  REQUIRE(diff.GetViewMode() == ce::DiffViewMode::Unified);
  REQUIRE_FALSE(diff.GetOriginalEditor().GetDocument());
  bump_unrelated();
  ui.Pump();
  REQUIRE(diff.GetViewMode() == ce::DiffViewMode::Unified);
  REQUIRE_FALSE(diff.GetOriginalEditor().GetDocument());

  // Imperative SetViewMode(SideBySide) must survive a subsequent declarative change to an unrelated diff setting.
  REQUIRE(diff.SetViewMode(ce::DiffViewMode::SideBySide));
  ui.PumpUntil([&] { return diff.GetOriginalEditor().GetDocument().has_value(); });
  set_stage(3);
  ui.Pump();
  REQUIRE(diff.GetViewMode() == ce::DiffViewMode::SideBySide);
  REQUIRE_FALSE(diff.GetDiffSettings()->show_gutter_markers);
  REQUIRE(diff.GetOriginalEditor().GetDocument().has_value());
}
