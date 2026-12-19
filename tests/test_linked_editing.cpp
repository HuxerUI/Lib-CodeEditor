#include <catch2/catch_amalgamated.hpp>

#include "core/document.h"
#include "core/editor_core.h"
#include "core/linked_editing.h"
#include "core/utility.h"

#include <algorithm>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace {

namespace ce = huxerui::codeeditor;

class LinkedTestMeasurer final : public ce::CoreTextMeasurer {
 public:
  float measureWidth(std::string_view utf8_text, int32_t) override {
    return static_cast<float>(ce::StrUtil::utf16Length(utf8_text.data(), utf8_text.size())) * 8.0F;
  }

  float measureInlayHintWidth(std::string_view utf8_text) override {
    return static_cast<float>(ce::StrUtil::utf16Length(utf8_text.data(), utf8_text.size())) * 7.0F;
  }

  float measureIconWidth(std::string_view) override { return 16.0F; }

  ce::CoreFontMetrics getFontMetrics() override { return {-12.0F, 4.0F}; }
};

struct CoreHarness {
  std::shared_ptr<LinkedTestMeasurer> measurer = std::make_shared<LinkedTestMeasurer>();
  ce::EditorCore editor{measurer, ce::CoreOptions{}};
  std::shared_ptr<ce::CoreDocument> doc;
  ce::EditorRenderModel model;

  explicit CoreHarness(std::string initial_text = "") {
    editor.setViewport({640.0F, 360.0F});
    ce::CoreRenderStyles styles;
    styles.linked_editing_active.border_color = static_cast<int32_t>(0xFF2563EBU);
    styles.linked_editing_inactive.border_color = static_cast<int32_t>(0xFF64748BU);
    editor.setRenderStyles(styles);
    doc = std::make_shared<ce::CoreDocument>(std::move(initial_text));
    editor.loadDocument(doc);
    editor.buildRenderModel(model);
  }

  ce::EditorActionResult pressKey(ce::KeyCode code, ce::KeyModifier mods = ce::KeyModifier::NONE) {
    ce::CoreKeyEvent event;
    event.key_code = code;
    event.modifiers = mods;
    return editor.handleKeyEvent(event);
  }

  ce::EditorActionResult tapPosition(ce::TextPosition pos, float x_bias = 1.0F) {
    editor.buildRenderModel(model);
    const ce::CursorRect rect = editor.getPositionScreenRect(pos);
    ce::GestureEvent ev;
    ev.type = ce::EventType::MOUSE_DOWN;
    ev.points.push_back({rect.x + x_bias, rect.y + rect.height * 0.5F});
    const auto down = editor.handleGestureEvent(ev);
    ev.type = ce::EventType::MOUSE_UP;
    const auto up = editor.handleGestureEvent(ev);
    return up.handled ? up : down;
  }

  std::pair<std::size_t, std::size_t> countLinkedEffects() {
    editor.buildRenderModel(model);
    std::size_t active = 0;
    std::size_t inactive = 0;
    for (const auto& effect : model.range_effects) {
      if (effect.kind == ce::RangeEffectKind::LINKED_EDITING_ACTIVE) ++active;
      if (effect.kind == ce::RangeEffectKind::LINKED_EDITING_INACTIVE) ++inactive;
    }
    return {active, inactive};
  }
};

ce::ImeCommand makeSetSelection(int64_t anchor, int64_t active) {
  ce::ImeCommand cmd;
  cmd.kind = ce::ImeCommandKind::SET_SELECTION;
  cmd.selection_after = {ce::ImeCoordinateSpace::DOCUMENT, anchor, active, ce::CaretAffinity::DOWNSTREAM};
  return cmd;
}

ce::ImeCommand makeBeginComposition(int64_t start, int64_t end) {
  ce::ImeCommand cmd;
  cmd.kind = ce::ImeCommandKind::BEGIN_COMPOSITION;
  cmd.target_range = {ce::ImeCoordinateSpace::DOCUMENT, start, end};
  return cmd;
}

ce::ImeCommand makeUpdateComposition(std::string text,
                                     std::optional<ce::ImeOffsetRange> target = std::nullopt) {
  ce::ImeCommand cmd;
  cmd.kind = ce::ImeCommandKind::UPDATE_COMPOSITION;
  cmd.text = std::move(text);
  if (target.has_value()) {
    cmd.target_range = *target;
  }
  return cmd;
}

ce::ImeCommand makeCommitText(std::string text,
                              std::optional<ce::ImeOffsetRange> target = std::nullopt) {
  ce::ImeCommand cmd;
  cmd.kind = ce::ImeCommandKind::COMMIT_TEXT;
  cmd.text = std::move(text);
  if (target.has_value()) {
    cmd.target_range = *target;
  }
  return cmd;
}

ce::ImeCommand makeFinishComposition() {
  ce::ImeCommand cmd;
  cmd.kind = ce::ImeCommandKind::FINISH_COMPOSITION;
  return cmd;
}

ce::ImeCommand makeCancelComposition() {
  ce::ImeCommand cmd;
  cmd.kind = ce::ImeCommandKind::CANCEL_COMPOSITION;
  return cmd;
}

ce::ImeCommand makeDeleteSurrounding(int64_t before, int64_t after,
                                     ce::ImeTextUnit unit = ce::ImeTextUnit::UTF16_CODE_UNIT) {
  ce::ImeCommand cmd;
  cmd.kind = ce::ImeCommandKind::DELETE_SURROUNDING;
  cmd.delete_before = before;
  cmd.delete_after = after;
  cmd.text_unit = unit;
  return cmd;
}

ce::ImeTextUpdateStep makeBufferStep(std::string old_text,
                                     std::optional<std::pair<int64_t, int64_t>> patch,
                                     std::string replacement,
                                     std::pair<int64_t, int64_t> selection_after,
                                     std::optional<std::pair<int64_t, int64_t>> composition_after = std::nullopt) {
  ce::ImeTextUpdateStep step;
  step.old_text = std::move(old_text);
  if (patch.has_value()) {
    step.patch_range = {ce::ImeCoordinateSpace::EDITING_BUFFER, patch->first, patch->second};
  }
  step.replacement_text = std::move(replacement);
  step.selection_after = {ce::ImeCoordinateSpace::EDITING_BUFFER, selection_after.first, selection_after.second,
                          ce::CaretAffinity::DOWNSTREAM};
  if (composition_after.has_value()) {
    step.composition_after = {ce::ImeCoordinateSpace::EDITING_BUFFER, composition_after->first,
                              composition_after->second};
  }
  return step;
}

}  // namespace

TEST_CASE("SnippetParser handles escapes, placeholders, ordering, multiline, CRLF, and Unicode",
          "[core][linked_editing][snippet]") {
  SECTION("escapes and nested braces inside default values") {
    const auto parsed = ce::SnippetParser::parse(
        R"(const \$v = ${1:map{a, b} \} \$ \\}; // \\ \} $1)", {0, 0});
    REQUIRE(parsed.text == R"(const $v = map{a, b} } $ \; // \ } map{a, b} } $ \)");
    REQUIRE(parsed.groups.size() == 1);
    REQUIRE(parsed.groups[0].index == 1);
    REQUIRE(parsed.groups[0].default_text == R"(map{a, b} } $ \)");
    REQUIRE(parsed.groups[0].ranges.size() == 2);
    REQUIRE(parsed.groups[0].ranges[0] == ce::TextRange{{0, 11}, {0, 26}});
    REQUIRE(parsed.groups[0].ranges[1] == ce::TextRange{{0, 35}, {0, 50}});
  }

  SECTION("first-seen default priority, shorthand forms, and index ordering with $0 last") {
    const auto parsed = ce::SnippetParser::parse(
        "${2:second} $0 ${1:first} + $1 + ${1:ignored} + ${3}", {0, 0});
    REQUIRE(parsed.text == "second  first + first + first + ");
    REQUIRE(parsed.groups.size() == 4);
    REQUIRE(parsed.groups[0].index == 1);
    REQUIRE(parsed.groups[0].default_text == "first");
    REQUIRE(parsed.groups[0].ranges.size() == 3);
    REQUIRE(parsed.groups[0].ranges[0] == ce::TextRange{{0, 8}, {0, 13}});
    REQUIRE(parsed.groups[0].ranges[1] == ce::TextRange{{0, 16}, {0, 21}});
    REQUIRE(parsed.groups[0].ranges[2] == ce::TextRange{{0, 24}, {0, 29}});

    REQUIRE(parsed.groups[1].index == 2);
    REQUIRE(parsed.groups[1].ranges == std::vector<ce::TextRange>{{{0, 0}, {0, 6}}});

    REQUIRE(parsed.groups[2].index == 3);
    REQUIRE(parsed.groups[2].default_text.empty());
    REQUIRE(parsed.groups[2].ranges == std::vector<ce::TextRange>{{{0, 32}, {0, 32}}});

    REQUIRE(parsed.groups[3].index == 0);
    REQUIRE(parsed.groups[3].ranges == std::vector<ce::TextRange>{{{0, 7}, {0, 7}}});
  }

  SECTION("malformed snippet tokens degrade literally without failing") {
    const auto parsed = ce::SnippetParser::parse("a $foo ${} ${abc} ${1x} $", {1, 3});
    REQUIRE(parsed.text == "a $foo ${} ${abc} ${1x} $");
    REQUIRE(parsed.groups.empty());
  }

  SECTION("multiline CRLF and UTF-16 CJK/emoji coordinates relative to non-zero insert position") {
    // Prefix on line 2 starts at column 4.
    // U+4E2D = 1 UTF-16 unit, U+1F600 (\xF0\x9F\x98\x80) = 2 UTF-16 units.
    const std::string tpl =
        "fn \xE4\xB8\xAD${1:\xF0\x9F\x98\x80" "x}() {\r\n"
        "  log(${1});\n"
        "  $0\r\n"
        "}";
    const auto parsed = ce::SnippetParser::parse(tpl, {2, 4});
    REQUIRE(parsed.groups.size() == 2);

    // Group 1: occurrence 0 at line 2 col 4 + len("fn " + U+4E2D = 4) = 8, len(U+1F600 + "x" = 3) -> [8, 11)
    // occurrence 1 at line 3 col len("  log("=6), len 3 -> [6, 9)
    REQUIRE(parsed.groups[0].index == 1);
    REQUIRE(parsed.groups[0].ranges.size() == 2);
    REQUIRE(parsed.groups[0].ranges[0] == ce::TextRange{{2, 8}, {2, 11}});
    REQUIRE(parsed.groups[0].ranges[1] == ce::TextRange{{3, 6}, {3, 9}});

    // Group 0: line 4 col 2 collapsed
    REQUIRE(parsed.groups[1].index == 0);
    REQUIRE(parsed.groups[1].ranges == std::vector<ce::TextRange>{{{4, 2}, {4, 2}}});
  }
}

TEST_CASE("LinkedEditingSession navigation, highlights, and edit batch adjustment",
          "[core][linked_editing][session]") {
  SECTION("empty session is immediately inactive") {
    ce::LinkedEditingSession empty({});
    REQUIRE_FALSE(empty.isActive());
    REQUIRE(empty.currentGroup() == nullptr);
    REQUIRE(empty.getAllHighlights().empty());
    REQUIRE_FALSE(empty.nextTabStop());
    REQUIRE_FALSE(empty.prevTabStop());
  }

  SECTION("navigation, highlights, and cancel lifecycle") {
    ce::LinkedEditingSession session({
        ce::TabStopGroup{1, {{{0, 0}, {0, 1}}, {{1, 2}, {1, 3}}}, "a"},
        ce::TabStopGroup{2, {{{1, 6}, {1, 7}}}, "b"},
        ce::TabStopGroup{0, {{{2, 0}, {2, 0}}}, ""},
    });

    REQUIRE(session.isActive());
    REQUIRE(session.currentGroupIndex() == 0);
    REQUIRE(session.primaryRange() == ce::TextRange{{0, 0}, {0, 1}});
    REQUIRE(session.finalCursorPosition() == ce::TextPosition{2, 0});
    REQUIRE_FALSE(session.prevTabStop());
    REQUIRE(session.currentGroupIndex() == 0);

    const auto hl0 = session.getAllHighlights();
    REQUIRE(hl0.size() == 4);
    REQUIRE(hl0[0].is_active);
    REQUIRE(hl0[1].is_active);
    REQUIRE_FALSE(hl0[2].is_active);
    REQUIRE_FALSE(hl0[3].is_active);

    REQUIRE(session.nextTabStop());
    REQUIRE(session.currentGroupIndex() == 1);
    REQUIRE(session.primaryRange() == ce::TextRange{{1, 6}, {1, 7}});
    const auto hl1 = session.getAllHighlights();
    REQUIRE_FALSE(hl1[0].is_active);
    REQUIRE_FALSE(hl1[1].is_active);
    REQUIRE(hl1[2].is_active);

    REQUIRE(session.prevTabStop());
    REQUIRE(session.currentGroupIndex() == 0);

    REQUIRE(session.nextTabStop());
    REQUIRE(session.nextTabStop());
    REQUIRE(session.currentGroupIndex() == 2);
    REQUIRE(session.isActive());

    // Advancing past $0 deactivates session.
    REQUIRE_FALSE(session.nextTabStop());
    REQUIRE_FALSE(session.isActive());
    REQUIRE(session.currentGroup() == nullptr);
    REQUIRE(session.getAllHighlights().empty());
  }

  SECTION("adjustRangesForEditBatch updates owned and unowned edits and rejects invalid batches atomically") {
    ce::LinkedEditingSession session({
        ce::TabStopGroup{1, {{{0, 4}, {0, 5}}, {{0, 10}, {0, 11}}}, "x"},
        ce::TabStopGroup{2, {{{0, 15}, {0, 16}}}, "y"},
        ce::TabStopGroup{0, {{{1, 2}, {1, 2}}}, ""},
    });

    // Owned replacement expanding "x" -> "ab\ncd" (adds 1 line and shifts trailing columns).
    REQUIRE(session.adjustRangesForEditBatch(
        {{{{0, 4}, {0, 5}}, "ab\ncd"}, {{{0, 10}, {0, 11}}, "ab\ncd"}},
        {std::size_t{0}, std::size_t{1}}));
    REQUIRE(session.currentGroup()->ranges[0] == ce::TextRange{{0, 4}, {1, 2}});
    // Second occurrence started 5 cols after first occurrence's end -> now on line 1 col 2 + 5 = 7, ends on line 2 col 2.
    REQUIRE(session.currentGroup()->ranges[1] == ce::TextRange{{1, 7}, {2, 2}});
    REQUIRE(session.nextTabStop());
    // Group 2 started 4 cols after second occurrence's end -> now on line 2 col 2 + 4 = 6, len 1.
    REQUIRE(session.primaryRange() == ce::TextRange{{2, 6}, {2, 7}});
    // $0 shifted down by 2 lines.
    REQUIRE(session.finalCursorPosition() == ce::TextPosition{3, 2});

    // External unowned edit before group 1 on line 0 shifts only line-0 coordinates.
    REQUIRE(session.prevTabStop());
    REQUIRE(session.adjustRangesForEditBatch({{{{0, 0}, {0, 2}}, "PREFIX"}}, {std::nullopt}));
    REQUIRE(session.currentGroup()->ranges[0] == ce::TextRange{{0, 8}, {1, 2}});

    // Invalid batches must return false without mutating existing ranges.
    const auto snapshot_hl = session.getAllHighlights();
    REQUIRE_FALSE(session.adjustRangesForEditBatch({{{{0, 0}, {0, 1}}, "z"}}, {}));              // size mismatch
    REQUIRE_FALSE(session.adjustRangesForEditBatch({{{{0, 0}, {0, 1}}, "z"}}, {std::size_t{9}})); // invalid owner
    REQUIRE_FALSE(session.adjustRangesForEditBatch(
        {{{{0, 8}, {1, 2}}, "a"}, {{{0, 8}, {1, 2}}, "b"}},
        {std::size_t{0}, std::size_t{0}}));                                                       // duplicate owner
    REQUIRE_FALSE(session.adjustRangesForEditBatch(
        {{{{2, 6}, {2, 7}}, "conflict"}}, {std::nullopt}));                                       // overlaps group 2
    REQUIRE(session.getAllHighlights().size() == snapshot_hl.size());
    for (std::size_t i = 0; i < snapshot_hl.size(); ++i) {
      REQUIRE(session.getAllHighlights()[i].range == snapshot_hl[i].range);
    }
  }
}

TEST_CASE("Adjacent linked ranges are deleted and restored together", "[core][linked][undo][adjacent_delete]") {
  CoreHarness h("aXXb");
  REQUIRE(h.editor.startLinkedEditing({
      ce::TabStopGroup{1, {{{0, 2}, {0, 3}}, {{0, 1}, {0, 2}}}, "X"},
  }).handled);
  REQUIRE(h.editor.backspace().handled);
  REQUIRE(h.doc->getU8Text() == "ab");
  REQUIRE(h.editor.undo().handled);
  REQUIRE(h.doc->getU8Text() == "aXXb");
  CHECK(h.editor.getSelection() == ce::TextRange{{0, 2}, {0, 3}});
  REQUIRE(h.editor.redo().handled);
  CHECK(h.doc->getU8Text() == "ab");
}

TEST_CASE("A CRLF join in linked deletion cannot fall back to deleting the primary range",
          "[core][linked][undo][adjacent_delete]") {
  CoreHarness h("a\rXX\nb");
  REQUIRE(h.editor.startLinkedEditing({
      ce::TabStopGroup{1, {{{1, 0}, {1, 1}}, {{1, 1}, {1, 2}}}, "X"},
  }).handled);
  const auto result = h.editor.backspace();
  CHECK(result.text_changes.empty());
  REQUIRE(h.doc->getU8Text() == "a\rXX\nb");
  CHECK(h.editor.isInLinkedEditing());
  CHECK(h.editor.getSelection() == ce::TextRange{{1, 0}, {1, 1}});
  CHECK_FALSE(h.editor.canUndo());
}

TEST_CASE("EditorCore linked editing validation, navigation, multi-step edits, undo, pointer, and render effects",
          "[core][linked_editing][core]") {
  SECTION("startLinkedEditing validates groups, sorts indices, replaces active session, and respects read-only") {
    CoreHarness h("alpha beta gamma\nsecond line");

    // Reject invalid group structures.
    REQUIRE_FALSE(h.editor.startLinkedEditing({}).handled);
    REQUIRE_FALSE(h.editor.startLinkedEditing({ce::TabStopGroup{1, {}, ""}}).handled);
    REQUIRE_FALSE(h.editor.startLinkedEditing({
        ce::TabStopGroup{1, {{{0, 0}, {0, 5}}}, ""},
        ce::TabStopGroup{1, {{{0, 6}, {0, 10}}}, ""},
    }).handled);                                                                     // duplicate group index
    REQUIRE_FALSE(h.editor.startLinkedEditing({
        ce::TabStopGroup{1, {{{5, 0}, {5, 1}}}, ""},
    }).handled);                                                                     // out-of-bounds line
    REQUIRE_FALSE(h.editor.startLinkedEditing({
        ce::TabStopGroup{1, {{{0, 5}, {0, 2}}}, ""},
    }).handled);                                                                     // reversed range
    REQUIRE_FALSE(h.editor.startLinkedEditing({
        ce::TabStopGroup{1, {{{0, 0}, {0, 5}}, {{0, 4}, {0, 8}}}, ""},
    }).handled);                                                                     // overlapping intra-group
    REQUIRE_FALSE(h.editor.startLinkedEditing({
        ce::TabStopGroup{1, {{{0, 0}, {0, 5}}}, ""},
        ce::TabStopGroup{2, {{{0, 3}, {0, 8}}}, ""},
    }).handled);                                                                     // overlapping inter-group
    REQUIRE_FALSE(h.editor.isInLinkedEditing());

    // Two collapsed ranges in distinct groups at the same position are allowed.
    REQUIRE(h.editor.startLinkedEditing({
        ce::TabStopGroup{0, {{{1, 0}, {1, 0}}}, ""},
        ce::TabStopGroup{2, {{{0, 6}, {0, 10}}}, ""},
        ce::TabStopGroup{1, {{{0, 0}, {0, 5}}}, ""},
    }).handled);
    REQUIRE(h.editor.isInLinkedEditing());
    // Unsorted groups must be sorted to 1 -> 2 -> 0.
    REQUIRE(h.editor.getSelection() == ce::TextRange{{0, 0}, {0, 5}});
    REQUIRE(h.editor.linkedEditingNextTabStop().handled);
    REQUIRE(h.editor.getSelection() == ce::TextRange{{0, 6}, {0, 10}});
    REQUIRE(h.editor.linkedEditingNextTabStop().handled);
    REQUIRE_FALSE(h.editor.hasSelection());
    REQUIRE(h.editor.getCursorPosition() == ce::TextPosition{1, 0});

    // Starting another session replaces the current one cleanly.
    REQUIRE(h.editor.startLinkedEditing({
        ce::TabStopGroup{1, {{{1, 0}, {1, 0}}}, ""},
        ce::TabStopGroup{0, {{{1, 0}, {1, 0}}}, ""},
    }).handled);
    REQUIRE(h.editor.isInLinkedEditing());
    REQUIRE(h.editor.getCursorPosition() == ce::TextPosition{1, 0});
    REQUIRE_FALSE(h.editor.hasSelection());

    // Read-only blocks both startLinkedEditing and insertSnippet.
    h.editor.cancelLinkedEditing();
    h.editor.setReadOnly(true);
    REQUIRE_FALSE(h.editor.startLinkedEditing({ce::TabStopGroup{1, {{{0, 0}, {0, 5}}}, ""}}).handled);
    REQUIRE_FALSE(h.editor.insertSnippet("${1:x}").handled);
    REQUIRE_FALSE(h.editor.isInLinkedEditing());
  }

  SECTION("multiline snippet replaces selection, supports incremental edits, backspace, delete, no-op, and auto-closing suppression") {
    CoreHarness h("prefix [REPLACE] suffix");
    h.editor.setAutoClosingPairs({{'(', ')'}, {'"', '"'}});
    h.editor.setSelection({{0, 7}, {0, 16}});

    REQUIRE(h.editor.insertSnippet("let ${1:val} = ${2:init};\nuse(${1:val});\n$0").handled);
    REQUIRE(h.editor.isInLinkedEditing());
    REQUIRE(h.doc->getU8Text() == "prefix let val = init;\nuse(val);\n suffix");
    REQUIRE(h.editor.getSelection() == ce::TextRange{{0, 11}, {0, 14}});

    // Render model emits active effects for group 1 (2 occurrences) and inactive effect for group 2 (1 occurrence).
    auto [active_hl, inactive_hl] = h.countLinkedEffects();
    REQUIRE(active_hl == 2);
    REQUIRE(inactive_hl == 1);

    // Replacing with identical text is a no-op that keeps linked editing active without pushing history.
    REQUIRE(h.editor.insertText("val").handled);
    REQUIRE(h.editor.isInLinkedEditing());
    REQUIRE_FALSE(h.editor.hasSelection());
    REQUIRE(h.editor.getCursorPosition() == ce::TextPosition{0, 14});

    // Incremental append, backspace, deleteForward, delete to empty, and re-type synchronize across lines.
    REQUIRE(h.editor.insertText("_1").handled);
    REQUIRE(h.doc->getU8Text() == "prefix let val_1 = init;\nuse(val_1);\n suffix");

    // Auto-closing pairs must be suppressed inside linked editing.
    REQUIRE(h.editor.insertText("(").handled);
    REQUIRE(h.doc->getU8Text() == "prefix let val_1( = init;\nuse(val_1();\n suffix");

    REQUIRE(h.editor.backspace().handled);
    REQUIRE(h.doc->getU8Text() == "prefix let val_1 = init;\nuse(val_1);\n suffix");

    // Move caret inside primary range and use deleteForward.
    h.editor.setCursorPosition({0, 11});
    REQUIRE(h.editor.deleteForward().handled);
    REQUIRE(h.doc->getU8Text() == "prefix let al_1 = init;\nuse(al_1);\n suffix");
    REQUIRE(h.editor.isInLinkedEditing());

    // Delete entire primary range to empty, then type a multiline replacement.
    h.editor.setSelection({{0, 11}, {0, 15}});
    REQUIRE(h.editor.backspace().handled);
    REQUIRE(h.doc->getU8Text() == "prefix let  = init;\nuse();\n suffix");
    REQUIRE(h.editor.isInLinkedEditing());

    REQUIRE(h.editor.insertText("v1\nv2").handled);
    REQUIRE(h.doc->getU8Text() == "prefix let v1\nv2 = init;\nuse(v1\nv2);\n suffix");
    REQUIRE(h.editor.isInLinkedEditing());

    // Tab advances to group 2 on shifted line 1, Shift+Tab returns to group 1, Enter finishes at $0 on line 4.
    REQUIRE(h.pressKey(ce::KeyCode::TAB).handled);
    REQUIRE(h.editor.getSelection() == ce::TextRange{{1, 5}, {1, 9}});
    // Group 2 is active (1 rect); group 1's two 2-line mirrors emit 4 inactive rects.
    auto [active_g2, inactive_g2] = h.countLinkedEffects();
    REQUIRE(active_g2 == 1);
    REQUIRE(inactive_g2 == 4);
    REQUIRE(h.editor.insertText("42").handled);
    REQUIRE(h.doc->getU8Text() == "prefix let v1\nv2 = 42;\nuse(v1\nv2);\n suffix");

    REQUIRE(h.pressKey(ce::KeyCode::TAB, ce::KeyModifier::SHIFT).handled);
    REQUIRE(h.editor.getSelection() == ce::TextRange{{0, 11}, {1, 2}});
    // Shift+Tab at first group stays active at group 0.
    REQUIRE(h.pressKey(ce::KeyCode::TAB, ce::KeyModifier::SHIFT).handled);
    REQUIRE(h.editor.isInLinkedEditing());
    REQUIRE(h.editor.getSelection() == ce::TextRange{{0, 11}, {1, 2}});

    REQUIRE(h.pressKey(ce::KeyCode::ENTER).handled);
    REQUIRE_FALSE(h.editor.isInLinkedEditing());
    REQUIRE(h.editor.getCursorPosition() == ce::TextPosition{4, 0});
    REQUIRE_FALSE(h.editor.hasSelection());

    auto [active_after, inactive_after] = h.countLinkedEffects();
    REQUIRE(active_after == 0);
    REQUIRE(inactive_after == 0);
  }

  SECTION("Escape cancels in place, Undo/Redo is atomic across mirrors, and external edits or outside clicks cancel") {
    CoreHarness h("head ");
    h.editor.setCursorPosition({0, 5});
    REQUIRE(h.editor.insertSnippet("${1:a} + ${1:a} = ${2:b}; $0").handled);
    REQUIRE(h.editor.isInLinkedEditing());
    REQUIRE(h.doc->getU8Text() == "head a + a = b; ");

    // Escape cancels linked editing without jumping to $0.
    REQUIRE(h.pressKey(ce::KeyCode::ESCAPE).handled);
    REQUIRE_FALSE(h.editor.isInLinkedEditing());
    REQUIRE(h.editor.getCursorPosition() == ce::TextPosition{0, 6});

    // Restart snippet and verify Undo reverts all mirrors atomically and exits linked editing.
    h.editor.selectAll();
    REQUIRE(h.editor.insertSnippet("${1:x} * ${1:x} + ${2:y} $0").handled);
    REQUIRE(h.editor.insertText("num").handled);
    REQUIRE(h.doc->getU8Text() == "num * num + y ");
    REQUIRE(h.editor.isInLinkedEditing());

    REQUIRE(h.editor.undo().handled);
    REQUIRE_FALSE(h.editor.isInLinkedEditing());
    REQUIRE(h.doc->getU8Text() == "x * x + y ");

    REQUIRE(h.editor.redo().handled);
    REQUIRE_FALSE(h.editor.isInLinkedEditing());
    REQUIRE(h.doc->getU8Text() == "num * num + y ");

    // Editing a secondary range directly via replaceText cancels linked editing and still applies the edit.
    h.editor.selectAll();
    REQUIRE(h.editor.insertSnippet("${1:foo} -> ${1:foo} -> ${2:bar}").handled);
    REQUIRE(h.editor.isInLinkedEditing());
    REQUIRE(h.editor.replaceText({{0, 7}, {0, 10}}, "sec").handled);
    REQUIRE_FALSE(h.editor.isInLinkedEditing());
    REQUIRE(h.doc->getU8Text() == "foo -> sec -> bar");

    // Line operations (deleteLine / moveLineDown) cancel linked editing.
    h.editor.selectAll();
    REQUIRE(h.editor.insertSnippet("${1:top}\nmid ${1:top}\nbottom").handled);
    REQUIRE(h.editor.isInLinkedEditing());
    REQUIRE(h.editor.moveLineDown().handled);
    REQUIRE_FALSE(h.editor.isInLinkedEditing());
    REQUIRE(h.doc->getU8Text() == "mid top\ntop\nbottom");

    // Pointer tap inside a tab stop keeps linked editing active; tap outside cancels it.
    h.editor.selectAll();
    REQUIRE(h.editor.insertSnippet("lead ${1:alpha} mid ${1:alpha} tail").handled);
    REQUIRE(h.editor.isInLinkedEditing());
    // Tap inside primary range [5, 10).
    h.tapPosition({0, 6});
    REQUIRE(h.editor.isInLinkedEditing());
    // Tap outside all tab stops at column 1 ("lead").
    h.tapPosition({0, 1});
    REQUIRE(h.editor.getCursorPosition().column <= 4);
    REQUIRE_FALSE(h.editor.isInLinkedEditing());
  }
}

TEST_CASE("EditorCore IME COMMAND model integrates with linked editing composition, commit, cancel, and delete surrounding",
          "[core][linked_editing][ime]") {
  SECTION("composition update syncs mirrors live, Escape/Cancel rolls back mirrors while keeping linked editing active") {
    CoreHarness h("");
    REQUIRE(h.editor.insertSnippet("let ${1:id} = ${1:id} + ${2:val}; $0").handled);
    REQUIRE(h.editor.isInLinkedEditing());

    const ce::ImeState session = h.editor.beginImeSession(ce::ImeMutationModel::COMMAND);
    REQUIRE(session.result_code == ce::ImeResultCode::OK);

    // Update composition inside primary range (selection is [4, 6) = "id").
    auto r1 = h.editor.applyImeCommands({session.session_id, {makeUpdateComposition("ni")}});
    REQUIRE(r1.handled);
    REQUIRE(h.editor.hasComposition());
    REQUIRE(h.editor.isInLinkedEditing());
    REQUIRE(h.doc->getU8Text() == "let ni = ni + val; ");

    // Second composition update with CJK + emoji updates every mirror.
    auto r2 = h.editor.applyImeCommands({session.session_id, {makeUpdateComposition("\xE4\xB8\xAD\xF0\x9F\x98\x80")}});
    REQUIRE(r2.handled);
    REQUIRE(h.editor.hasComposition());
    REQUIRE(h.editor.isInLinkedEditing());
    REQUIRE(h.doc->getU8Text() == "let \xE4\xB8\xAD\xF0\x9F\x98\x80 = \xE4\xB8\xAD\xF0\x9F\x98\x80 + val; ");

    // Escape cancels active composition first, restoring all mirrors and keeping linked editing active.
    REQUIRE(h.pressKey(ce::KeyCode::ESCAPE).handled);
    REQUIRE_FALSE(h.editor.hasComposition());
    REQUIRE(h.editor.isInLinkedEditing());
    REQUIRE(h.doc->getU8Text() == "let id = id + val; ");

    // Update composition again and cancel via explicit CANCEL_COMPOSITION command.
    REQUIRE(h.editor.applyImeCommands({session.session_id, {makeUpdateComposition("tmp")}}).handled);
    REQUIRE(h.doc->getU8Text() == "let tmp = tmp + val; ");
    REQUIRE(h.editor.applyImeCommands({session.session_id, {makeCancelComposition()}}).handled);
    REQUIRE_FALSE(h.editor.hasComposition());
    REQUIRE(h.editor.isInLinkedEditing());
    REQUIRE(h.doc->getU8Text() == "let id = id + val; ");

    // Second Escape (now without composition) cancels linked editing.
    REQUIRE(h.pressKey(ce::KeyCode::ESCAPE).handled);
    REQUIRE_FALSE(h.editor.isInLinkedEditing());
  }

  SECTION("composition commit, finish, and Tab/Enter mid-composition settle atomically with single-step Undo") {
    CoreHarness h("");
    REQUIRE(h.editor.insertSnippet("${1:a} + ${1:a} + ${2:b} $0").handled);

    const ce::ImeState session = h.editor.beginImeSession(ce::ImeMutationModel::COMMAND);
    REQUIRE(session.result_code == ce::ImeResultCode::OK);

    // Update composition then commit different final text.
    REQUIRE(h.editor.applyImeCommands({session.session_id, {makeUpdateComposition("pin")}}).handled);
    REQUIRE(h.doc->getU8Text() == "pin + pin + b ");
    REQUIRE(h.editor.applyImeCommands({session.session_id, {makeCommitText("\xE5\x93\x81")}}).handled);
    REQUIRE_FALSE(h.editor.hasComposition());
    REQUIRE(h.editor.isInLinkedEditing());
    REQUIRE(h.doc->getU8Text() == "\xE5\x93\x81 + \xE5\x93\x81 + b ");

    // Undo reverts the entire committed linked composition in one step.
    REQUIRE(h.editor.undo().handled);
    REQUIRE(h.doc->getU8Text() == "a + a + b ");
    REQUIRE_FALSE(h.editor.isInLinkedEditing());

    // Tab mid-composition finishes active composition and jumps to next tab stop.
    h.editor.selectAll();
    REQUIRE(h.editor.insertSnippet("${1:k} = ${1:k}; ${2:v}; $0").handled);
    REQUIRE(h.editor.applyImeCommands({session.session_id, {makeUpdateComposition("key")}}).handled);
    REQUIRE(h.editor.hasComposition());
    REQUIRE(h.pressKey(ce::KeyCode::TAB).handled);
    REQUIRE_FALSE(h.editor.hasComposition());
    REQUIRE(h.editor.isInLinkedEditing());
    REQUIRE(h.doc->getU8Text() == "key = key; v; ");
    REQUIRE(h.editor.getSelection() == ce::TextRange{{0, 11}, {0, 12}});

    // Enter mid-composition on group 2 finishes composition and jumps to $0.
    REQUIRE(h.editor.applyImeCommands({session.session_id, {makeUpdateComposition("99")}}).handled);
    REQUIRE(h.pressKey(ce::KeyCode::ENTER).handled);
    REQUIRE_FALSE(h.editor.hasComposition());
    REQUIRE_FALSE(h.editor.isInLinkedEditing());
    REQUIRE(h.doc->getU8Text() == "key = key; 99; ");
    REQUIRE(h.editor.getCursorPosition() == ce::TextPosition{0, 15});
  }

  SECTION("direct COMMIT_TEXT, non-owning BEGIN_COMPOSITION, and DELETE_SURROUNDING inside and outside linked ranges") {
    CoreHarness h("");
    REQUIRE(h.editor.insertSnippet("pre ${1:abcd} mid ${1:abcd} post").handled);
    const ce::ImeState session = h.editor.beginImeSession(ce::ImeMutationModel::COMMAND);
    REQUIRE(session.result_code == ce::ImeResultCode::OK);

    // Direct COMMIT_TEXT without composition replaces all mirrors.
    REQUIRE(h.editor.applyImeCommands({session.session_id, {makeCommitText("wxyz")}}).handled);
    REQUIRE(h.editor.isInLinkedEditing());
    REQUIRE(h.doc->getU8Text() == "pre wxyz mid wxyz post");

    // DELETE_SURROUNDING inside primary range without composition deletes across all mirrors.
    // Caret is at end of primary range (offset 8, right after "wxyz").
    REQUIRE(h.editor.applyImeCommands({session.session_id, {makeDeleteSurrounding(2, 0)}}).handled);
    REQUIRE(h.editor.isInLinkedEditing());
    REQUIRE(h.doc->getU8Text() == "pre wx mid wx post");

    // Non-owning BEGIN_COMPOSITION + COMMIT_TEXT inside primary range updates all mirrors.
    REQUIRE(h.editor.applyImeCommands({session.session_id, {
        makeBeginComposition(4, 6),
        makeCommitText("hello"),
    }}).handled);
    REQUIRE(h.editor.isInLinkedEditing());
    REQUIRE_FALSE(h.editor.hasComposition());
    REQUIRE(h.doc->getU8Text() == "pre hello mid hello post");

    // Active linked composition + DELETE_SURROUNDING strictly inside composition updates all mirrors.
    REQUIRE(h.editor.applyImeCommands({session.session_id, {
        makeSetSelection(4, 9),
        makeUpdateComposition("alpha"),
    }}).handled);
    REQUIRE(h.doc->getU8Text() == "pre alpha mid alpha post");
    REQUIRE(h.editor.applyImeCommands({session.session_id, {makeDeleteSurrounding(2, 0)}}).handled);
    REQUIRE(h.editor.hasComposition());
    REQUIRE(h.editor.isInLinkedEditing());
    REQUIRE(h.doc->getU8Text() == "pre alp mid alp post");

    // Active linked composition + DELETE_SURROUNDING outside all linked ranges remaps baseline cleanly.
    // Move caret to offset 2 ("pr|e ") and delete 1 char before ("r").
    REQUIRE(h.editor.applyImeCommands({session.session_id, {
        makeSetSelection(2, 2),
        makeDeleteSurrounding(1, 0),
    }}).handled);
    REQUIRE(h.editor.hasComposition());
    REQUIRE(h.editor.isInLinkedEditing());
    REQUIRE(h.doc->getU8Text() == "pe alp mid alp post");

    // Canceling composition after baseline remap must keep the external edit ("pe ") and restore mirrors ("hello").
    REQUIRE(h.editor.applyImeCommands({session.session_id, {makeCancelComposition()}}).handled);
    REQUIRE_FALSE(h.editor.hasComposition());
    REQUIRE(h.editor.isInLinkedEditing());
    REQUIRE(h.doc->getU8Text() == "pe hello mid hello post");

    // Active linked composition + DELETE_SURROUNDING overlapping a linked range settles conflict and exits.
    REQUIRE(h.editor.applyImeCommands({session.session_id, {
        makeSetSelection(3, 8),
        makeUpdateComposition("zeta"),
    }}).handled);
    REQUIRE(h.doc->getU8Text() == "pe zeta mid zeta post");
    // Caret at offset 3 (start of "zeta"); deleting 1 char before (" ") and 1 char after ("z") overlaps primary range.
    REQUIRE(h.editor.applyImeCommands({session.session_id, {
        makeSetSelection(3, 3),
        makeDeleteSurrounding(1, 1),
    }}).handled);
    REQUIRE_FALSE(h.editor.hasComposition());
    REQUIRE_FALSE(h.editor.isInLinkedEditing());
    REQUIRE(h.doc->getU8Text() == "peeta mid zeta post");
    // Undo rolls back conflict settlement back to pre-composition state.
    REQUIRE(h.editor.undo().handled);
    REQUIRE(h.doc->getU8Text() == "pe hello mid hello post");

    // Starting composition outside primary range cancels linked editing.
    h.editor.selectAll();
    REQUIRE(h.editor.insertSnippet("aa ${1:bb} cc ${1:bb}").handled);
    REQUIRE(h.editor.isInLinkedEditing());
    REQUIRE(h.editor.applyImeCommands({session.session_id, {
        makeSetSelection(0, 2),
        makeUpdateComposition("zz"),
    }}).handled);
    REQUIRE(h.editor.hasComposition());
    REQUIRE_FALSE(h.editor.isInLinkedEditing());
    REQUIRE(h.doc->getU8Text() == "zz bb cc bb");
  }
}

TEST_CASE("EditorCore IME TEXT_UPDATE model integrates with linked editing composition, remap, and conflict settlement",
          "[core][linked_editing][ime]") {
  SECTION("linked composition start, update, commit, and direct edit via editing buffer") {
    CoreHarness h("");
    REQUIRE(h.editor.insertSnippet("pre ${1:id} + ${1:id} + ${2:n}").handled);
    REQUIRE(h.editor.isInLinkedEditing());

    ce::ImeState state = h.editor.beginImeSession(ce::ImeMutationModel::TEXT_UPDATE);
    REQUIRE(state.result_code == ce::ImeResultCode::OK);
    auto ctx = h.editor.getImeContext(state.session_id, ce::ImeTextSource::EDITING_BUFFER, 0, -1);
    REQUIRE(ctx.text == "pre id + id + n");

    // 1) Start composition inside primary range [4, 6) -> "ab" syncs to both mirrors.
    auto r1 = h.editor.applyImeTextUpdates({
        state.session_id,
        state.state_revision,
        {makeBufferStep(ctx.text, std::pair<int64_t, int64_t>{4, 6}, "ab", {6, 6},
                        std::pair<int64_t, int64_t>{4, 6})},
    });
    REQUIRE(r1.handled);
    REQUIRE(r1.ime_state.result_code == ce::ImeResultCode::OK);
    REQUIRE(h.editor.hasComposition());
    REQUIRE(h.editor.isInLinkedEditing());
    REQUIRE(h.doc->getU8Text() == "pre ab + ab + n");

    // 2) Update composition inside primary range [4, 6) -> "xyz" syncs to both mirrors.
    state = h.editor.getImeState(state.session_id);
    ctx = h.editor.getImeContext(state.session_id, ce::ImeTextSource::EDITING_BUFFER, 0, -1);
    REQUIRE(ctx.text == "pre ab + ab + n");
    auto r2 = h.editor.applyImeTextUpdates({
        state.session_id,
        state.state_revision,
        {makeBufferStep(ctx.text, std::pair<int64_t, int64_t>{4, 6}, "xyz", {7, 7},
                        std::pair<int64_t, int64_t>{4, 7})},
    });
    REQUIRE(r2.handled);
    REQUIRE(h.editor.hasComposition());
    REQUIRE(h.editor.isInLinkedEditing());
    REQUIRE(h.doc->getU8Text() == "pre xyz + xyz + n");

    // 3) Commit composition (composition_after = none) with final text "var".
    state = h.editor.getImeState(state.session_id);
    ctx = h.editor.getImeContext(state.session_id, ce::ImeTextSource::EDITING_BUFFER, 0, -1);
    REQUIRE(ctx.text == "pre xyz + xyz + n");
    auto r3 = h.editor.applyImeTextUpdates({
        state.session_id,
        state.state_revision,
        {makeBufferStep(ctx.text, std::pair<int64_t, int64_t>{4, 7}, "var", {7, 7}, std::nullopt)},
    });
    REQUIRE(r3.handled);
    REQUIRE_FALSE(h.editor.hasComposition());
    REQUIRE(h.editor.isInLinkedEditing());
    REQUIRE(h.doc->getU8Text() == "pre var + var + n");

    // 4) Direct non-composing text update inside primary range [4, 7) -> "item".
    state = h.editor.getImeState(state.session_id);
    ctx = h.editor.getImeContext(state.session_id, ce::ImeTextSource::EDITING_BUFFER, 0, -1);
    REQUIRE(ctx.text == "pre var + var + n");
    auto r4 = h.editor.applyImeTextUpdates({
        state.session_id,
        state.state_revision,
        {makeBufferStep(ctx.text, std::pair<int64_t, int64_t>{4, 7}, "item", {8, 8}, std::nullopt)},
    });
    REQUIRE(r4.handled);
    REQUIRE(h.editor.isInLinkedEditing());
    REQUIRE(h.doc->getU8Text() == "pre item + item + n");

    // 5) Direct non-composing external edit outside primary range cancels linked editing and applies cleanly.
    state = h.editor.getImeState(state.session_id);
    ctx = h.editor.getImeContext(state.session_id, ce::ImeTextSource::EDITING_BUFFER, 0, -1);
    auto r5 = h.editor.applyImeTextUpdates({
        state.session_id,
        state.state_revision,
        {makeBufferStep(ctx.text, std::pair<int64_t, int64_t>{0, 3}, "HEAD", {4, 4}, std::nullopt)},
    });
    REQUIRE(r5.handled);
    REQUIRE_FALSE(h.editor.isInLinkedEditing());
    REQUIRE(h.doc->getU8Text() == "HEAD item + item + n");
  }

  SECTION("active linked composition remaps baseline on disjoint edit and settles conflict with RESTART_SESSION") {
    CoreHarness h("");
    REQUIRE(h.editor.insertSnippet("pre ${1:id} + ${1:id} + ${2:n}").handled);

    ce::ImeState state = h.editor.beginImeSession(ce::ImeMutationModel::TEXT_UPDATE);
    REQUIRE(state.result_code == ce::ImeResultCode::OK);
    auto ctx = h.editor.getImeContext(state.session_id, ce::ImeTextSource::EDITING_BUFFER, 0, -1);

    // Start linked composition: "pre ab + ab + n", composition at [4, 6).
    REQUIRE(h.editor.applyImeTextUpdates({
        state.session_id,
        state.state_revision,
        {makeBufferStep(ctx.text, std::pair<int64_t, int64_t>{4, 6}, "ab", {6, 6},
                        std::pair<int64_t, int64_t>{4, 6})},
    }).handled);
    REQUIRE(h.editor.hasComposition());
    REQUIRE(h.editor.isInLinkedEditing());

    // Disjoint external edit ("pre" -> "LONG") while keeping composition alive triggers remapLinkedCompositionBaseline.
    state = h.editor.getImeState(state.session_id);
    ctx = h.editor.getImeContext(state.session_id, ce::ImeTextSource::EDITING_BUFFER, 0, -1);
    REQUIRE(ctx.text == "pre ab + ab + n");
    auto remap_res = h.editor.applyImeTextUpdates({
        state.session_id,
        state.state_revision,
        {makeBufferStep(ctx.text, std::pair<int64_t, int64_t>{0, 3}, "LONG", {7, 7},
                        std::pair<int64_t, int64_t>{5, 7})},
    });
    REQUIRE(remap_res.handled);
    REQUIRE(h.editor.hasComposition());
    REQUIRE(h.editor.isInLinkedEditing());
    REQUIRE(h.doc->getU8Text() == "LONG ab + ab + n");

    // Conflicting edit touching the secondary linked range [10, 12) triggers settleLinkedCompositionConflict + RESTART_SESSION.
    state = h.editor.getImeState(state.session_id);
    ctx = h.editor.getImeContext(state.session_id, ce::ImeTextSource::EDITING_BUFFER, 0, -1);
    REQUIRE(ctx.text == "LONG ab + ab + n");
    auto conflict_res = h.editor.applyImeTextUpdates({
        state.session_id,
        state.state_revision,
        {makeBufferStep(ctx.text, std::pair<int64_t, int64_t>{10, 12}, "ZZ", {7, 7},
                        std::pair<int64_t, int64_t>{5, 7})},
    });
    REQUIRE(conflict_res.handled);
    REQUIRE(conflict_res.ime_host_action == ce::ImeHostAction::RESTART_SESSION);
    REQUIRE_FALSE(h.editor.hasComposition());
    REQUIRE_FALSE(h.editor.isInLinkedEditing());
    REQUIRE(h.doc->getU8Text() == "LONG ab + ZZ + n");

    // Single Undo reverses the settled conflict back to baseline ("LONG id + id + n").
    REQUIRE(h.editor.undo().handled);
    REQUIRE(h.doc->getU8Text() == "LONG id + id + n");
  }
}
