#include <catch2/catch_amalgamated.hpp>

#include "core_test_support.h"
#include "core/document.h"

#include <algorithm>
#include <iterator>
#include <memory>
#include <random>
#include <string>
#include <vector>

namespace ce = huxerui::codeeditor;

using codeeditor_test::FixedWidthMeasurer;
using codeeditor_test::ReferenceByteOffset;

namespace {

using Tokens = std::vector<std::string>;

std::string JoinTokens(const Tokens& tokens) {
  std::string text;
  for (const auto& token : tokens) text += token;
  return text;
}

const std::string& RandomToken(std::mt19937& rng) {
  static const Tokens tokens = {"x", "y", " ", "\t", "\xE4\xB8\xAD", "\xF0\x9F\x99\x82", "e\xCC\x81", "\n", "\r\n"};
  return tokens[rng() % tokens.size()];
}

struct EditHistory {
  struct Step {
    std::string before;
    std::string after;
    ce::TextRange selection_before;
    ce::TextRange selection_after;
  };

  ce::EditorCore editor{std::make_shared<FixedWidthMeasurer>(), ce::CoreOptions{}};
  std::shared_ptr<ce::CoreDocument> doc;
  std::string replay;
  std::vector<Step> steps;

  explicit EditHistory(const std::string& text) : doc(std::make_shared<ce::CoreDocument>(text)), replay(text) {
    editor.setViewport({640, 320});
    editor.loadDocument(doc);
  }

  void Verify(const ce::EditorActionResult& result, const std::string& expected) {
    REQUIRE(result.handled);
    REQUIRE_FALSE(result.text_changes.empty());
    for (const auto& change : result.text_changes) {
      const auto start = ReferenceByteOffset(replay, change.range.start);
      const auto end = ReferenceByteOffset(replay, change.range.end);
      REQUIRE(start <= end);
      REQUIRE(replay.substr(start, end - start) == change.old_text);
      replay.replace(start, end - start, change.new_text);
    }
    REQUIRE(replay == expected);
    REQUIRE(doc->getU8Text() == expected);
    REQUIRE(doc->verifyInvariants());
    REQUIRE(result.cursor_after == editor.getCursorPosition());
    REQUIRE(result.selection_after == editor.getSelection());
    REQUIRE(result.has_selection_after == editor.hasSelection());
  }

  void Record(const ce::EditorActionResult& result, const std::string& expected) {
    steps.push_back({replay, expected, result.selection_before, editor.getSelection()});
    Verify(result, expected);
    REQUIRE(editor.canUndo());
    REQUIRE_FALSE(editor.canRedo());
  }

  void CheckHistory() {
    for (std::size_t i = steps.size(); i > 0; --i) {
      CAPTURE(i);
      const auto& step = steps[i - 1];
      const auto undo = editor.undo();
      REQUIRE(undo.text_change_kind == ce::TextChangeKind::UNDO);
      Verify(undo, step.before);
      REQUIRE(editor.getSelection() == step.selection_before);
    }
    REQUIRE_FALSE(editor.canUndo());
    for (std::size_t i = 0; i < steps.size(); ++i) {
      CAPTURE(i);
      const auto redo = editor.redo();
      REQUIRE(redo.text_change_kind == ce::TextChangeKind::REDO);
      Verify(redo, steps[i].after);
      REQUIRE(editor.getSelection() == steps[i].selection_after);
    }
    REQUIRE_FALSE(editor.canRedo());
  }
};

void CheckEditSessions(std::size_t trials) {
  constexpr unsigned seed = 0xCE11AB1E;
  std::mt19937 rng(seed);
  for (std::size_t trial = 0; trial < trials; ++trial) {
    CAPTURE(seed, trial);
    Tokens text(48);
    for (auto& token : text) token = RandomToken(rng);
    EditHistory h(JoinTokens(text));
    for (int step = 0; step < 16; ++step) {
      CAPTURE(step);
      std::vector<ce::TextPosition> pos{{0, 0}};
      for (const auto& token : text) {
        const auto p = pos.back();
        pos.push_back(token.ends_with('\n') ? ce::TextPosition{p.line + 1, 0}
                                          : ce::TextPosition{p.line, p.column + ce::StrUtil::utf16Length(token)});
      }
      if (step % 3 == 0) {
        const auto at = rng() % pos.size();
        h.editor.setCursorPosition(pos[at]);
        const auto& token = RandomToken(rng);
        text.insert(text.begin() + at, token);
        h.Record(h.editor.insertLiteralText(token), JoinTokens(text));
        continue;
      }

      // Two adjacent deletions, a boundary insertion and a separate replacement share the original coordinates.
      const auto at = rng() % (text.size() - 3);
      const auto last = text.size() - 1;
      const auto insert = pos[at + (rng() % 2) * 2];
      const auto& token = RandomToken(rng);
      const std::string replacement = "id" + RandomToken(rng);
      std::vector<ce::TextEdit> edits{
          {{pos[at], pos[at + 1]}, ""}, {{pos[at + 1], pos[at + 2]}, ""},
          {{insert, insert}, token}, {{pos[last], pos.back()}, replacement},
      };
      std::shuffle(edits.begin(), edits.end(), rng);
      h.editor.setSelection({pos[at + 2], pos[at]});
      text.back() = replacement;
      text.erase(text.begin() + at, text.begin() + at + 2);
      text.insert(text.begin() + at, token);
      h.Record(h.editor.applyTextEdits(std::move(edits)), JoinTokens(text));
    }
    h.CheckHistory();
  }
}

void CheckUnicodeSeams(std::size_t trials) {
  struct Seam {
    std::string left, removed, inserted, right;
  };
  const std::string person = "\xF0\x9F\x91\xA9";
  const Seam seams[] = {
      {"e", "", "\xCC\x81", "()"}, {person, "", "\xF0\x9F\x8F\xBD", "!"},
      {person, "", "\xE2\x80\x8D", "\xF0\x9F\x92\xBB"}, {"\r", "X", "", "\n"},
      {"\r", "", "\n", "tail"}, {"head", "", "\r", "\n"}, {"\r", "X", "\ncode\r", "\n"},
  };
  constexpr unsigned seed = 0xCE21E01;
  std::mt19937 rng(seed);
  for (std::size_t trial = 0; trial < trials; ++trial) {
    const auto& seam = seams[trial % std::size(seams)];
    std::string prefix, suffix;
    for (unsigned i = 0, n = rng() % 12; i < n; ++i) prefix += RandomToken(rng);
    for (unsigned i = 0, n = rng() % 12; i < n; ++i) suffix += RandomToken(rng);
    prefix += seam.left;
    suffix = seam.right + suffix;
    CAPTURE(seed, trial, prefix, suffix);
    EditHistory h(prefix + seam.removed + suffix);
    const auto line = static_cast<std::size_t>(std::count(prefix.begin(), prefix.end(), '\n')) + prefix.ends_with('\r');
    const auto eol = prefix.find_last_of("\r\n");
    const auto column = ce::StrUtil::utf16Length(prefix.substr(eol == std::string::npos ? 0 : eol + 1));
    h.editor.setSelection({{line, column}, {line, column + ce::StrUtil::utf16Length(seam.removed)}});
    h.Record(seam.inserted.empty() ? h.editor.backspace() : h.editor.insertLiteralText(seam.inserted),
             prefix + seam.inserted + suffix);
    h.CheckHistory();
  }
}

void CheckLineCommands(std::size_t trials) {
  constexpr unsigned seed = 0xCE31E01;
  std::mt19937 rng(seed);
  const std::string endings[] = {"\n", "\r", "\r\n"};
  for (std::size_t trial = 0; trial < trials; ++trial) {
    Tokens lines(5 + rng() % 8);
    std::string text;
    for (std::size_t i = 0; i < lines.size(); ++i) {
      if (i != 0) {
        auto eol = endings[rng() % 3];
        if (text.ends_with('\r') && eol == "\n") eol = "\r\n";
        text += eol;
      }
      if (rng() % 3 != 0) lines[i] = "line" + std::to_string(i);
      text += lines[i];
    }
    const auto first = 1 + rng() % (lines.size() - 2);
    const auto end = first + 1 + rng() % (lines.size() - first - 1);
    CAPTURE(seed, trial, first, end, text);
    EditHistory h(text);
    const ce::TextPosition start{first, 0}, finish{end, 0};
    h.editor.setSelection(rng() % 2 ? ce::TextRange{start, finish} : ce::TextRange{finish, start});
    ce::EditorActionResult result;
    const auto begin = lines.begin() + first;
    const auto limit = lines.begin() + end;
    switch (trial % 5) {
      case 0:
        result = h.editor.moveLineUp();
        std::rotate(begin - 1, begin, limit);
        break;
      case 1:
        result = h.editor.moveLineDown();
        std::rotate(begin, limit, limit + 1);
        break;
      case 2:
      case 3: {
        const bool up = trial % 5 == 2;
        result = up ? h.editor.copyLineUp() : h.editor.copyLineDown();
        const Tokens copy(begin, limit);
        lines.insert(up ? begin : limit, copy.begin(), copy.end());
        break;
      }
      default:
        result = h.editor.deleteLine();
        lines.erase(begin, limit);
    }
    REQUIRE(h.doc->getLineCount() == lines.size());
    for (std::size_t i = 0; i < lines.size(); ++i) REQUIRE(h.doc->getLineU8Text(i) == lines[i]);
    // Empty neighboring lines can exchange places without changing a byte.
    const auto after = h.doc->getU8Text();
    if (after == text) {
      REQUIRE(result.text_changes.empty());
      REQUIRE_FALSE(h.editor.canUndo());
    } else {
      h.Record(result, after);
      h.CheckHistory();
    }
  }
}

void CheckSnippetEdits(std::size_t trials) {
  constexpr unsigned seed = 0xCE41AB1E;
  std::mt19937 rng(seed);
  for (std::size_t trial = 0; trial < trials; ++trial) {
    const std::string eol = rng() % 2 ? "\n" : "\r\n";
    std::string prefix(rng() % 8, ' ');
    if (trial % 3 == 0) prefix += "/*\xF0\x9F\x99\x82*/ ";
    const auto column = ce::StrUtil::utf16Length(prefix);
    const std::string typed = rng() % 2 ? "pr" : "";
    const auto name = "item" + std::to_string(rng() % 100);
    const auto replacement = "id" + std::to_string(rng() % 100);
    const auto import_text = "import lib;" + eol;
    CAPTURE(seed, trial, prefix, typed, name);
    EditHistory h(prefix + typed + eol + "--tail");
    const ce::TextRange primary{{0, column}, {0, column + typed.size()}};
    h.editor.setSelection(primary);
    const auto expand = [&](const std::string& value) {
      return "let " + value + " = 0;" + eol + "use(" + value + ");";
    };
    std::vector<ce::TextEdit> edits{
        {primary, expand("${1:" + name + "}") + "$0"},
        {{{0, 0}, {0, 0}}, import_text}, {{{1, 0}, {1, 1}}, ""}, {{{1, 1}, {1, 2}}, ""},
    };
    std::shuffle(edits.begin() + 1, edits.end(), rng);
    h.Record(h.editor.applyTextEdits(std::move(edits), true), import_text + prefix + expand(name) + eol + "tail");
    REQUIRE(h.editor.isInLinkedEditing());
    REQUIRE(h.editor.getSelectedText() == name);
    h.Record(h.editor.insertText(replacement), import_text + prefix + expand(replacement) + eol + "tail");
    REQUIRE(h.editor.isInLinkedEditing());
    h.CheckHistory();
  }
}

void CheckDeletionBoundaries(std::size_t trials) {
  constexpr unsigned seed = 0xCE51AB1E;
  std::mt19937 rng(seed);
  for (std::size_t trial = 0; trial < trials; ++trial) {
    const bool unsafe = trial % 2 == 0;
    const auto count = 2 + rng() % 7;
    const std::string prefix = unsafe ? "a\r" : "a\r\n";
    const auto original = prefix + std::string(count, 'X') + "\nb";
    CAPTURE(seed, trial, original);
    EditHistory h(original);
    std::vector<ce::TextRange> ranges;
    for (std::size_t i = 0; i < count; ++i) ranges.push_back({{1, i}, {1, i + 1}});
    std::shuffle(ranges.begin(), ranges.end(), rng);
    const bool linked = trial % 4 < 2;
    if (linked) {
      REQUIRE(h.editor.startLinkedEditing({ce::TabStopGroup{1, ranges, "X"}}).handled);
    } else {
      REQUIRE(h.editor.search({.pattern = "X"}).handled);
      REQUIRE(h.editor.getSearchState().match_count == count);
    }
    const auto selection = h.editor.getSelection();
    const auto result = linked ? h.editor.backspace() : h.editor.replaceAllSearchMatches("");
    if (unsafe) {
      REQUIRE(result.text_changes.empty());
      REQUIRE(h.doc->getU8Text() == original);
      REQUIRE(h.editor.getSelection() == selection);
      REQUIRE_FALSE(h.editor.canUndo());
      REQUIRE(h.editor.isInLinkedEditing() == linked);
      if (!linked) REQUIRE(h.editor.getSearchState().match_count == count);
      REQUIRE(h.doc->verifyInvariants());
    } else {
      h.Record(result, prefix + "\nb");
      h.CheckHistory();
    }
  }
}

}  // namespace

TEST_CASE("Random editing sessions preserve history and replayable text changes", "[core][edit][history][random]") {
  SECTION("Interleaved insertions and shuffled adjacent edits") { CheckEditSessions(6); }
  SECTION("Grapheme and CRLF boundaries") { CheckUnicodeSeams(28); }
  SECTION("Moving, copying and deleting mixed-ending lines") { CheckLineCommands(30); }
  SECTION("Snippet expansion with imports, adjacent deletions and mirrors") { CheckSnippetEdits(12); }
  SECTION("Search and linked deletions at CRLF boundaries") { CheckDeletionBoundaries(16); }
}

TEST_CASE("Extended randomized editing and history checks", "[.stress]") {
  SECTION("Edit sessions") { CheckEditSessions(1'000); }
  SECTION("Unicode") { CheckUnicodeSeams(25'000); }
  SECTION("Line commands") { CheckLineCommands(12'000); }
  SECTION("Snippet edits") { CheckSnippetEdits(5'000); }
  SECTION("Adjacent deletions") { CheckDeletionBoundaries(10'000); }
}
