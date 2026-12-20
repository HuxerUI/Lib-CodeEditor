#include <catch2/catch_amalgamated.hpp>

#include "core/document.h"
#include "core/editor_core.h"
#include "core/utility.h"

#include <chrono>
#include <memory>
#include <string>

namespace {

namespace ce = huxerui::codeeditor;

class ImeTestMeasurer final : public ce::CoreTextMeasurer {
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

struct ImeHarness {
  std::shared_ptr<ImeTestMeasurer> measurer = std::make_shared<ImeTestMeasurer>();
  ce::EditorCore editor{measurer, ce::CoreOptions{}};
  std::shared_ptr<ce::CoreDocument> doc;
  ce::EditorRenderModel model;

  explicit ImeHarness(std::string text) {
    editor.setViewport({600.0F, 300.0F});
    doc = std::make_shared<ce::CoreDocument>(std::move(text));
    editor.loadDocument(doc);
    editor.buildRenderModel(model);
  }
};

ce::ImeOffsetRange bufRange(int64_t start, int64_t end) {
  return {ce::ImeCoordinateSpace::EDITING_BUFFER, start, end};
}

ce::ImeOffsetRange noneRange() {
  return {ce::ImeCoordinateSpace::DOCUMENT, -1, -1};
}

ce::ImeSelection bufSelection(int64_t anchor, int64_t active,
                              ce::CaretAffinity affinity = ce::CaretAffinity::DOWNSTREAM) {
  return {ce::ImeCoordinateSpace::EDITING_BUFFER, anchor, active, affinity};
}

}  // namespace

TEST_CASE("EditorCore IME session errors cover SESSION_MISMATCH, READ_ONLY, duplicate session, and invalid queries",
          "[core][ime][errors]") {
  ImeHarness h("hello world");

  // 1. Read-only blocks beginImeSession with READ_ONLY.
  h.editor.setReadOnly(true);
  const ce::ImeState ro_begin = h.editor.beginImeSession(ce::ImeMutationModel::COMMAND);
  REQUIRE(ro_begin.result_code == ce::ImeResultCode::READ_ONLY);
  REQUIRE(ro_begin.session_id == 0);

  // 2. Writable editor starts a COMMAND session; duplicate begin returns REJECTED.
  h.editor.setReadOnly(false);
  const ce::ImeState session = h.editor.beginImeSession(ce::ImeMutationModel::COMMAND);
  REQUIRE(session.result_code == ce::ImeResultCode::OK);
  REQUIRE(session.session_id > 0);
  REQUIRE(h.editor.beginImeSession(ce::ImeMutationModel::COMMAND).result_code == ce::ImeResultCode::REJECTED);

  // 3. Mismatched session_id returns SESSION_MISMATCH across all session APIs.
  const uint64_t bad_sid = session.session_id + 99;
  REQUIRE(h.editor.getImeState(bad_sid).result_code == ce::ImeResultCode::SESSION_MISMATCH);
  REQUIRE(h.editor.getImeContext(bad_sid, ce::ImeTextSource::EDITING, 0, 5).result_code ==
          ce::ImeResultCode::SESSION_MISMATCH);
  {
    ce::ImeCommand cmd;
    cmd.kind = ce::ImeCommandKind::COMMIT_TEXT;
    cmd.text = "x";
    REQUIRE(h.editor.applyImeCommands({bad_sid, {cmd}}).ime_state.result_code == ce::ImeResultCode::SESSION_MISMATCH);
  }
  {
    ce::ImeTextUpdateStep step;
    step.old_text = "hello world";
    step.patch_range = noneRange();
    step.selection_after = bufSelection(0, 0);
    step.composition_after = noneRange();
    REQUIRE(h.editor.applyImeTextUpdates({bad_sid, 1, {step}}).ime_state.result_code ==
            ce::ImeResultCode::SESSION_MISMATCH);
  }
  REQUIRE(h.editor.endImeSession(bad_sid).ime_state.result_code == ce::ImeResultCode::SESSION_MISMATCH);

  // 4. Malformed context queries return REJECTED without closing the session.
  REQUIRE(h.editor.getImeContext(session.session_id, ce::ImeTextSource::EDITING_BUFFER, 0, -1).result_code ==
          ce::ImeResultCode::REJECTED);
  REQUIRE(h.editor.getImeContext(session.session_id, ce::ImeTextSource::EDITING, -1, 4).result_code ==
          ce::ImeResultCode::REJECTED);
  REQUIRE(h.editor.getImeState(session.session_id).result_code == ce::ImeResultCode::OK);

  // Cross-model mutation rejects, closes the session, and requests RESTART_SESSION.
  {
    ce::ImeTextUpdateStep step;
    step.old_text = "hello world";
    step.patch_range = noneRange();
    step.selection_after = bufSelection(0, 0);
    step.composition_after = noneRange();
    const auto cross = h.editor.applyImeTextUpdates({session.session_id, 1, {step}});
    REQUIRE(cross.ime_state.result_code == ce::ImeResultCode::REJECTED);
    REQUIRE(cross.ime_host_action == ce::ImeHostAction::RESTART_SESSION);
    REQUIRE(h.editor.getImeState(session.session_id).result_code == ce::ImeResultCode::SESSION_MISMATCH);
  }

  // 5. Re-open COMMAND session; switching to read-only while composing settles composition and requests CLOSE_SESSION.
  const ce::ImeState session2 = h.editor.beginImeSession(ce::ImeMutationModel::COMMAND);
  REQUIRE(session2.result_code == ce::ImeResultCode::OK);
  ce::ImeCommand compose;
  compose.kind = ce::ImeCommandKind::UPDATE_COMPOSITION;
  compose.text = "ni";
  REQUIRE(h.editor.applyImeCommands({session2.session_id, {compose}}).ime_state.result_code == ce::ImeResultCode::OK);
  REQUIRE(h.editor.hasComposition());

  const ce::EditorActionResult ro_mid = h.editor.setReadOnly(true);
  REQUIRE_FALSE(h.editor.hasComposition());
  REQUIRE(ro_mid.ime_host_action == ce::ImeHostAction::CLOSE_SESSION);
  REQUIRE(h.doc->getU8Text() == "nihello world");
  // Subsequent use of old session returns SESSION_MISMATCH.
  REQUIRE(h.editor.getImeState(session2.session_id).result_code == ce::ImeResultCode::SESSION_MISMATCH);

  // 6. Calling applyImeCommands on a TEXT_UPDATE session returns REJECTED and closes session;
  //    EDITING_BUFFER query requires start == 0 && length == -1.
  h.editor.setReadOnly(false);
  const ce::ImeState tu_session = h.editor.beginImeSession(ce::ImeMutationModel::TEXT_UPDATE);
  REQUIRE(tu_session.result_code == ce::ImeResultCode::OK);
  REQUIRE(h.editor.getImeContext(tu_session.session_id, ce::ImeTextSource::EDITING_BUFFER, 1, -1).result_code ==
          ce::ImeResultCode::REJECTED);
  {
    ce::ImeCommand cmd;
    cmd.kind = ce::ImeCommandKind::COMMIT_TEXT;
    cmd.text = "z";
    const auto cross_tu = h.editor.applyImeCommands({tu_session.session_id, {cmd}});
    REQUIRE(cross_tu.ime_state.result_code == ce::ImeResultCode::REJECTED);
    REQUIRE(cross_tu.ime_host_action == ce::ImeHostAction::RESTART_SESSION);
  }
  REQUIRE(h.editor.getImeState(tu_session.session_id).result_code == ce::ImeResultCode::SESSION_MISMATCH);
}

TEST_CASE("IME edits retain offscreen wraps and folds while updating inline decorations", "[core][ime][layout]") {
  ImeHarness h(std::string(900, 'x') + std::string(100, '\n') + "end");
  h.editor.setWrapMode(ce::WrapMode::CHAR_BREAK);
  h.editor.setFoldRegions({{30, 40, true}});
  h.editor.buildRenderModel(h.model);
  const auto row = h.editor.getPositionScreenRect({0, 0}).height;
  REQUIRE(h.editor.getPositionScreenRect({1, 0}).y > 10 * row);
  h.editor.gotoPosition(100, 0);
  h.editor.buildRenderModel(h.model);
  const auto before = h.editor.getScrollMetrics();
  const auto session = h.editor.beginImeSession(ce::ImeMutationModel::COMMAND);
  ce::ImeCommand cmd;
  cmd.kind = ce::ImeCommandKind::UPDATE_COMPOSITION;
  cmd.text = "ni";
  REQUIRE(h.editor.applyImeCommands({session.session_id, {cmd}}).handled);
  REQUIRE(h.editor.hasComposition());
  h.editor.setLineLinks(100, {{2, 3, "url"}});
  h.editor.setLineInlayHints(100, {ce::InlayHint::Text(2, "hint")});
  h.editor.buildRenderModel(h.model);
  CHECK(h.editor.getScrollMetrics().content_height == Catch::Approx(before.content_height));
  CHECK(h.editor.getScrollMetrics().scroll_y == Catch::Approx(before.scroll_y));
  CHECK_FALSE(h.editor.isLineVisible(35));
  CHECK(h.editor.getLinkTargetAt(100, 2) == "url");
  cmd.kind = ce::ImeCommandKind::CANCEL_COMPOSITION;
  cmd.text.clear();
  REQUIRE(h.editor.applyImeCommands({session.session_id, {cmd}}).handled);
  h.editor.buildRenderModel(h.model);
  CHECK(h.doc->getLineU8Text(100) == "end");
  CHECK(h.editor.getScrollMetrics().content_height == Catch::Approx(before.content_height));
  CHECK_FALSE(h.editor.isLineVisible(35));
}

TEST_CASE("IME rejects a composition boundary inside a new CRLF before changing text", "[core][ime][eol]") {
  ImeHarness h("a\rb");
  h.editor.setCursorPosition({1, 0});
  const auto session = h.editor.beginImeSession(ce::ImeMutationModel::COMMAND);
  ce::ImeCommand command;
  command.kind = ce::ImeCommandKind::UPDATE_COMPOSITION;
  command.text = "\n";
  const auto result = h.editor.applyImeCommands({session.session_id, {command}});
  CHECK(result.ime_state.result_code == ce::ImeResultCode::REJECTED);
  CHECK(result.text_changes.empty());
  CHECK_FALSE(h.editor.hasComposition());
  CHECK_FALSE(h.editor.canUndo());
  CHECK(h.doc->getU8Text() == "a\rb");
}

TEST_CASE("EditorCore IME COMMAND model covers composition sources, undo/edit settlement, and DELETE_SURROUNDING",
          "[core][ime][command]") {
  SECTION("COMMITTED vs EDITING sources during composition, cancel, external edit, and undo interruption") {
    ImeHarness h("alpha beta");
    h.editor.setCursorPosition({0, 6});
    h.editor.insertText("X");
    REQUIRE(h.doc->getU8Text() == "alpha Xbeta");
    REQUIRE(h.editor.canUndo());

    const ce::ImeState s = h.editor.beginImeSession(ce::ImeMutationModel::COMMAND);
    REQUIRE(s.result_code == ce::ImeResultCode::OK);

    ce::ImeCommand comp;
    comp.kind = ce::ImeCommandKind::UPDATE_COMPOSITION;
    comp.text = "nihao";
    REQUIRE(h.editor.applyImeCommands({s.session_id, {comp}}).ime_state.result_code == ce::ImeResultCode::OK);
    REQUIRE(h.editor.hasComposition());

    // EDITING includes composing text; COMMITTED excludes composing text.
    const ce::ImeTextContext editing_ctx =
        h.editor.getImeContext(s.session_id, ce::ImeTextSource::EDITING, 0, -1);
    const ce::ImeTextContext committed_ctx =
        h.editor.getImeContext(s.session_id, ce::ImeTextSource::COMMITTED, 0, -1);
    REQUIRE(editing_ctx.result_code == ce::ImeResultCode::OK);
    REQUIRE(committed_ctx.result_code == ce::ImeResultCode::OK);
    REQUIRE(editing_ctx.text == "alpha Xnihaobeta");
    REQUIRE(committed_ctx.text == "alpha Xbeta");
    REQUIRE(editing_ctx.total_length_utf16 == committed_ctx.total_length_utf16 + 5);

    // Undo during owned composition cancels only the composition, preserving prior committed "X".
    h.editor.undo();
    REQUIRE_FALSE(h.editor.hasComposition());
    REQUIRE(h.doc->getU8Text() == "alpha Xbeta");

    // Re-compose then CANCEL_COMPOSITION explicitly restores pre-composition text.
    REQUIRE(h.editor.applyImeCommands({s.session_id, {comp}}).ime_state.result_code == ce::ImeResultCode::OK);
    REQUIRE(h.doc->getU8Text() == "alpha Xnihaobeta");
    ce::ImeCommand cancel;
    cancel.kind = ce::ImeCommandKind::CANCEL_COMPOSITION;
    REQUIRE(h.editor.applyImeCommands({s.session_id, {cancel}}).ime_state.result_code == ce::ImeResultCode::OK);
    REQUIRE_FALSE(h.editor.hasComposition());
    REQUIRE(h.doc->getU8Text() == "alpha Xbeta");

    // Re-compose then external insertText finishes composition before inserting.
    REQUIRE(h.editor.applyImeCommands({s.session_id, {comp}}).ime_state.result_code == ce::ImeResultCode::OK);
    h.editor.insertText("!");
    REQUIRE_FALSE(h.editor.hasComposition());
    REQUIRE(h.doc->getU8Text() == "alpha Xnihao!beta");

    REQUIRE(h.editor.endImeSession(s.session_id).ime_state.result_code == ce::ImeResultCode::OK);
  }

  SECTION("DELETE_SURROUNDING with UNICODE_CODE_POINT vs UTF16_CODE_UNIT on normal and ultra-long lines") {
    // 1. Normal multi-line document with 4-byte emoji (2 UTF-16 code units).
    // Line 0: "ab" + U+1F600 + "cd" + U+1F600 + "ef"  (UTF-16 cols: 0:'a',1:'b',2-3:emoji,4:'c',5:'d',6-7:emoji,8:'e',9:'f')
    ImeHarness h("ab\xF0\x9F\x98\x80" "cd\xF0\x9F\x98\x80" "ef\nnext");
    const ce::ImeState s = h.editor.beginImeSession(ce::ImeMutationModel::COMMAND);
    REQUIRE(s.result_code == ce::ImeResultCode::OK);

    // Place caret right after first emoji (col 4) and delete 1 UNICODE_CODE_POINT before -> deletes whole emoji.
    h.editor.setCursorPosition({0, 4});
    ce::ImeCommand del_cp_before;
    del_cp_before.kind = ce::ImeCommandKind::DELETE_SURROUNDING;
    del_cp_before.delete_before = 1;
    del_cp_before.delete_after = 0;
    del_cp_before.text_unit = ce::ImeTextUnit::UNICODE_CODE_POINT;
    REQUIRE(h.editor.applyImeCommands({s.session_id, {del_cp_before}}).ime_state.result_code == ce::ImeResultCode::OK);
    REQUIRE(h.doc->getLineU8Text(0) == "abcd\xF0\x9F\x98\x80" "ef");

    // Place caret right before remaining emoji (col 4) and delete 1 UNICODE_CODE_POINT after -> deletes whole emoji.
    h.editor.setCursorPosition({0, 4});
    ce::ImeCommand del_cp_after;
    del_cp_after.kind = ce::ImeCommandKind::DELETE_SURROUNDING;
    del_cp_after.delete_before = 0;
    del_cp_after.delete_after = 1;
    del_cp_after.text_unit = ce::ImeTextUnit::UNICODE_CODE_POINT;
    REQUIRE(h.editor.applyImeCommands({s.session_id, {del_cp_after}}).ime_state.result_code == ce::ImeResultCode::OK);
    REQUIRE(h.doc->getLineU8Text(0) == "abcdef");

    // Cross-line delete_before from start of line 1 merges lines cleanly.
    h.editor.setCursorPosition({1, 0});
    ce::ImeCommand del_cross;
    del_cross.kind = ce::ImeCommandKind::DELETE_SURROUNDING;
    del_cross.delete_before = 2;  // newline + 'f'
    del_cross.delete_after = 1;   // 'n'
    del_cross.text_unit = ce::ImeTextUnit::UNICODE_CODE_POINT;
    REQUIRE(h.editor.applyImeCommands({s.session_id, {del_cross}}).ime_state.result_code == ce::ImeResultCode::OK);
    REQUIRE(h.doc->getU8Text() == "abcdeext");
    REQUIRE(h.editor.endImeSession(s.session_id).ime_state.result_code == ce::ImeResultCode::OK);

    // 2. Ultra-long line (> 4096 cols) exercises the O(1) 2-unit surrogate slice fast path in deletionRangesForCaret.
    std::string long_line(20'000, 'a');
    // Insert two 4-byte emojis at byte offsets 10000 and 10006 (ASCII before 10000 so UTF-16 col == byte offset).
    // Layout around col 10000: [9999:'a'][10000..10001:emoji1][10002:'X'][10003:'Y'][10004..10005:emoji2][10006:'Z']
    long_line.replace(10'000, 9, "\xF0\x9F\x98\x80XY\xF0\x9F\x98\x80Z");
    ImeHarness lh(std::move(long_line));
    const ce::ImeState ls = lh.editor.beginImeSession(ce::ImeMutationModel::COMMAND);
    REQUIRE(ls.result_code == ce::ImeResultCode::OK);

    // Caret at col 10002 (right after emoji1): delete 1 code point before + 1 code point after ('X').
    lh.editor.setCursorPosition({0, 10'002});
    ce::ImeCommand long_del_cp;
    long_del_cp.kind = ce::ImeCommandKind::DELETE_SURROUNDING;
    long_del_cp.delete_before = 1;
    long_del_cp.delete_after = 1;
    long_del_cp.text_unit = ce::ImeTextUnit::UNICODE_CODE_POINT;
    const auto t0 = std::chrono::steady_clock::now();
    REQUIRE(lh.editor.applyImeCommands({ls.session_id, {long_del_cp}}).ime_state.result_code == ce::ImeResultCode::OK);
    REQUIRE(lh.editor.getCursorPosition() == ce::TextPosition{0, 10'000});
    REQUIRE(lh.doc->getLineSliceU8(0, 9'999, 6) == "aY\xF0\x9F\x98\x80Za");
    // Remaining around col 10000: 'Y' + emoji2 + 'Z'. Now caret is at 10000; delete 2 code points after ('Y' + emoji2).
    ce::ImeCommand long_del_after;
    long_del_after.kind = ce::ImeCommandKind::DELETE_SURROUNDING;
    long_del_after.delete_before = 0;
    long_del_after.delete_after = 2;
    long_del_after.text_unit = ce::ImeTextUnit::UNICODE_CODE_POINT;
    REQUIRE(lh.editor.applyImeCommands({ls.session_id, {long_del_after}}).ime_state.result_code ==
            ce::ImeResultCode::OK);
    REQUIRE(lh.editor.getCursorPosition() == ce::TextPosition{0, 10'000});
    REQUIRE(lh.doc->getLineSliceU8(0, 9'999, 3) == "aZa");
    // Verify UTF16_CODE_UNIT also works on ultra-long line (delete 1 ASCII before and 1 ('Z') after).
    ce::ImeCommand long_del_u16;
    long_del_u16.kind = ce::ImeCommandKind::DELETE_SURROUNDING;
    long_del_u16.delete_before = 1;
    long_del_u16.delete_after = 1;
    long_del_u16.text_unit = ce::ImeTextUnit::UTF16_CODE_UNIT;
    REQUIRE(lh.editor.applyImeCommands({ls.session_id, {long_del_u16}}).ime_state.result_code == ce::ImeResultCode::OK);
    const double elapsed_ms =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();

    REQUIRE(lh.editor.getCursorPosition() == ce::TextPosition{0, 9'999});
    REQUIRE(lh.doc->getU8Text() == std::string(19'990, 'a'));
    REQUIRE(elapsed_ms < 50.0);
    REQUIRE(lh.editor.endImeSession(ls.session_id).ime_state.result_code == ce::ImeResultCode::OK);
  }
}

TEST_CASE("EditorCore IME TEXT_UPDATE model covers composition, revision mismatch, guard-zone RESTART_SESSION, and external edits",
          "[core][ime][text_update]") {
  SECTION("Normal composition -> update -> commit, stale revision rejection, and old_text / surrogate validation") {
    ImeHarness h("ab\xF0\x9F\x98\x80z");  // UTF-16: 0:'a', 1:'b', 2-3:emoji, 4:'z'
    h.editor.setCursorPosition({0, 2});

    const ce::ImeState s0 = h.editor.beginImeSession(ce::ImeMutationModel::TEXT_UPDATE);
    REQUIRE(s0.result_code == ce::ImeResultCode::OK);
    REQUIRE(s0.state_revision == 1);

    const ce::ImeTextContext buf0 = h.editor.getImeContext(s0.session_id, ce::ImeTextSource::EDITING_BUFFER, 0, -1);
    REQUIRE(buf0.result_code == ce::ImeResultCode::OK);
    REQUIRE(buf0.text == "ab\xF0\x9F\x98\x80z");

    // Wrong expected_state_revision is REJECTED, leaves document untouched, and requests RESTART_SESSION.
    {
      ce::ImeTextUpdateStep step;
      step.old_text = buf0.text;
      step.patch_range = bufRange(2, 2);
      step.replacement_text = "n";
      step.selection_after = bufSelection(3, 3);
      step.composition_after = bufRange(2, 3);
      const auto bad_rev = h.editor.applyImeTextUpdates({s0.session_id, s0.state_revision + 1, {step}});
      REQUIRE(bad_rev.ime_state.result_code == ce::ImeResultCode::REJECTED);
      REQUIRE(bad_rev.ime_host_action == ce::ImeHostAction::RESTART_SESSION);
      REQUIRE(h.doc->getU8Text() == "ab\xF0\x9F\x98\x80z");
      REQUIRE(h.editor.getImeState(s0.session_id).result_code == ce::ImeResultCode::SESSION_MISMATCH);
    }

    // Stale old_text is REJECTED and requests RESTART_SESSION.
    {
      const ce::ImeState s_old = h.editor.beginImeSession(ce::ImeMutationModel::TEXT_UPDATE);
      REQUIRE(s_old.result_code == ce::ImeResultCode::OK);
      ce::ImeTextUpdateStep step;
      step.old_text = "wrong";
      step.patch_range = bufRange(2, 2);
      step.replacement_text = "n";
      step.selection_after = bufSelection(3, 3);
      step.composition_after = bufRange(2, 3);
      const auto bad_old = h.editor.applyImeTextUpdates({s_old.session_id, s_old.state_revision, {step}});
      REQUIRE(bad_old.ime_state.result_code == ce::ImeResultCode::REJECTED);
      REQUIRE(bad_old.ime_host_action == ce::ImeHostAction::RESTART_SESSION);
    }

    // Patching into the middle of a UTF-16 surrogate pair (offset 3) is REJECTED and requests RESTART_SESSION.
    {
      const ce::ImeState s_surr = h.editor.beginImeSession(ce::ImeMutationModel::TEXT_UPDATE);
      REQUIRE(s_surr.result_code == ce::ImeResultCode::OK);
      ce::ImeTextUpdateStep step;
      step.old_text = buf0.text;
      step.patch_range = bufRange(3, 3);
      step.replacement_text = "x";
      step.selection_after = bufSelection(4, 4);
      step.composition_after = noneRange();
      const auto bad_surr = h.editor.applyImeTextUpdates({s_surr.session_id, s_surr.state_revision, {step}});
      REQUIRE(bad_surr.ime_state.result_code == ce::ImeResultCode::REJECTED);
      REQUIRE(bad_surr.ime_host_action == ce::ImeHostAction::RESTART_SESSION);
    }

    // Restart clean session and run valid composition start -> commit -> undo.
    const ce::ImeState s_ok = h.editor.beginImeSession(ce::ImeMutationModel::TEXT_UPDATE);
    REQUIRE(s_ok.result_code == ce::ImeResultCode::OK);
    REQUIRE(s_ok.state_revision == 1);

    ce::ImeTextUpdateStep s1_step;
    s1_step.old_text = buf0.text;
    s1_step.patch_range = bufRange(2, 2);
    s1_step.replacement_text = "ni";
    s1_step.selection_after = bufSelection(4, 4);
    s1_step.composition_after = bufRange(2, 4);
    const auto r1 = h.editor.applyImeTextUpdates({s_ok.session_id, 1, {s1_step}});
    REQUIRE(r1.ime_state.result_code == ce::ImeResultCode::OK);
    REQUIRE(r1.ime_state.state_revision == 2);
    REQUIRE(r1.ime_host_action == ce::ImeHostAction::NONE);
    REQUIRE(h.editor.hasComposition());
    REQUIRE(h.doc->getU8Text() == "abni\xF0\x9F\x98\x80z");

    // Valid commit: replace composing range [2, 4) with "OK" and clear composition.
    ce::ImeTextUpdateStep s2_step;
    s2_step.old_text = "abni\xF0\x9F\x98\x80z";
    s2_step.patch_range = bufRange(2, 4);
    s2_step.replacement_text = "OK";
    s2_step.selection_after = bufSelection(4, 4);
    s2_step.composition_after = noneRange();
    const auto r2 = h.editor.applyImeTextUpdates({s_ok.session_id, 2, {s2_step}});
    REQUIRE(r2.ime_state.result_code == ce::ImeResultCode::OK);
    REQUIRE(r2.ime_state.state_revision == 3);
    REQUIRE_FALSE(h.editor.hasComposition());
    REQUIRE(h.doc->getU8Text() == "abOK\xF0\x9F\x98\x80z");

    // Undo reverts the committed IME edit as a single step and refreshes the TEXT_UPDATE buffer via SYNC_EDITING_STATE.
    const auto undone = h.editor.undo();
    REQUIRE(h.doc->getU8Text() == "ab\xF0\x9F\x98\x80z");
    REQUIRE(undone.ime_host_action == ce::ImeHostAction::SYNC_EDITING_STATE);
    REQUIRE(undone.ime_state.session_id == s_ok.session_id);
    REQUIRE(undone.ime_state.state_revision == 4);
    REQUIRE(h.editor.getImeContext(s_ok.session_id, ce::ImeTextSource::EDITING_BUFFER, 0, -1).text ==
            "ab\xF0\x9F\x98\x80z");
    REQUIRE(h.editor.endImeSession(s_ok.session_id).ime_state.result_code == ce::ImeResultCode::OK);
  }

  SECTION("Windowed EDITING_BUFFER (>8 KB doc) stays in-place inside safe interior and triggers RESTART_SESSION in guard zone") {
    std::string big_doc(12'000, 'm');
    ImeHarness h(std::move(big_doc));
    h.editor.setCursorPosition({0, 6'000});

    const ce::ImeState s = h.editor.beginImeSession(ce::ImeMutationModel::TEXT_UPDATE);
    REQUIRE(s.result_code == ce::ImeResultCode::OK);

    const ce::ImeTextContext buf = h.editor.getImeContext(s.session_id, ce::ImeTextSource::EDITING_BUFFER, 0, -1);
    REQUIRE(buf.result_code == ce::ImeResultCode::OK);
    const int64_t buf_len = static_cast<int64_t>(ce::StrUtil::utf16Length(buf.text));
    REQUIRE(buf_len > 200);
    REQUIRE(buf_len < 12'000);
    REQUIRE(buf.selection.active_utf16 > 64);
    REQUIRE(buf.selection.active_utf16 < buf_len - 64);

    // 1. Edit in safe center of buffer succeeds in-place without restarting session.
    const int64_t mid = buf.selection.active_utf16;
    ce::ImeTextUpdateStep safe_step;
    safe_step.old_text = buf.text;
    safe_step.patch_range = bufRange(mid, mid);
    safe_step.replacement_text = "Q";
    safe_step.selection_after = bufSelection(mid + 1, mid + 1);
    safe_step.composition_after = noneRange();
    const auto safe_res = h.editor.applyImeTextUpdates({s.session_id, s.state_revision, {safe_step}});
    REQUIRE(safe_res.ime_state.result_code == ce::ImeResultCode::OK);
    REQUIRE(safe_res.ime_host_action == ce::ImeHostAction::NONE);
    REQUIRE(safe_res.ime_state.state_revision == s.state_revision + 1);

    // 2. Moving caret into left guard zone (offset <= 64 with hidden_left) requests RESTART_SESSION.
    const ce::ImeTextContext buf_after =
        h.editor.getImeContext(s.session_id, ce::ImeTextSource::EDITING_BUFFER, 0, -1);
    ce::ImeTextUpdateStep guard_step;
    guard_step.old_text = buf_after.text;
    guard_step.patch_range = noneRange();
    guard_step.selection_after = bufSelection(10, 10);
    guard_step.composition_after = noneRange();
    const auto guard_res =
        h.editor.applyImeTextUpdates({s.session_id, safe_res.ime_state.state_revision, {guard_step}});
    REQUIRE(guard_res.ime_state.result_code == ce::ImeResultCode::OK);
    REQUIRE(guard_res.ime_host_action == ce::ImeHostAction::RESTART_SESSION);
    // Session was closed to force host re-centering; re-opening succeeds with fresh revision.
    REQUIRE(h.editor.getImeState(s.session_id).result_code == ce::ImeResultCode::SESSION_MISMATCH);
    const ce::ImeState restarted = h.editor.beginImeSession(ce::ImeMutationModel::TEXT_UPDATE);
    REQUIRE(restarted.result_code == ce::ImeResultCode::OK);
    REQUIRE(restarted.session_id != s.session_id);
    REQUIRE(h.editor.endImeSession(restarted.session_id).ime_state.result_code == ce::ImeResultCode::OK);
  }
}
