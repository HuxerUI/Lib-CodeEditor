#include <catch2/catch_amalgamated.hpp>

#include "core_test_support.h"
#include "core/document.h"
#include "core/editor_core.h"
#include "core/keymap.h"
#include "core/line_height_tree.h"
#include "core/sparse_line_tree.hpp"
#include "core/utility.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <iterator>
#include <map>
#include <random>
#include <stdexcept>
#include <string_view>
#include <thread>

namespace ce = huxerui::codeeditor;

using codeeditor_test::FixedWidthMeasurer;
using codeeditor_test::ReferenceByteOffset;

TEST_CASE("Core UTF-8 and UTF-16 codec handles ASCII, CJK, emoji, and invalid bytes", "[core][unicode]") {
  const std::string utf8 = "Hello \xE4\xB8\x96\xE7\x95\x8C \xF0\x9F\x99\x82!";
  REQUIRE(ce::StrUtil::utf16Length(utf8) == 12);

  ce::U16String u16;
  ce::StrUtil::convertUTF8ToUTF16(utf8, u16);
  REQUIRE(u16.size() == 12);

  std::string roundtrip;
  ce::StrUtil::convertUTF16ToUTF8(u16, roundtrip);
  REQUIRE(roundtrip == utf8);

  // Invalid byte sequence decodes safely to U+FFFD replacement char.
  const std::string invalid = "a\xFF" "b";
  ce::U16String invalid_u16;
  ce::StrUtil::convertUTF8ToUTF16(invalid, invalid_u16);
  REQUIRE(invalid_u16.size() == 3);
  REQUIRE(static_cast<uint16_t>(invalid_u16[1]) == 0xFFFDu);
}

TEST_CASE("UTF-16 length respects unaligned slices and truncated UTF-8", "[core][unicode]") {
  alignas(8) constexpr char text[] = "!0123456\0abcdef\r\n\xF0\x9F\x99\x82";
  constexpr size_t ascii_length = 16;
  for (size_t length = 0; length <= ascii_length + 4; ++length) {
    CAPTURE(length);
    // The four-byte emoji is still present in memory even when the slice ends inside it.
    const bool full_emoji = length == ascii_length + 4;
    const bool expected_valid = length <= ascii_length || full_emoji;
    bool valid = !expected_valid;
    CHECK(ce::StrUtil::utf16Length(text + 1, length, &valid) == (full_emoji ? ascii_length + 2 : length));
    CHECK(valid == expected_valid);
  }
}

TEST_CASE("UTF-16 length preserves mixed and malformed text across ASCII runs", "[core][unicode]") {
  for (size_t prefix = 8; prefix < 16; ++prefix) {
    CAPTURE(prefix);
    const std::string text = std::string(prefix, 'a') + "\xC3\xA9\xE4\xB8\xAD\xF0\x9F\x99\x82" + std::string(17, 'b');
    bool valid = false;
    const size_t units = prefix + 4 + 17;
    CHECK(ce::StrUtil::utf16Length(text.data(), text.size(), &valid) == units);
    CHECK(valid);

    const std::string malformed = std::string(prefix, 'x') + "\xED\xA0\x80" + text;
    CHECK(ce::StrUtil::utf16Length(malformed.data(), malformed.size(), &valid) == prefix + 3 + units);
    CHECK_FALSE(valid);
  }
}

TEST_CASE("Core CoreDocument preserves offsets and edits", "[core][document]") {
  auto verify = [](ce::CoreDocument& doc) {
    REQUIRE(doc.getLineCount() == 3);
    REQUIRE(doc.getU8Text() == "alpha\nbeta\ngamma");
    REQUIRE(doc.getCharIndexFromPosition({1, 2}) == 8);
    REQUIRE(doc.getPositionFromCharIndex(8) == ce::TextPosition{1, 2});

    doc.replaceU8Text({{1, 0}, {1, 4}}, "BETA\nDELTA");
    REQUIRE(doc.getLineCount() == 4);
    REQUIRE(doc.getU8Text() == "alpha\nBETA\nDELTA\ngamma");
  };

  ce::CoreDocument line_doc("alpha\nbeta\ngamma");
  verify(line_doc);

  auto text = std::make_shared<std::string>("alpha\nbeta\ngamma");
  ce::CoreDocument piece_doc(ce::TextBufferPage{text->data(), text->size(), text});
  text.reset();
  verify(piece_doc);
}

TEST_CASE("Core KeyMap directly exports default bindings and resolves multi-chord sequences", "[core][keymap]") {
  const auto km = ce::KeyMap::createDefault();
  const auto bindings = km.getBindings();
  REQUIRE(bindings.size() >= 30);

  bool found_copy = false;
  bool found_undo = false;
  for (const auto& binding : bindings) {
    if (binding.first == ce::KeyChord{ce::KeyModifier::CTRL, ce::KeyCode::C} &&
        binding.command == static_cast<ce::EditorCommandId>(ce::EditorBuiltinCommand::COPY)) {
      found_copy = true;
    }
    if (binding.first == ce::KeyChord{ce::KeyModifier::CTRL, ce::KeyCode::Z} &&
        binding.command == static_cast<ce::EditorCommandId>(ce::EditorBuiltinCommand::UNDO)) {
      found_undo = true;
    }
  }
  REQUIRE(found_copy);
  REQUIRE(found_undo);

  ce::KeyMap custom = ce::KeyMap::createDefault();
  constexpr ce::EditorCommandId kChordCmd = ce::EDITOR_BUILTIN_COMMAND_MAX + 7;
  custom.addBinding({{ce::KeyModifier::CTRL, ce::KeyCode::K}, {ce::KeyModifier::CTRL, ce::KeyCode::C}, kChordCmd});
  ce::KeyResolver resolver(2000);
  resolver.setKeyMap(std::move(custom));

  const auto first = resolver.resolve({ce::KeyModifier::CTRL, ce::KeyCode::K});
  REQUIRE(first.status == ce::ResolveStatus::PENDING);
  REQUIRE(resolver.isPending());

  const auto second = resolver.resolve({ce::KeyModifier::CTRL, ce::KeyCode::C});
  REQUIRE(second.status == ce::ResolveStatus::MATCHED);
  REQUIRE(second.command == kChordCmd);
  REQUIRE_FALSE(resolver.isPending());
}

TEST_CASE("Core batch edits reject conflicts and apply valid edits atomically with Undo/Redo", "[core][edit]") {
  auto measurer = std::make_shared<FixedWidthMeasurer>();
  ce::EditorCore editor(measurer, ce::CoreOptions{});
  editor.setViewport({400.0F, 240.0F});
  auto doc = std::make_shared<ce::CoreDocument>("one two three");
  editor.loadDocument(doc);

  // Overlapping edits must be rejected without modifying the document.
  const auto rejected = editor.applyTextEdits({
      {{{0, 0}, {0, 5}}, "X"},
      {{{0, 3}, {0, 7}}, "Y"},
  });
  REQUIRE_FALSE(rejected.handled);
  REQUIRE(doc->getU8Text() == "one two three");

  // Non-overlapping edits apply in one undoable transaction.
  const auto applied = editor.applyTextEdits({
      {{{0, 0}, {0, 3}}, "ONE"},
      {{{0, 8}, {0, 13}}, "THREE"},
  });
  REQUIRE(applied.handled);
  REQUIRE(doc->getU8Text() == "ONE two THREE");
  REQUIRE(editor.canUndo());

  REQUIRE(editor.undo().handled);
  REQUIRE(doc->getU8Text() == "one two three");
  REQUIRE(editor.canRedo());

  REQUIRE(editor.redo().handled);
  REQUIRE(doc->getU8Text() == "ONE two THREE");
}

TEST_CASE("An out-of-bounds edit rejects the entire document batch", "[core][document][edit]") {
  ce::CoreDocument doc("one\r\ntwo\nthree");
  const auto before = doc.createSnapshot();
  const auto end = GENERATE(ce::TextPosition{1, 4}, ce::TextPosition{3, 0});
  CAPTURE(end.line, end.column);
  const ce::Vector<ce::TextEdit> edits{
      {{{0, 0}, {0, 3}}, "ONE"},
      {{{1, 0}, end}, "bad"},
  };
  REQUIRE_THROWS_AS(doc.replaceU8TextBatch(edits), std::out_of_range);
  CHECK(doc.getU8Text() == "one\r\ntwo\nthree");
  CHECK(doc.getU8Text() == before.getU8Text());
  CHECK(doc.verifyInvariants());
}

TEST_CASE("Splitting a surrogate pair rejects the entire document batch", "[core][document][edit]") {
  const std::string original = "first\na\xF0\x9F\x99\x82z\nlast";
  ce::CoreDocument doc(original);
  const auto invalid = GENERATE(ce::TextRange{{1, 2}, {1, 2}}, ce::TextRange{{1, 1}, {1, 2}},
                                ce::TextRange{{1, 2}, {1, 3}});
  CAPTURE(invalid.start.column, invalid.end.column);
  const ce::Vector<ce::TextEdit> edits{
      {{{0, 0}, {0, 5}}, "FIRST"},
      {{{2, 0}, {2, 4}}, "LAST"},
      {invalid, "bad"},
  };
  REQUIRE_THROWS_AS(doc.replaceU8TextBatch(edits), std::invalid_argument);
  CHECK(doc.getU8Text() == original);
  CHECK(doc.verifyInvariants());
}

TEST_CASE("Shuffled batches match a string reference through Undo and Redo", "[core][edit][undo]") {
  std::mt19937 rng(0xC0DE1234U);
  constexpr std::size_t pairs = 6;
  const std::uint32_t columns[]{0, 1, 3, 4, 5};
  const std::string replacements[]{"X", "", "\xE4\xB8\xAD\nnext", "Q\r\n\xF0\x9F\x99\x82"};
  std::string original;
  for (std::size_t i = 0; i < pairs; ++i) {
    original += "a\xF0\x9F\x99\x82" "bc\r\ndefg\n";
  }
  ce::EditorCore editor(std::make_shared<FixedWidthMeasurer>(), ce::CoreOptions{});
  editor.setViewport({400.0F, 240.0F});
  for (int trial = 0; trial < 64; ++trial) {
    CAPTURE(trial);
    auto doc = std::make_shared<ce::CoreDocument>(original);
    editor.loadDocument(doc);
    ce::Vector<ce::TextEdit> edits;
    std::string expected;
    std::size_t consumed = 0;
    // Each pair of lines owns one edit, so even multiline replacements cannot overlap.
    for (std::size_t line = 0; line < pairs * 2; line += 2) {
      const auto start = rng() % std::size(columns);
      const ce::TextPosition from{line, columns[start]};
      const ce::TextPosition to = rng() % 2
          ? ce::TextPosition{line + 1, static_cast<std::uint32_t>(rng() % 5)}
          : ce::TextPosition{line, columns[start + rng() % (std::size(columns) - start)]};
      auto replacement = replacements[rng() % std::size(replacements)];
      if (from == to && replacement.empty()) {
        replacement = "insert";
      }
      edits.push_back({{from, to}, replacement});
      expected.append(original, consumed, ReferenceByteOffset(original, from) - consumed);
      expected += replacement;
      consumed = ReferenceByteOffset(original, to);
    }
    expected.append(original, consumed);
    std::shuffle(edits.begin(), edits.end(), rng);
    REQUIRE(editor.applyTextEdits(std::move(edits)).handled);
    REQUIRE(doc->getU8Text() == expected);
    REQUIRE(doc->verifyInvariants());
    REQUIRE(editor.undo().handled);
    REQUIRE(doc->getU8Text() == original);
    REQUIRE_FALSE(editor.canUndo());
    REQUIRE(doc->verifyInvariants());
    REQUIRE(editor.redo().handled);
    REQUIRE(doc->getU8Text() == expected);
    REQUIRE(doc->verifyInvariants());
  }
}

TEST_CASE("Core search supports literal, regex, capture replacement, and error reporting", "[core][search]") {
  auto measurer = std::make_shared<FixedWidthMeasurer>();
  ce::EditorCore editor(measurer, ce::CoreOptions{});
  editor.setViewport({400.0F, 240.0F});
  auto doc = std::make_shared<ce::CoreDocument>("foo_1 foo_2 bar_3");
  editor.loadDocument(doc);

  const auto regex_res = editor.search({
      .pattern = "foo_([0-9]+)",
      .options = {.case_sensitive = true, .use_regex = true},
  });
  REQUIRE(regex_res.handled);
  const auto state = editor.getSearchState();
  REQUIRE(state.status == ce::SearchStatus::READY);
  REQUIRE(state.match_count == 2);

  REQUIRE(editor.replaceAllSearchMatches("item_$1").handled);
  REQUIRE(doc->getU8Text() == "item_1 item_2 bar_3");

  // Invalid regex sets FAILED status with error message.
  editor.search({.pattern = "[unclosed", .options = {.use_regex = true}});
  const auto failed = editor.getSearchState();
  REQUIRE(failed.status == ce::SearchStatus::FAILED);
  REQUIRE_FALSE(failed.error_message.empty());
}

TEST_CASE("Core snippet expansion and linked editing navigate tab stops", "[core][snippet]") {
  auto measurer = std::make_shared<FixedWidthMeasurer>();
  ce::EditorCore editor(measurer, ce::CoreOptions{});
  editor.setViewport({400.0F, 240.0F});
  auto doc = std::make_shared<ce::CoreDocument>("");
  editor.loadDocument(doc);

  REQUIRE(editor.insertSnippet("for (int ${1:i} = 0; ${1:i} < ${2:n}; ++${1:i}) { $0 }").handled);
  REQUIRE(editor.isInLinkedEditing());
  REQUIRE(doc->getU8Text() == "for (int i = 0; i < n; ++i) {  }");

  // Editing tab stop 1 updates all linked occurrences simultaneously.
  REQUIRE(editor.insertText("idx").handled);
  REQUIRE(doc->getU8Text() == "for (int idx = 0; idx < n; ++idx) {  }");

  REQUIRE(editor.linkedEditingNextTabStop().handled);
  REQUIRE(editor.insertText("count").handled);
  REQUIRE(doc->getU8Text() == "for (int idx = 0; idx < count; ++idx) {  }");

  // Advance to $0, then one more Tab finishes linked editing.
  REQUIRE(editor.linkedEditingNextTabStop().handled);
  REQUIRE(editor.isInLinkedEditing());
  editor.linkedEditingNextTabStop();
  REQUIRE_FALSE(editor.isInLinkedEditing());
}

TEST_CASE("Core render model materializes UTF-8 runs, string IDs, and reuses capacity", "[core][render]") {
  auto measurer = std::make_shared<FixedWidthMeasurer>();
  ce::EditorCore editor(measurer, ce::CoreOptions{});
  editor.setViewport({400.0F, 240.0F});
  editor.loadDocument(std::make_shared<ce::CoreDocument>("int main() {\n  return 0;\n}\n"));
  editor.setMaxGutterIcons(1);
  editor.setLineGutterIcons(0, {ce::GutterIcon{"breakpoint"}});
  editor.setLineCodeLens(0, {ce::CodeLensItem{0, "action.run", "Run Main"}});
  editor.setLineInlayHints(1, {
      ce::InlayHint::Text(9, ": int"),
      ce::InlayHint::Icon(9, "hint.info"),
      ce::InlayHint::Color(9, static_cast<int32_t>(0xFF2563EB)),
  });

  ce::EditorRenderModel model;
  editor.buildRenderModel(model);

  REQUIRE(measurer->last_icon_id == "hint.info");
  REQUIRE(measurer->last_inlay_utf8 == ": int");
  REQUIRE(model.gutter_icons.size() == 1);
  REQUIRE(model.gutter_icons[0].icon_id == "breakpoint");

  bool found_codelens = false;
  bool found_text_utf8 = false;
  bool found_inlay_text = false;
  bool found_inlay_icon = false;
  bool found_inlay_color = false;
  for (const auto& line : model.lines) {
    for (const auto& run : line.runs) {
      if (run.type == ce::VisualRunType::CODELENS) {
        found_codelens = true;
        REQUIRE(run.command_id == "action.run");
        REQUIRE(run.utf8_text == "Run Main");
      } else if (run.type == ce::VisualRunType::TEXT && run.utf8_text == "int main() {") {
        found_text_utf8 = true;
      } else if (run.type == ce::VisualRunType::INLAY_HINT) {
        if (run.utf8_text == ": int") found_inlay_text = true;
        if (run.icon_id == "hint.info") found_inlay_icon = true;
        if (run.color_value == static_cast<int32_t>(0xFF2563EB)) found_inlay_color = true;
      }
    }
  }
  REQUIRE(found_codelens);
  REQUIRE(found_text_utf8);
  REQUIRE(found_inlay_text);
  REQUIRE(found_inlay_icon);
  REQUIRE(found_inlay_color);

  // Rebuilding into the same render model preserves vector buffer capacity.
  const std::size_t lines_capacity = model.lines.capacity();
  editor.buildRenderModel(model);
  REQUIRE(model.lines.capacity() >= lines_capacity);
}

TEST_CASE("Core hit testing returns distinct string command_id and icon_id", "[core][hittest]") {
  auto measurer = std::make_shared<FixedWidthMeasurer>();
  ce::EditorCore editor(measurer, ce::CoreOptions{});
  editor.setViewport({400.0F, 240.0F});
  editor.loadDocument(std::make_shared<ce::CoreDocument>("class Foo {}\n"));
  editor.setMaxGutterIcons(1);
  editor.setLineGutterIcons(0, {ce::GutterIcon{"class.symbol"}});
  editor.setLineCodeLens(0, {ce::CodeLensItem{0, "cmd.run_foo", "Run"}});

  ce::EditorRenderModel model;
  editor.buildRenderModel(model);

  REQUIRE(model.gutter_icons.size() == 1);
  const auto& gutter_rect = model.gutter_icons[0].rect;
  ce::GestureEvent gutter_down;
  gutter_down.type = ce::EventType::MOUSE_DOWN;
  gutter_down.points.push_back({gutter_rect.x + 4.0F, gutter_rect.y + 4.0F});
  const auto gutter_result = editor.handleGestureEvent(gutter_down);
  ce::GestureEvent gutter_up = gutter_down;
  gutter_up.type = ce::EventType::MOUSE_UP;
  editor.handleGestureEvent(gutter_up);
  REQUIRE(gutter_result.hit_target.type == ce::HitTargetType::GUTTER_ICON);
  REQUIRE(gutter_result.hit_target.icon_id == "class.symbol");
  REQUIRE(gutter_result.hit_target.command_id.empty());

  ce::PointF cl_point{};
  bool have_cl = false;
  for (const auto& line : model.lines) {
    if (line.kind == ce::VisualLineKind::CODELENS && !line.runs.empty()) {
      cl_point = {line.runs[0].x + 4.0F, line.runs[0].y - 4.0F};
      have_cl = true;
      break;
    }
  }
  REQUIRE(have_cl);
  ce::GestureEvent cl_down;
  cl_down.type = ce::EventType::MOUSE_DOWN;
  cl_down.points.push_back(cl_point);
  const auto cl_result = editor.handleGestureEvent(cl_down);
  ce::GestureEvent cl_up = cl_down;
  cl_up.type = ce::EventType::MOUSE_UP;
  editor.handleGestureEvent(cl_up);
  REQUIRE(cl_result.hit_target.type == ce::HitTargetType::CODELENS);
  REQUIRE(cl_result.hit_target.command_id == "cmd.run_foo");
  REQUIRE(cl_result.hit_target.icon_id.empty());
}

TEST_CASE("Core inline diff highlights added lines and inserts removed virtual rows", "[core][diff]") {
  auto measurer = std::make_shared<FixedWidthMeasurer>();
  ce::EditorCore editor(measurer, ce::CoreOptions{});
  editor.setViewport({400.0F, 240.0F});
  ce::CoreRenderStyles colors;
  colors.diff_added_line_background = static_cast<int32_t>(0xFF1B3025);
  colors.diff_removed_line_background = static_cast<int32_t>(0xFF342126);
  editor.setRenderStyles(colors);
  editor.loadDocument(std::make_shared<ce::CoreDocument>("keep\nadded\nend\n"));
  editor.computeDiff("keep\nremoved\nend\n");

  ce::EditorRenderModel model;
  editor.buildRenderModel(model);

  bool saw_removed = false;
  bool saw_added = false;
  for (const auto& line : model.lines) {
    if (line.kind == ce::VisualLineKind::DIFF_REMOVED) {
      saw_removed = true;
      REQUIRE(line.line_background_color == colors.diff_removed_line_background);
      REQUIRE(line.line_number == -1);
      REQUIRE_FALSE(line.runs.empty());
      REQUIRE(line.runs[0].utf8_text == "removed");
    } else if (line.kind == ce::VisualLineKind::CONTENT && line.logical_line == 1) {
      saw_added = true;
      REQUIRE(line.line_background_color == colors.diff_added_line_background);
      REQUIRE(line.line_number == 2);
    }
  }
  REQUIRE(saw_removed);
  REQUIRE(saw_added);

  editor.clearDiff();
  editor.buildRenderModel(model);
  for (const auto& line : model.lines) {
    REQUIRE(line.kind != ce::VisualLineKind::DIFF_REMOVED);
    REQUIRE(line.line_background_color == 0);
  }
}

TEST_CASE("Core SparseLineTree matches std::map across randomized edits and line shifts", "[core][sparse_tree]") {
  ce::SparseLineTree<int> tree;
  std::map<size_t, int> ref;
  std::mt19937 rng(0xC0DE1234u);

  auto verify_equal = [&] {
    REQUIRE(tree.verifyInvariants());
    REQUIRE(tree.size() == ref.size());
    std::vector<std::pair<size_t, int>> actual;
    tree.forEach([&](size_t line, const int& val) { actual.emplace_back(line, val); });
    REQUIRE(actual.size() == ref.size());
    size_t idx = 0;
    for (const auto& [k, v] : ref) {
      REQUIRE(actual[idx].first == k);
      REQUIRE(actual[idx].second == v);
      const int* found = tree.find(k);
      REQUIRE(found != nullptr);
      REQUIRE(*found == v);
      ++idx;
    }
  };

  for (int step = 0; step < 500; ++step) {
    const int op = static_cast<int>(rng() % 100);
    if (op < 45) {
      const size_t line = rng() % 4000;
      const int val = static_cast<int>(rng() % 10000);
      tree.set(line, val);
      ref[line] = val;
    } else if (op < 65) {
      const size_t line = rng() % 4000;
      REQUIRE(tree.erase(line) == (ref.erase(line) > 0));
    } else if (op < 80) {
      const size_t a = rng() % 3500;
      const size_t b = a + (rng() % 300);
      tree.eraseRange(a, b);
      ref.erase(ref.lower_bound(a), ref.upper_bound(b));
    } else {
      const size_t old_start = rng() % 3000;
      const size_t deleted_lines = rng() % 40;
      const size_t added_lines = rng() % 40;
      const size_t old_end = old_start + deleted_lines;
      const int64_t delta = static_cast<int64_t>(added_lines) - static_cast<int64_t>(deleted_lines);
      tree.adjustLinesForEdit(old_start, old_end, delta);

      std::map<size_t, int> next_ref;
      for (const auto& [k, v] : ref) {
        if (k <= old_start) {
          next_ref[k] = v;
        } else if (k > old_end) {
          next_ref[static_cast<size_t>(static_cast<int64_t>(k) + delta)] = v;
        }
      }
      ref = std::move(next_ref);
    }

    if (step % 25 == 0) {
      verify_equal();
      const size_t lo = rng() % 3500;
      const size_t hi = lo + (rng() % 500);
      std::vector<std::pair<size_t, int>> range_actual;
      tree.forEachInRange(lo, hi, [&](size_t l, const int& v) { range_actual.emplace_back(l, v); });
      std::vector<std::pair<size_t, int>> range_expected;
      for (auto it = ref.lower_bound(lo); it != ref.end() && it->first <= hi; ++it) {
        range_expected.emplace_back(it->first, it->second);
      }
      REQUIRE(range_actual == range_expected);
    }
  }
  verify_equal();
}

TEST_CASE("Core LineHeightTree matches flat vector across folds, wraps, and edits", "[core][line_height_tree]") {
  ce::LineHeightTree big;
  big.resetUniform(1'000'000, 1);
  REQUIRE(big.verifyInvariants());
  REQUIRE(big.totalLines() == 1'000'000);
  REQUIRE(big.totalVisualRows() == 1'000'000);
  REQUIRE(big.prefixVisualRows(999'999) == 999'999);
  const auto lookup = big.findLineAtVisualRow(999'999);
  REQUIRE(lookup.line == 999'999);
  REQUIRE(lookup.line_start_row == 999'999);
  REQUIRE(lookup.line_rows == 1);

  ce::LineHeightTree tree;
  std::vector<uint32_t> ref(200, 1);
  tree.resetUniform(ref.size(), 1);
  std::mt19937 rng(0x5150FACEu);

  auto verify = [&] {
    REQUIRE(tree.verifyInvariants());
    REQUIRE(tree.totalLines() == ref.size());
    uint64_t running = 0;
    for (size_t i = 0; i < ref.size(); ++i) {
      REQUIRE(tree.getLineRows(i) == ref[i]);
      REQUIRE(tree.prefixVisualRows(i) == running);
      if (ref[i] > 0) {
        const auto hit = tree.findLineAtVisualRow(running);
        REQUIRE(hit.line == i);
        REQUIRE(hit.line_start_row == running);
        REQUIRE(hit.line_rows == ref[i]);
      }
      running += ref[i];
    }
    REQUIRE(tree.totalVisualRows() == running);
  };

  for (int step = 0; step < 300; ++step) {
    const int op = static_cast<int>(rng() % 100);
    if (op < 35 && !ref.empty()) {
      const size_t idx = rng() % ref.size();
      const uint32_t rows = static_cast<uint32_t>(rng() % 5);
      tree.setLineRows(idx, rows);
      ref[idx] = rows;
    } else if (op < 55 && !ref.empty()) {
      const size_t start = rng() % ref.size();
      const size_t cnt = 1 + (rng() % std::min<size_t>(40, ref.size() - start));
      const uint32_t rows = (rng() % 2 == 0) ? 0u : static_cast<uint32_t>(1 + (rng() % 3));
      tree.setRangeRows(start, cnt, rows);
      for (size_t i = start; i < start + cnt; ++i) ref[i] = rows;
    } else if (op < 75) {
      const size_t pos = rng() % (ref.size() + 1);
      const size_t cnt = 1 + (rng() % 15);
      const uint32_t rows = static_cast<uint32_t>(1 + (rng() % 3));
      tree.insertLines(pos, cnt, rows);
      ref.insert(ref.begin() + static_cast<ptrdiff_t>(pos), cnt, rows);
    } else if (op < 90 && ref.size() > 5) {
      const size_t start = rng() % ref.size();
      const size_t cnt = 1 + (rng() % std::min<size_t>(15, ref.size() - start));
      tree.eraseLines(start, cnt);
      ref.erase(ref.begin() + static_cast<ptrdiff_t>(start),
                ref.begin() + static_cast<ptrdiff_t>(start + cnt));
    } else if (!ref.empty()) {
      const size_t old_start = rng() % ref.size();
      const size_t max_span = std::min<size_t>(10, ref.size() - 1 - old_start);
      const size_t old_end = old_start + (max_span > 0 ? rng() % (max_span + 1) : 0);
      const size_t new_end = old_start + (rng() % 10);
      tree.adjustForEdit(old_start, old_end, new_end);
      if (old_end > old_start) {
        ref.erase(ref.begin() + static_cast<ptrdiff_t>(old_start + 1),
                  ref.begin() + static_cast<ptrdiff_t>(old_end + 1));
      }
      if (new_end > old_start) {
        ref.insert(ref.begin() + static_cast<ptrdiff_t>(old_start + 1), new_end - old_start, 1u);
      }
    }
    if (step % 20 == 0) {
      verify();
    }
  }
  verify();
}

TEST_CASE("Line lookups keep byte and UTF-16 boundaries across a fragmented edit", "[core][piece_tree][unicode]") {
  const std::string emoji = "\xF0\x9F\x99\x82";
  const std::string cjk = "\xE4\xB8\xAD";
  const std::string prefix(ce::PieceTree::kChunkTargetBytes - 2, 'x');
  const std::string first = prefix + "\r\n";
  const std::string body = "a" + emoji + cjk;
  ce::CoreDocument doc(first + body + "\r\n\r" + cjk);
  const auto original = doc.createSnapshot();

  auto verify = [&](const ce::PieceTreeSnapshot& snap) {
    REQUIRE(snap.getLineCount() == 4);
    CHECK(snap.getLineColumns(0) == prefix.size());
    CHECK(snap.getLineColumns(1) == 4);
    CHECK(snap.getLineColumns(2) == 0);
    CHECK(snap.getLineColumns(3) == 1);
    CHECK(snap.getByteOffsetFromPosition({1, 2}) == first.size() + 1);
    CHECK(snap.getByteOffsetFromPosition({1, 3}) == first.size() + 5);
    CHECK(snap.getByteOffsetFromPosition({1, std::string::npos}) == first.size() + body.size());
    CHECK(snap.getByteOffsetFromPosition({2, 0}) == first.size() + body.size() + 2);
    CHECK(snap.getByteOffsetFromPosition({3, 1}) == snap.getByteLength());
    CHECK(snap.getLineSliceU8(1, 1, 1).empty());
    CHECK(snap.getLineSliceU8(1, 2, 1) == emoji);
    CHECK(snap.getLineSliceU16(1, 1, 1) == ce::U16String(1, static_cast<ce::U16Char>(0xD83D)));
    CHECK(snap.getLineSliceU16(1, 2, 1) == ce::U16String(1, static_cast<ce::U16Char>(0xDE42)));
    CHECK(snap.getLineSliceU8(2, 0, 1).empty());
    CHECK(snap.getLineSliceU16(3, 0, 2) == CHAR16("\u4E2D"));
  };

  verify(original);
  doc.replaceU8Text({{1, 1}, {1, 3}}, "abc");
  REQUIRE(doc.getU8Text() == first + "aabc" + cjk + "\r\n\r" + cjk);
  doc.replaceU8Text({{1, 1}, {1, 4}}, emoji);
  verify(doc.createSnapshot());
  verify(original);
}

TEST_CASE("An inserted line keeps its columns and UTF-16 slices across line endings", "[core][piece_tree][unicode]") {
  const std::string emoji = "\xF0\x9F\x99\x82";
  const std::string body = "\xE4\xB8\xAD" + emoji + "z";
  for (const std::string ending : {"\n", "\r", "\r\n"}) {
    CAPTURE(ending);
    ce::CoreDocument doc("head\ntail");
    doc.insertU8Text({1, 0}, body + ending);
    const auto snap = doc.createSnapshot();
    REQUIRE(snap.getLineCount() == 3);
    CHECK(snap.getLineColumns(1) == 4);
    CHECK(snap.getLineSliceU8(1, 1, 2) == emoji);
    CHECK(snap.getLineSliceU16(1, 2, 2) == ce::U16String{static_cast<ce::U16Char>(0xDE42), 'z'});
    CHECK(snap.getByteOffsetFromPosition({1, 4}) == 5 + body.size());
    doc.replaceU8Text({{1, 1}, {1, 3}}, "x");
    CHECK(doc.getU8Text() == "head\n\xE4\xB8\xADxz" + ending + "tail");
    CHECK(snap.getLineU8Text(1) == body);
  }
}

TEST_CASE("Malformed UTF-8 never consumes the next character when a line is split", "[core][piece_tree][unicode]") {
  const std::string emoji = "\xF0\x9F\x99\x82";
  for (const std::string bad : {"\xC2", "\xE4\xB8", "\xF0\x9F", "\xED\xA0\x80", "\xC0\x80"}) {
    CAPTURE(static_cast<unsigned char>(bad.front()));
    const std::string line = "A" + bad + "BC" + emoji;
    const size_t col = 1 + bad.size();
    const size_t end_col = col + 4;
    ce::CoreDocument doc(line + "\r\nZ");
    const auto before = doc.createSnapshot();
    // Replace C with itself to change the piece boundaries without changing the bytes.
    doc.replaceU8Text({{0, col + 1}, {0, col + 2}}, "C");
    REQUIRE(doc.getU8Text() == line + "\r\nZ");
    for (const auto& snap : {before, doc.createSnapshot()}) {
      CHECK(snap.getLineColumns(0) == end_col);
      CHECK(snap.getByteOffsetFromPosition({0, col}) == col);
      CHECK(snap.getLineSliceU8(0, col, 1) == "B");
      CHECK(snap.getLineSliceU16(0, col, 1) == CHAR16("B"));
      CHECK(snap.getLineSliceU8(0, col + 2, 2) == emoji);
      CHECK(snap.getPositionFromCharIndex(end_col) == ce::TextPosition{0, end_col});
    }
    doc.replaceU8Text({{0, col}, {0, col + 1}}, "x");
    CHECK(doc.getU8Text() == "A" + bad + "xC" + emoji + "\r\nZ");
  }
}

TEST_CASE("Line lookup stays consistent across short and long lines", "[core][piece_tree][slice][unicode]") {
  const std::string emoji = "\xF0\x9F\x99\x82";
  for (size_t bytes : {4095u, 4096u, 4097u, 131072u}) {
    CAPTURE(bytes);
    const std::string line = std::string(bytes - emoji.size(), 'x') + emoji;
    const std::string prefix = "\xE4\xB8\xAD\r\n";
    ce::CoreDocument doc(prefix + line + "\r\n");
    const auto snap = doc.createSnapshot();
    const size_t col = bytes - emoji.size();
    CHECK(snap.getLineColumns(1) == col + 2);
    CHECK(snap.getByteOffsetFromPosition({1, col + 1}) == prefix.size() + col);
    CHECK(snap.getLineSliceU8(1, col, std::string::npos) == emoji);
    CHECK(snap.getLineSliceU16(1, col, std::string::npos) == CHAR16("\U0001F642"));
    CHECK(snap.getLineColumns(2) == 0);
    CHECK(snap.getByteOffsetFromPosition({2, 0}) == snap.getByteLength());
    doc.replaceU8Text({{1, col}, {1, col + 2}}, "z");
    CHECK(doc.getU8Text() == prefix + std::string(col, 'x') + "z\r\n");
  }
}

TEST_CASE("Mixed line lookups agree with a flat UTF-16 reference", "[core][piece_tree][slice][unicode]") {
  std::mt19937 rng(0xCE1A41);
  const std::vector<std::string> tokens{"x", "\t", "\xC3\xA9", "\xE4\xB8\xAD", "\xF0\x9F\x99\x82", "e\xCC\x81"};
  const std::vector<std::string> endings{"\r", "\n", "\r\n"};
  std::vector<std::string> lines;
  std::string text;
  for (size_t i = 0; i < 80; ++i) {
    std::string line = "a";
    for (size_t j = rng() % 10; j > 0; --j) line += tokens[rng() % tokens.size()];
    if (i != 0) text += endings[rng() % endings.size()];
    lines.push_back(line);
    text += line;
  }
  const ce::CoreDocument doc(text);
  const auto snap = doc.createSnapshot();
  size_t logical = 0;
  for (size_t i = 0; i < lines.size(); ++i) {
    ce::U16String ref;
    ce::StrUtil::convertUTF8ToUTF16(lines[i], ref);
    REQUIRE(snap.getLineColumns(i) == ref.size());
    const auto byte_at = [&](size_t col) {
      if (col < ref.size() && ce::UnicodeUtil::isTrailSurrogate(ref[col])) --col;
      return ReferenceByteOffset(text, {i, col});
    };
    for (size_t col = 0; col <= ref.size(); ++col) {
      CAPTURE(i, col);
      const size_t length = 1 + rng() % 5;
      const auto start = byte_at(col);
      const auto end = byte_at(std::min(col + length, ref.size()));
      REQUIRE(snap.getByteOffsetFromPosition({i, col}) == start);
      REQUIRE(snap.getCharIndexFromPosition({i, col}) == logical + col);
      REQUIRE(snap.getPositionFromCharIndex(logical + col) == ce::TextPosition{i, col});
      REQUIRE(snap.getLineSliceU8(i, col, length) == text.substr(start, end - start));
      REQUIRE(snap.getLineSliceU16(i, col, length) == ref.substr(col, length));
    }
    logical += ref.size() + 1;
  }
}

TEST_CASE("Line slices clamp oversized lengths at the UTF-16 line end", "[core][piece_tree][slice]") {
  const std::string suffix = "\xE4\xB8\xAD\xF0\x9F\x99\x82";
  const ce::U16String suffix_u16 = CHAR16("\u4E2D\U0001F642");
  const ce::CoreDocument doc("head\nab" + suffix + "\r\nnext");
  for (const auto length : {suffix_u16.size(), std::string::npos - 1, std::string::npos}) {
    CAPTURE(length);
    CHECK(doc.getLineSliceU8(1, 2, length) == suffix);
    CHECK(doc.getLineSliceU16(1, 2, length) == suffix_u16);
  }
  CHECK(doc.getLineSliceU8(1, 2, 1) == "\xE4\xB8\xAD");
  CHECK(doc.getLineSliceU16(1, 2, 1) == CHAR16("\u4E2D"));
  CHECK(doc.getLineSliceU16(1, 2, 0).empty());
  for (const auto start : {std::size_t{doc.getLineColumns(1)}, std::string::npos}) {
    CAPTURE(start);
    CHECK(doc.getLineSliceU8(1, start, std::string::npos).empty());
    CHECK(doc.getLineSliceU16(1, start, std::string::npos).empty());
  }
}

TEST_CASE("Byte slices and logical UTF-16 counts clamp oversized lengths at EOF", "[core][piece_tree][slice]") {
  const std::string prefix(65'534, 'x');
  const std::string suffix = "\xF0\x9F\x99\x82\r\n\xE4\xB8\xAD";
  const ce::CoreDocument doc(prefix + suffix);
  const auto snapshot = doc.createSnapshot();
  for (const auto length : {suffix.size(), std::string::npos - 1, std::string::npos}) {
    CAPTURE(length);
    CHECK(snapshot.getU8Text(prefix.size(), length) == suffix);
    CHECK(snapshot.countChars(prefix.size(), length) == 4);
  }
  CHECK(snapshot.getU8Text(prefix.size(), 4) == "\xF0\x9F\x99\x82");
  CHECK(snapshot.countChars(prefix.size(), 4) == 2);
  CHECK(snapshot.getU8Text(prefix.size(), 0).empty());
  CHECK(snapshot.countChars(prefix.size(), 0) == 0);
  for (const auto start : {snapshot.getByteLength(), std::string::npos}) {
    CAPTURE(start);
    CHECK(snapshot.getU8Text(start, std::string::npos).empty());
    CHECK(snapshot.countChars(start, std::string::npos) == 0);
  }
}

TEST_CASE("Core CoreDocument handles CRLF boundaries, Unicode slices, fuzz edits, and concurrent CoW snapshots",
          "[core][piece_tree]") {
  // 1. Chunk-boundary CRLF and 4-byte UTF-8 emoji placement around 64 KB.
  {
    std::string raw(65535, 'x');
    raw += "\r\n";               // straddles 65535..65536
    raw += "mid\xF0\x9F\x99\x82"; // 4-byte emoji
    raw.append(65530, 'y');
    raw += "\xF0\x9F\x99\x82\r\nend";
    ce::CoreDocument doc(raw);
    REQUIRE(doc.verifyInvariants());
    REQUIRE(doc.getU8Text() == raw);
    REQUIRE(doc.getLineCount() == 3);
    REQUIRE(doc.getLineEnding(0) == ce::LineEnding::CRLF);
    REQUIRE(doc.getLineEnding(1) == ce::LineEnding::CRLF);
    REQUIRE(doc.getLineEnding(2) == ce::LineEnding::NONE);
    REQUIRE(doc.getLineSliceU8(1, 0, 5) == "mid\xF0\x9F\x99\x82");
    // Slicing mid-surrogate at UTF-16 column 4 (second unit of 🙂 at cols 3..4) must not corrupt output.
    const ce::U16String mid_surrogate = doc.getLineSliceU16(1, 4, 2);
    REQUIRE(mid_surrogate.size() == 2);
    REQUIRE(mid_surrogate[1] == u'y');
  }

  // 2. CRLF split / merge invariants on edits.
  {
    ce::CoreDocument doc("a\r\nb");
    REQUIRE(doc.verifyInvariants());
    REQUIRE(doc.getLineCount() == 2);
    REQUIRE(doc.getLineEnding(0) == ce::LineEnding::CRLF);
    REQUIRE(doc.getCharIndexFromPosition({1, 0}) == 2);
    REQUIRE(doc.getPositionFromCharIndex(2) == ce::TextPosition{1, 0});

    doc.replaceU8Text({{0, 1}, {1, 0}}, "\r");
    REQUIRE(doc.verifyInvariants());
    REQUIRE(doc.getU8Text() == "a\rb");
    REQUIRE(doc.getLineEnding(0) == ce::LineEnding::CR);
    REQUIRE(doc.getCharIndexFromPosition({1, 0}) == 2);

    doc.replaceU8Text({{0, 1}, {1, 0}}, "\r\n");
    REQUIRE(doc.verifyInvariants());
    REQUIRE(doc.getU8Text() == "a\r\nb");
    REQUIRE(doc.getLineEnding(0) == ce::LineEnding::CRLF);
    REQUIRE(doc.getCharIndexFromPosition({1, 0}) == 2);
  }

  // 3. Randomized fuzz edits vs naive string reference.
  {
    std::string ref = "hello\nworld\r\n\xE4\xB8\x96\xE7\x95\x8C\n\xF0\x9F\x99\x82!";
    ce::CoreDocument doc(ref);
    std::mt19937 rng(0xFEEDBACAu);
    const std::vector<std::string> payloads = {
        "a", "xyz", "\n", "\r\n", "\r", "\xE4\xB8\xAD\xE6\x96\x87", "\xF0\x9F\x99\x82", "line1\nline2\r\n"
    };

    auto logical_lines = [](const std::string& s) {
      std::vector<std::string> lines;
      size_t start = 0;
      for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\r') {
          lines.push_back(s.substr(start, i - start));
          if (i + 1 < s.size() && s[i + 1] == '\n') ++i;
          start = i + 1;
        } else if (s[i] == '\n') {
          lines.push_back(s.substr(start, i - start));
          start = i + 1;
        }
      }
      lines.push_back(s.substr(start));
      return lines;
    };

    for (int step = 0; step < 250; ++step) {
      const size_t total_lines = doc.getLineCount();
      const size_t l1 = rng() % total_lines;
      const size_t l2 = rng() % total_lines;
      const size_t s_line = std::min(l1, l2);
      const size_t e_line = std::max(l1, l2);
      const size_t s_col_max = doc.getLineColumns(s_line);
      const size_t e_col_max = doc.getLineColumns(e_line);
      size_t s_col = s_col_max > 0 ? rng() % (s_col_max + 1) : 0;
      size_t e_col = e_col_max > 0 ? rng() % (e_col_max + 1) : 0;
      // Avoid splitting surrogate pairs in test input range.
      auto snap_to_bmp_boundary = [&](size_t line, size_t col) {
        const ce::U16String u16 = doc.getLineU16Text(line);
        if (col > 0 && col < u16.size() && u16[col] >= 0xDC00 && u16[col] <= 0xDFFF) {
          return col - 1;
        }
        return col;
      };
      s_col = snap_to_bmp_boundary(s_line, s_col);
      e_col = snap_to_bmp_boundary(e_line, e_col);
      if (s_line == e_line && s_col > e_col) std::swap(s_col, e_col);

      const ce::TextRange range{{s_line, s_col}, {e_line, e_col}};
      const std::string& insert_text = (rng() % 3 == 0) ? std::string{} : payloads[rng() % payloads.size()];

      const size_t b_start = ReferenceByteOffset(ref, range.start);
      const size_t b_end = ReferenceByteOffset(ref, range.end);
      const ce::PieceTreeSnapshot pre_snap = doc.createSnapshot();
      CAPTURE(step, s_line, s_col, e_line, e_col);
      REQUIRE(pre_snap.getByteOffsetFromPosition(range.start) == b_start);
      REQUIRE(pre_snap.getByteOffsetFromPosition(range.end) == b_end);

      doc.replaceU8Text(range, insert_text);
      ref.replace(b_start, b_end - b_start, insert_text);

      REQUIRE(doc.verifyInvariants());
      REQUIRE(doc.getU8Text() == ref);
      if (step % 25 == 0) {
        const auto expected_lines = logical_lines(ref);
        REQUIRE(doc.getLineCount() == expected_lines.size());
        for (size_t li = 0; li < expected_lines.size(); ++li) {
          REQUIRE(doc.getLineU8Text(li) == expected_lines[li]);
          const size_t cidx = doc.getCharIndexFromPosition({li, 0});
          REQUIRE(doc.getPositionFromCharIndex(cidx) == ce::TextPosition{li, 0});
        }
      }
    }
  }

  // 4. Concurrent CoW PieceTreeSnapshot immutability across > 64 KB of edits (including mid-page snapshots).
  {
    std::string initial;
    for (int i = 0; i < 500; ++i) {
      initial += "line_" + std::to_string(i) + "_payload\n";
    }
    ce::CoreDocument doc(initial);
    const ce::PieceTreeSnapshot frozen = doc.createSnapshot();
    const size_t expected_lines = frozen.getLineCount();

    // Perform a few edits onto the first 64 KB edit page, then freeze a mid-page snapshot that
    // shares the same backing edit page while the writer keeps appending past its used offset.
    const std::string chunk(64, 'Z');
    for (int i = 0; i < 20; ++i) {
      doc.insertU8Text({static_cast<size_t>(i), 0}, chunk);
    }
    const ce::PieceTreeSnapshot mid_page_frozen = doc.createSnapshot();
    const std::string expected_mid = mid_page_frozen.getU8Text();

    std::atomic<bool> writer_done{false};
    std::atomic<bool> reader_ok{true};
    std::thread reader1([&] {
      int checks = 0;
      while (!writer_done.load(std::memory_order_acquire) || checks < 5) {
        if (frozen.getLineCount() != expected_lines || frozen.getU8Text() != initial) {
          reader_ok.store(false, std::memory_order_relaxed);
          return;
        }
        ++checks;
      }
    });
    std::thread reader2([&] {
      int checks = 0;
      while (!writer_done.load(std::memory_order_acquire) || checks < 5) {
        if (mid_page_frozen.getByteLength() != expected_mid.size() || mid_page_frozen.getU8Text() != expected_mid) {
          reader_ok.store(false, std::memory_order_relaxed);
          return;
        }
        ++checks;
      }
    });

    for (int i = 20; i < 1500; ++i) {
      doc.insertU8Text({static_cast<size_t>(i % 400), 0}, chunk);
    }
    writer_done.store(true, std::memory_order_release);
    reader1.join();
    reader2.join();

    REQUIRE(reader_ok.load());
    REQUIRE(doc.verifyInvariants());
    REQUIRE(frozen.getU8Text() == initial);
    REQUIRE(mid_page_frozen.getU8Text() == expected_mid);
    REQUIRE(doc.getByteLength() == initial.size() + 1500 * chunk.size());
  }
}

TEST_CASE("Core handles ultra-long single line (>4096 cols) in NONE and wrap modes", "[core][long_line]") {
  constexpr size_t kLineCols = 120'000;
  std::string json;
  json.reserve(kLineCols + 64);
  for (size_t i = 0; json.size() < kLineCols; ++i) {
    json += "{\"k\":";
    json += std::to_string(i);
    json += ",\"v\":\"abc\"},";
  }

  auto measurer = std::make_shared<FixedWidthMeasurer>();
  ce::EditorCore editor(measurer, ce::CoreOptions{});
  editor.setViewport({800.0F, 400.0F});
  auto doc = std::make_shared<ce::CoreDocument>(json);
  editor.loadDocument(doc);

  ce::EditorRenderModel model;
  editor.buildRenderModel(model);
  REQUIRE(model.lines.size() == 1);
  // Windowed horizontal layout should not materialize the entire 120,000-character string.
  size_t materialized_chars = 0;
  for (const auto& run : model.lines[0].runs) {
    materialized_chars += run.utf8_text.size();
  }
  REQUIRE(materialized_chars > 0);
  REQUIRE(materialized_chars < 4096);

  // Pan far right (col ~60,000 => x ~480,000 px) and verify visible slice updates accurately.
  editor.setScroll(60'000.0 * 8.0, 0.0);
  editor.buildRenderModel(model);
  REQUIRE(model.lines.size() == 1);
  REQUIRE_FALSE(model.lines[0].runs.empty());
  const std::string expected_window = doc->getLineSliceU8(0, 60'000, 16);
  std::string rendered_text;
  for (const auto& run : model.lines[0].runs) rendered_text += run.utf8_text;
  REQUIRE(rendered_text.find(expected_window) != std::string::npos);

  // Edit at column 60,000 on ultra-long line.
  editor.setCursorPosition({0, 60'000});
  REQUIRE(editor.insertText("MARKER").handled);
  REQUIRE(doc->getLineSliceU8(0, 60'000, 6) == "MARKER");

  // Switch to CHAR_BREAK virtual chunked wrapping and scroll deep into wrapped chunks.
  editor.setWrapMode(ce::WrapMode::CHAR_BREAK);
  editor.setScroll(0.0, 0.0);
  editor.buildRenderModel(model);
  REQUIRE(model.lines.size() >= 10);
  REQUIRE(model.lines.size() <= 60);
  const auto wrap_metrics = editor.getScrollMetrics();
  REQUIRE(wrap_metrics.max_scroll_y > 10'000.0);

  editor.setScroll(0.0, 5'000.0);
  editor.buildRenderModel(model);
  REQUIRE(model.lines.size() >= 10);
  REQUIRE(model.lines.size() <= 60);
}

TEST_CASE("Core double-precision scroll retains exact 1px increments beyond float32 2^24 limit", "[core][scroll]") {
  std::string text;
  text.reserve(1'000'000 * 2);
  for (int i = 0; i < 1'000'000; ++i) {
    text.push_back('a');
    text.push_back('\n');
  }
  auto measurer = std::make_shared<FixedWidthMeasurer>();
  ce::EditorCore editor(measurer, ce::CoreOptions{});
  editor.setViewport({800.0F, 600.0F});
  editor.setLineSpacing(8.0F, 1.0F);  // line_height = 16 + 8 = 24 px => 1M lines = 24,000,000 px (> 2^24)
  editor.loadDocument(std::make_shared<ce::CoreDocument>(std::move(text)));

  constexpr double kDeepY = 20'000'000.0;
  editor.setScroll(0.0, kDeepY);
  const auto m1 = editor.getScrollMetrics();
  REQUIRE(m1.scroll_y == Catch::Approx(kDeepY).margin(0.001));

  editor.setScroll(0.0, kDeepY + 1.0);
  const auto m2 = editor.getScrollMetrics();
  REQUIRE(m2.scroll_y == Catch::Approx(kDeepY + 1.0).margin(0.001));
  REQUIRE(m2.scroll_y - m1.scroll_y == Catch::Approx(1.0).margin(0.001));

  ce::EditorRenderModel model;
  editor.buildRenderModel(model);
  REQUIRE_FALSE(model.lines.empty());
  for (const auto& line : model.lines) {
    REQUIRE(line.line_number_position.y > -200.0F);
    REQUIRE(line.line_number_position.y < 800.0F);
  }
}

TEST_CASE("Core deep B-Tree rebalance, height>=2 splits/merges, and boundary invariants", "[core][btree][deep]") {
  // 1. SparseLineTree height >= 2: internal-node borrow/merge, cross-level carry_gap, shift to line 0.
  {
    ce::SparseLineTree<int> tree;
    std::map<size_t, int> ref;
    for (size_t i = 0; i < 2500; ++i) {
      const size_t line = i * 3 + 5;
      tree.set(line, static_cast<int>(i));
      ref[line] = static_cast<int>(i);
    }
    REQUIRE(tree.verifyInvariants());

    auto assert_matches = [&] {
      REQUIRE(tree.verifyInvariants());
      REQUIRE(tree.size() == ref.size());
      std::vector<std::pair<size_t, int>> actual;
      tree.forEach([&](size_t l, const int& v) { actual.emplace_back(l, v); });
      REQUIRE(actual.size() == ref.size());
      size_t idx = 0;
      for (const auto& [k, v] : ref) {
        REQUIRE(actual[idx].first == k);
        REQUIRE(actual[idx].second == v);
        ++idx;
      }
    };

    // Erase rightmost entries repeatedly to force carry_gap propagation across leaf and internal boundaries.
    for (size_t i = 2499; i >= 1800; --i) {
      const size_t line = i * 3 + 5;
      REQUIRE(tree.erase(line));
      ref.erase(line);
    }
    assert_matches();

    // Erase a large middle slice to force internal-node merges and sibling borrows.
    tree.eraseRange(600, 4200);
    ref.erase(ref.lower_bound(600), ref.upper_bound(4200));
    assert_matches();

    // Shift negatively all the way down to line 0 (tests leftmost_branch && idx == 0 allowing gap == 0).
    tree.shiftAfter(0, -5);
    {
      std::map<size_t, int> shifted;
      for (const auto& [k, v] : ref) shifted[k - 5] = v;
      ref = std::move(shifted);
    }
    assert_matches();
    REQUIRE(tree.find(0) != nullptr);
    REQUIRE(*tree.find(0) == 0);

    // Erase remaining entries down to empty and re-insert.
    tree.eraseRange(0, 100000);
    ref.clear();
    assert_matches();
    REQUIRE(tree.empty());
    tree.set(42, 99);
    ref[42] = 99;
    assert_matches();
  }

  // 2. LineHeightTree height >= 2: > 1000 alternating runs exercising internal rebalanceChild and all-hidden case.
  {
    constexpr size_t kLines = 2000;
    ce::LineHeightTree tree;
    tree.resetUniform(kLines, 1);
    std::vector<uint32_t> ref(kLines, 1);
    for (size_t i = 1; i < kLines; i += 2) {
      tree.setLineRows(i, 2);
      ref[i] = 2;
    }
    REQUIRE(tree.verifyInvariants());
    REQUIRE(tree.totalLines() == kLines);
    REQUIRE(tree.totalVisualRows() == 3000);

    auto verify_all = [&] {
      REQUIRE(tree.verifyInvariants());
      REQUIRE(tree.totalLines() == ref.size());
      uint64_t running = 0;
      for (size_t i = 0; i < ref.size(); ++i) {
        REQUIRE(tree.getLineRows(i) == ref[i]);
        REQUIRE(tree.prefixVisualRows(i) == running);
        if (ref[i] > 0) {
          const auto hit = tree.findLineAtVisualRow(running);
          REQUIRE(hit.line == i);
          REQUIRE(hit.line_start_row == running);
          REQUIRE(hit.line_rows == ref[i]);
        }
        running += ref[i];
      }
      REQUIRE(tree.totalVisualRows() == running);
    };

    // Erase large spans across multiple internal nodes to trigger internal merge & fixChildren.
    tree.eraseLines(200, 650);
    ref.erase(ref.begin() + 200, ref.begin() + 850);
    verify_all();

    tree.setRangeRows(50, 400, 0);
    for (size_t i = 50; i < 450; ++i) ref[i] = 0;
    verify_all();

    tree.eraseLines(600, 500);
    ref.erase(ref.begin() + 600, ref.begin() + 1100);
    verify_all();

    // Collapse all 2000 alternating runs back to uniform 1 one-by-one (tests leaf-coalesce underflow in setLineRowsRec).
    {
      ce::LineHeightTree shrink_tree;
      shrink_tree.resetUniform(2000, 1);
      for (size_t i = 1; i < 2000; i += 2) shrink_tree.setLineRows(i, 2);
      REQUIRE(shrink_tree.verifyInvariants());
      for (size_t i = 1; i < 2000; i += 2) {
        REQUIRE(shrink_tree.setLineRows(i, 1));
      }
      REQUIRE(shrink_tree.verifyInvariants());
      REQUIRE(shrink_tree.totalLines() == 2000);
      REQUIRE(shrink_tree.totalVisualRows() == 2000);
    }

    // All lines hidden (0 visual rows): findLineAtVisualRow must return empty safely.
    tree.setRangeRows(0, tree.totalLines(), 0);
    REQUIRE(tree.verifyInvariants());
    REQUIRE(tree.totalVisualRows() == 0);
    const auto empty_hit = tree.findLineAtVisualRow(0);
    REQUIRE(empty_hit.line == 0);
    REQUIRE(empty_hit.line_rows == 0);
  }

  // 3. PieceTree empty/delete-to-empty, deep height>=2 splits/concats, >64KB paste, 4KB coalesce & 64KB page rollover.
  {
    // Empty & delete-to-empty lifecycle.
    ce::CoreDocument empty_doc("");
    REQUIRE(empty_doc.verifyInvariants());
    REQUIRE(empty_doc.getLineCount() == 1);
    REQUIRE(empty_doc.getByteLength() == 0);
    REQUIRE(empty_doc.getLineColumns(0) == 0);
    REQUIRE(empty_doc.getLineEnding(0) == ce::LineEnding::NONE);
    REQUIRE(empty_doc.getCharIndexFromPosition({0, 0}) == 0);
    REQUIRE(empty_doc.getPositionFromCharIndex(0) == ce::TextPosition{0, 0});
    REQUIRE(empty_doc.createSnapshot().isValid());

    empty_doc.insertU8Text({0, 0}, "hello\nworld");
    REQUIRE(empty_doc.getLineCount() == 2);
    empty_doc.deleteU8Text({{0, 0}, {1, 5}});
    REQUIRE(empty_doc.verifyInvariants());
    REQUIRE(empty_doc.getByteLength() == 0);
    REQUIRE(empty_doc.getLineCount() == 1);
    REQUIRE(empty_doc.getU8Text().empty());
    empty_doc.insertU8Text({0, 0}, "restored");
    REQUIRE(empty_doc.getU8Text() == "restored");

    // Deep height >= 2 tree (>1024 pieces via non-contiguous scattered inserts + >64KB paste + bulk deletes).
    std::string ref;
    ref.reserve(2000 * 10);
    for (int i = 0; i < 2000; ++i) ref += "line_aaaa\n";
    ce::CoreDocument doc(ref);
    for (size_t i = 0; i < 1400; ++i) {
      const size_t line = (i * 13) % 1990;
      const size_t byte_off = ReferenceByteOffset(ref, {line, 5});
      doc.insertU8Text({line, 5}, "Q");
      ref.insert(byte_off, "Q");
    }
    REQUIRE(doc.verifyInvariants());
    REQUIRE(doc.createSnapshot().root() != nullptr);
    REQUIRE(doc.createSnapshot().root()->height >= 2);
    REQUIRE(doc.getU8Text() == ref);

    // > 64 KB single paste (dedicated edit page + asymmetric-height concat).
    const std::string big_paste(80 * 1024, 'P');
    {
      const size_t b_start = ReferenceByteOffset(ref, {200, 0});
      const size_t b_end = ReferenceByteOffset(ref, {1200, 0});
      doc.replaceU8Text({{200, 0}, {1200, 0}}, big_paste);
      ref.replace(b_start, b_end - b_start, big_paste);
    }
    REQUIRE(doc.verifyInvariants());
    REQUIRE(doc.getU8Text() == ref);

    // 4 KB coalescing + 64 KB edit-page rollover via sequential appends, then backspace across boundaries.
    ce::CoreDocument seq_doc("");
    for (size_t i = 0; i < 70'000; ++i) {
      seq_doc.insertU8Text({0, i}, "a");
    }
    REQUIRE(seq_doc.verifyInvariants());
    REQUIRE(seq_doc.getByteLength() == 70'000);
    seq_doc.deleteU8Text({{0, 60'000}, {0, 68'000}});
    REQUIRE(seq_doc.verifyInvariants());
    REQUIRE(seq_doc.getByteLength() == 62'000);
    REQUIRE(seq_doc.getLineSliceU8(0, 59'995, 10) == "aaaaaaaaaa");

    {
      ce::CoreDocument empty_page_doc(ce::TextBufferPage{});
      REQUIRE(empty_page_doc.verifyInvariants());
      REQUIRE(empty_page_doc.getLineCount() == 1);
      REQUIRE(empty_page_doc.getByteLength() == 0);
      empty_page_doc.insertU8Text({0, 0}, "typed");
      REQUIRE(empty_page_doc.getU8Text() == "typed");
    }

    std::string disk_text;
    disk_text.reserve(160 * 1024);
    for (int i = 0; i < 3200; ++i) disk_text += "row_" + std::to_string(i) + "_0123456789_0123456789_0123456789_0123\n";
    {
      auto storage = std::make_shared<std::string>(disk_text);
      ce::CoreDocument shared_doc(ce::TextBufferPage{storage->data(), storage->size(), storage});
      storage.reset();
      REQUIRE(shared_doc.verifyInvariants());
      REQUIRE(shared_doc.getU8Text() == disk_text);
      const size_t b_start = ReferenceByteOffset(disk_text, {1000, 0});
      const size_t b_end = ReferenceByteOffset(disk_text, {2200, 0});
      shared_doc.replaceU8Text({{1000, 0}, {2200, 0}}, "REPLACED\n");
      std::string expected = disk_text;
      expected.replace(b_start, b_end - b_start, "REPLACED\n");
      REQUIRE(shared_doc.verifyInvariants());
      REQUIRE(shared_doc.getU8Text() == expected);
    }
  }
}

TEST_CASE("Large page indexing preserves Unicode, line endings and edits across partitions",
          "[core][piece_tree][large]") {
  // Put the four-way cuts inside an emoji, inside CRLF and just after a lone CR.
  // Keep the cuts off the regular 64 KiB boundaries and leave a short remainder.
  constexpr size_t part = 32 * 1024 * 1024 + 7;
  constexpr size_t size = 4 * part + 3;
  std::string text(size, 'x');
  text.replace(part - 2, 4, "\xF0\x9F\x99\x82");
  text.replace(2 * part - 1, 2, "\r\n");
  text.replace(3 * part - 4, 4, "\r\xE4\xB8\xAD");
  text.replace(4 * part, 3, "end");

  ce::PieceTree tree(std::move(text));
  const auto original = tree.snapshot();
  REQUIRE(original.verifyInvariants());
  REQUIRE(original.getByteLength() == size);
  REQUIRE(original.getLineCount() == 3);
  CHECK(original.getLogicalUtf16Length() == size - 5);
  CHECK(original.getLineSliceU8(0, part - 2, 2) == "\xF0\x9F\x99\x82");
  CHECK(original.getByteOffsetFromPosition({0, part}) == part + 2);
  CHECK(original.getLineColumns(0) == 2 * part - 3);
  CHECK(original.getLineEnding(0) == ce::LineEnding::CRLF);
  CHECK(original.getLineByteSpan(1).start_byte == 2 * part + 1);
  CHECK(original.getLineEnding(1) == ce::LineEnding::CR);
  CHECK(original.getLineSliceU8(2, 0, 2) == "\xE4\xB8\xADx");
  CHECK(original.getU8Text(size - 3, 3) == "end");

  tree.replaceU8Text({{0, 2 * part - 4}, {1, 1}}, "-");
  const auto edited = tree.snapshot();
  REQUIRE(edited.verifyInvariants());
  REQUIRE(edited.getLineCount() == 2);
  CHECK(edited.getU8Text(2 * part - 3, 3) == "x-x");
  CHECK(edited.getLineEnding(0) == ce::LineEnding::CR);
  CHECK(original.getU8Text(2 * part - 2, 4) == "x\r\nx");
}

TEST_CASE("Piece boundaries preserve valid code points next to malformed continuation bytes",
          "[core][piece_tree][unicode]") {
  constexpr size_t cut = ce::PieceTree::kChunkTargetBytes;
  const std::string emoji = "\xF0\x9F\x99\x82";
  for (size_t prefix = 1; prefix <= emoji.size(); ++prefix) {
    CAPTURE(prefix);
    const auto text = std::string(cut - prefix, 'x') + emoji + std::string(32, '\x80') + "\r\nend";
    const auto snap = ce::PieceTree(text).snapshot();
    REQUIRE(snap.getLineCount() == 2);
    CHECK(snap.getLineColumns(0) == cut - prefix + 2 + 32);
    CHECK(snap.getLineSliceU8(0, cut - prefix, 2) == emoji);
    CHECK(snap.getLineU8Text(1) == "end");
  }
}

TEST_CASE("Core CoreDocument enforces CRLF invariants across piece boundaries and batch edits",
          "[core][piece_tree][crlf]") {
  // 1. Cross-piece '\r' + '\n' collision: delete text between '\r' and '\n' in separate pieces.
  {
    ce::PieceTree tree("a\rX\nb");
    tree.replaceBytes(2, 0, "Y");  // "a\rYX\nb" (forces separate pieces)
    tree.replaceBytes(4, 0, "Z");  // "a\rYXZ\nb"
    REQUIRE(tree.verifyInvariants());
    REQUIRE(tree.snapshot().getLineCount() == 3);
    // Delete "YXZ" so '\r' from left piece meets '\n' from right piece -> must coalesce into 1 CRLF piece.
    tree.replaceBytes(2, 3, "");
    const auto snap = tree.snapshot();
    REQUIRE(snap.verifyInvariants());
    REQUIRE(snap.getU8Text() == "a\r\nb");
    REQUIRE(snap.getLineCount() == 2);
    REQUIRE(snap.getLineEnding(0) == ce::LineEnding::CRLF);
    REQUIRE(snap.getCharIndexFromPosition({1, 0}) == 2);
    REQUIRE(snap.getPositionFromCharIndex(2) == ce::TextPosition{1, 0});
  }

  // 2. Delete only '\r' from CRLF -> LF; delete only '\n' -> CR; insert between '\r' and '\n' -> CR + LF.
  {
    ce::PieceTree t1("a\r\nb");
    t1.replaceBytes(1, 1, "");  // remove '\r'
    REQUIRE(t1.verifyInvariants());
    REQUIRE(t1.snapshot().getU8Text() == "a\nb");
    REQUIRE(t1.snapshot().getLineEnding(0) == ce::LineEnding::LF);
    REQUIRE(t1.snapshot().getCharIndexFromPosition({1, 0}) == 2);

    ce::PieceTree t2("a\r\nb");
    t2.replaceBytes(2, 1, "");  // remove '\n'
    REQUIRE(t2.verifyInvariants());
    REQUIRE(t2.snapshot().getU8Text() == "a\rb");
    REQUIRE(t2.snapshot().getLineEnding(0) == ce::LineEnding::CR);
    REQUIRE(t2.snapshot().getCharIndexFromPosition({1, 0}) == 2);

    ce::PieceTree t3("a\r\nb");
    t3.replaceBytes(2, 0, "X");  // split CRLF with 'X'
    REQUIRE(t3.verifyInvariants());
    REQUIRE(t3.snapshot().getU8Text() == "a\rX\nb");
    REQUIRE(t3.snapshot().getLineCount() == 3);
    REQUIRE(t3.snapshot().getLineEnding(0) == ce::LineEnding::CR);
    REQUIRE(t3.snapshot().getLineEnding(1) == ce::LineEnding::LF);
  }

  // 3. Standalone '\r' at EOF followed by appending '\n' -> becomes CRLF.
  {
    ce::CoreDocument doc("abc\r");
    REQUIRE(doc.getLineCount() == 2);
    REQUIRE(doc.getLineEnding(0) == ce::LineEnding::CR);
    doc.insertU8Text({1, 0}, "\n");
    REQUIRE(doc.verifyInvariants());
    REQUIRE(doc.getU8Text() == "abc\r\n");
    REQUIRE(doc.getLineCount() == 2);
    REQUIRE(doc.getLineEnding(0) == ce::LineEnding::CRLF);
    REQUIRE(doc.getCharIndexFromPosition({1, 0}) == 4);
  }

  // 4. Batch edits across mixed CRLF, LF, and 4-byte emoji lines.
  {
    ce::CoreDocument doc("one\r\n\xF0\x9F\x99\x82two\r\nthree\nfour");
    doc.replaceU8TextBatch({
        {{{0, 0}, {0, 3}}, "ONE"},
        {{{1, 2}, {1, 5}}, "TWO"},
        {{{2, 0}, {2, 5}}, "THREE\r\nEXTRA"},
        {{{3, 0}, {3, 4}}, "FOUR"},
    });
    REQUIRE(doc.verifyInvariants());
    REQUIRE(doc.getU8Text() == "ONE\r\n\xF0\x9F\x99\x82TWO\r\nTHREE\r\nEXTRA\nFOUR");
    REQUIRE(doc.getLineCount() == 5);
    REQUIRE(doc.getLineEnding(0) == ce::LineEnding::CRLF);
    REQUIRE(doc.getLineEnding(1) == ce::LineEnding::CRLF);
    REQUIRE(doc.getLineEnding(2) == ce::LineEnding::CRLF);
    REQUIRE(doc.getLineEnding(3) == ce::LineEnding::LF);
  }
}

TEST_CASE("Core nested and overlapping folds match brute-force reference and sync with EditorCore", "[core][fold]") {
  // 1. Exhaustive Decorations fold index verification against brute-force reference.
  {
    ce::Decorations deco;
    ce::Vector<ce::FoldRegion> regions = {
        {10, 50, false},
        {20, 30, false},
        {22, 28, false},
        {51, 60, false},
        {100, 1100, false},
        {1200, 1250, false},
    };
    deco.setFoldRegions(std::move(regions));

    auto verify_against_brute_force = [&] {
      const auto& all = deco.getFoldRegions();
      for (size_t line = 0; line <= 1300; ++line) {
        bool expected_hidden = false;
        const ce::FoldRegion* expected_first = nullptr;
        for (const auto& r : all) {
          if (line >= r.start_line && line <= r.end_line && expected_first == nullptr) {
            expected_first = &r;
          }
          if (r.collapsed && line > r.start_line && line <= r.end_line) {
            expected_hidden = true;
          }
        }
        REQUIRE(deco.isLineHidden(line) == expected_hidden);
        REQUIRE(deco.getFoldRegionForLine(line) == expected_first);
      }
    };

    verify_against_brute_force();

    // Innermost enclosing fold selection when line is not a fold start.
    REQUIRE(deco.foldAt(25));  // must fold innermost [22, 28]
    REQUIRE(deco.getFoldStateForLine(22) == 2);
    REQUIRE(deco.getFoldStateForLine(20) == 1);
    REQUIRE(deco.getFoldStateForLine(10) == 1);
    verify_against_brute_force();

    // Collapse outer [10, 50] while inner [20, 30] is expanded and [22, 28] is collapsed.
    REQUIRE(deco.foldAt(10));
    REQUIRE(deco.foldAt(100));
    verify_against_brute_force();

    // Re-applying fold regions preserves existing collapsed states in O(log F).
    ce::Vector<ce::FoldRegion> refreshed = {
        {10, 50, false},
        {20, 30, false},
        {22, 28, false},
        {51, 60, false},
        {100, 1100, false},
        {1200, 1260, false},  // end changed, start preserved
    };
    deco.setFoldRegions(std::move(refreshed));
    REQUIRE(deco.getFoldStateForLine(10) == 2);
    REQUIRE(deco.getFoldStateForLine(22) == 2);
    REQUIRE(deco.getFoldStateForLine(100) == 2);
    REQUIRE(deco.getFoldStateForLine(20) == 1);
    verify_against_brute_force();

    // Unfolding overlapping regions unfolds both outer [10, 50] and inner [22, 28] on edit at line 25.
    REQUIRE(deco.unfoldRegionsOverlapping(25, 25));
    REQUIRE(deco.getFoldStateForLine(10) == 1);
    REQUIRE(deco.getFoldStateForLine(22) == 1);
    REQUIRE(deco.getFoldStateForLine(100) == 2);
    verify_against_brute_force();

    deco.foldAll();
    verify_against_brute_force();
    deco.unfoldAll();
    verify_against_brute_force();
  }

  // 2. EditorCore integration: 1000-line collapsed fold, scrollToLine, hitTestPointer, auto-unfold, and edit shift.
  {
    std::string text;
    text.reserve(1500 * 16);
    for (int i = 0; i < 1500; ++i) {
      text += "line_" + std::to_string(i) + "_body\n";
    }
    auto measurer = std::make_shared<FixedWidthMeasurer>();
    ce::EditorCore editor(measurer, ce::CoreOptions{});
    editor.setViewport({800.0F, 400.0F});
    auto doc = std::make_shared<ce::CoreDocument>(text);
    editor.loadDocument(doc);

    editor.setFoldRegions({{10, 50, false}, {20, 30, false}, {100, 1100, false}});
    editor.setLineSpans(1200, ce::SpanLayer::SYNTAX, {{0, 4, 1}});
    editor.setLineGutterIcons(1200, {{"bp"}});
    editor.setLineCodeLens(1200, {{0, "cmd.test", "Test"}});
    editor.setLineLinks(1200, {{0, 4, "https://example.com"}});

    REQUIRE(editor.foldAt(100).handled);
    REQUIRE_FALSE(editor.isLineVisible(500));
    REQUIRE(editor.isLineVisible(1200));

    // Scroll to line 1200 below the 1000-line collapsed fold: scroll_y should reflect ~200 visual rows, not 1200.
    editor.scrollToLine(1200, ce::ScrollBehavior::GOTO_TOP);
    const auto metrics = editor.getScrollMetrics();
    const double line_h = static_cast<double>(editor.getLayoutMetrics().font_height) * 1.2;
    REQUIRE(metrics.scroll_y < 300.0 * line_h);

    ce::EditorRenderModel model;
    editor.buildRenderModel(model);
    bool saw_1200 = false;
    for (const auto& vl : model.lines) {
      const bool in_folded_body = (vl.logical_line > 100 && vl.logical_line <= 1100);
      REQUIRE_FALSE(in_folded_body);
      if (vl.kind == ce::VisualLineKind::CONTENT && vl.logical_line == 1200) {
        saw_1200 = true;
      }
    }
    REQUIRE(saw_1200);

    // Coordinate -> pointer hit-test round-trip below the collapsed 1000-line fold.
    const ce::CursorRect rect = editor.getPositionScreenRect({1200, 4});
    ce::GestureEvent click;
    click.type = ce::EventType::MOUSE_DOWN;
    click.points.push_back({rect.x + 1.0F, rect.y + rect.height * 0.5F});
    editor.handleGestureEvent(click);
    click.type = ce::EventType::MOUSE_UP;
    editor.handleGestureEvent(click);
    REQUIRE(editor.getCursorPosition() == ce::TextPosition{1200, 4});

    // Nested auto-unfold on programmatic edit inside collapsed outer+inner folds.
    REQUIRE(editor.foldAt(20).handled);
    REQUIRE(editor.foldAt(10).handled);
    REQUIRE_FALSE(editor.isLineVisible(25));
    REQUIRE(editor.replaceText({{25, 0}, {25, 1}}, "X").handled);
    REQUIRE(editor.isLineVisible(25));
    REQUIRE(editor.isLineVisible(15));

    // Insert 3 newlines at line 5: folds & sparse decorations at line 1200 must shift cleanly to 1203.
    editor.setCursorPosition({5, 0});
    REQUIRE(editor.insertText("\n\n\n").handled);
    REQUIRE(editor.getLinkTargetAt(1203, 0) == "https://example.com");
    REQUIRE(editor.getLinkTargetAt(1200, 0).empty());
    REQUIRE_FALSE(editor.isLineVisible(503));
  }
}

TEST_CASE("Core ultra-long single line (>4096 cols) supports hit-test, caret, selection, editing, brackets, and Unicode",
          "[core][long_line][interaction]") {
  // Build a ~80,000-col single line with CJK+Emoji near col 40,000 and a bracket block near col 60,000.
  std::string line(40'000, 'a');
  // Insert "世界🙂Z" at col 40,000 (UTF-16 cols: 40000='世', 40001='界', 40002..40003='🙂', 40004='Z').
  line += "\xE4\xB8\x96\xE7\x95\x8C\xF0\x9F\x99\x82Z";
  // Pad UTF-16 length up to 60,000.
  line.append(60'000 - 40'005, 'b');
  // Put a matched brace pair "{hello_world}" right at col 60,000..60,012.
  line += "{hello_world}";
  line.append(20'000, 'c');

  auto measurer = std::make_shared<FixedWidthMeasurer>();
  ce::EditorCore editor(measurer, ce::CoreOptions{});
  editor.setViewport({800.0F, 400.0F});
  ce::CoreRenderStyles styles;
  styles.bracket_match.background_color = static_cast<int32_t>(0x44FFFFFF);
  styles.selection.background_color = static_cast<int32_t>(0x44264F78);
  editor.setRenderStyles(styles);
  editor.setBracketPairs({{'{', '}'}, {'(', ')'}});
  auto doc = std::make_shared<ce::CoreDocument>(line);
  editor.loadDocument(doc);
  REQUIRE(doc->getLineColumns(0) == 80'013);

  // 1. Horizontal pan to col 60,000: caret rect, hitTestPointer, selection rects, bracket match.
  editor.setScroll(60'000.0 * 8.0 - 120.0, 0.0);
  editor.setCursorPosition({0, 60'000});
  ce::EditorRenderModel model;
  editor.buildRenderModel(model);

  const ce::CursorRect caret_rect = editor.getCursorScreenRect();
  REQUIRE(caret_rect.x > 0.0F);
  REQUIRE(caret_rect.x < 800.0F);
  // Bracket match highlights both '{' at 60000 and '}' at 60012.
  size_t bracket_rects = 0;
  for (const auto& fx : model.range_effects) {
    if (fx.kind == ce::RangeEffectKind::BRACKET_MATCH) ++bracket_rects;
  }
  REQUIRE(bracket_rects == 2);

  // Pointer hit-test at col 60,000 + 4 cols ("{hel") must land accurately at {0, 60004}.
  ce::GestureEvent click;
  click.type = ce::EventType::MOUSE_DOWN;
  click.points.push_back({caret_rect.x + 4.0F * 8.0F + 1.0F, caret_rect.y + caret_rect.height * 0.5F});
  editor.handleGestureEvent(click);
  click.type = ce::EventType::MOUSE_UP;
  editor.handleGestureEvent(click);
  REQUIRE(editor.getCursorPosition() == ce::TextPosition{0, 60'004});

  // Selection across visible window on ultra-long line emits valid viewport selection rects.
  editor.setSelection({{0, 60'001}, {0, 60'006}});
  editor.buildRenderModel(model);
  size_t selection_rects = 0;
  for (const auto& fx : model.range_effects) {
    if (fx.kind == ce::RangeEffectKind::SELECTION) ++selection_rects;
  }
  REQUIRE(selection_rects >= 1);
  REQUIRE(editor.getSelectedText() == "hello");

  // Cursor movement, insert, backspace, and deleteForward on ultra-long line.
  editor.setCursorPosition({0, 60'001});
  REQUIRE(editor.moveCursorRight().handled);
  REQUIRE(editor.getCursorPosition() == ce::TextPosition{0, 60'002});
  REQUIRE(editor.moveCursorLeft().handled);
  REQUIRE(editor.getCursorPosition() == ce::TextPosition{0, 60'001});
  REQUIRE(editor.insertText("!").handled);
  REQUIRE(doc->getLineSliceU8(0, 60'000, 7) == "{!hello");
  REQUIRE(editor.backspace().handled);
  REQUIRE(doc->getLineSliceU8(0, 60'000, 6) == "{hello");
  REQUIRE(editor.deleteForward().handled);
  REQUIRE(doc->getLineSliceU8(0, 60'000, 5) == "{ello");

  // 2. CJK + surrogate-pair emoji near col 40,000: moveCursorRight/Left & backspace respect grapheme boundary.
  editor.setScroll(40'000.0 * 8.0 - 80.0, 0.0);
  editor.setCursorPosition({0, 40'002});  // right before '🙂' (cols 40002..40003)
  REQUIRE(editor.moveCursorRight().handled);
  REQUIRE(editor.getCursorPosition() == ce::TextPosition{0, 40'004});  // stepped past full surrogate pair
  REQUIRE(editor.backspace().handled);                                 // deletes whole '🙂'
  REQUIRE(doc->getLineSliceU8(0, 40'000, 3) == "\xE4\xB8\x96\xE7\x95\x8CZ");

  // 3. WrapMode::CHAR_BREAK: caret rect & hit-test work deep inside virtual wrapped chunks.
  editor.setWrapMode(ce::WrapMode::CHAR_BREAK);
  editor.gotoPosition(0, 60'000);
  editor.buildRenderModel(model);
  const ce::CursorRect wrap_caret = editor.getCursorScreenRect();
  REQUIRE(wrap_caret.y >= 0.0F);
  REQUIRE(wrap_caret.y < 400.0F);
  ce::GestureEvent wrap_click;
  wrap_click.type = ce::EventType::MOUSE_DOWN;
  wrap_click.points.push_back({wrap_caret.x + 1.0F, wrap_caret.y + wrap_caret.height * 0.5F});
  editor.handleGestureEvent(wrap_click);
  wrap_click.type = ce::EventType::MOUSE_UP;
  editor.handleGestureEvent(wrap_click);
  REQUIRE(editor.getCursorPosition().line == 0);
  REQUIRE(std::abs(static_cast<int64_t>(editor.getCursorPosition().column) - 60'000) <= 1);
}

TEST_CASE("Core TextLayout LRU eviction (>2048 lines) and incremental max width shrink", "[core][layout][lru]") {
  constexpr size_t kLines = 3000;
  std::string text;
  text.reserve(kLines * 24 + 400);
  for (size_t i = 0; i < kLines; ++i) {
    if (i == 10) {
      text.append(300, 'W');
      text.push_back('\n');
    } else {
      text += "short_line_01234567\n";
    }
  }

  auto measurer = std::make_shared<FixedWidthMeasurer>();
  ce::EditorCore editor(measurer, ce::CoreOptions{});
  editor.setViewport({600.0F, 300.0F});
  auto doc = std::make_shared<ce::CoreDocument>(text);
  editor.loadDocument(doc);

  ce::EditorRenderModel model;
  editor.buildRenderModel(model);
  const double wide_content_w = editor.getScrollMetrics().content_width;
  REQUIRE(wide_content_w >= 300.0 * 8.0);

  // Scroll sequentially across all 3000 lines to exceed kLayoutCacheCapacity (2048) and force LRU evictions.
  const double line_h = static_cast<double>(editor.getLayoutMetrics().font_height) * 1.2;
  for (size_t line = 0; line < kLines; line += 15) {
    editor.setScroll(0.0, static_cast<double>(line) * line_h);
    editor.buildRenderModel(model);
    REQUIRE_FALSE(model.lines.empty());
  }

  // Return to line 10, shrink the widest line from 300 chars down to 5 chars, and verify max width shrinks.
  editor.setScroll(0.0, 0.0);
  editor.buildRenderModel(model);
  REQUIRE(editor.replaceText({{10, 0}, {10, 300}}, "tiny!").handled);
  editor.buildRenderModel(model);
  const double shrunk_content_w = editor.getScrollMetrics().content_width;
  REQUIRE(shrunk_content_w < wide_content_w * 0.5);
}

TEST_CASE("Core IME handles O(1) logical UTF-16 length and surrogate boundaries on ultra-long lines", "[core][ime][large]") {
  // Verify CRLF counts as 1 logical UTF-16 unit and supplementary emoji counts as 2 units.
  auto crlf_doc = std::make_shared<ce::CoreDocument>(std::string("ab\r\n\xF0\x9F\x99\x82z"));
  REQUIRE(crlf_doc->getLogicalUtf16Length() == 6);  // 'a','b','\n',lead,trail,'z'

  // Build a 1 MB single line with an embedded 4-byte emoji right at offset 500,000.
  std::string long_line(1'000'000, 'x');
  long_line.replace(500'000, 4, "\xF0\x9F\x99\x82");  // U+1F642 (2 UTF-16 code units, 4 UTF-8 bytes)

  auto measurer = std::make_shared<FixedWidthMeasurer>();
  ce::EditorCore editor(measurer, ce::CoreOptions{});
  editor.setViewport({600.0F, 300.0F});
  auto doc = std::make_shared<ce::CoreDocument>(std::move(long_line));
  editor.loadDocument(doc);
  REQUIRE(doc->getLogicalUtf16Length() == 999'998);

  editor.setCursorPosition({0, 500'002});  // immediately after the emoji

  // COMMAND session: slice query across emoji boundary must clamp safely without splitting surrogates.
  const ce::ImeState cmd_state = editor.beginImeSession(ce::ImeMutationModel::COMMAND);
  REQUIRE(cmd_state.result_code == ce::ImeResultCode::OK);
  REQUIRE(cmd_state.selection.active_utf16 == 500'002);

  const ce::ImeTextContext mid_surrogate =
      editor.getImeContext(cmd_state.session_id, ce::ImeTextSource::EDITING, 500'001, 4);
  REQUIRE(mid_surrogate.result_code == ce::ImeResultCode::OK);
  REQUIRE(mid_surrogate.slice_start_utf16 == 500'002);
  REQUIRE(mid_surrogate.total_length_utf16 == 999'998);
  REQUIRE(mid_surrogate.text == "xxx");

  // Applying a valid commit command at offset 500,002 succeeds in O(log N) without decoding the whole line.
  ce::ImeCommand commit;
  commit.kind = ce::ImeCommandKind::COMMIT_TEXT;
  commit.text = "!";
  const ce::EditorActionResult applied = editor.applyImeCommands({cmd_state.session_id, {commit}});
  REQUIRE(applied.ime_state.result_code == ce::ImeResultCode::OK);
  REQUIRE(doc->getLineSliceU8(0, 500'000, 4) == "\xF0\x9F\x99\x82!x");
  REQUIRE(editor.endImeSession(cmd_state.session_id).ime_state.result_code == ce::ImeResultCode::OK);

  // TEXT_UPDATE session: buildImeEditingBuffer must also clamp cleanly on the ultra-long line.
  const ce::ImeState text_update_state = editor.beginImeSession(ce::ImeMutationModel::TEXT_UPDATE);
  REQUIRE(text_update_state.result_code == ce::ImeResultCode::OK);
  const ce::ImeTextContext buffer_ctx =
      editor.getImeContext(text_update_state.session_id, ce::ImeTextSource::EDITING_BUFFER, 0, -1);
  REQUIRE(buffer_ctx.result_code == ce::ImeResultCode::OK);
  REQUIRE(buffer_ctx.text.size() <= 8192);
  REQUIRE(editor.endImeSession(text_update_state.session_id).ime_state.result_code == ce::ImeResultCode::OK);
}

TEST_CASE("Core Decorations span merge preserves layer precedence, overlap tie-breaking, unsorted order, and range clipping",
          "[core][decorations][spans]") {
  // 1. Non-overlapping multi-layer sweep-line merge + coalescing + range clipping
  {
    ce::Decorations deco;
    deco.setLineSpans(0, ce::SpanLayer::SYNTAX, {{0, 10, 1}, {10, 5, 1}, {20, 10, 2}});
    deco.setLineSpans(0, ce::SpanLayer::SEMANTIC, {{4, 4, 10}});
    deco.setLineSpans(0, ce::SpanLayer::OVERLAY, {{6, 6, 20}, {22, 3, 2}});

    const ce::Vector<ce::StyleSpan> full = deco.getMergedLineSpans(0);
    const ce::Vector<ce::StyleSpan> expected_full = {
        {0, 4, 1},
        {4, 2, 10},
        {6, 6, 20},
        {12, 3, 1},
        {20, 10, 2},
    };
    REQUIRE(full == expected_full);

    const ce::Vector<ce::StyleSpan> clipped = deco.getMergedLineSpansInRange(0, 5, 14);
    const ce::Vector<ce::StyleSpan> expected_clipped = {
        {5, 1, 10},
        {6, 6, 20},
        {12, 2, 1},
    };
    REQUIRE(clipped == expected_clipped);
    REQUIRE(deco.getMergedLineSpansInRange(0, 15, 20).empty());
    REQUIRE(deco.getMergedLineSpansInRange(0, 500, 600).empty());
    REQUIRE(deco.getMergedLineSpansInRange(0, 10, 10).empty());
  }

  // 2. Long span starting far before col_start (tests max_length lower_bound pruning + edit refresh)
  {
    ce::Decorations deco;
    ce::Vector<ce::StyleSpan> syntax;
    for (uint32_t c = 0; c < 100; c += 2) {
      syntax.push_back({c, 1, 1});
    }
    syntax.push_back({100, 5000, 7});
    syntax.push_back({6000, 10, 8});
    deco.setLineSpans(0, ce::SpanLayer::SYNTAX, std::move(syntax));
    deco.setLineSpans(0, ce::SpanLayer::OVERLAY, {{2500, 5, 9}});

    const ce::Vector<ce::StyleSpan> mid = deco.getMergedLineSpansInRange(0, 2490, 2520);
    const ce::Vector<ce::StyleSpan> expected_mid = {
        {2490, 10, 7},
        {2500, 5, 9},
        {2505, 15, 7},
    };
    REQUIRE(mid == expected_mid);

    // Extend the long span by inserting 1000 chars inside it and verify max_length stays accurate.
    deco.adjustForEdit({{0, 200}, {0, 200}}, {0, 1200});
    const ce::Vector<ce::StyleSpan> extended = deco.getMergedLineSpansInRange(0, 5500, 5600);
    REQUIRE(extended == ce::Vector<ce::StyleSpan>{{5500, 100, 7}});
  }

  // 3. Unsorted + overlapping spans keep caller order in getLineSpans and first-match tie-breaking on merge
  {
    ce::Decorations deco;
    const ce::Vector<ce::StyleSpan> unsorted_syntax = {{10, 5, 1}, {0, 20, 2}};
    deco.setLineSpans(0, ce::SpanLayer::SYNTAX, ce::Vector<ce::StyleSpan>(unsorted_syntax));
    REQUIRE(deco.getLineSpans(0, ce::SpanLayer::SYNTAX) == unsorted_syntax);

    deco.setLineSpans(0, ce::SpanLayer::OVERLAY, {{12, 2, 3}});
    const ce::Vector<ce::StyleSpan> full = deco.getMergedLineSpans(0);
    const ce::Vector<ce::StyleSpan> expected_full = {
        {0, 10, 2},
        {10, 2, 1},
        {12, 2, 3},
        {14, 1, 1},
        {15, 5, 2},
    };
    REQUIRE(full == expected_full);

    const ce::Vector<ce::StyleSpan> clipped = deco.getMergedLineSpansInRange(0, 9, 16);
    const ce::Vector<ce::StyleSpan> expected_clipped = {
        {9, 1, 2},
        {10, 2, 1},
        {12, 2, 3},
        {14, 1, 1},
        {15, 1, 2},
    };
    REQUIRE(clipped == expected_clipped);

    // Point decorations boundary semantics (include_end_points=false vs true)
    deco.setLineLinks(0, {{5, 10, "https://example.com"}});
    deco.setLineInlayHints(0, {ce::InlayHint::Text(10, "a"), ce::InlayHint::Text(16, "b")});
    deco.setLinePhantomTexts(0, {{16, "ghost"}});

    const ce::LineLayoutDecorations excl = deco.getLineLayoutDecorationsInRange(0, 10, 16, false);
    REQUIRE(excl.links == ce::Vector<ce::LinkSpan>{{10, 5, "https://example.com"}});
    REQUIRE(excl.inlay_hints.size() == 1);
    REQUIRE(excl.inlay_hints[0].column == 10);
    REQUIRE(excl.phantom_texts.empty());

    const ce::LineLayoutDecorations incl = deco.getLineLayoutDecorationsInRange(0, 10, 16, true);
    REQUIRE(incl.inlay_hints.size() == 2);
    REQUIRE(incl.phantom_texts.size() == 1);
    REQUIRE(incl.phantom_texts[0].column == 16);
  }
}

TEST_CASE("Core ultra-long line wrap incremental chunk reuse, cross-chunk spans, and span deduplication",
          "[core][long_line][wrap][spans]") {
  std::string text;
  text.reserve(50'000);
  for (size_t i = 0; text.size() < 49'000; ++i) {
    text += "{\"k\":";
    text += std::to_string(i);
    text += ",\"v\":\"abc\"},";
  }

  auto build_syntax_spans = []() {
    ce::Vector<ce::StyleSpan> spans;
    spans.push_back({100, 420, 1});  // intentionally straddles multiple virtual wrap chunks
    for (uint32_t c = 520; c < 16'000; c += 5) {
      spans.push_back({c, 3, (c % 10 == 0) ? 1U : 3U});
    }
    return spans;
  };
  auto build_overlay_spans = []() {
    ce::Vector<ce::StyleSpan> spans;
    spans.push_back({150, 12, 2});
    for (uint32_t c = 600; c < 16'000; c += 25) {
      spans.push_back({c, 1, 2});
    }
    return spans;
  };

  auto configure_editor = [&](ce::EditorCore& editor, const std::shared_ptr<ce::CoreDocument>& doc,
                              huxerui::Size viewport, ce::WrapMode wrap) {
    editor.setViewport(viewport);
    editor.registerTextStyle(1, {static_cast<int32_t>(0xFFAA0000U), 0, ce::FONT_STYLE_NORMAL});
    editor.registerTextStyle(2, {static_cast<int32_t>(0xFF00AA00U), 0, ce::FONT_STYLE_BOLD});
    editor.registerTextStyle(3, {static_cast<int32_t>(0xFF0000AAU), 0, ce::FONT_STYLE_NORMAL});
    editor.loadDocument(doc);
    editor.setLineSpans(0, ce::SpanLayer::SYNTAX, build_syntax_spans());
    editor.setLineSpans(0, ce::SpanLayer::OVERLAY, build_overlay_spans());
    editor.setLineLinks(0, {{140, 260, "https://huxerui.dev"}});
    editor.setLineInlayHints(0, {ce::InlayHint::Text(120, "hint")});
    editor.setWrapMode(wrap);
  };

  auto measurer = std::make_shared<FixedWidthMeasurer>();
  auto doc = std::make_shared<ce::CoreDocument>(text);
  ce::EditorCore editor(measurer, ce::CoreOptions{});
  configure_editor(editor, doc, {800.0F, 400.0F}, ce::WrapMode::WORD_BREAK);

  // 1. Span deduplication: re-submitting identical spans must not invalidate or request redraw.
  {
    const ce::EditorActionResult same_single = editor.setLineSpans(0, ce::SpanLayer::SYNTAX, build_syntax_spans());
    REQUIRE(same_single.handled);
    REQUIRE_FALSE(same_single.needs_redraw);
    REQUIRE_FALSE(same_single.decoration_changed);

    ce::Vector<std::pair<size_t, ce::Vector<ce::StyleSpan>>> same_batch;
    same_batch.push_back({0, build_overlay_spans()});
    const ce::EditorActionResult same_batch_res =
        editor.setBatchLineSpans(ce::SpanLayer::OVERLAY, std::move(same_batch));
    REQUIRE(same_batch_res.handled);
    REQUIRE_FALSE(same_batch_res.needs_redraw);
    REQUIRE_FALSE(same_batch_res.decoration_changed);

    ce::Vector<ce::StyleSpan> tweaked = build_overlay_spans();
    tweaked.push_back({16'050, 4, 2});
    const ce::EditorActionResult changed_res = editor.setLineSpans(0, ce::SpanLayer::OVERLAY, std::move(tweaked));
    REQUIRE(changed_res.handled);
    REQUIRE(changed_res.needs_redraw);
    REQUIRE(changed_res.decoration_changed);

    // Restore original overlay spans so comparison with fresh reference editor matches.
    const ce::EditorActionResult restored_res = editor.setLineSpans(0, ce::SpanLayer::OVERLAY, build_overlay_spans());
    REQUIRE(restored_res.handled);
    REQUIRE(restored_res.needs_redraw);
  }

  auto assert_models_equal = [](const ce::EditorRenderModel& actual, const ce::EditorRenderModel& expected) {
    REQUIRE(actual.lines.size() == expected.lines.size());
    for (size_t i = 0; i < actual.lines.size(); ++i) {
      const auto& a = actual.lines[i];
      const auto& e = expected.lines[i];
      REQUIRE(a.logical_line == e.logical_line);
      REQUIRE(a.wrap_index == e.wrap_index);
      REQUIRE(a.owns_gutter_semantics == e.owns_gutter_semantics);
      REQUIRE(a.runs.size() == e.runs.size());
      for (size_t r = 0; r < a.runs.size(); ++r) {
        REQUIRE(a.runs[r].type == e.runs[r].type);
        REQUIRE(a.runs[r].column == e.runs[r].column);
        REQUIRE(a.runs[r].length == e.runs[r].length);
        REQUIRE(a.runs[r].text == e.runs[r].text);
        REQUIRE(a.runs[r].style.color == e.runs[r].style.color);
        REQUIRE(a.runs[r].style.font_style == e.runs[r].style.font_style);
      }
    }
  };

  // 2. Scroll forward and backward across multiple virtual-wrap cache window slides;
  //    every frame must match a fresh uncached reference editor bit-for-bit.
  ce::EditorRenderModel actual_model;
  for (double scroll_y : {0.0, 120.0, 360.0, 720.0, 1100.0, 720.0, 240.0, 0.0, 4000.0}) {
    editor.setScroll(0.0, scroll_y);
    editor.buildRenderModel(actual_model);
    REQUIRE_FALSE(actual_model.lines.empty());

    auto ref_doc = std::make_shared<ce::CoreDocument>(text);
    ce::EditorCore ref_editor(measurer, ce::CoreOptions{});
    configure_editor(ref_editor, ref_doc, {800.0F, 400.0F}, ce::WrapMode::WORD_BREAK);
    ce::EditorRenderModel ref_model;
    // Seed virtual-wrap height tree, then clear layout cache so ref_editor builds from scratch at scroll_y.
    ref_editor.buildRenderModel(ref_model);
    ref_editor.setScroll(0.0, scroll_y);
    ref_editor.setRenderLineBreaks(true);
    ref_editor.setRenderLineBreaks(false);
    ref_editor.buildRenderModel(ref_model);

    REQUIRE(editor.getScrollMetrics().scroll_y == Catch::Approx(ref_editor.getScrollMetrics().scroll_y));
    assert_models_equal(actual_model, ref_model);
  }

  // 3. Viewport resize must invalidate reused chunks cleanly and match a fresh editor.
  editor.setViewport({520.0F, 400.0F});
  editor.buildRenderModel(actual_model);
  editor.setScroll(0.0, 200.0);
  editor.buildRenderModel(actual_model);
  {
    auto ref_doc = std::make_shared<ce::CoreDocument>(text);
    ce::EditorCore ref_editor(measurer, ce::CoreOptions{});
    configure_editor(ref_editor, ref_doc, {520.0F, 400.0F}, ce::WrapMode::WORD_BREAK);
    ce::EditorRenderModel ref_model;
    ref_editor.buildRenderModel(ref_model);
    ref_editor.setScroll(0.0, 200.0);
    ref_editor.setRenderLineBreaks(true);
    ref_editor.setRenderLineBreaks(false);
    ref_editor.buildRenderModel(ref_model);
    REQUIRE(editor.getScrollMetrics().scroll_y == Catch::Approx(ref_editor.getScrollMetrics().scroll_y));
    assert_models_equal(actual_model, ref_model);
  }

  // 4. WrapMode::NONE horizontal pan uses range-clipped spans and matches fresh reference.
  editor.setWrapMode(ce::WrapMode::NONE);
  for (double scroll_x : {0.0, 1000.0, 200'000.0}) {
    editor.setScroll(scroll_x, 0.0);
    editor.buildRenderModel(actual_model);

    auto ref_doc = std::make_shared<ce::CoreDocument>(text);
    ce::EditorCore ref_editor(measurer, ce::CoreOptions{});
    configure_editor(ref_editor, ref_doc, {520.0F, 400.0F}, ce::WrapMode::NONE);
    ce::EditorRenderModel ref_model;
    ref_editor.buildRenderModel(ref_model);
    ref_editor.setScroll(scroll_x, 0.0);
    ref_editor.setRenderLineBreaks(true);
    ref_editor.setRenderLineBreaks(false);
    ref_editor.buildRenderModel(ref_model);
    REQUIRE(editor.getScrollMetrics().scroll_x == Catch::Approx(ref_editor.getScrollMetrics().scroll_x));
    assert_models_equal(actual_model, ref_model);
  }
}

TEST_CASE("Core wrapped scroll position survives fold refresh, viewport resize, and editing on ultra-long and multi-line docs",
          "[core][wrap][scroll][fold]") {
  // 1. Ultra-long single-line document in WrapMode::WORD_BREAK
  {
    std::string long_line(200'000, 'x');
    auto measurer = std::make_shared<FixedWidthMeasurer>();
    ce::EditorCore editor(measurer, ce::CoreOptions{});
    editor.setViewport({800.0F, 400.0F});
    auto doc = std::make_shared<ce::CoreDocument>(long_line);
    editor.loadDocument(doc);
    editor.setWrapMode(ce::WrapMode::WORD_BREAK);

    // Virtual-wrap height must already be valid immediately after setWrapMode (before first render).
    REQUIRE(editor.getScrollMetrics().max_scroll_y > 10'000.0);

    editor.setScroll(0.0, 8'000.0);
    ce::EditorRenderModel model;
    editor.buildRenderModel(model);
    REQUIRE(editor.getScrollMetrics().scroll_y == Catch::Approx(8'000.0));

    // Re-delivering empty fold regions (as DecorationProvider does on click / scroll settle) must be a no-op.
    const ce::EditorActionResult empty_folds = editor.setFoldRegions({});
    REQUIRE(empty_folds.handled);
    REQUIRE_FALSE(empty_folds.needs_redraw);
    REQUIRE(editor.getScrollMetrics().scroll_y == Catch::Approx(8'000.0));
    REQUIRE(editor.getScrollMetrics().max_scroll_y > 10'000.0);

    // Viewport width resize must recompute virtual-wrap rows with the NEW width instead of clamping scroll_y to 0.
    editor.setViewport({600.0F, 400.0F});
    REQUIRE(editor.getScrollMetrics().scroll_y == Catch::Approx(8'000.0));
    REQUIRE(editor.getScrollMetrics().max_scroll_y > 15'000.0);

    // Clicking & typing deep inside the wrapped line must keep scroll_y around the click without snapping to 0.
    ce::GestureEvent click;
    click.type = ce::EventType::MOUSE_DOWN;
    click.points.push_back({240.0F, 180.0F});
    editor.handleGestureEvent(click);
    click.type = ce::EventType::MOUSE_UP;
    editor.handleGestureEvent(click);
    const size_t clicked_col = editor.getCursorPosition().column;
    REQUIRE(clicked_col > 20'000);
    REQUIRE(editor.insertText("Z").handled);
    REQUIRE(editor.getCursorPosition().column == clicked_col + 1);
    REQUIRE(editor.getScrollMetrics().scroll_y > 7'000.0);
  }

  // 2. Multi-line wrapped document: identical or non-collapsed fold refresh must not reset wrapped scroll position.
  {
    std::string text;
    for (size_t i = 0; i < 60; ++i) {
      text.append(160, static_cast<char>('a' + (i % 26)));
      text.push_back('\n');
    }
    auto measurer = std::make_shared<FixedWidthMeasurer>();
    ce::EditorCore editor(measurer, ce::CoreOptions{});
    editor.setViewport({320.0F, 240.0F});
    auto doc = std::make_shared<ce::CoreDocument>(text);
    editor.loadDocument(doc);
    editor.setWrapMode(ce::WrapMode::WORD_BREAK);
    editor.setFoldRegions({{0, 5, false}, {10, 20, false}});

    // Scroll down progressively so wrapped rows accumulate in LineHeightTree past the 1-row-per-line estimate.
    ce::EditorRenderModel model;
    for (int step = 0; step < 25; ++step) {
      editor.setScroll(0.0, static_cast<double>(step) * 200.0);
      editor.buildRenderModel(model);
    }
    const double deep_y = editor.getScrollMetrics().scroll_y;
    REQUIRE(deep_y > 2'000.0);

    // Identical fold refresh -> no-op, scroll preserved.
    const ce::EditorActionResult same_folds = editor.setFoldRegions({{0, 5, false}, {10, 20, false}});
    REQUIRE(same_folds.handled);
    REQUIRE_FALSE(same_folds.needs_redraw);
    REQUIRE(editor.getScrollMetrics().scroll_y == Catch::Approx(deep_y));

    // Adding another uncollapsed fold region (no collapsed change) -> preserves wrapped scroll position.
    const ce::EditorActionResult added_uncollapsed = editor.setFoldRegions({{0, 5, false}, {10, 20, false}, {30, 35, false}});
    REQUIRE(added_uncollapsed.handled);
    REQUIRE(added_uncollapsed.needs_redraw);
    REQUIRE(editor.getScrollMetrics().scroll_y == Catch::Approx(deep_y));
  }
}

TEST_CASE("Core O(1) grapheme boundary lookup matches reference and ultra-long wrap bottom word selection stays fast",
          "[core][unicode][wrap][long_line]") {
  // 1. Exhaustive equivalence against brute-force scan from column 0 across combining marks, ZWJ,
  //    surrogate pairs, variation selectors, skin-tone modifiers, and 1..5 consecutive Regional Indicators.
  {
    auto ref_left = [](const ce::U16String& text, size_t col) {
      const size_t target = std::min(text.length(), col);
      size_t prev = 0;
      size_t cur = 0;
      while (cur < target) {
        prev = cur;
        cur = ce::UnicodeUtil::nextGraphemeBoundaryColumn(text, cur);
        if (cur <= prev) break;
      }
      return (cur == target) ? cur : prev;
    };
    auto ref_right = [](const ce::U16String& text, size_t col) {
      const size_t target = std::min(text.length(), col);
      size_t cur = 0;
      while (cur < target) {
        const size_t next = ce::UnicodeUtil::nextGraphemeBoundaryColumn(text, cur);
        if (next <= cur) break;
        cur = next;
      }
      return cur;
    };
    auto ref_prev = [](const ce::U16String& text, size_t col) {
      const size_t target = ce::UnicodeUtil::clampColumnToCodePointBoundaryLeft(text, col);
      size_t prev = 0;
      size_t cur = 0;
      while (cur < target) {
        prev = cur;
        cur = ce::UnicodeUtil::nextGraphemeBoundaryColumn(text, cur);
        if (cur <= prev) break;
      }
      return prev;
    };

    // Build tricky UTF-16 string combining ASCII, e + acute + tilde, family ZWJ, emoji + skin tone + VS16,
    // and 5 consecutive Regional Indicators (U+1F1FA U+1F1F8 U+1F1E8 U+1F1F3 U+1F1EF).
    const std::string utf8 =
        "ab"
        "e\xCC\x81\xCC\x83"
        "x"
        "\xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F\x91\xA7"
        "\xF0\x9F\x91\x8D\xF0\x9F\x8F\xBD\xEF\xB8\x8F"
        "z"
        "\xF0\x9F\x87\xBA\xF0\x9F\x87\xB8\xF0\x9F\x87\xA8\xF0\x9F\x87\xB3\xF0\x9F\x87\xAF"
        "end";
    ce::U16String u16;
    ce::StrUtil::convertUTF8ToUTF16(utf8, u16);

    for (size_t col = 0; col <= u16.length() + 2; ++col) {
      REQUIRE(ce::UnicodeUtil::clampColumnToGraphemeBoundaryLeft(u16, col) == ref_left(u16, col));
      REQUIRE(ce::UnicodeUtil::clampColumnToGraphemeBoundaryRight(u16, col) == ref_right(u16, col));
      REQUIRE(ce::UnicodeUtil::prevGraphemeBoundaryColumn(u16, col) == ref_prev(u16, col));
    }
  }

  // 2. Ultra-long wrapped single line (~2 MB): double-tap word selection and getWordAtCursor at the bottom
  //    must select the exact word without full-line decoding or O(N * word_len) hangs.
  {
    std::string text;
    text.reserve(2'050'000);
    while (text.size() < 2'000'000) {
      text += "{\"node\":\"piece_012345\",\"ok\":true},";
    }
    const size_t tail_word_start = text.size() + 9;
    text += "{\"node\":\"final_target_word\",\"ok\":false}";

    auto measurer = std::make_shared<FixedWidthMeasurer>();
    ce::EditorCore editor(measurer, ce::CoreOptions{});
    editor.setViewport({390.0F, 844.0F});
    auto doc = std::make_shared<ce::CoreDocument>(text);
    editor.loadDocument(doc);
    editor.setWrapMode(ce::WrapMode::WORD_BREAK);

    ce::EditorRenderModel model;
    editor.buildRenderModel(model);
    const double max_y = editor.getScrollMetrics().max_scroll_y;
    REQUIRE(max_y > 100'000.0);
    editor.setScroll(0.0, max_y);
    editor.buildRenderModel(model);

    // Query word at cursor inside "final_target_word" near column 2,000,000.
    editor.setCursorPosition({0, tail_word_start + 12});
    const auto t0 = std::chrono::steady_clock::now();
    const ce::TextRange word_range = editor.getWordRangeAtCursor();
    const std::string word_text = editor.getWordAtCursor();
    const double word_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    REQUIRE(word_range == ce::TextRange{{0, tail_word_start}, {0, tail_word_start + 17}});
    REQUIRE(word_text == "final_target_word");
    REQUIRE(word_ms < 50.0);

    // Double-tap touch gesture directly on "final_target_word" at the bottom of the wrapped line.
    const ce::CursorRect rect = editor.getPositionScreenRect({0, tail_word_start + 10});
    ce::GestureEvent ev;
    ev.points.push_back({rect.x + 1.0F, rect.y + rect.height * 0.5F});

    const auto t1 = std::chrono::steady_clock::now();
    ev.type = ce::EventType::TOUCH_DOWN;
    editor.handleGestureEvent(ev);
    ev.type = ce::EventType::TOUCH_UP;
    editor.handleGestureEvent(ev);
    ev.type = ce::EventType::TOUCH_DOWN;
    editor.handleGestureEvent(ev);
    ev.type = ce::EventType::TOUCH_UP;
    const ce::EditorActionResult dt = editor.handleGestureEvent(ev);
    const double dt_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t1).count();

    REQUIRE(dt.gesture_type == ce::GestureType::DOUBLE_TAP);
    REQUIRE(editor.hasSelection());
    REQUIRE(editor.getSelection() == ce::TextRange{{0, tail_word_start}, {0, tail_word_start + 17}});
    REQUIRE(editor.getSelectedText() == "final_target_word");
    REQUIRE(dt_ms < 100.0);
  }
}

TEST_CASE("StrUtil sanitizes ill-formed UTF-8, embedded NULs, and lone UTF-16 surrogates", "[core][unicode]") {
  const std::string raw = std::string("ok") + std::string("\0", 1) + "\xFF\xFE\x80\xC0\xAF\xED\xA0\x80" +
                          "\xE4\xB8" + "\xF0\x9F\x99\x82" + "end";
  REQUIRE_FALSE(ce::StrUtil::isValidUTF8(raw, true));
  REQUIRE_FALSE(ce::StrUtil::isValidUTF8(raw, false));

  const std::string sanitized_keep_nul = ce::StrUtil::sanitizeUTF8(raw, false);
  REQUIRE(ce::StrUtil::isValidUTF8(sanitized_keep_nul, true));
  REQUIRE_FALSE(ce::StrUtil::isValidUTF8(sanitized_keep_nul, false));
  REQUIRE(ce::StrUtil::utf16Length(sanitized_keep_nul) == ce::StrUtil::utf16Length(raw));

  const std::string sanitized_no_nul = ce::StrUtil::sanitizeUTF8(raw, true);
  REQUIRE(ce::StrUtil::isValidUTF8(sanitized_no_nul, false));
  REQUIRE(sanitized_no_nul.find('\0') == std::string::npos);
  REQUIRE(sanitized_no_nul.find("\xF0\x9F\x99\x82") != std::string::npos);
  REQUIRE(ce::StrUtil::utf16Length(sanitized_no_nul) == ce::StrUtil::utf16Length(raw));

  std::string in_place_valid = "hello \xF0\x9F\x99\x82";
  REQUIRE_FALSE(ce::StrUtil::sanitizeUTF8InPlace(in_place_valid, true));
  std::string in_place_raw = raw;
  REQUIRE(ce::StrUtil::sanitizeUTF8InPlace(in_place_raw, true));
  REQUIRE(in_place_raw == sanitized_no_nul);

  // Lone high/low surrogates and reversed pairs must never encode to CESU-8 surrogates.
  const ce::U16String lone_surrogates = {u'A', 0xD83D, u'B', 0xDE42, 0xDE42, 0xD83D, 0xD83D, 0xDE42, 0xD83D};
  const std::string converted = ce::StrUtil::toUTF8(lone_surrogates);
  REQUIRE(ce::StrUtil::isValidUTF8(converted, false));
  REQUIRE(converted.find("\xF0\x9F\x99\x82") != std::string::npos);

  // Virtual soft-wrap chunking across supplementary-plane emoji must never split a surrogate pair.
  std::string long_emoji_line(5000, 'a');
  for (int i = 0; i < 400; ++i) {
    long_emoji_line += "x\xF0\x9F\x99\x82";
  }
  auto measurer = std::make_shared<FixedWidthMeasurer>();
  ce::EditorCore editor(measurer, ce::CoreOptions{});
  editor.setViewport({240.0F, 320.0F});
  editor.loadDocument(std::make_shared<ce::CoreDocument>(long_emoji_line));
  editor.setWrapMode(ce::WrapMode::CHAR_BREAK);
  ce::EditorRenderModel model;
  editor.buildRenderModel(model);
  const double max_y = editor.getScrollMetrics().max_scroll_y;
  for (int step = 0; step <= 6; ++step) {
    editor.setScroll(0.0, max_y * static_cast<double>(step) / 6.0);
    editor.buildRenderModel(model);
    for (const auto& line : model.lines) {
      for (const auto& run : line.runs) {
        REQUIRE(ce::StrUtil::isValidUTF8(run.utf8_text, false));
      }
    }
  }
}

TEST_CASE("Core line backgrounds span wrapped visual rows, override diff per channel, and shift on edit",
          "[core][decoration][line_background]") {
  auto measurer = std::make_shared<FixedWidthMeasurer>();
  ce::EditorCore editor(measurer, ce::CoreOptions{});
  editor.setViewport({220.0F, 300.0F});
  editor.setWrapMode(ce::WrapMode::CHAR_BREAK);

  ce::CoreRenderStyles styles;
  styles.text_foreground = static_cast<int32_t>(0xFFD7DEE9U);
  styles.diff_added_line_background = static_cast<int32_t>(0xFF1B3025U);
  styles.diff_added_gutter_background = static_cast<int32_t>(0xFF1E3A2CU);
  styles.diff_removed_line_background = static_cast<int32_t>(0xFF342126U);
  styles.diff_removed_gutter_background = static_cast<int32_t>(0xFF3A242AU);
  editor.setRenderStyles(styles);

  constexpr int32_t kSyntaxColor = static_cast<int32_t>(0xFF7AA2F7U);
  constexpr int32_t kExecLineBg = static_cast<int32_t>(0x55F5C542U);
  constexpr int32_t kExecGutterBg = static_cast<int32_t>(0x66F5C542U);
  editor.registerTextStyle(1, {kSyntaxColor, 0, ce::FONT_STYLE_NORMAL});

  auto doc = std::make_shared<ce::CoreDocument>(
      "header\nint execution_line_that_wraps_across_multiple_visual_rows = 42;\ntail");
  editor.loadDocument(doc);
  editor.setLineSpans(1, ce::SpanLayer::SYNTAX, {{0, 3, 1}});
  editor.setLineCodeLens(1, {{0, "debug.run", "Debug"}});

  ce::DiffPresentation diff;
  diff.active = true;
  diff.line_status[1] = ce::DiffLineStatus::ADDED;
  diff.removed_before_line[1] = {ce::DiffRemovedLineEntry{.original_line = 0, .hunk_index = 0, .text = "removed_old"}};
  editor.setDiffPresentation(std::move(diff));

  // Explicit line_color overrides diff line background while preserving diff gutter background.
  REQUIRE(editor.setLineBackground(1, {kExecLineBg, 0}).needs_redraw);
  REQUIRE_FALSE(editor.setLineBackground(1, {kExecLineBg, 0}).needs_redraw);

  ce::EditorRenderModel model;
  editor.buildRenderModel(model);

  std::size_t wrapped_content_rows = 0;
  bool saw_syntax_foreground = false;
  bool saw_codelens = false;
  bool saw_diff_removed = false;
  for (const auto& vl : model.lines) {
    if (vl.kind == ce::VisualLineKind::CONTENT && vl.logical_line == 1) {
      ++wrapped_content_rows;
      CHECK(vl.line_background_color == kExecLineBg);
      CHECK(vl.gutter_background_color == styles.diff_added_gutter_background);
      for (const auto& run : vl.runs) {
        if (run.utf8_text == "int") {
          saw_syntax_foreground = (run.style.color == kSyntaxColor);
        }
      }
    } else if (vl.kind == ce::VisualLineKind::CODELENS) {
      saw_codelens = true;
      CHECK(vl.line_background_color == 0);
      CHECK(vl.gutter_background_color == 0);
    } else if (vl.kind == ce::VisualLineKind::DIFF_REMOVED) {
      saw_diff_removed = true;
      CHECK(vl.line_background_color == styles.diff_removed_line_background);
      CHECK(vl.gutter_background_color == styles.diff_removed_gutter_background);
    }
  }
  REQUIRE(wrapped_content_rows >= 2);
  REQUIRE(saw_syntax_foreground);
  REQUIRE(saw_codelens);
  REQUIRE(saw_diff_removed);

  // Explicit gutter_color overrides diff gutter background as well.
  REQUIRE(editor.setLineBackground(1, {kExecLineBg, kExecGutterBg}).needs_redraw);
  editor.buildRenderModel(model);
  for (const auto& vl : model.lines) {
    if (vl.kind == ce::VisualLineKind::CONTENT && vl.logical_line == 1) {
      CHECK(vl.line_background_color == kExecLineBg);
      CHECK(vl.gutter_background_color == kExecGutterBg);
    }
  }

  // Inserting a line above shifts the background to line 2; clearing restores diff background.
  REQUIRE(editor.replaceText({{0, 0}, {0, 0}}, "prepended\n").handled);
  CHECK(doc->getDecorations().getLineBackground(1).isEmpty());
  CHECK(doc->getDecorations().getLineBackground(2) == ce::CoreLineBackground{kExecLineBg, kExecGutterBg});

  REQUIRE(editor.clearLineBackgrounds().needs_redraw);
  REQUIRE_FALSE(editor.clearLineBackgrounds().needs_redraw);
  CHECK(doc->getDecorations().getLineBackground(2).isEmpty());
}

TEST_CASE("Core gutter hit testing isolates fold lane, detects empty gutter, and guards boundaries",
          "[core][interaction][gutter]") {
  auto measurer = std::make_shared<FixedWidthMeasurer>();
  ce::EditorCore editor(measurer, ce::CoreOptions{});
  editor.setViewport({320.0F, 260.0F});
  editor.setFoldArrowMode(ce::FoldArrowMode::ALWAYS);
  editor.setMaxGutterIcons(1);

  auto doc = std::make_shared<ce::CoreDocument>("fn demo() {\n  body_line_with_lots_of_characters_for_scroll();\n}\n");
  editor.loadDocument(doc);
  editor.setFoldRegions({{0, 2, false}});
  editor.setLineGutterIcons(0, {{"bp.line0"}});
  editor.setLineCodeLens(2, {{0, "cmd.run", "Run"}});

  ce::EditorRenderModel model;
  editor.buildRenderModel(model);
  REQUIRE(model.gutter_icons.size() == 1);
  REQUIRE(model.fold_markers.size() == 1);

  editor.setCursorPosition({1, 4});

  const auto tap = [&](float x, float y) {
    ce::GestureEvent down;
    down.type = ce::EventType::MOUSE_DOWN;
    down.points.push_back({x, y});
    const auto res = editor.handleGestureEvent(down);
    ce::GestureEvent up;
    up.type = ce::EventType::MOUSE_UP;
    up.points.push_back({x, y});
    editor.handleGestureEvent(up);
    return res;
  };

  // 1) Tapping gutter icon on line 0 hits GUTTER_ICON and preserves caret.
  const auto& icon_rect = model.gutter_icons.front().rect;
  const auto icon_tap = tap(icon_rect.x + icon_rect.width * 0.5F, icon_rect.y + icon_rect.height * 0.5F);
  REQUIRE(icon_tap.hit_target.type == ce::HitTargetType::GUTTER_ICON);
  REQUIRE(icon_tap.hit_target.line == 0);
  REQUIRE(icon_tap.hit_target.icon_id == "bp.line0");
  CHECK(editor.getCursorPosition() == ce::TextPosition{1, 4});

  // 2) Tapping empty gutter on line 1 (left of fold lane) hits GUTTER and preserves caret.
  //    A rapid second tap at the same spot stays a discrete GUTTER tap (never DOUBLE_TAP word selection).
  const auto line1_rect = editor.getPositionScreenRect({1, 0});
  const auto empty_tap = tap(6.0F, line1_rect.y + line1_rect.height * 0.5F);
  REQUIRE(empty_tap.hit_target.type == ce::HitTargetType::GUTTER);
  REQUIRE(empty_tap.hit_target.line == 1);
  CHECK(editor.getCursorPosition() == ce::TextPosition{1, 4});
  const auto rapid_second_tap = tap(6.0F, line1_rect.y + line1_rect.height * 0.5F);
  REQUIRE(rapid_second_tap.gesture_type == ce::GestureType::TAP);
  REQUIRE(rapid_second_tap.hit_target.type == ce::HitTargetType::GUTTER);
  REQUIRE(rapid_second_tap.hit_target.line == 1);
  CHECK_FALSE(editor.hasSelection());
  CHECK(editor.getCursorPosition() == ce::TextPosition{1, 4});

  // 3) Tapping inside the fold lane on line 1 (non-foldable) must NOT mis-trigger GUTTER.
  const auto& fold_rect = model.fold_markers.front().rect;
  const auto fold_lane_non_foldable = tap(fold_rect.x + fold_rect.width * 0.5F, line1_rect.y + line1_rect.height * 0.5F);
  REQUIRE(fold_lane_non_foldable.hit_target.type == ce::HitTargetType::NONE);

  // 4) Tapping the fold lane on line 0 hits FOLD_GUTTER and toggles fold.
  const auto fold_tap = tap(fold_rect.x + fold_rect.width * 0.5F, fold_rect.y + fold_rect.height * 0.5F);
  REQUIRE(fold_tap.hit_target.type == ce::HitTargetType::FOLD_GUTTER);
  REQUIRE(fold_tap.hit_target.line == 0);
  REQUIRE_FALSE(editor.isLineVisible(1));
  REQUIRE(editor.unfoldAt(0).handled);

  // 5) Tapping CodeLens virtual row gutter does NOT trigger GUTTER.
  editor.buildRenderModel(model);
  const auto codelens_it = std::ranges::find_if(
      model.lines, [](const ce::VisualLine& vl) { return vl.kind == ce::VisualLineKind::CODELENS; });
  REQUIRE(codelens_it != model.lines.end());
  const auto codelens_gutter_tap = tap(6.0F, codelens_it->line_number_position.y);
  REQUIRE(codelens_gutter_tap.hit_target.type == ce::HitTargetType::NONE);

  // 6) Tapping below the last line in the gutter does NOT trigger GUTTER.
  const auto below_tap = tap(6.0F, 240.0F);
  REQUIRE(below_tap.hit_target.type == ce::HitTargetType::NONE);

  // 7) FoldArrowMode::HIDDEN: tapping line 0's blank number area hits GUTTER instead of folding invisibly.
  editor.setFoldArrowMode(ce::FoldArrowMode::HIDDEN);
  editor.buildRenderModel(model);
  const auto line0_rect = editor.getPositionScreenRect({0, 0});
  const auto hidden_fold_tap = tap(4.0F, line0_rect.y + line0_rect.height * 0.5F);
  REQUIRE(hidden_fold_tap.hit_target.type == ce::HitTargetType::GUTTER);
  REQUIRE(hidden_fold_tap.hit_target.line == 0);
  REQUIRE(editor.isLineVisible(1));

  // 8) Non-sticky gutter scrolled horizontally out of view must not hijack taps in the text area.
  editor.setGutterSticky(false);
  editor.setScroll(200.0, 0.0);
  editor.buildRenderModel(model);
  const auto scrolled_tap = tap(4.0F, line1_rect.y + line1_rect.height * 0.5F);
  REQUIRE(scrolled_tap.hit_target.type == ce::HitTargetType::NONE);
}
