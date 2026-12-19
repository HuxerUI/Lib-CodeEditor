#include <catch2/catch_amalgamated.hpp>

#include <huxerui/codeeditor/diff.h>
#include "core/diff.h"
#include "core/document.h"
#include "core/editor_core.h"

#include <memory>
#include <random>
#include <string>
#include <vector>

namespace {

namespace ce = huxerui::codeeditor;

class DiffTestMeasurer final : public ce::CoreTextMeasurer {
 public:
  float measureWidth(std::string_view utf8_text, int32_t) override {
    return static_cast<float>(utf8_text.size()) * 8.0F;
  }

  float measureInlayHintWidth(std::string_view utf8_text) override {
    return static_cast<float>(utf8_text.size()) * 7.0F;
  }

  float measureIconWidth(std::string_view) override { return 16.0F; }

  ce::CoreFontMetrics getFontMetrics() override { return {-12.0F, 4.0F}; }
};

std::string MakeNumberedLines(std::size_t count, std::string_view prefix = "line_") {
  std::string out;
  out.reserve(count * 16);
  for (std::size_t i = 0; i < count; ++i) {
    if (i > 0) out.push_back('\n');
    out.append(prefix);
    out += std::to_string(i);
  }
  return out;
}

void RequireHunkRoundTrip(const std::string& original, const std::string& modified,
                          ce::DiffAlgorithm algorithm = ce::DiffAlgorithm::Histogram) {
  const auto diff = ce::ComputeDiff(original, modified, {.algorithm = algorithm});
  const auto source = ce::splitDiffLinesUtf8(original);
  ce::CoreDocument target(modified);
  REQUIRE(diff.original_line_count == source.size());
  REQUIRE(diff.modified_line_count == target.getLineCount());
  REQUIRE(diff.IsEmpty() == (original == modified));

  // Applying bottom-up keeps the remaining ranges in their pre-edit coordinates.
  std::size_t left = source.size();
  std::size_t right = target.getLineCount();
  for (auto it = diff.hunks.rbegin(); it != diff.hunks.rend(); ++it) {
    const auto from = it->original_range;
    const auto to = it->modified_range;
    REQUIRE(from.start_line <= left);
    REQUIRE(to.start_line <= right);
    REQUIRE(from.line_count <= left - from.start_line);
    REQUIRE(to.line_count <= right - to.start_line);
    const std::vector<std::string> replacement(source.begin() + from.start_line, source.begin() + from.EndLine());
    const auto edit = ce::buildHunkReplacementEdit(target, to, replacement);
    target.replaceU8Text(edit.range, edit.new_text);
    left = from.start_line;
    right = to.start_line;
  }
  REQUIRE(target.getU8Text() == original);
  REQUIRE(target.verifyInvariants());
}

}  // namespace

TEST_CASE("Diff hunks reconstruct empty and populated documents in both directions", "[core][diff][roundtrip]") {
  for (const std::string text : {"x", "\n", "\nalpha\nbeta", "one\ntwo\n"}) {
    CAPTURE(text);
    RequireHunkRoundTrip("", text);
    RequireHunkRoundTrip(text, "");
  }
}

TEST_CASE("Diff hunks add and remove trailing line breaks without changing the last line", "[core][diff][roundtrip]") {
  for (const std::string base : {"last", "first\nlast", "first\nlast\n"}) {
    CAPTURE(base);
    RequireHunkRoundTrip(base, base + "\n");
    RequireHunkRoundTrip(base + "\n", base);
  }
}

TEST_CASE("Histogram and Myers reconstruct randomized edits with repeated lines", "[core][diff][roundtrip]") {
  std::mt19937 rng(0xD1FFu);
  const std::vector<std::string> tokens = {"", "{", "}", "  return;", "id", "\xE4\xB8\xAD", "\xF0\x9F\x99\x82"};
  auto join = [](const std::vector<std::string>& lines) {
    std::string text;
    for (std::size_t i = 0; i < lines.size(); ++i) {
      if (i) text += '\n';
      text += lines[i];
    }
    return text;
  };
  for (int trial = 0; trial < 128; ++trial) {
    std::vector<std::string> lines(1 + rng() % 48);
    for (auto& line : lines) line = tokens[rng() % tokens.size()];
    const auto original = join(lines);
    for (int i = 0; i < 12; ++i) {
      const auto index = rng() % (lines.size() + 1);
      const auto op = rng() % 3;
      if (op == 0 || index == lines.size()) {
        lines.insert(lines.begin() + index, tokens[rng() % tokens.size()]);
      } else if (op == 1) {
        lines.erase(lines.begin() + index);
      } else {
        lines[index] = tokens[rng() % tokens.size()];
      }
    }
    const auto modified = join(lines);
    for (auto algorithm : {ce::DiffAlgorithm::Histogram, ce::DiffAlgorithm::Myers}) {
      CAPTURE(trial, algorithm, original, modified);
      RequireHunkRoundTrip(original, modified, algorithm);
      RequireHunkRoundTrip(modified, original, algorithm);
    }
  }
}

TEST_CASE("ComputeDiff handles identical, insert, delete, and trailing EOF deletions", "[core][diff]") {
  SECTION("identical texts produce empty diff") {
    const auto empty = ce::ComputeDiff("", "");
    REQUIRE(empty.IsEmpty());
    REQUIRE(empty.original_line_count == 1);
    REQUIRE(empty.modified_line_count == 1);

    const auto same = ce::ComputeDiff("alpha\nbeta\ngamma", "alpha\nbeta\ngamma");
    REQUIRE(same.IsEmpty());
    REQUIRE(same.stats.hunk_count == 0);
  }

  SECTION("pure insertion in middle") {
    const auto diff = ce::ComputeDiff("a\nc", "a\nb1\nb2\nc");
    REQUIRE(diff.hunks.size() == 1);
    REQUIRE(diff.hunks[0].type == ce::DiffChangeType::Insert);
    REQUIRE(diff.hunks[0].original_range == ce::DiffLineRange{1, 0});
    REQUIRE(diff.hunks[0].modified_range == ce::DiffLineRange{1, 2});
    REQUIRE(diff.stats.added_lines == 2);
    REQUIRE(diff.stats.deleted_lines == 0);
  }

  SECTION("pure deletion at EOF anchors after last modified line") {
    const auto diff = ce::ComputeDiff("first\nsecond\nthird", "first");
    REQUIRE(diff.hunks.size() == 1);
    REQUIRE(diff.hunks[0].type == ce::DiffChangeType::Delete);
    REQUIRE(diff.hunks[0].original_range == ce::DiffLineRange{1, 2});
    REQUIRE(diff.hunks[0].modified_range == ce::DiffLineRange{1, 0});
    REQUIRE(diff.stats.deleted_lines == 2);

    const auto orig_lines = ce::splitDiffLinesUtf8("first\nsecond\nthird");
    const auto pres = ce::buildUnifiedDiffPresentation(diff, orig_lines, 1, ce::InlineDiffOptions{});
    REQUIRE(pres.removed_before_line.empty());
    REQUIRE(pres.removed_after_last_line.size() == 2);
    REQUIRE(pres.removed_after_last_line[0].text == "second");
    REQUIRE(pres.removed_after_last_line[1].text == "third");
  }
}

TEST_CASE("ComputeDiff produces accurate UTF-16 word and character inline spans", "[core][diff][inline]") {
  SECTION("word granularity highlights only changed identifier") {
    const auto diff = ce::ComputeDiff("int count = oldValue + 1;", "int count = newValue + 1;");
    REQUIRE(diff.hunks.size() == 1);
    REQUIRE(diff.hunks[0].type == ce::DiffChangeType::Modify);
    REQUIRE(diff.hunks[0].original_inline_spans.size() == 1);
    REQUIRE(diff.hunks[0].modified_inline_spans.size() == 1);
    REQUIRE(diff.hunks[0].original_inline_spans[0] == ce::DiffInlineSpan{0, 12, 8});
    REQUIRE(diff.hunks[0].modified_inline_spans[0] == ce::DiffInlineSpan{0, 12, 8});
  }

  SECTION("character granularity handles UTF-16 surrogate pairs for emoji") {
    // "A🙂B" in UTF-16: 'A'(col 0, len 1), '🙂'(col 1, len 2), 'B'(col 3, len 1)
    ce::DiffCompareOptions opts;
    opts.inline_granularity = ce::DiffInlineGranularity::Character;
    const auto diff = ce::ComputeDiff("A\xF0\x9F\x99\x82" "B", "A\xF0\x9F\x99\x82" "X", opts);
    REQUIRE(diff.hunks.size() == 1);
    REQUIRE(diff.hunks[0].original_inline_spans.size() == 1);
    REQUIRE(diff.hunks[0].original_inline_spans[0] == ce::DiffInlineSpan{0, 3, 1});
    REQUIRE(diff.hunks[0].modified_inline_spans.size() == 1);
    REQUIRE(diff.hunks[0].modified_inline_spans[0] == ce::DiffInlineSpan{0, 3, 1});
  }
}

TEST_CASE("Inline diff counts UTF-16 columns before falling back to a line highlight", "[core][diff][inline]") {
  const std::size_t columns = GENERATE(4095, 4096, 4097);
  CAPTURE(columns);
  const std::string prefix = "\xf0\x9f\x99\x82" + std::string(columns - 4, 'x') + " ";
  const auto diff = ce::ComputeDiff(prefix + "a", prefix + "b");
  REQUIRE(diff.hunks.size() == 1);
  const auto& hunk = diff.hunks.front();
  REQUIRE(hunk.type == ce::DiffChangeType::Modify);
  CHECK(hunk.original_range == ce::DiffLineRange{0, 1});
  CHECK(hunk.modified_range == ce::DiffLineRange{0, 1});
  std::vector<ce::DiffInlineSpan> expected;
  if (columns <= 4096) expected.push_back({0, columns - 1, 1});
  CHECK(hunk.original_inline_spans == expected);
  CHECK(hunk.modified_inline_spans == expected);
}

TEST_CASE("Character diff limits token work without dropping a change in a minified line", "[core][diff][inline]") {
  const std::size_t tokens = GENERATE(2048, 2049);
  CAPTURE(tokens);
  const std::string prefix(tokens - 1, 'a');
  const auto diff = ce::ComputeDiff(prefix + "1", prefix + "2",
                                    {.inline_granularity = ce::DiffInlineGranularity::Character});
  REQUIRE(diff.hunks.size() == 1);
  const auto& hunk = diff.hunks.front();
  REQUIRE(hunk.type == ce::DiffChangeType::Modify);
  CHECK(hunk.original_range == ce::DiffLineRange{0, 1});
  CHECK(hunk.modified_range == ce::DiffLineRange{0, 1});
  std::vector<ce::DiffInlineSpan> expected;
  if (tokens <= 2048) expected.push_back({0, tokens - 1, 1});
  CHECK(hunk.original_inline_spans == expected);
  CHECK(hunk.modified_inline_spans == expected);
}

TEST_CASE("Large modified hunks keep their full ranges when inline highlighting is skipped", "[core][diff][inline]") {
  const std::size_t lines = GENERATE(255, 256, 257);
  CAPTURE(lines);
  const auto diff = ce::ComputeDiff(MakeNumberedLines(lines, "config.old = "),
                                    MakeNumberedLines(lines, "config.new = "));
  REQUIRE(diff.hunks.size() == 1);
  const auto& hunk = diff.hunks.front();
  REQUIRE(hunk.type == ce::DiffChangeType::Modify);
  CHECK(hunk.original_range == ce::DiffLineRange{0, lines});
  CHECK(hunk.modified_range == ce::DiffLineRange{0, lines});
  const std::size_t highlighted = lines <= 256 ? lines : 0;
  REQUIRE(hunk.original_inline_spans.size() == highlighted);
  REQUIRE(hunk.modified_inline_spans.size() == highlighted);
  for (std::size_t line = 0; line < highlighted; ++line) {
    CHECK(hunk.original_inline_spans[line] == ce::DiffInlineSpan{line, 7, 3});
    CHECK(hunk.modified_inline_spans[line] == ce::DiffInlineSpan{line, 7, 3});
  }
}

TEST_CASE("ComputeDiff respects whitespace, EOL, Histogram, and Myers options", "[core][diff][options]") {
  SECTION("whitespace normalization modes") {
    const std::string a = "  int x = 1;\n";
    const std::string b = "int x =   1;\n";

    REQUIRE_FALSE(ce::ComputeDiff(a, b, {.whitespace = ce::DiffWhitespaceMode::Exact}).IsEmpty());
    REQUIRE_FALSE(ce::ComputeDiff(a, b, {.whitespace = ce::DiffWhitespaceMode::IgnoreLeadingTrailing}).IsEmpty());
    REQUIRE(ce::ComputeDiff(a, b, {.whitespace = ce::DiffWhitespaceMode::IgnoreAll}).IsEmpty());

    const std::string lead_a = "    return 0;";
    const std::string lead_b = "return 0;   ";
    REQUIRE(ce::ComputeDiff(lead_a, lead_b, {.whitespace = ce::DiffWhitespaceMode::IgnoreLeadingTrailing}).IsEmpty());
  }

  SECTION("EOL ignore option") {
    const std::string lf = "a\nb\nc\n";
    const std::string crlf = "a\r\nb\r\nc\r\n";
    REQUIRE(ce::ComputeDiff(lf, crlf, {.ignore_eol = true}).IsEmpty());
    REQUIRE_FALSE(ce::ComputeDiff(lf, crlf, {.ignore_eol = false}).IsEmpty());
  }

  SECTION("Histogram and Myers both handle repeated braces and large diffs accurately") {
    const std::string orig =
        "void foo() {\n"
        "  step1();\n"
        "}\n"
        "\n"
        "void bar() {\n"
        "  step2();\n"
        "}\n";
    const std::string mod =
        "void foo() {\n"
        "  step1();\n"
        "}\n"
        "\n"
        "void inserted() {\n"
        "  helper();\n"
        "}\n"
        "\n"
        "void bar() {\n"
        "  step2();\n"
        "}\n";

    const auto hist = ce::ComputeDiff(orig, mod, {.algorithm = ce::DiffAlgorithm::Histogram});
    const auto myers = ce::ComputeDiff(orig, mod, {.algorithm = ce::DiffAlgorithm::Myers});
    REQUIRE(hist.hunks.size() == 1);
    REQUIRE(hist.hunks[0].type == ce::DiffChangeType::Insert);
    REQUIRE(hist.hunks[0].modified_range.line_count == 4);
    REQUIRE(myers.hunks.size() == 1);
    REQUIRE(myers.hunks[0].modified_range.line_count == 4);
  }

  SECTION("Large 4k-line diff with 20 scattered edits uses linear-space Myers cleanly") {
    std::string orig = MakeNumberedLines(4000);
    std::string mod = orig;
    for (std::size_t k = 100; k < 4000; k += 200) {
      const std::string needle = "line_" + std::to_string(k);
      const auto pos = mod.find(needle);
      REQUIRE(pos != std::string::npos);
      mod.replace(pos, needle.size(), "changed_" + std::to_string(k));
    }
    const auto diff = ce::ComputeDiff(orig, mod, {.algorithm = ce::DiffAlgorithm::Myers});
    REQUIRE(diff.hunks.size() == 20);
    REQUIRE(diff.stats.modified_lines == 20);
    for (std::size_t i = 0; i < diff.hunks.size(); ++i) {
      REQUIRE(diff.hunks[i].original_range == ce::DiffLineRange{100 + 200 * i, 1});
      REQUIRE(diff.hunks[i].modified_range == diff.hunks[i].original_range);
    }
  }
}

TEST_CASE("DiffResult navigation queries and unchanged-region collapse computation", "[core][diff][queries]") {
  const std::string orig = MakeNumberedLines(30);
  std::string mod = orig;
  const auto p2 = mod.find("line_2");
  mod.replace(p2, 6, "mod_2");
  const auto p25 = mod.find("line_25");
  mod.replace(p25, 7, "mod_25");

  const auto diff = ce::ComputeDiff(orig, mod);
  REQUIRE(diff.hunks.size() == 2);
  REQUIRE(diff.FindHunkAtModifiedLine(2) == 0);
  REQUIRE(diff.FindHunkAtModifiedLine(25) == 1);
  REQUIRE(diff.FindHunkAtModifiedLine(10) == std::nullopt);

  REQUIRE(diff.NextHunkIndex(0, true) == 0);
  REQUIRE(diff.NextHunkIndex(2, true) == 1);
  REQUIRE(diff.NextHunkIndex(25, true) == 0);
  REQUIRE(diff.NextHunkIndex(25, false) == std::nullopt);

  REQUIRE(diff.PreviousHunkIndex(29, true) == 1);
  REQUIRE(diff.PreviousHunkIndex(25, true) == 0);
  REQUIRE(diff.PreviousHunkIndex(2, true) == 1);
  REQUIRE(diff.PreviousHunkIndex(2, false) == std::nullopt);

  const auto collapsed = diff.ComputeUnchangedRegions(3, 4);
  // Lines [3..24] = 22 unchanged lines; keep 3 after hunk 0 (3,4,5) and 3 before hunk 1 (22,23,24) -> [6..21] = 16 lines.
  REQUIRE(collapsed.size() == 1);
  REQUIRE(collapsed[0].original_range == ce::DiffLineRange{6, 16});
  REQUIRE(collapsed[0].modified_range == ce::DiffLineRange{6, 16});
}

TEST_CASE("Diff context on both sides is excluded from the minimum fold size", "[core][diff][collapse]") {
  const std::size_t gap = GENERATE(7, 8, 9);
  CAPTURE(gap);
  const auto common = "\n" + MakeNumberedLines(gap) + "\n";
  const auto diff = ce::ComputeDiff("before" + common + "after", "first" + common + "last");
  REQUIRE(diff.hunks.size() == 2);
  const auto regions = diff.ComputeUnchangedRegions(2, 4);
  if (gap < 8) {
    CHECK(regions.empty());
  } else {
    REQUIRE(regions.size() == 1);
    CHECK(regions.front().original_range == ce::DiffLineRange{3, gap - 4});
    CHECK(regions.front().modified_range == ce::DiffLineRange{3, gap - 4});
  }
}

TEST_CASE("EditorCore layout renders EOF removals, collapsed banners, spacers, and exact line bands",
          "[core][diff][layout]") {
  auto measurer = std::make_shared<DiffTestMeasurer>();
  ce::EditorCore editor(measurer, ce::CoreOptions{});
  editor.setViewport({600.0F, 400.0F});

  ce::CoreRenderStyles styles;
  styles.text_foreground = static_cast<int32_t>(0xFFFFFFFF);
  styles.diff_added_line_background = static_cast<int32_t>(0xFF1B3025);
  styles.diff_removed_line_background = static_cast<int32_t>(0xFF342126);
  styles.diff_modified_line_background = static_cast<int32_t>(0xFF1D2C3F);
  styles.diff_removed_word.background_color = static_cast<int32_t>(0xFF632F39);
  styles.diff_modified_word.background_color = static_cast<int32_t>(0xFF2E527D);
  styles.diff_added_overview_color = static_cast<int32_t>(0xCC4ADE80);
  styles.diff_removed_overview_color = static_cast<int32_t>(0xCCF7768E);
  styles.diff_modified_overview_color = static_cast<int32_t>(0xCC7AA2F7);
  editor.setRenderStyles(styles);

  SECTION("trailing deleted lines render below the final content line") {
    auto doc = std::make_shared<ce::CoreDocument>("keep_line");
    editor.loadDocument(doc);
    editor.computeDiff("keep_line\ndeleted_tail_1\ndeleted_tail_2");

    ce::EditorRenderModel model;
    editor.buildRenderModel(model);
    REQUIRE(model.lines.size() == 3);
    REQUIRE(model.lines[0].kind == ce::VisualLineKind::CONTENT);
    REQUIRE(model.lines[1].kind == ce::VisualLineKind::DIFF_REMOVED);
    REQUIRE(model.lines[2].kind == ce::VisualLineKind::DIFF_REMOVED);
    REQUIRE(model.lines[1].secondary_line_number == 2);
    REQUIRE(model.lines[2].secondary_line_number == 3);
    REQUIRE(model.lines[1].line_number_position.y > model.lines[0].line_number_position.y);
    REQUIRE_FALSE(model.vertical_scrollbar_markers.empty());
  }

  SECTION("collapsed unchanged region hides middle lines and emits DIFF_COLLAPSED banner") {
    const std::string orig = MakeNumberedLines(25);
    std::string mod = orig;
    mod.replace(mod.find("line_0"), 6, "mod_0");
    mod.replace(mod.find("line_24"), 7, "mod_24");

    auto doc = std::make_shared<ce::CoreDocument>(mod);
    editor.loadDocument(doc);
    ce::InlineDiffOptions opts;
    opts.collapse_unchanged_regions = true;
    opts.unchanged_context_lines = 2;
    opts.min_collapse_lines = 4;
    editor.computeDiff(orig, opts);

    ce::EditorRenderModel model;
    editor.buildRenderModel(model);

    bool found_collapsed = false;
    for (const auto& vl : model.lines) {
      if (vl.kind == ce::VisualLineKind::DIFF_COLLAPSED) {
        found_collapsed = true;
        REQUIRE(vl.diff_region_id == 0);
      }
    }
    REQUIRE(found_collapsed);
  }

  SECTION("AlignedSpacers mode emits DIFF_SPACER rows and getLineBandRange reflects real geometry") {
    auto doc = std::make_shared<ce::CoreDocument>("top\nbottom");
    editor.loadDocument(doc);
    const auto diff = ce::ComputeDiff("top\nbottom", "top\nins1\nins2\nins3\nbottom");
    auto left_pres = ce::buildSideBySidePanePresentation(diff, true, true, true, true, true, false, 3, 4);
    editor.setDiffPresentation(std::move(left_pres));

    ce::EditorRenderModel model;
    editor.buildRenderModel(model);
    std::size_t spacer_count = 0;
    for (const auto& vl : model.lines) {
      if (vl.kind == ce::VisualLineKind::DIFF_SPACER) ++spacer_count;
    }
    REQUIRE(spacer_count == 3);

    const auto top_band = editor.getLineBandRange(0, 1, false);
    const auto bottom_band = editor.getLineBandRange(1, 1, false);
    REQUIRE(bottom_band.top_y > top_band.bottom_y);
  }

  SECTION("buildHunkReplacementEdit handles replace, insert, delete, and EOF delete") {
    auto doc = std::make_shared<ce::CoreDocument>("a\nb\nc");
    editor.loadDocument(doc);

    // Replace middle line
    const auto e1 = editor.buildHunkEdit({1, 1}, {"B1", "B2"});
    REQUIRE(e1);
    editor.replaceText(e1->range, e1->new_text);
    REQUIRE(doc->getU8Text() == "a\nB1\nB2\nc");

    // Delete trailing line
    const auto e2 = editor.buildHunkEdit({3, 1}, {});
    REQUIRE(e2);
    editor.replaceText(e2->range, e2->new_text);
    REQUIRE(doc->getU8Text() == "a\nB1\nB2");

    // Append line at EOF
    const auto e3 = editor.buildHunkEdit({3, 0}, {"tail"});
    REQUIRE(e3);
    editor.replaceText(e3->range, e3->new_text);
    REQUIRE(doc->getU8Text() == "a\nB1\nB2\ntail");
  }
}
