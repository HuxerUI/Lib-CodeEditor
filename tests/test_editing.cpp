#include <catch2/catch_amalgamated.hpp>

#include "core/document.h"
#include "core/editor_core.h"
#include "core/undo.h"
#include "core/utility.h"

#include <algorithm>
#include <chrono>
#include <memory>
#include <string>

namespace {

namespace ce = huxerui::codeeditor;

class EditingTestMeasurer : public ce::CoreTextMeasurer {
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

struct EditHarness {
  std::shared_ptr<EditingTestMeasurer> measurer = std::make_shared<EditingTestMeasurer>();
  ce::EditorCore editor{measurer, ce::CoreOptions{}};
  std::shared_ptr<ce::CoreDocument> doc;
  ce::EditorRenderModel model;

  explicit EditHarness(std::string initial_text, huxerui::Size viewport = {640.0F, 320.0F}) {
    editor.setViewport(viewport);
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
};

struct WrapSample {
  const char* cluster;
  ce::WrapMode mode;
};

constexpr WrapSample kSmile{"\xF0\x9F\x99\x82", ce::WrapMode::CHAR_BREAK};
constexpr WrapSample kAccent{"e\xCC\x81", ce::WrapMode::WORD_BREAK};
constexpr WrapSample kFamily{"\xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F\x91\xA7",
                             ce::WrapMode::WORD_BREAK};

std::size_t FirstWrapColumn(EditHarness& h, ce::WrapMode mode) {
  h.editor.setWrapMode(mode);
  h.editor.buildRenderModel(h.model);
  REQUIRE(h.model.lines.size() >= 2);
  REQUIRE_FALSE(h.model.lines[1].runs.empty());
  return h.model.lines[1].runs.front().column;
}

ce::TextPosition InsertAtWrapBoundary(EditHarness& h, const WrapSample& sample) {
  const auto boundary = FirstWrapColumn(h, sample.mode);
  REQUIRE(boundary > 1);

  // Straddle the measured boundary so this also exercises different viewport widths and gutters.
  const ce::TextPosition start{0, boundary - 1};
  REQUIRE(h.editor.replaceText({start, start}, sample.cluster).handled);
  h.editor.buildRenderModel(h.model);
  return start;
}

void RequireWrappedCluster(const WrapSample& sample) {
  EditHarness h(std::string(8192, 'x'));
  const auto start = InsertAtWrapBoundary(h, sample);
  std::string visible;
  std::size_t whole_rows = 0;
  for (const auto& row : h.model.lines) {
    std::string text;
    for (const auto& run : row.runs) {
      if (run.type != ce::VisualRunType::TEXT) continue;
      ce::U16String decoded;
      ce::StrUtil::convertUTF8ToUTF16(run.utf8_text, decoded);
      CHECK(decoded == run.text);
      text += run.utf8_text;
    }
    if (text.find(sample.cluster) != std::string::npos) ++whole_rows;
    visible += text;
  }
  CHECK(whole_rows == 1);
  CHECK(visible.find(sample.cluster) == start.column);
}

void CheckFirstWrappedRowFits(ce::EditorCore& editor, ce::VisualRunType expected = ce::VisualRunType::TEXT) {
  ce::EditorRenderModel model;
  editor.buildRenderModel(model);
  REQUIRE_FALSE(editor.getScrollMetrics().can_scroll_x);
  REQUIRE(model.lines.size() >= 2);
  const auto& runs = model.lines.front().runs;
  REQUIRE(std::any_of(runs.begin(), runs.end(), [&](const auto& run) { return run.type == expected; }));
  REQUIRE_FALSE(model.lines[1].runs.empty());
  const auto& last = runs.back();
  REQUIRE(last.type == ce::VisualRunType::TEXT);
  // Clipping the trailing text instead of wrapping it would leave a gap in the source columns.
  REQUIRE(last.column + last.length == model.lines[1].runs.front().column);
  CHECK(last.x + last.width <= model.viewport_size.width + 0.1F);
}

}  // namespace

TEST_CASE("Virtual wrap preserves text, cursor movement and backspace across a grapheme",
          "[core][wrap][unicode][long_line]") {
  const auto sample = GENERATE(kSmile, kAccent, kFamily);
  CAPTURE(sample.cluster);
  const std::string original(8192, 'x');
  EditHarness h(original);
  const auto start = InsertAtWrapBoundary(h, sample);
  std::string expected = original;
  expected.insert(start.column, sample.cluster);
  REQUIRE(h.doc->getU8Text() == expected);

  // Joining the rows must preserve the source even when a row boundary splits a grapheme.
  ce::U16String visible;
  for (const auto& row : h.model.lines) {
    for (const auto& run : row.runs) {
      if (run.type != ce::VisualRunType::TEXT) continue;
      CHECK(run.column == visible.size());
      visible += run.text;
    }
  }
  const std::size_t end = start.column + ce::StrUtil::utf16Length(sample.cluster);
  REQUIRE(visible.size() >= end);
  CHECK(visible == h.doc->getLineSliceU16(0, 0, visible.size()));

  h.editor.setCursorPosition(start);
  REQUIRE(h.editor.moveCursorRight().handled);
  CHECK(h.editor.getCursorPosition() == ce::TextPosition{0, end});
  REQUIRE(h.editor.backspace().handled);
  CHECK(h.editor.getCursorPosition() == start);
  REQUIRE(h.doc->getU8Text() == original);
}

// Fixed-column virtual wrapping can split a surrogate pair or a longer grapheme across rows.
TEST_CASE("Virtual wrap keeps a surrogate pair together at a row boundary",
          "[core][wrap][unicode][long_line][!shouldfail]") {
  RequireWrappedCluster(kSmile);
}

TEST_CASE("Virtual wrap keeps extended graphemes on one row", "[core][wrap][unicode][long_line][!shouldfail]") {
  SECTION("combining accent") {
    RequireWrappedCluster(kAccent);
  }
  SECTION("family joined with ZWJ") {
    RequireWrappedCluster(kFamily);
  }
}

TEST_CASE("Virtual wrap refreshes visible text after an equal-length edit, undo and redo",
          "[core][wrap][unicode][long_line][undo]") {
  EditHarness h(std::string(8192, 'x'));
  const auto column = FirstWrapColumn(h, ce::WrapMode::CHAR_BREAK);
  const auto height = h.editor.getScrollMetrics().content_height;
  const auto check = [&](ce::U16Char expected) {
    h.editor.buildRenderModel(h.model);
    ce::U16String visible;
    for (const auto& row : h.model.lines) {
      for (const auto& run : row.runs) visible += run.text;
    }
    REQUIRE(visible.size() > column);
    CHECK(visible[column] == expected);
    CHECK(visible == h.doc->getLineSliceU16(0, 0, visible.size()));
  };

  REQUIRE(h.editor.replaceText({{0, column}, {0, column + 1}}, "\xE4\xB8\xAD").handled);
  check(CHAR16('\u4E2D'));
  REQUIRE(h.editor.undo().handled);
  check('x');
  CHECK(h.editor.getScrollMetrics().content_height == Catch::Approx(height));
  REQUIRE(h.editor.redo().handled);
  check(CHAR16('\u4E2D'));
}

TEST_CASE("Virtual wrap keeps hits and selection aligned across a row boundary",
          "[core][wrap][long_line][interaction]") {
  ce::TextStyleRegistry styles;
  ce::TextLayout layout(std::make_shared<EditingTestMeasurer>(), styles);
  layout.setViewport({640.0F, 160.0F});
  layout.setWrapMode(ce::WrapMode::CHAR_BREAK);
  layout.loadDocument(std::make_shared<ce::CoreDocument>(std::string(8192, 'x')));
  const auto& rows = layout.layoutLine(0).visual_lines;
  REQUIRE(rows.size() >= 2);
  REQUIRE_FALSE(rows[0].runs.empty());
  REQUIRE_FALSE(rows[1].runs.empty());
  const auto cut = rows[1].runs.front().column;
  REQUIRE(cut > 0);
  const float left = layout.getLayoutMetrics().textAreaX();
  const float right = left + rows[0].runs.back().x + rows[0].runs.back().width;
  const float height = layout.getLineHeight();
  const auto up = layout.hitTestPointer({right - 1.0F, height * 0.5F});
  const auto down = layout.hitTestPointer({left + 1.0F, height * 1.5F});
  CHECK(up.position == ce::TextPosition{0, cut});
  CHECK(up.affinity == ce::CaretAffinity::UPSTREAM);
  CHECK(down.position == ce::TextPosition{0, cut});
  CHECK(down.affinity == ce::CaretAffinity::DOWNSTREAM);

  ce::Vector<huxerui::Rect> rects;
  layout.getColumnSelectionRects(0, cut - 1, cut + 1, height, rects);
  REQUIRE(rects.size() == 2);
  CHECK(rects[0].x == Catch::Approx(right - 8.0F));
  CHECK(rects[0].y == Catch::Approx(0.0F));
  CHECK(rects[0].width == Catch::Approx(8.0F));
  CHECK(rects[1].x == Catch::Approx(left));
  CHECK(rects[1].y == Catch::Approx(height));
  CHECK(rects[1].width == Catch::Approx(8.0F));
}

// The hit is upstream, but the virtual row lookup currently draws the caret on the next row.
TEST_CASE("Virtual wrap keeps the caret at the clicked end of a visual row",
          "[core][wrap][long_line][affinity][!shouldfail]") {
  EditHarness h(std::string(8192, 'x'));
  // The vertical scrollbar would intercept the click near the right edge.
  h.editor.setScrollbarConfig({.mode = ce::ScrollbarMode::NEVER});
  const auto cut = FirstWrapColumn(h, ce::WrapMode::CHAR_BREAK);
  REQUIRE_FALSE(h.model.lines.front().runs.empty());
  const auto& last = h.model.lines.front().runs.back();
  const float right = last.x + last.width;
  ce::GestureEvent click;
  click.points.push_back({right - 1.0F, h.model.cursor.height * 0.5F});
  click.type = ce::EventType::MOUSE_DOWN;
  h.editor.handleGestureEvent(click);
  click.type = ce::EventType::MOUSE_UP;
  h.editor.handleGestureEvent(click);
  REQUIRE(h.editor.getCursorPosition() == ce::TextPosition{0, cut});
  REQUIRE(h.editor.getCaretAffinity() == ce::CaretAffinity::UPSTREAM);
  const auto rect = h.editor.getCursorScreenRect();
  CHECK(rect.y == Catch::Approx(0.0F));
  CHECK(rect.x == Catch::Approx(right));
}

TEST_CASE("Virtual wrap reveals an uncached grapheme on the first frame after gotoPosition",
          "[core][wrap][long_line][unicode][navigation]") {
  const auto sample = GENERATE(kSmile, kAccent, kFamily);
  const auto row = GENERATE(64u, 448u);
  const bool after = GENERATE(false, true);
  CAPTURE(sample.cluster, row, after);

  // Goto centers the logical line first. Put the target well outside that window in either direction.
  const huxerui::Size viewport{636.0F, 160.0F};
  EditHarness probe(std::string(8192, 'x') + sample.cluster, viewport);
  const auto cols = FirstWrapColumn(probe, sample.mode);
  const auto length = ce::StrUtil::utf16Length(sample.cluster);
  REQUIRE(cols > length);
  const auto start = row * cols - (length - 1);
  EditHarness h(std::string(start, 'x') + sample.cluster + std::string((512 - row) * cols, 'x'), viewport);
  h.editor.setWrapMode(sample.mode);
  const ce::TextPosition target{0, after ? start + length : start};
  REQUIRE(h.editor.gotoPosition(target.line, target.column).handled);
  h.editor.buildRenderModel(h.model);

  REQUIRE(h.editor.getCursorPosition() == target);
  REQUIRE(h.model.cursor.text_position == target);
  const auto& caret = h.model.cursor;
  const float left = h.editor.getScrollMetrics().text_area_x;
  CAPTURE(caret.position.y, caret.height);
  CHECK(caret.position.x >= left - 0.1F);
  CHECK(caret.position.x <= viewport.width + 0.1F);
  CHECK(caret.position.y >= -0.1F);
  CHECK(caret.position.y + caret.height <= viewport.height + 0.1F);
}

TEST_CASE("Virtual wrap keeps plain text inside the viewport", "[core][wrap][long_line][width]") {
  EditHarness h(std::string(8192, 'x'), {636.0F, 160.0F});
  h.editor.setWrapMode(ce::WrapMode::CHAR_BREAK);
  CheckFirstWrappedRowFits(h.editor);
}

// Fixed-column wrapping does not account for extra pixel width. Keep each failure independent.
TEST_CASE("Virtual wrap fits the text following a tab", "[core][wrap][long_line][width][!shouldfail]") {
  EditHarness h("\t" + std::string(8192, 'x'), {636.0F, 160.0F});
  h.editor.setWrapMode(ce::WrapMode::CHAR_BREAK);
  h.editor.setTabSize(4);
  CheckFirstWrappedRowFits(h.editor, ce::VisualRunType::TAB);
}

TEST_CASE("Virtual wrap fits the text following an inlay hint", "[core][wrap][long_line][width][!shouldfail]") {
  EditHarness h(std::string(8192, 'x'), {636.0F, 160.0F});
  h.editor.setWrapMode(ce::WrapMode::CHAR_BREAK);
  REQUIRE(h.editor.setLineInlayHints(0, {ce::InlayHint::Text(8, "count:")}).handled);
  CheckFirstWrappedRowFits(h.editor, ce::VisualRunType::INLAY_HINT);
}

TEST_CASE("Virtual wrap fits the text following an inline completion", "[core][wrap][long_line][width][!shouldfail]") {
  EditHarness h(std::string(8192, 'x'), {636.0F, 160.0F});
  h.editor.setWrapMode(ce::WrapMode::CHAR_BREAK);
  REQUIRE(h.editor.setLinePhantomTexts(0, {{8, "value"}}).handled);
  CheckFirstWrappedRowFits(h.editor, ce::VisualRunType::PHANTOM_TEXT);
}

TEST_CASE("Virtual wrap keeps double-width CJK text inside the viewport",
          "[core][wrap][long_line][width][unicode][!shouldfail]") {
  // Use a deterministic double-width glyph regardless of the installed fonts.
  class CjkMeasurer final : public EditingTestMeasurer {
    float measureWidth(std::string_view text, int32_t) override {
      ce::U16String units;
      ce::StrUtil::convertUTF8ToUTF16(text, units);
      return 8.0F * (units.size() + std::count(units.begin(), units.end(), CHAR16('\u4E2D')));
    }
  };

  std::string text;
  for (int i = 0; i < 8192; ++i) text += "\xE4\xB8\xAD";
  ce::EditorCore editor(std::make_shared<CjkMeasurer>(), ce::CoreOptions{});
  editor.setViewport({636.0F, 160.0F});
  editor.setWrapMode(ce::WrapMode::CHAR_BREAK);
  editor.loadDocument(std::make_shared<ce::CoreDocument>(std::move(text)));
  CheckFirstWrappedRowFits(editor);
}

// The minimum virtual row length can exceed the available width in a split editor.
TEST_CASE("Virtual wrap fits the text area after resizing to a narrow split",
          "[core][wrap][long_line][width][!shouldfail]") {
  EditHarness h(std::string(8192, 'x'));
  h.editor.setWrapMode(ce::WrapMode::WORD_BREAK);
  h.editor.buildRenderModel(h.model);
  const float left = h.editor.getScrollMetrics().text_area_x;
  h.editor.setViewport({left + 24 * 8.0F, 160.0F});
  CheckFirstWrappedRowFits(h.editor);
}

TEST_CASE("Virtual wrap keeps text and links aligned when scrolling in both directions",
          "[core][wrap][unicode][long_line]") {
  std::string text;
  ce::Vector<ce::LinkSpan> links;
  // Each link consists of a CJK character and a unique four-digit number.
  constexpr uint32_t gap = 75;
  constexpr uint32_t stride = gap + 5;
  for (uint32_t i = 0; i < 256; ++i) {
    text.append(gap, 'x');
    text += "\xE4\xB8\xAD" + std::to_string(1000 + i);
    links.push_back({i * stride + gap, 5, "https://example.com"});
  }
  EditHarness h(text, {640.0F, 160.0F});
  h.editor.setWrapMode(ce::WrapMode::CHAR_BREAK);
  REQUIRE(h.editor.setLineLinks(0, std::move(links)).handled);
  const auto height = h.editor.getCursorScreenRect().height;
  for (const auto row : {0, 20, 40, 20, 180, 160, 0}) {
    CAPTURE(row);
    h.editor.setScroll(0, row * height);
    h.editor.buildRenderModel(h.model);
    REQUIRE_FALSE(h.model.lines.empty());
    REQUIRE_FALSE(h.model.lines.front().runs.empty());
    auto column = h.model.lines.front().runs.front().column;
    bool saw_link = false;
    for (const auto& line : h.model.lines) {
      for (const auto& run : line.runs) {
        REQUIRE(run.column == column);
        CHECK(run.text == h.doc->getLineSliceU16(0, column, run.length));
        const auto offset = column % stride;
        const bool linked = offset >= gap;
        CHECK(offset + run.length <= (linked ? stride : gap));
        CHECK(run.type == (linked ? ce::VisualRunType::LINK : ce::VisualRunType::TEXT));
        saw_link |= linked;
        column += run.length;
      }
    }
    CHECK(saw_link);
  }
}

TEST_CASE("Horizontal long-line windows never cache half a surrogate pair", "[core][unicode][long_line]") {
  ce::TextStyleRegistry styles;
  ce::TextLayout layout(std::make_shared<EditingTestMeasurer>(), styles);
  layout.setViewport({640.0F, 320.0F});
  layout.setWrapMode(ce::WrapMode::NONE);
  layout.loadDocument(std::make_shared<ce::CoreDocument>(std::string(8192, 'x')));
  layout.setViewState({.scroll_x = 16000.0});
  const auto& probe = layout.layoutLine(0);
  const auto left = probe.window_start_col;
  const auto right = probe.window_end_col;
  REQUIRE(left > 4);
  REQUIRE(right > left + 1);
  REQUIRE(right < 8192);
  std::string text(8192, 'x');
  text.replace(2010, 4, "link");
  text.replace(right - 1, 2, "\xF0\x9F\x99\x82");
  text.replace(left - 1, 2, "\xF0\x9F\x99\x82");
  const auto doc = std::make_shared<ce::CoreDocument>(text);
  doc->getDecorations().setLineLinks(0, {{2010, 4, "https://example.com"}});
  layout.loadDocument(doc);
  const auto& window = layout.layoutLine(0);
  CHECK(window.window_start_col == left + 1);
  CHECK(window.window_end_col == right - 1);
  CHECK(window.window_base_x == Catch::Approx((left + 1) * 8.0));
  REQUIRE(window.visual_lines.size() == 1);
  const auto& runs = window.visual_lines.front().runs;
  REQUIRE(runs.size() == 3);
  REQUIRE_FALSE(runs.front().text.empty());
  REQUIRE_FALSE(runs.back().text.empty());
  CHECK_FALSE(ce::UnicodeUtil::isTrailSurrogate(runs.front().text.front()));
  CHECK_FALSE(ce::UnicodeUtil::isLeadSurrogate(runs.back().text.back()));
  CHECK(runs.front().column == left + 1);
  CHECK(runs.back().column + runs.back().length == right - 1);
  CHECK(runs[1].type == ce::VisualRunType::LINK);
  CHECK(runs[1].column == 2010);
  CHECK(runs[1].text == CHAR16("link"));
  CHECK(window.window_start_col < 2000);
  CHECK(window.window_end_col > 2080);

  // Scroll each excluded pair into view and verify both sides of the glyph after the cache rebuild.
  for (const auto col : {left - 1, right - 1}) {
    CAPTURE(col);
    layout.setViewState({.scroll_x = (col - 4) * 8.0});
    const auto start = layout.getPositionScreenCoord({0, col});
    const auto end = layout.getPositionScreenCoord({0, col + 2});
    CHECK(start.x == Catch::Approx(layout.getLayoutMetrics().textAreaX() + 32.0F));
    CHECK(end.x == Catch::Approx(start.x + 16.0F));
    const float middle = (start.x + end.x) * 0.5F;
    const float y = layout.getLineHeight() * 0.5F;
    CHECK(layout.hitTestPointer({middle - 1.0F, y}).position == ce::TextPosition{0, col});
    CHECK(layout.hitTestPointer({middle + 1.0F, y}).position == ce::TextPosition{0, col + 2});
  }
}

TEST_CASE("Edits across the long-line threshold keep the final row and caret reachable", "[core][wrap][long_line]") {
  const auto threshold = ce::TextLayout::kLongLineColumnThreshold;
  EditHarness h(std::string(threshold - 1, 'x'));
  h.editor.setWrapMode(ce::WrapMode::CHAR_BREAK);
  h.editor.gotoPosition(0, threshold - 1);
  const auto check_end = [&](std::size_t columns) {
    CAPTURE(columns);
    h.editor.buildRenderModel(h.model);
    REQUIRE(h.doc->getLineColumns(0) == columns);
    REQUIRE(h.editor.getCursorPosition() == ce::TextPosition{0, columns});
    const auto rect = h.editor.getCursorScreenRect();
    CHECK(rect.y >= 0.0F);
    CHECK(rect.y < 320.0F);
    REQUIRE_FALSE(h.model.lines.empty());
    REQUIRE_FALSE(h.model.lines.back().runs.empty());
    const auto& last = h.model.lines.back().runs.back();
    CHECK(last.column + last.length == columns);
  };
  check_end(threshold - 1);
  REQUIRE(h.editor.insertText("A").handled);
  check_end(threshold);
  REQUIRE(h.editor.insertText("B").handled);
  check_end(threshold + 1);
  REQUIRE(h.editor.backspace().handled);
  check_end(threshold);
  REQUIRE(h.editor.backspace().handled);
  check_end(threshold - 1);
  REQUIRE(h.doc->getU8Text() == std::string(threshold - 1, 'x'));
}

TEST_CASE("CJK, tab and emoji agree on long-line click, selection and deletion positions",
          "[core][unicode][long_line][interaction]") {
  const std::string mixed = "\xE4\xB8\xAD\t\xF0\x9F\x99\x82";
  const std::string prefix(6000, 'a');
  const std::string suffix(2000, 'b');
  EditHarness h(prefix + mixed + suffix);
  h.editor.gotoPosition(0, 6004);
  h.editor.buildRenderModel(h.model);
  const auto rect = h.editor.getPositionScreenRect({0, 6002});
  REQUIRE(rect.x > 0.0F);
  REQUIRE(rect.x < 640.0F);
  ce::GestureEvent click;
  click.points.push_back({rect.x + 1.0F, rect.y + rect.height * 0.5F});
  click.type = ce::EventType::MOUSE_DOWN;
  h.editor.handleGestureEvent(click);
  click.type = ce::EventType::MOUSE_UP;
  h.editor.handleGestureEvent(click);
  REQUIRE(h.editor.getCursorPosition() == ce::TextPosition{0, 6002});
  h.editor.moveCursorRight();
  REQUIRE(h.editor.getCursorPosition() == ce::TextPosition{0, 6004});
  h.editor.setSelection({{0, 6000}, {0, 6004}});
  REQUIRE(h.editor.getSelectedText() == mixed);
  REQUIRE(h.editor.backspace().handled);
  REQUIRE(h.doc->getU8Text() == prefix + suffix);
  REQUIRE(h.editor.undo().handled);
  REQUIRE(h.doc->getU8Text() == prefix + mixed + suffix);
}

TEST_CASE("Visiting a wrapped long line near EOF keeps the last line reachable after resize",
          "[core][long_line][wrap][scroll]") {
  const std::size_t lines = GENERATE(4095, 4096, 4097);
  CAPTURE(lines);
  const std::string long_line(16'384, 'x');
  EditHarness h(std::string(lines - 2, '\n') + long_line + "\ntail", {640.0F, 240.0F});
  h.editor.setWrapMode(ce::WrapMode::CHAR_BREAK);
  REQUIRE(h.doc->getLineCount() == lines);
  const auto visit = [&](std::size_t line, std::size_t column) {
    h.editor.gotoPosition(line, column);
    h.editor.buildRenderModel(h.model);
    CHECK(h.editor.getCursorPosition() == ce::TextPosition{line, column});
    CHECK(h.editor.getVisibleLineRange().contains(line));
    const auto caret = h.editor.getCursorScreenRect();
    CHECK(caret.y >= 0);
    CHECK(caret.y < 240.0F);
  };
  visit(lines - 2, long_line.size() - 1);
  visit(lines - 1, 4);
  const auto wide = h.editor.getScrollMetrics();
  h.editor.setViewport({360.0F, 240.0F});
  visit(lines - 1, 4);
  CHECK(h.editor.getScrollMetrics().content_height > wide.content_height);
  h.editor.setViewport({640.0F, 240.0F});
  visit(lines - 1, 4);
  CHECK(h.editor.getScrollMetrics().max_scroll_y == Catch::Approx(wide.max_scroll_y));
}

TEST_CASE("A narrow split view can reopen at the same position in a wrapped long line",
          "[core][long_line][wrap][scroll]") {
  EditHarness h(std::string(32'768, 'x'), {720.0F, 240.0F});
  h.editor.setWrapMode(ce::WrapMode::CHAR_BREAK);
  const ce::TextPosition target{0, 30'001};
  h.editor.gotoPosition(target.line, target.column);
  h.editor.buildRenderModel(h.model);
  const auto initial = h.editor.getScrollMetrics();
  REQUIRE(initial.scroll_y > 0);
  for (const float width : {96.0F, 720.0F, 96.0F, 720.0F}) {
    CAPTURE(width);
    h.editor.setViewport({width, 240.0F});
    h.editor.gotoPosition(target.line, target.column);
    h.editor.buildRenderModel(h.model);
    const auto metrics = h.editor.getScrollMetrics();
    CHECK(metrics.scroll_y > 0);
    CHECK(metrics.scroll_y <= metrics.max_scroll_y);
    CHECK(h.editor.getCursorPosition() == target);
    const auto caret = h.editor.getCursorScreenRect();
    CHECK(caret.y >= 0);
    CHECK(caret.y < 240.0F);
    if (width == 720.0F) CHECK(metrics.content_height == Catch::Approx(initial.content_height));
  }
  REQUIRE(h.editor.insertText("!").handled);
  CHECK(h.doc->getLineSliceU8(0, target.column - 1, 3) == "x!x");
  REQUIRE(h.editor.undo().handled);
  CHECK(h.doc->getU8Text() == std::string(32'768, 'x'));
}

TEST_CASE("Unordered multiline edits keep the caret at the end of the primary replacement", "[core][edit][undo]") {
  const std::string original = "head\n  old\nend tail";
  const std::string edited = "import\nhead\n  new\nresult X";
  EditHarness h(original);
  const ce::TextRange selection{{1, 2}, {2, 3}};
  REQUIRE(h.editor.setSelection(selection).handled);
  REQUIRE(h.editor.applyTextEdits({
      {selection, "new\nresult"},
      {{{0, 0}, {0, 0}}, "import\n"},
      {{{2, 4}, {2, 8}}, "X"},
  }).handled);
  REQUIRE(h.doc->getU8Text() == edited);
  CHECK_FALSE(h.editor.hasSelection());
  CHECK(h.editor.getCursorPosition().line == 3);
  CHECK(h.editor.getCursorPosition().column == 6);

  REQUIRE(h.editor.undo().handled);
  REQUIRE(h.doc->getU8Text() == original);
  CHECK(h.editor.getSelection() == selection);
  CHECK_FALSE(h.editor.canUndo());
  REQUIRE(h.editor.redo().handled);
  REQUIRE(h.doc->getU8Text() == edited);
  CHECK(h.editor.getCursorPosition().line == 3);
  CHECK(h.editor.getCursorPosition().column == 6);
  CHECK_FALSE(h.editor.canRedo());
}

TEST_CASE("Undo restores adjacent deletions in source order without combining redo edits", "[core][undo][adjacent_delete]") {
  EditHarness h("abcd");
  const ce::TextRange selection{{0, 1}, {0, 3}};
  REQUIRE(h.editor.setSelection(selection).handled);
  const auto edit = h.editor.applyTextEdits({
      {{{0, 2}, {0, 3}}, ""},
      {{{0, 1}, {0, 2}}, ""},
  });
  REQUIRE(edit.handled);
  REQUIRE(edit.text_changes.size() == 2);
  REQUIRE(h.doc->getU8Text() == "ad");
  CHECK(h.editor.getCursorPosition() == ce::TextPosition{0, 1});
  for (int cycle = 0; cycle < 2; ++cycle) {
    const auto undo = h.editor.undo();
    REQUIRE(undo.handled);
    CHECK(undo.text_changes == std::vector<ce::TextChange>{{{{0, 1}, {0, 1}}, "", "bc"}});
    REQUIRE(h.doc->getU8Text() == "abcd");
    CHECK(h.editor.getSelection() == selection);
    CHECK_FALSE(h.editor.canUndo());
    const auto redo = h.editor.redo();
    REQUIRE(redo.handled);
    CHECK(redo.text_changes == edit.text_changes);
    REQUIRE(h.doc->getU8Text() == "ad");
    CHECK_FALSE(h.editor.hasSelection());
    CHECK(h.editor.getCursorPosition() == ce::TextPosition{0, 1});
    CHECK_FALSE(h.editor.canRedo());
  }
}

TEST_CASE("An unordered chain of deletions spans Unicode text and a complete CRLF", "[core][undo][adjacent_delete]") {
  const std::string removed = std::string(kSmile.cluster) + "\r\n\xE4\xB8\xAD";
  EditHarness h("pre" + removed + "post");
  REQUIRE(h.editor.applyTextEdits({
      {{{0, 5}, {1, 0}}, ""},
      {{{1, 0}, {1, 1}}, ""},
      {{{0, 3}, {0, 5}}, ""},
  }).handled);
  REQUIRE(h.doc->getU8Text() == "prepost");
  const auto undo = h.editor.undo();
  REQUIRE(undo.handled);
  CHECK(undo.text_changes == std::vector<ce::TextChange>{{{{0, 3}, {0, 3}}, "", removed}});
  REQUIRE(h.doc->getU8Text() == "pre" + removed + "post");
  CHECK(h.doc->verifyInvariants());
  REQUIRE(h.editor.redo().handled);
  CHECK(h.doc->getU8Text() == "prepost");
}

TEST_CASE("Insertions and replacements separate deletion runs in history", "[core][undo][adjacent_delete]") {
  EditHarness h("abcdefg");
  REQUIRE(h.editor.applyTextEdits({
      {{{0, 3}, {0, 4}}, "MID"},
      {{{0, 0}, {0, 1}}, ""},
      {{{0, 1}, {0, 2}}, ""},
      {{{0, 2}, {0, 2}}, "X"},
      {{{0, 2}, {0, 3}}, ""},
      {{{0, 5}, {0, 6}}, ""},
      {{{0, 6}, {0, 7}}, ""},
  }).handled);
  REQUIRE(h.doc->getU8Text() == "XMIDe");
  REQUIRE(h.editor.undo().handled);
  REQUIRE(h.doc->getU8Text() == "abcdefg");
  REQUIRE(h.editor.redo().handled);
  CHECK(h.doc->getU8Text() == "XMIDe");
}

TEST_CASE("Undo restores the text separating CR and LF together with the deleted LF", "[core][undo][adjacent_delete]") {
  EditHarness h("a-\nb");
  REQUIRE(h.editor.applyTextEdits({
      {{{0, 0}, {0, 1}}, "\r"},
      {{{0, 1}, {0, 2}}, ""},
      {{{0, 2}, {1, 0}}, ""},
  }).handled);
  REQUIRE(h.doc->getU8Text() == "\rb");
  REQUIRE(h.editor.undo().handled);
  REQUIRE(h.doc->getU8Text() == "a-\nb");
  REQUIRE(h.editor.redo().handled);
  CHECK(h.doc->getU8Text() == "\rb");
}

TEST_CASE("Unsafe CRLF joins reject the entire batch before it changes history", "[core][undo][adjacent_delete]") {
  const bool joins_on_undo = GENERATE(false, true);
  const std::string original = joins_on_undo ? "a--\nb" : "a\r--\nb";
  EditHarness h(original);
  REQUIRE(h.editor.insertText("prefix").handled);
  REQUIRE(h.editor.undo().handled);
  const ce::TextRange selection{{0, 0}, {0, 1}};
  REQUIRE(h.editor.setSelection(selection).handled);
  const auto result = joins_on_undo ? h.editor.applyTextEdits({
      {{{0, 0}, {0, 1}}, "\r"},
      {{{0, 1}, {0, 2}}, ""},
      {{{0, 2}, {0, 3}}, ""},
      {{{0, 3}, {1, 0}}, "X"},
  }) : h.editor.applyTextEdits({
      {{{0, 0}, {0, 1}}, "A"},
      {{{1, 0}, {1, 1}}, ""},
      {{{1, 1}, {1, 2}}, ""},
  });
  CHECK_FALSE(result.handled);
  CHECK(result.text_changes.empty());
  REQUIRE(h.doc->getU8Text() == original);
  CHECK(h.editor.getSelection() == selection);
  CHECK_FALSE(h.editor.canUndo());
  REQUIRE(h.editor.redo().handled);
  CHECK(h.doc->getU8Text() == "prefix" + original);
}

TEST_CASE("A longer primary replacement keeps its caret before a later same-line edit", "[core][edit]") {
  EditHarness h("let x = old;");
  REQUIRE(h.editor.applyTextEdits({
      {{{0, 4}, {0, 5}}, "result"},
      {{{0, 8}, {0, 11}}, "v"},
  }).handled);
  REQUIRE(h.doc->getU8Text() == "let result = v;");
  REQUIRE(h.editor.getCursorPosition() == ce::TextPosition{0, 10});
}

TEST_CASE("Insertions at both primary range boundaries keep the caret inside the delimiters", "[core][edit][undo]") {
  EditHarness h("old;");
  REQUIRE(h.editor.applyTextEdits({
      {{{0, 0}, {0, 3}}, "value"},
      {{{0, 0}, {0, 0}}, "("},
      {{{0, 3}, {0, 3}}, ")"},
  }).handled);
  REQUIRE(h.doc->getU8Text() == "(value);");
  CHECK(h.editor.getCursorPosition() == ce::TextPosition{0, 6});
  REQUIRE(h.editor.undo().handled);
  REQUIRE(h.doc->getU8Text() == "old;");
  REQUIRE(h.editor.redo().handled);
  REQUIRE(h.doc->getU8Text() == "(value);");
  CHECK(h.editor.getCursorPosition() == ce::TextPosition{0, 6});
}

TEST_CASE("A workspace rename updates hundreds of UTF-16 ranges in a single file", "[core][ide][edit][undo]") {
  const std::string prefix = std::string("/*") + kSmile.cluster + "\xE4\xB8\xAD*/ ";
  std::string original;
  std::string renamed;
  std::vector<ce::TextEdit> edits;
  for (size_t line = 0; line < 300; ++line) {
    const std::string end = line == 299 ? ";" : ";\r\n";
    original += prefix + "id = f(id)" + end;
    renamed += prefix + "userId = f(userId)" + end;
    edits.push_back({{{line, 15}, {line, 17}}, "userId"});
    edits.push_back({{{line, 8}, {line, 10}}, "userId"});
  }
  EditHarness h(original);
  const auto result = h.editor.applyTextEdits(std::move(edits));
  REQUIRE(result.handled);
  CHECK(result.text_changes.size() == 600);
  REQUIRE(h.doc->getU8Text() == renamed);
  CHECK(h.editor.getCursorPosition() == ce::TextPosition{0, 25});
  REQUIRE(h.doc->verifyInvariants());
  REQUIRE(h.editor.undo().handled);
  REQUIRE(h.doc->getU8Text() == original);
  CHECK_FALSE(h.editor.canUndo());
  REQUIRE(h.editor.redo().handled);
  REQUIRE(h.doc->getU8Text() == renamed);
  CHECK(h.doc->verifyInvariants());
}

TEST_CASE("Formatting a file and typing afterwards have independent undo steps", "[core][ide][edit][undo]") {
  const std::string original = "fn(){\n  old();  \n}";
  const std::string formatted = "import lib;\nfn() {\n    run();\n}";
  EditHarness h(original);
  const ce::TextRange selection{{1, 5}, {1, 2}};
  REQUIRE(h.editor.setSelection(selection).handled);
  const auto result = h.editor.applyTextEdits({
      {{{1, 2}, {1, 5}}, "run"},
      {{{1, 9}, {1, 10}}, ""},
      {{{0, 4}, {0, 4}}, " "},
      {{{2, 0}, {2, 1}}, "}"},
      {{{1, 0}, {1, 2}}, "    "},
      {{{0, 0}, {0, 0}}, "import lib;\n"},
      {{{1, 8}, {1, 9}}, ""},
  });
  REQUIRE(result.handled);
  CHECK(result.text_changes.size() == 6);
  REQUIRE(h.doc->getU8Text() == formatted);
  REQUIRE(h.editor.getCursorPosition() == ce::TextPosition{2, 7});
  REQUIRE(h.editor.insertText("X").handled);
  REQUIRE(h.doc->getU8Text() == "import lib;\nfn() {\n    runX();\n}");
  REQUIRE(h.editor.undo().handled);
  REQUIRE(h.doc->getU8Text() == formatted);
  REQUIRE(h.editor.undo().handled);
  REQUIRE(h.doc->getU8Text() == original);
  CHECK(h.editor.getSelection() == selection);
  CHECK_FALSE(h.editor.canUndo());
  REQUIRE(h.editor.redo().handled);
  REQUIRE(h.doc->getU8Text() == formatted);
  REQUIRE(h.editor.redo().handled);
  CHECK(h.doc->getU8Text() == "import lib;\nfn() {\n    runX();\n}");
}

TEST_CASE("An empty primary edit keeps the caret inside a call after imports change", "[core][edit][undo]") {
  const bool remove_import = GENERATE(false, true);
  CAPTURE(remove_import);
  const std::string header = "import api;\r\nimport types;\r\n";
  const std::string original = (remove_import ? header : "") + "call();";
  EditHarness h(original);
  const std::size_t line = remove_import ? 2 : 0;
  const ce::TextPosition caret{line, 5};
  REQUIRE(h.editor.setCursorPosition(caret).handled);
  REQUIRE(h.editor.applyTextEdits({
      {{caret, caret}, ""},
      {{{0, 0}, {line, 0}}, remove_import ? "" : header},
      {{{line, 0}, {line, 4}}, "service.call"},
  }).handled);
  const std::string expected = (remove_import ? "" : header) + "service.call();";
  const ce::TextPosition target{2 - line, 13};
  CHECK(h.doc->getU8Text() == expected);
  CHECK(h.editor.getCursorPosition() == target);
  REQUIRE(h.editor.undo().handled);
  CHECK(h.doc->getU8Text() == original);
  CHECK(h.editor.getCursorPosition() == caret);
  REQUIRE(h.editor.redo().handled);
  CHECK(h.doc->getU8Text() == expected);
  CHECK(h.editor.getCursorPosition() == target);
}

TEST_CASE("Pasting a large block across the edit page limit preserves Unicode and history", "[core][edit][piece_tree]") {
  const std::size_t bytes = GENERATE(65'535, 65'536, 65'537, 131'073);
  CAPTURE(bytes);
  const std::string suffix = std::string(kSmile.cluster) + "\r\n";
  const auto block = std::string(bytes - suffix.size(), 'x') + suffix;
  EditHarness h("head|tail");
  REQUIRE(h.editor.setCursorPosition({0, 4}).handled);
  REQUIRE(h.editor.insertText(block).handled);
  const auto expected = "head" + block + "|tail";
  REQUIRE(h.doc->verifyInvariants());
  REQUIRE(h.doc->getU8Text() == expected);
  CHECK(h.editor.getCursorPosition() == ce::TextPosition{1, 0});
  REQUIRE(h.editor.undo().handled);
  CHECK(h.doc->getU8Text() == "head|tail");
  CHECK_FALSE(h.editor.canUndo());
  REQUIRE(h.editor.redo().handled);
  REQUIRE(h.doc->verifyInvariants());
  CHECK(h.doc->getU8Text() == expected);
}

TEST_CASE("Backspace and Delete remove a CRLF as one line break", "[core][edit][undo]") {
  const bool backspace = GENERATE(false, true);
  CAPTURE(backspace);
  const std::string left = std::string("A") + kSmile.cluster;
  EditHarness h(left + "\r\nB");
  const ce::TextRange eol{{0, 3}, {1, 0}};
  const auto caret = backspace ? eol.end : eol.start;
  REQUIRE(h.editor.setCursorPosition(caret).handled);
  const auto result = h.pressKey(backspace ? ce::KeyCode::BACKSPACE : ce::KeyCode::DELETE_KEY);
  REQUIRE(result.handled);
  REQUIRE(result.text_changes == std::vector<ce::TextChange>{{eol, "\r\n", ""}});
  REQUIRE(h.doc->getU8Text() == left + "B");
  REQUIRE(h.editor.getCursorPosition() == eol.start);
  REQUIRE(h.editor.undo().handled);
  REQUIRE(h.doc->getU8Text() == left + "\r\nB");
  REQUIRE(h.editor.getCursorPosition() == caret);
  REQUIRE_FALSE(h.editor.canUndo());
}

TEST_CASE("Undo restores the direction of a replaced multiline Unicode selection", "[core][edit][undo][unicode]") {
  const std::string selected = std::string("\xE4\xB8\xAD") + kSmile.cluster + "\r\n\xE6\x96\x87";
  EditHarness h("P" + selected + "T");
  const ce::TextRange reverse{{1, 1}, {0, 1}};
  REQUIRE(h.editor.setSelection(reverse).handled);
  REQUIRE(h.editor.getSelectedText() == selected);
  REQUIRE(h.editor.insertText("X").handled);
  REQUIRE(h.doc->getU8Text() == "PXT");
  REQUIRE_FALSE(h.editor.hasSelection());
  REQUIRE(h.editor.getCursorPosition() == ce::TextPosition{0, 2});
  REQUIRE(h.editor.undo().handled);
  REQUIRE(h.doc->getU8Text() == "P" + selected + "T");
  REQUIRE(h.editor.getSelection() == reverse);
  REQUIRE(h.editor.getCursorPosition() == reverse.end);
  REQUIRE(h.editor.getSelectedText() == selected);
  REQUIRE(h.editor.redo().handled);
  REQUIRE(h.doc->getU8Text() == "PXT");
  REQUIRE_FALSE(h.editor.hasSelection());
}

TEST_CASE("Undo preserves the base character when an edit extends an existing grapheme", "[core][ide][undo][unicode]") {
  const std::string person = "\xF0\x9F\x91\xA9";
  const std::string laptop = "\xF0\x9F\x92\xBB";
  const auto check = [](const std::string& prefix, const std::string& suffix, size_t column, const std::string& added) {
    EditHarness h(prefix + suffix);
    REQUIRE(h.editor.setCursorPosition({0, column}).handled);
    REQUIRE(h.editor.insertText(added).handled);
    REQUIRE(h.doc->getU8Text() == prefix + added + suffix);
    REQUIRE(h.editor.undo().handled);
    CHECK(h.doc->getU8Text() == prefix + suffix);
    CHECK(h.editor.getCursorPosition() == ce::TextPosition{0, column});
    CHECK(h.doc->verifyInvariants());
    REQUIRE(h.editor.redo().handled);
    CHECK(h.doc->getU8Text() == prefix + added + suffix);
  };
  SECTION("Combining accent") { check("cafe", "()", 4, "\xCC\x81"); }
  SECTION("Skin tone modifier") { check(person, "!", 2, "\xF0\x9F\x8F\xBD"); }
  SECTION("Join two existing emoji") { check(person, laptop, 2, "\xE2\x80\x8D"); }
}

TEST_CASE("History replays only the added code points in a batch on a long line", "[core][undo][unicode]") {
  const std::string prefix(100'000, 'x');
  const std::string accent = "\xCC\x81";
  EditHarness h(prefix + "e\nb");
  REQUIRE(h.editor.applyTextEdits({{{{0, 100001}, {0, 100001}}, accent}, {{{1, 1}, {1, 1}}, accent}}).handled);
  const auto undo = h.editor.undo();
  REQUIRE(undo.text_changes.size() == 2);
  CHECK(undo.text_changes[0].old_text == accent);
  CHECK(undo.text_changes[1].range == ce::TextRange{{0, 100001}, {0, 100002}});
  CHECK(h.doc->getU8Text() == prefix + "e\nb");
  REQUIRE(h.editor.redo().handled);
  CHECK(h.doc->getU8Text() == prefix + "e" + accent + "\nb" + accent);
}

TEST_CASE("Typing after a joined emoji cannot merge across the adjusted caret", "[core][undo][unicode]") {
  const std::string left = "\xF0\x9F\x91\xA9";
  const std::string right = "\xF0\x9F\x92\xBB";
  EditHarness h(left + right);
  h.editor.setCursorPosition({0, 2});
  REQUIRE(h.editor.insertText("\xE2\x80\x8D").handled);
  const auto joined = h.doc->getU8Text();
  REQUIRE(h.editor.insertText("x").handled);
  const auto typed = h.doc->getU8Text();
  REQUIRE(h.editor.undo().handled);
  CHECK(h.doc->getU8Text() == joined);
  REQUIRE(h.editor.undo().handled);
  CHECK(h.doc->getU8Text() == left + right);
  REQUIRE(h.editor.redo().handled);
  REQUIRE(h.editor.redo().handled);
  CHECK(h.doc->getU8Text() == typed);
}

TEST_CASE("Deleting a separator between CR and LF can be undone without moving it", "[core][ide][undo][eol]") {
  const std::string original = "a\rX\nb";
  EditHarness h(original);
  SECTION("Delete a selection") {
    REQUIRE(h.editor.setSelection({{1, 0}, {1, 1}}).handled);
    REQUIRE(h.editor.backspace().handled);
  }
  SECTION("Replace the only match") {
    REQUIRE(h.editor.search({.pattern = "X"}).handled);
    REQUIRE(h.editor.getSearchState().match_count == 1);
    REQUIRE(h.editor.replaceAllSearchMatches("").handled);
  }
  REQUIRE(h.doc->getU8Text() == "a\r\nb");
  REQUIRE(h.editor.undo().handled);
  CHECK(h.doc->getU8Text() == original);
  CHECK(h.doc->getLineCount() == 3);
  REQUIRE(h.editor.redo().handled);
  CHECK(h.doc->getU8Text() == "a\r\nb");
}

TEST_CASE("Undo of an inserted line ending preserves the neighboring original terminator", "[core][ide][undo][eol]") {
  const bool append_lf = GENERATE(true, false);
  CAPTURE(append_lf);
  const std::string original = append_lf ? "head\rtail\nend" : "head\ntail\nend";
  const ce::TextPosition point = append_lf ? ce::TextPosition{1, 0} : ce::TextPosition{0, 4};
  EditHarness h(original);
  REQUIRE(h.editor.setCursorPosition(point).handled);
  REQUIRE(h.editor.insertText(append_lf ? "\n" : "\r").handled);
  REQUIRE(h.doc->getU8Text() == "head\r\ntail\nend");
  REQUIRE(h.editor.undo().handled);
  CHECK(h.doc->getU8Text() == original);
  CHECK(h.editor.getCursorPosition() == point);
  REQUIRE(h.editor.redo().handled);
  CHECK(h.doc->getU8Text() == "head\r\ntail\nend");
}

TEST_CASE("CRLF joins expose reversible logical ranges to text change consumers", "[core][edit][undo][eol]") {
  EditHarness h("a\rX\nb");
  ce::EditorActionResult result;
  SECTION("Replace one range") {
    result = h.editor.replaceText({{1, 0}, {1, 1}}, "\ncode\r");
  }
  SECTION("Apply one workspace edit") {
    result = h.editor.applyTextEdits({{{{1, 0}, {1, 1}}, "\ncode\r"}});
  }
  SECTION("Replace the only search hit") {
    REQUIRE(h.editor.search({.pattern = "X"}).handled);
    result = h.editor.replaceAllSearchMatches("\ncode\r");
  }
  REQUIRE(result.text_changes.size() == 1);
  CHECK(result.text_changes[0].range == ce::TextRange{{0, 1}, {2, 0}});
  CHECK(result.text_changes[0].old_text == "\rX\n");
  CHECK(result.text_changes[0].new_text == "\r\ncode\r\n");
  CHECK(h.editor.getCursorPosition() == ce::TextPosition{2, 0});
  REQUIRE(h.doc->getU8Text() == "a\r\ncode\r\nb");
  REQUIRE(h.editor.undo().handled);
  REQUIRE(h.doc->getU8Text() == "a\rX\nb");
  CHECK(h.editor.redo().text_changes == result.text_changes);
  CHECK(h.doc->getU8Text() == "a\r\ncode\r\nb");
}

TEST_CASE("A batch cannot silently invalidate another edit by joining CRLF", "[core][edit][undo][eol]") {
  EditHarness h("a\rX\nb");
  CHECK_FALSE(h.editor.applyTextEdits({{{{1, 0}, {1, 1}}, ""}, {{{2, 0}, {2, 1}}, "tail"}}).handled);
  CHECK(h.doc->getU8Text() == "a\rX\nb");
  CHECK_FALSE(h.editor.canUndo());
}

TEST_CASE("Undo groups consecutive typing and separates newlines and expired edits", "[core][edit][undo]") {
  SECTION("Typing and Enter") {
    EditHarness h("");
    REQUIRE(h.editor.insertText("a").handled);
    REQUIRE(h.editor.insertText("b").handled);
    REQUIRE(h.editor.insertText("c").handled);
    REQUIRE(h.pressKey(ce::KeyCode::ENTER).handled);
    REQUIRE(h.doc->getU8Text() == "abc\n");
    REQUIRE(h.editor.undo().handled);
    REQUIRE(h.doc->getU8Text() == "abc");
    REQUIRE(h.editor.undo().handled);
    REQUIRE(h.doc->getU8Text().empty());
    REQUIRE_FALSE(h.editor.canUndo());
    REQUIRE(h.editor.redo().handled);
    REQUIRE(h.doc->getU8Text() == "abc");
    REQUIRE(h.editor.redo().handled);
    REQUIRE(h.doc->getU8Text() == "abc\n");
  }
  SECTION("Merge timeout") {
    const auto insertion = [](std::size_t column) {
      const ce::TextPosition start{0, column};
      const ce::TextPosition end{0, column + 1};
      ce::HistoryEntry entry;
      entry.redo_replacements = {{{start, start}, "x"}};
      entry.undo_replacements = {{{start, end}, ""}};
      entry.caret_before = {start, start};
      entry.caret_after = {end, end};
      entry.allows_merge = true;
      return entry;
    };
    const auto first = insertion(0);
    auto next = insertion(1);
    next.timestamp = first.timestamp + std::chrono::milliseconds(500);
    CHECK(first.canMergeWith(next));
    next.timestamp += std::chrono::milliseconds(1);
    CHECK_FALSE(first.canMergeWith(next));
  }
}

TEST_CASE("Redo restores the final caret or selection of a command", "[core][edit][undo]") {
  EditHarness h("");
  SECTION("Auto closing pair") {
    h.editor.setAutoClosingPairs({{'(', ')'}});
    REQUIRE(h.editor.insertText("(").handled);
    REQUIRE(h.editor.insertText("x").handled);
    REQUIRE(h.editor.undo().handled);
    REQUIRE(h.doc->getU8Text() == "()");
    REQUIRE(h.editor.undo().handled);
    REQUIRE(h.doc->getU8Text().empty());
    REQUIRE(h.editor.redo().handled);
    CHECK(h.editor.getCursorPosition() == ce::TextPosition{0, 1});
    REQUIRE(h.editor.redo().handled);
    CHECK(h.doc->getU8Text() == "(x)");
  }
  SECTION("Snippet placeholder") {
    REQUIRE(h.editor.insertSnippet("call(${1:arg})$0").handled);
    REQUIRE(h.editor.undo().handled);
    REQUIRE(h.editor.redo().handled);
    CHECK(h.editor.getSelection() == ce::TextRange{{0, 5}, {0, 8}});
    CHECK_FALSE(h.editor.isInLinkedEditing());
  }
}

TEST_CASE("Explicit replacements and line breaks separate typing history", "[core][edit][undo]") {
  EditHarness h("");
  REQUIRE(h.editor.insertText("a").handled);
  SECTION("Single character replacement") {
    REQUIRE(h.editor.replaceText({{0, 1}, {0, 1}}, "b").handled);
  }
  SECTION("Enter") {
    REQUIRE(h.pressKey(ce::KeyCode::ENTER).handled);
  }
  const auto intermediate = h.doc->getU8Text();
  REQUIRE(h.editor.insertText("x").handled);
  REQUIRE(h.editor.undo().handled);
  CHECK(h.doc->getU8Text() == intermediate);
  REQUIRE(h.editor.undo().handled);
  CHECK(h.doc->getU8Text() == "a");
}

TEST_CASE("Consecutive deletions undo and redo in document order in either direction", "[core][edit][undo]") {
  const bool backspace = GENERATE(false, true);
  CAPTURE(backspace);
  EditHarness h("LabcdR");
  const ce::TextPosition start{0, backspace ? 5U : 1U};
  REQUIRE(h.editor.setCursorPosition(start).handled);
  for (int i = 0; i < 4; ++i) {
    REQUIRE(h.pressKey(backspace ? ce::KeyCode::BACKSPACE : ce::KeyCode::DELETE_KEY).handled);
  }
  REQUIRE(h.doc->getU8Text() == "LR");
  REQUIRE(h.editor.getCursorPosition() == ce::TextPosition{0, 1});
  REQUIRE(h.editor.undo().handled);
  REQUIRE(h.doc->getU8Text() == "LabcdR");
  REQUIRE(h.editor.getCursorPosition() == start);
  REQUIRE_FALSE(h.editor.canUndo());
  REQUIRE(h.editor.redo().handled);
  REQUIRE(h.doc->getU8Text() == "LR");
  REQUIRE(h.editor.getCursorPosition() == ce::TextPosition{0, 1});
}

TEST_CASE("Delete Line handles a trailing empty line and excludes a selection ending at column zero",
          "[core][edit][undo]") {
  const std::string original = "one\r\ntwo\r\nthree\r\n";
  EditHarness h(original);
  SECTION("Trailing empty line") {
    REQUIRE(h.editor.setCursorPosition({3, 0}).handled);
    REQUIRE(h.editor.deleteLine().handled);
    REQUIRE(h.doc->getU8Text() == "one\r\ntwo\r\nthree");
    REQUIRE(h.editor.getCursorPosition() == ce::TextPosition{2, 5});
    REQUIRE(h.editor.undo().handled);
    REQUIRE(h.editor.getCursorPosition() == ce::TextPosition{3, 0});
  }
  SECTION("Selection ending at the start of the third line") {
    const ce::TextRange selection{{0, 1}, {2, 0}};
    REQUIRE(h.editor.setSelection(selection).handled);
    REQUIRE(h.editor.deleteLine().handled);
    REQUIRE(h.doc->getU8Text() == "three\r\n");
    REQUIRE_FALSE(h.editor.hasSelection());
    REQUIRE(h.editor.undo().handled);
    REQUIRE(h.editor.getSelection() == selection);
  }
  REQUIRE(h.doc->getU8Text() == original);
  REQUIRE_FALSE(h.editor.canUndo());
}

TEST_CASE("Editing after Undo discards the abandoned redo branch", "[core][edit][undo]") {
  EditHarness h("");
  REQUIRE(h.editor.insertText("first").handled);
  REQUIRE(h.editor.insertText(" old").handled);
  REQUIRE(h.editor.undo().handled);
  REQUIRE(h.doc->getU8Text() == "first");
  REQUIRE(h.editor.canRedo());

  REQUIRE(h.editor.insertText(" new").handled);
  REQUIRE_FALSE(h.editor.canRedo());
  REQUIRE_FALSE(h.editor.redo().handled);
  REQUIRE(h.doc->getU8Text() == "first new");
  REQUIRE(h.editor.undo().handled);
  REQUIRE(h.doc->getU8Text() == "first");
  REQUIRE(h.editor.redo().handled);
  REQUIRE(h.doc->getU8Text() == "first new");
}

TEST_CASE("Undo history evicts only the oldest transaction at its configured limit", "[core][edit][undo]") {
  ce::EditorCore editor(std::make_shared<EditingTestMeasurer>(), ce::CoreOptions{.max_undo_stack_size = 2});
  const auto doc = std::make_shared<ce::CoreDocument>("");
  editor.loadDocument(doc);
  REQUIRE(editor.insertText("one").handled);
  REQUIRE(editor.insertText(" two").handled);
  REQUIRE(editor.insertText(" three").handled);
  REQUIRE(editor.undo().handled);
  REQUIRE(doc->getU8Text() == "one two");
  REQUIRE(editor.undo().handled);
  REQUIRE_FALSE(editor.canUndo());
  REQUIRE_FALSE(editor.undo().handled);
  REQUIRE(doc->getU8Text() == "one");
  REQUIRE(editor.redo().handled);
  REQUIRE(doc->getU8Text() == "one two");
  REQUIRE(editor.redo().handled);
  REQUIRE(doc->getU8Text() == "one two three");
  REQUIRE_FALSE(editor.canRedo());
}

TEST_CASE("An edit before a search hit invalidates both replacement commands", "[core][search]") {
  EditHarness h("foo foo");
  REQUIRE(h.editor.search({.pattern = "foo"}).handled);
  REQUIRE(h.editor.findNextSearchMatch().handled);
  REQUIRE(h.editor.getSelection() == ce::TextRange{{0, 4}, {0, 7}});
  REQUIRE(h.editor.setCursorPosition({0, 0}).handled);
  REQUIRE(h.editor.insertText("prefix ").handled);
  const auto stale = h.editor.getSearchState();
  CHECK(stale.status == ce::SearchStatus::STALE);
  CHECK(stale.match_count == 0);
  CHECK(stale.current_index == -1);
  CHECK_FALSE(stale.has_current_match);
  CHECK(stale.current_range == ce::TextRange{});
  CHECK_FALSE(h.editor.replaceCurrentSearchMatch("bad").handled);
  CHECK_FALSE(h.editor.replaceAllSearchMatches("bad").handled);
  REQUIRE(h.doc->getU8Text() == "prefix foo foo");
  REQUIRE(h.editor.undo().handled);
  REQUIRE(h.doc->getU8Text() == "foo foo");
  REQUIRE_FALSE(h.editor.canUndo());
}

TEST_CASE("Search navigation honors wrap-around at both boundaries", "[core][search]") {
  const bool wrap = GENERATE(false, true);
  CAPTURE(wrap);
  EditHarness h("hit\nlast hit");
  const ce::TextRange first{{0, 0}, {0, 3}};
  const ce::TextRange last{{1, 5}, {1, 8}};
  REQUIRE(h.editor.search({.pattern = "hit", .options = {.wrap_around = wrap}}).handled);
  REQUIRE(h.editor.findNextSearchMatch().handled);
  REQUIRE(h.editor.getSelection() == last);
  REQUIRE(h.editor.findNextSearchMatch().handled == wrap);
  REQUIRE(h.editor.getSelection() == (wrap ? first : last));
  REQUIRE(h.editor.getSearchState().current_index == (wrap ? 0 : 1));

  if (!wrap) REQUIRE(h.editor.findPreviousSearchMatch().handled);
  REQUIRE(h.editor.getSelection() == first);
  REQUIRE(h.editor.findPreviousSearchMatch().handled == wrap);
  REQUIRE(h.editor.getSelection() == (wrap ? last : first));
  REQUIRE(h.editor.getSearchState().current_index == (wrap ? 1 : 0));
}

TEST_CASE("Literal search combines case sensitivity and whole-word boundaries", "[core][search]") {
  const bool sensitive = GENERATE(false, true);
  const bool whole = GENERATE(false, true);
  CAPTURE(sensitive, whole);
  EditHarness h("foo FOO foo_bar food xfoo");
  REQUIRE(h.editor.search({.pattern = "foo", .options = {.case_sensitive = sensitive, .whole_word = whole}}).handled);
  REQUIRE(h.editor.getSearchState().match_count == (whole ? 1 : 4) + (sensitive ? 0 : 1));
  REQUIRE(h.editor.replaceAllSearchMatches("X").handled);
  const std::string prefix = sensitive ? "X FOO " : "X X ";
  REQUIRE(h.doc->getU8Text() == prefix + (whole ? "foo_bar food xfoo" : "X_bar Xd xX"));
}

TEST_CASE("Replace All uses UTF-16 ranges across CRLF lines and undoes in one action", "[core][search][unicode]") {
  const std::string word = "\xE4\xB8\xAD\xE6\x96\x87";
  const std::string original = kSmile.cluster + word + "!\r\nA" + kSmile.cluster + word + "\r\n";
  EditHarness h(original);
  REQUIRE(h.editor.search({.pattern = word}).handled);
  REQUIRE(h.editor.getSearchState().match_count == 2);
  REQUIRE(h.editor.getSearchState().current_range == ce::TextRange{{0, 2}, {0, 4}});
  REQUIRE(h.editor.findNextSearchMatch().handled);
  REQUIRE(h.editor.getSelection() == ce::TextRange{{1, 3}, {1, 5}});
  REQUIRE(h.editor.getSelectedText() == word);
  REQUIRE(h.editor.replaceAllSearchMatches("X").handled);
  REQUIRE(h.doc->getU8Text() == std::string(kSmile.cluster) + "X!\r\nA" + kSmile.cluster + "X\r\n");
  REQUIRE(h.editor.undo().handled);
  REQUIRE(h.doc->getU8Text() == original);
  REQUIRE_FALSE(h.editor.canUndo());
}

TEST_CASE("Replace All can remove adjacent matches in separate runs", "[core][search][undo][adjacent_delete]") {
  const std::string original = "--a\r\n---\nb--";
  EditHarness h(original);
  REQUIRE(h.editor.search({.pattern = "-"}).handled);
  REQUIRE(h.editor.getSearchState().match_count == 7);
  REQUIRE(h.editor.replaceAllSearchMatches("").handled);
  REQUIRE(h.doc->getU8Text() == "a\r\n\nb");
  const auto undo = h.editor.undo();
  REQUIRE(undo.handled);
  CHECK(undo.text_changes.size() == 3);
  REQUIRE(h.doc->getU8Text() == original);
  CHECK_FALSE(h.editor.canUndo());
  REQUIRE(h.editor.redo().handled);
  CHECK(h.doc->getU8Text() == "a\r\n\nb");
}

TEST_CASE("Replace All preserves the search when adjacent deletions would join CR and LF",
          "[core][search][undo][adjacent_delete]") {
  EditHarness h("a\r--\nb-");
  REQUIRE(h.editor.search({.pattern = "-"}).handled);
  REQUIRE(h.editor.getSearchState().match_count == 3);
  CHECK_FALSE(h.editor.replaceAllSearchMatches("").handled);
  CHECK(h.doc->getU8Text() == "a\r--\nb-");
  CHECK(h.editor.getSearchState().match_count == 3);
  CHECK_FALSE(h.editor.canUndo());
  CHECK_FALSE(h.editor.canRedo());
}

TEST_CASE("Read-only search allows navigation but rejects replacements without changing history", "[core][search]") {
  EditHarness h("one one");
  REQUIRE(h.editor.setReadOnly(true).handled);
  REQUIRE(h.editor.search({.pattern = "one"}).handled);
  REQUIRE(h.editor.findNextSearchMatch().handled);
  REQUIRE(h.editor.getSelection() == ce::TextRange{{0, 4}, {0, 7}});
  const auto state = h.editor.getSearchState();
  CHECK_FALSE(h.editor.replaceCurrentSearchMatch("two").handled);
  CHECK_FALSE(h.editor.replaceAllSearchMatches("two").handled);
  REQUIRE(h.doc->getU8Text() == "one one");
  REQUIRE(h.editor.getSearchState() == state);
  REQUIRE_FALSE(h.editor.canUndo());
  REQUIRE_FALSE(h.editor.canRedo());
  REQUIRE(h.editor.findPreviousSearchMatch().handled);
  REQUIRE(h.editor.getSelection() == ce::TextRange{{0, 0}, {0, 3}});
}

TEST_CASE("Repeated regex searches preserve anchors and word boundaries", "[core][search][regex]") {
  const auto check = [](const char* original, const char* pattern, std::uint32_t count, const char* expected) {
    CAPTURE(original, pattern);
    EditHarness h(original);
    REQUIRE(h.editor.search({.pattern = pattern, .options = {.use_regex = true}}).handled);
    CHECK(h.editor.getSearchState().match_count == count);
    REQUIRE(h.editor.replaceAllSearchMatches("X").handled);
    CHECK(h.doc->getU8Text() == expected);
    REQUIRE(h.editor.undo().handled);
    CHECK(h.doc->getU8Text() == original);
  };
  SECTION("start of text") { check("foofoo foo", "^foo", 1, "Xfoo foo"); }
  SECTION("start of word") { check("foofoo foo", R"(\bfoo)", 2, "Xfoo X"); }
  SECTION("inside a word") { check("foofoofoo", R"(\Bfoo)", 2, "fooXX"); }
  SECTION("previous match consumed a separator") { check("foo,foo", R"(\bfoo,?)", 2, "XX"); }
  SECTION("only one alternative is anchored") { check("foofoo bar", "^foo|bar", 2, "Xfoo X"); }
}

TEST_CASE("Zero-width regex matches do not create replacements or history", "[core][search][regex]") {
  const auto pattern = GENERATE("^", "$", "(?=a)");
  CAPTURE(pattern);
  EditHarness h("aaa");
  REQUIRE(h.editor.search({.pattern = pattern, .options = {.use_regex = true}}).handled);
  const auto state = h.editor.getSearchState();
  REQUIRE(state.status == ce::SearchStatus::READY);
  CHECK(state.match_count == 0);
  CHECK_FALSE(state.has_current_match);
  CHECK_FALSE(h.editor.replaceCurrentSearchMatch("X").handled);
  CHECK_FALSE(h.editor.replaceAllSearchMatches("X").handled);
  CHECK(h.doc->getU8Text() == "aaa");
  CHECK_FALSE(h.editor.canUndo());
}

TEST_CASE("Search limits bound both navigation and replacement", "[core][search]") {
  const std::uint32_t limit = GENERATE(0u, 1u, 3u, 4u, 5u);
  const bool regex = GENERATE(false, true);
  CAPTURE(limit, regex);
  EditHarness h("a a a a");
  REQUIRE(h.editor.search({.pattern = "a", .options = {.use_regex = regex, .wrap_around = false,
                                                       .max_matches = limit}}).handled);
  const auto count = limit == 0 || limit > 4 ? 4u : limit;
  REQUIRE(h.editor.getSearchState().match_count == count);
  std::string expected = "a a a a";
  for (std::size_t i = 0; i < count; ++i) {
    if (i > 0) REQUIRE(h.editor.findNextSearchMatch().handled);
    CHECK(h.editor.getSearchState().current_range == ce::TextRange{{0, 2 * i}, {0, 2 * i + 1}});
    expected[2 * i] = 'x';
  }
  CHECK_FALSE(h.editor.findNextSearchMatch().handled);
  REQUIRE(h.editor.replaceAllSearchMatches("x").handled);
  CHECK(h.doc->getU8Text() == expected);
  REQUIRE(h.editor.undo().handled);
  CHECK(h.doc->getU8Text() == "a a a a");
  CHECK_FALSE(h.editor.canUndo());
}

TEST_CASE("Regex replacement expands optional captures, literal dollars and two-digit references",
          "[core][search][regex]") {
  SECTION("optional currency prefix and the entire match") {
    EditHarness h("USD12 34");
    REQUIRE(h.editor.search({.pattern = R"((USD)?(\d+))", .options = {.use_regex = true}}).handled);
    REQUIRE(h.editor.getSearchState().match_count == 2);
    REQUIRE(h.editor.replaceAllSearchMatches("$1$$$2 ($&)").handled);
    CHECK(h.doc->getU8Text() == "USD$12 (USD12) $34 (34)");
  }
  SECTION("mask a ten-digit number") {
    EditHarness h("0123456789");
    REQUIRE(h.editor.search({.pattern = R"((\d)(\d)(\d)(\d)(\d)(\d)(\d)(\d)(\d)(\d))",
                             .options = {.use_regex = true}}).handled);
    REQUIRE(h.editor.replaceCurrentSearchMatch("$1********$10").handled);
    CHECK(h.doc->getU8Text() == "0********9");
  }
}

TEST_CASE("Correcting a broken regex clears the error without reviving obsolete matches", "[core][search][regex]") {
  EditHarness h("one two");
  REQUIRE(h.editor.search({.pattern = "one"}).handled);
  REQUIRE(h.editor.search({.pattern = "[", .options = {.use_regex = true}}).handled);
  const auto failed = h.editor.getSearchState();
  REQUIRE(failed.status == ce::SearchStatus::FAILED);
  CHECK_FALSE(failed.error_message.empty());
  CHECK_FALSE(h.editor.replaceCurrentSearchMatch("bad").handled);
  CHECK_FALSE(h.editor.canUndo());
  REQUIRE(h.editor.search({.pattern = "[t]wo", .options = {.use_regex = true}}).handled);
  const auto ready = h.editor.getSearchState();
  REQUIRE(ready.status == ce::SearchStatus::READY);
  CHECK(ready.error_message.empty());
  CHECK(ready.current_range == ce::TextRange{{0, 4}, {0, 7}});
  REQUIRE(h.editor.replaceCurrentSearchMatch("three").handled);
  CHECK(h.doc->getU8Text() == "one three");
}

TEST_CASE("A multiline search spans mixed line endings and undo restores the original bytes", "[core][search]") {
  const std::string original = "head\r\nleft\r\nright\nleft\rright\r\ntail";
  EditHarness h(original);
  REQUIRE(h.editor.search({.pattern = "left\nright"}).handled);
  REQUIRE(h.editor.getSearchState().match_count == 2);
  CHECK(h.editor.getSearchState().current_range == ce::TextRange{{1, 0}, {2, 5}});
  REQUIRE(h.editor.replaceAllSearchMatches("joined").handled);
  CHECK(h.doc->getU8Text() == "head\r\njoined\njoined\r\ntail");
  REQUIRE(h.editor.undo().handled);
  CHECK(h.doc->getU8Text() == original);
  CHECK_FALSE(h.editor.canUndo());
}

TEST_CASE("EditorCore auto-closing pairs handle insert, skip-over, context guard, selection wrap, and pair backspace",
          "[core][editing][auto_close]") {
  EditHarness h("");
  h.editor.setAutoClosingPairs({{'(', ')'}, {'[', ']'}, {'{', '}'}, {'"', '"'}});

  // 1. Insert open bracket at EOL auto-closes and leaves caret between pair.
  h.editor.insertText("(");
  REQUIRE(h.doc->getU8Text() == "()");
  REQUIRE(h.editor.getCursorPosition() == ce::TextPosition{0, 1});

  // 2. Typing matching closing bracket skips over instead of duplicating.
  h.editor.insertText(")");
  REQUIRE(h.doc->getU8Text() == "()");
  REQUIRE(h.editor.getCursorPosition() == ce::TextPosition{0, 2});

  // 3. Backspace between empty pair deletes both characters.
  h.editor.setCursorPosition({0, 1});
  h.editor.backspace();
  REQUIRE(h.doc->getU8Text().empty());
  REQUIRE(h.editor.getCursorPosition() == ce::TextPosition{0, 0});

  // 4. Symmetric quote pair auto-closes and skips over on second quote.
  h.editor.insertText("\"");
  REQUIRE(h.doc->getU8Text() == "\"\"");
  REQUIRE(h.editor.getCursorPosition() == ce::TextPosition{0, 1});
  h.editor.insertText("\"");
  REQUIRE(h.doc->getU8Text() == "\"\"");
  REQUIRE(h.editor.getCursorPosition() == ce::TextPosition{0, 2});

  // 5. Context guard: does NOT auto-close directly before an identifier, DOES auto-close before ';' or ','.
  h.doc = std::make_shared<ce::CoreDocument>("foo;,");
  h.editor.loadDocument(h.doc);
  h.editor.setCursorPosition({0, 0});
  h.editor.insertText("(");
  REQUIRE(h.doc->getU8Text() == "(foo;,");
  REQUIRE(h.editor.getCursorPosition() == ce::TextPosition{0, 1});

  h.editor.setCursorPosition({0, 4});  // right before ';'
  h.editor.insertText("(");
  REQUIRE(h.doc->getU8Text() == "(foo();,");
  REQUIRE(h.editor.getCursorPosition() == ce::TextPosition{0, 5});

  // 6. Typing open bracket with non-empty selection wraps the selection.
  h.doc = std::make_shared<ce::CoreDocument>("alpha beta");
  h.editor.loadDocument(h.doc);
  h.editor.setSelection({{0, 6}, {0, 10}});
  h.editor.insertText("[");
  REQUIRE(h.doc->getU8Text() == "alpha [beta]");

  // 7. Ultra-long line (> 4096 cols) auto-closes and deletes pair on backspace without full-line decode.
  std::string long_line(6'000, 'a');
  h.doc = std::make_shared<ce::CoreDocument>(std::move(long_line));
  h.editor.loadDocument(h.doc);
  h.editor.setCursorPosition({0, 6'000});
  h.editor.insertText("{");
  REQUIRE(h.doc->getLineColumns(0) == 6'002);
  REQUIRE(h.doc->getLineSliceU8(0, 5'999, 3) == "a{}");
  REQUIRE(h.editor.getCursorPosition() == ce::TextPosition{0, 6'001});
  h.editor.backspace();
  REQUIRE(h.doc->getLineColumns(0) == 6'000);
  REQUIRE(h.editor.getCursorPosition() == ce::TextPosition{0, 6'000});

  // 8. Clearing auto-closing pairs disables auto-closing.
  h.editor.setAutoClosingPairs({});
  h.doc = std::make_shared<ce::CoreDocument>("");
  h.editor.loadDocument(h.doc);
  h.editor.insertText("(");
  REQUIRE(h.doc->getU8Text() == "(");
}

TEST_CASE("EditorCore indentation covers backspace_unindent, auto_indent_mode, and INSERT_TAB including ultra-long lines",
          "[core][editing][indent]") {
  SECTION("backspace_unindent snaps leading spaces to tab stops and merges blank indented lines") {
    EditHarness h("top\n        code\n    ");
    h.editor.setTabSize(4);
    h.editor.setBackspaceUnindent(true);

    // 8 leading spaces before non-whitespace -> snaps to 4 spaces.
    h.editor.setCursorPosition({1, 8});
    h.editor.backspace();
    REQUIRE(h.doc->getLineU8Text(1) == "    code");
    REQUIRE(h.editor.getCursorPosition() == ce::TextPosition{1, 4});

    // Non-aligned 6 leading spaces -> snaps back to previous tab stop (4 spaces).
    h.editor.insertText("  ");
    REQUIRE(h.doc->getLineU8Text(1) == "      code");
    h.editor.backspace();
    REQUIRE(h.doc->getLineU8Text(1) == "    code");

    // Blank indented line (line 2) merges with previous line in a single backspace.
    h.editor.setCursorPosition({2, 4});
    h.editor.backspace();
    REQUIRE(h.doc->getLineCount() == 2);
    REQUIRE(h.doc->getLineU8Text(1) == "    code");

    // With backspace_unindent disabled, backspace deletes only one space.
    h.editor.setBackspaceUnindent(false);
    h.editor.setCursorPosition({1, 4});
    h.editor.backspace();
    REQUIRE(h.doc->getLineU8Text(1) == "   code");
    REQUIRE(h.editor.getCursorPosition() == ce::TextPosition{1, 3});
  }

  SECTION("auto_indent_mode KEEP_INDENT vs NONE on Enter") {
    EditHarness h("    hello world");
    h.editor.setAutoIndentMode(ce::AutoIndentMode::KEEP_INDENT);
    h.editor.setCursorPosition({0, 9});
    h.pressKey(ce::KeyCode::ENTER);
    REQUIRE(h.doc->getU8Text() == "    hello\n     world");

    h.doc = std::make_shared<ce::CoreDocument>("    hello world");
    h.editor.loadDocument(h.doc);
    h.editor.setAutoIndentMode(ce::AutoIndentMode::NONE);
    h.editor.setCursorPosition({0, 9});
    h.pressKey(ce::KeyCode::ENTER);
    REQUIRE(h.doc->getU8Text() == "    hello\n world");
  }

  SECTION("INSERT_TAB respects insert_spaces, tab stops, and ultra-long line fast path") {
    EditHarness h("ab");
    h.editor.setTabSize(4);

    // insert_spaces = false -> literal '\t'.
    h.editor.setInsertSpaces(false);
    h.editor.setCursorPosition({0, 2});
    h.pressKey(ce::KeyCode::TAB);
    REQUIRE(h.doc->getU8Text() == "ab\t");

    // insert_spaces = true -> pads to next multiple of 4 (col 2 -> +2 spaces, col 4 -> +4 spaces).
    h.doc = std::make_shared<ce::CoreDocument>("ab");
    h.editor.loadDocument(h.doc);
    h.editor.setInsertSpaces(true);
    h.editor.setCursorPosition({0, 2});
    h.pressKey(ce::KeyCode::TAB);
    REQUIRE(h.doc->getU8Text() == "ab  ");
    REQUIRE(h.editor.getCursorPosition() == ce::TextPosition{0, 4});
    h.pressKey(ce::KeyCode::TAB);
    REQUIRE(h.doc->getU8Text() == "ab      ");
    REQUIRE(h.editor.getCursorPosition() == ce::TextPosition{0, 8});

    // Ultra-long line (> 4096 cols): col 5002 with tab_size 4 inserts 2 spaces -> col 5004.
    h.doc = std::make_shared<ce::CoreDocument>(std::string(5'002, 'x'));
    h.editor.loadDocument(h.doc);
    h.editor.setCursorPosition({0, 5'002});
    h.pressKey(ce::KeyCode::TAB);
    REQUIRE(h.doc->getLineColumns(0) == 5'004);
    REQUIRE(h.doc->getLineSliceU8(0, 5'000, 4) == "xx  ");
    REQUIRE(h.editor.getCursorPosition() == ce::TextPosition{0, 5'004});
  }
}

TEST_CASE("Moving and duplicating code blocks keep a CRLF file consistent", "[core][ide][line_ops][eol]") {
  const std::string original = "head\r\none\r\ntwo\r\ntail";
  EditHarness h(original);
  const ce::TextRange block{{1, 0}, {3, 0}};
  REQUIRE(h.editor.setSelection(block).handled);
  std::string expected;
  SECTION("Move up") {
    REQUIRE(h.editor.moveLineUp().handled);
    expected = "one\r\ntwo\r\nhead\r\ntail";
  }
  SECTION("Move down") {
    REQUIRE(h.editor.moveLineDown().handled);
    expected = "head\r\ntail\r\none\r\ntwo";
  }
  SECTION("Duplicate above") {
    REQUIRE(h.editor.copyLineUp().handled);
    expected = "head\r\none\r\ntwo\r\none\r\ntwo\r\ntail";
  }
  SECTION("Duplicate below") {
    REQUIRE(h.editor.copyLineDown().handled);
    expected = "head\r\none\r\ntwo\r\none\r\ntwo\r\ntail";
  }
  CHECK(h.doc->getU8Text() == expected);
  REQUIRE(h.editor.undo().handled);
  CHECK(h.doc->getU8Text() == original);
  CHECK(h.editor.getSelection() == block);
  REQUIRE_FALSE(h.editor.canUndo());
  REQUIRE(h.editor.redo().handled);
  CHECK(h.doc->getU8Text() == expected);
}

TEST_CASE("Line commands reuse the local terminator, including on the last line", "[core][line_ops][eol]") {
  const auto eol = GENERATE(std::string("\r\n"), std::string("\r"), std::string("\n"));
  const std::string original = "head" + eol + "  end";
  EditHarness h(original);
  h.editor.setCursorPosition({1, 5});
  auto expected = original;
  SECTION("Enter") {
    h.editor.setAutoIndentMode(ce::AutoIndentMode::KEEP_INDENT);
    REQUIRE(h.pressKey(ce::KeyCode::ENTER).handled);
    expected += eol + "  ";
  }
  SECTION("Insert above") {
    REQUIRE(h.editor.insertLineAbove().handled);
    expected = "head" + eol + eol + "  end";
  }
  SECTION("Insert below") {
    REQUIRE(h.editor.insertLineBelow().handled);
    expected += eol;
  }
  SECTION("Duplicate final line") {
    REQUIRE(h.editor.copyLineDown().handled);
    expected += eol + "  end";
  }
  REQUIRE(h.doc->getU8Text() == expected);
  REQUIRE(h.editor.undo().handled);
  CHECK(h.doc->getU8Text() == original);
  REQUIRE(h.editor.redo().handled);
  CHECK(h.doc->getU8Text() == expected);
}

TEST_CASE("Moving a mixed ending block keeps its internal separator and final selection", "[core][line_ops][eol]") {
  EditHarness h("first\r\nlonger\nx");
  h.editor.setSelection({{2, 0}, {0, 0}});
  REQUIRE(h.editor.moveLineDown().handled);
  CHECK(h.doc->getU8Text() == "x\nfirst\r\nlonger");
  CHECK(h.editor.getSelection() == ce::TextRange{{2, 6}, {1, 0}});
  REQUIRE(h.editor.undo().handled);
  CHECK(h.doc->getU8Text() == "first\r\nlonger\nx");
}

TEST_CASE("Moving or deleting next to an empty line keeps distinct CR and LF breaks", "[core][line_ops][eol]") {
  EditHarness h("a\rb\n\nc");
  h.editor.setCursorPosition({1, 0});
  SECTION("Move past the blank line") {
    REQUIRE(h.editor.moveLineDown().handled);
    CHECK(h.doc->getLineCount() == 4);
    CHECK(h.doc->getLineU8Text(1).empty());
    CHECK(h.doc->getLineU8Text(2) == "b");
  }
  SECTION("Delete the line before the blank line") {
    REQUIRE(h.editor.deleteLine().handled);
    CHECK(h.doc->getLineCount() == 3);
    CHECK(h.doc->getLineU8Text(1).empty());
  }
  SECTION("Enter at the start of the line") {
    REQUIRE(h.pressKey(ce::KeyCode::ENTER).handled);
    CHECK(h.doc->getLineCount() == 5);
    CHECK(h.doc->getLineU8Text(2) == "b");
  }
  REQUIRE(h.editor.undo().handled);
  CHECK(h.doc->getU8Text() == "a\rb\n\nc");
}

TEST_CASE("Moving a whole-line selection to EOF keeps the last line selected", "[core][ide][line_ops][undo]") {
  const bool reverse = GENERATE(false, true);
  CAPTURE(reverse);
  EditHarness h("one\ntwo\nend");
  const ce::TextRange block = reverse ? ce::TextRange{{2, 0}, {0, 0}} : ce::TextRange{{0, 0}, {2, 0}};
  const ce::TextRange moved = reverse ? ce::TextRange{{2, 3}, {1, 0}} : ce::TextRange{{1, 0}, {2, 3}};
  REQUIRE(h.editor.setSelection(block).handled);
  REQUIRE(h.editor.moveLineDown().handled);
  REQUIRE(h.doc->getU8Text() == "end\none\ntwo");
  CHECK(h.editor.getSelectedText() == "one\ntwo");
  CHECK(h.editor.getSelection() == moved);
  CHECK(h.editor.getCursorPosition() == moved.end);
  REQUIRE(h.editor.undo().handled);
  CHECK(h.doc->getU8Text() == "one\ntwo\nend");
  CHECK(h.editor.getSelection() == block);
  REQUIRE(h.editor.redo().handled);
  CHECK(h.editor.getSelection() == moved);
}

TEST_CASE("EditorCore line operations cover moveLineUp/Down, copyLineUp/Down, insertLineAbove/Below, and deleteLine",
          "[core][editing][line_ops]") {
  SECTION("moveLineUp and moveLineDown on single line, multi-line selection, and document boundaries") {
    EditHarness h("zero\none\ntwo\nthree");

    // At top line: moveLineUp is a no-op.
    h.editor.setCursorPosition({0, 2});
    h.editor.moveLineUp();
    REQUIRE(h.doc->getU8Text() == "zero\none\ntwo\nthree");

    // Single line moveLineDown & moveLineUp.
    h.editor.setCursorPosition({1, 2});
    h.editor.moveLineDown();
    REQUIRE(h.doc->getU8Text() == "zero\ntwo\none\nthree");
    REQUIRE(h.editor.getCursorPosition() == ce::TextPosition{2, 2});

    h.editor.moveLineUp();
    REQUIRE(h.doc->getU8Text() == "zero\none\ntwo\nthree");
    REQUIRE(h.editor.getCursorPosition() == ce::TextPosition{1, 2});

    // At last line: moveLineDown is a no-op.
    h.editor.setCursorPosition({3, 1});
    h.editor.moveLineDown();
    REQUIRE(h.doc->getU8Text() == "zero\none\ntwo\nthree");

    // Multi-line selection ending at col 0 of line 3 covers only lines [1, 2], NOT line 3.
    h.editor.setSelection({{1, 0}, {3, 0}});
    h.editor.moveLineUp();
    REQUIRE(h.doc->getU8Text() == "one\ntwo\nzero\nthree");
    REQUIRE(h.editor.getSelection() == ce::TextRange{{0, 0}, {2, 0}});

    // Single undo restores the whole block move and selection.
    h.editor.undo();
    REQUIRE(h.doc->getU8Text() == "zero\none\ntwo\nthree");
    REQUIRE(h.editor.getSelection() == ce::TextRange{{1, 0}, {3, 0}});
  }

  SECTION("copyLineUp and copyLineDown on single line and multi-line selection") {
    EditHarness h("alpha\nbeta\ngamma");

    h.editor.setCursorPosition({1, 2});
    h.editor.copyLineUp();
    REQUIRE(h.doc->getU8Text() == "alpha\nbeta\nbeta\ngamma");
    h.editor.undo();
    REQUIRE(h.doc->getU8Text() == "alpha\nbeta\ngamma");

    h.editor.setSelection({{0, 1}, {1, 2}});
    h.editor.copyLineDown();
    REQUIRE(h.doc->getU8Text() == "alpha\nbeta\nalpha\nbeta\ngamma");
    h.editor.undo();
    REQUIRE(h.doc->getU8Text() == "alpha\nbeta\ngamma");
  }

  SECTION("insertLineAbove, insertLineBelow, deleteLine, and read-only protection") {
    EditHarness h("first\nsecond\nthird");

    // insertLineAbove from middle of line 1 does not split "second".
    h.editor.setCursorPosition({1, 3});
    h.editor.insertLineAbove();
    REQUIRE(h.doc->getU8Text() == "first\n\nsecond\nthird");
    REQUIRE(h.editor.getCursorPosition() == ce::TextPosition{1, 0});
    h.editor.undo();
    REQUIRE(h.doc->getU8Text() == "first\nsecond\nthird");
    REQUIRE(h.editor.getCursorPosition() == ce::TextPosition{1, 3});

    // insertLineBelow from middle of line 0 inserts blank line 1 without splitting "first".
    h.editor.setCursorPosition({0, 2});
    h.editor.insertLineBelow();
    REQUIRE(h.doc->getU8Text() == "first\n\nsecond\nthird");
    REQUIRE(h.editor.getCursorPosition() == ce::TextPosition{1, 0});

    // deleteLine on middle line, then last line, then only line.
    h.editor.deleteLine();
    REQUIRE(h.doc->getU8Text() == "first\nsecond\nthird");
    h.editor.setCursorPosition({2, 0});
    h.editor.deleteLine();
    REQUIRE(h.doc->getU8Text() == "first\nsecond");
    h.editor.setSelection({{0, 0}, {1, 3}});
    h.editor.deleteLine();
    REQUIRE(h.doc->getU8Text().empty());
    REQUIRE(h.doc->getLineCount() == 1);

    // Read-only blocks all line operations.
    h.doc = std::make_shared<ce::CoreDocument>("a\nb");
    h.editor.loadDocument(h.doc);
    h.editor.setReadOnly(true);
    h.editor.setCursorPosition({0, 0});
    h.editor.moveLineDown();
    h.editor.copyLineDown();
    h.editor.insertLineBelow();
    h.editor.insertLineAbove();
    h.editor.deleteLine();
    REQUIRE(h.doc->getU8Text() == "a\nb");
  }
}

TEST_CASE("Links and diagnostics follow their text after prefix edits", "[core][decoration]") {
  const bool remove = GENERATE(false, true);
  CAPTURE(remove);
  const std::string prefix = std::string("123456") + kSmile.cluster;
  EditHarness h((remove ? prefix : "") + "a target and more");
  const std::uint32_t start = remove ? 10 : 2;
  const std::uint32_t expected = remove ? 2 : 10;
  h.editor.setLineLinks(0, {{start, 6, "url"}});
  h.editor.setLineDiagnostics(0, {{start, 6, ce::DiagnosticSeverity::DIAG_WARNING}});
  REQUIRE(h.editor.getLinkTargetAt(0, start) == "url");

  REQUIRE(h.editor.replaceText({{0, 0}, {0, remove ? 8U : 0U}}, remove ? "" : prefix).handled);
  REQUIRE(h.doc->getLineSliceU8(0, expected, 6) == "target");
  const auto& decorations = h.doc->getDecorations();
  const auto& links = decorations.getLineLinks(0);
  const auto& diagnostics = decorations.getLineDiagnostics(0);
  REQUIRE(links.size() == 1);
  REQUIRE(diagnostics.size() == 1);
  CHECK(links.front().column == expected);
  CHECK(links.front().length == 6);
  CHECK(diagnostics.front().column == expected);
  CHECK(diagnostics.front().length == 6);
  CHECK(diagnostics.front().severity == ce::DiagnosticSeverity::DIAG_WARNING);
  CHECK(h.editor.getLinkTargetAt(0, start).empty());
  CHECK(h.editor.getLinkTargetAt(0, expected) == "url");
  CHECK(h.editor.getLinkTargetAt(0, expected + 5) == "url");
  CHECK(h.editor.getLinkTargetAt(0, expected + 6).empty());
}

TEST_CASE("Range decorations track adjacent edits through Undo and Redo", "[core][decoration][undo]") {
  EditHarness h("a prefix: target!");
  h.editor.setLineLinks(0, {{10, 6, "url"}});
  h.editor.setLineDiagnostics(0, {{10, 6, ce::DiagnosticSeverity::DIAG_WARNING}});
  h.editor.setLineSpans(0, ce::SpanLayer::SYNTAX, {{10, 6, 7}});
  const auto& decorations = h.doc->getDecorations();
  const auto check = [&](std::uint32_t column) {
    CAPTURE(column);
    REQUIRE(h.doc->getLineSliceU8(0, column, 6) == "target");
    CHECK(decorations.getLineLinks(0) == ce::Vector<ce::LinkSpan>{{column, 6, "url"}});
    CHECK(decorations.getLineDiagnostics(0) ==
          ce::Vector<ce::Diagnostic>{{column, 6, ce::DiagnosticSeverity::DIAG_WARNING}});
    CHECK(decorations.getLineSpans(0, ce::SpanLayer::SYNTAX) == ce::Vector<ce::StyleSpan>{{column, 6, 7}});
    CHECK(h.editor.getLinkTargetAt(0, column - 1).empty());
    CHECK(h.editor.getLinkTargetAt(0, column) == "url");
    CHECK(h.editor.getLinkTargetAt(0, column + 6).empty());
  };
  const auto roundTrip = [&](ce::TextRange range, const std::string& replacement, std::uint32_t expected) {
    REQUIRE(h.editor.replaceText(range, replacement).handled);
    check(expected);
    REQUIRE(h.editor.undo().handled);
    check(10);
    REQUIRE(h.editor.redo().handled);
    check(expected);
  };
  SECTION("Delete up to the start of the range") { roundTrip({{0, 2}, {0, 10}}, "", 2); }
  SECTION("Shorten the preceding text") { roundTrip({{0, 2}, {0, 10}}, kSmile.cluster, 4); }
  SECTION("Insert at the start of the range") { roundTrip({{0, 10}, {0, 10}}, kSmile.cluster, 12); }
}

TEST_CASE("Point decorations stay at an insertion but follow the end of a replacement", "[core][decoration]") {
  EditHarness h("a prefix: target!");
  h.editor.setLineInlayHints(0, {ce::InlayHint::Text(10, "hint"), ce::InlayHint::Text(13, "later")});
  h.editor.setLinePhantomTexts(0, {{10, "ghost"}, {13, "tail"}});
  const auto& decorations = h.doc->getDecorations();
  const auto check = [&](std::uint32_t first, std::uint32_t second) {
    CAPTURE(first, second);
    CHECK(decorations.getLineInlayHints(0) ==
          ce::Vector<ce::InlayHint>{ce::InlayHint::Text(first, "hint"), ce::InlayHint::Text(second, "later")});
    CHECK(decorations.getLinePhantomTexts(0) == ce::Vector<ce::PhantomText>{{first, "ghost"}, {second, "tail"}});
  };
  SECTION("Delete up to the first point") {
    REQUIRE(h.editor.replaceText({{0, 2}, {0, 10}}, "").handled);
    check(2, 5);
    REQUIRE(h.editor.undo().handled);
    // Undo inserts at column 2, so the point there stays before the restored text.
    check(2, 13);
    REQUIRE(h.editor.redo().handled);
    check(2, 5);
  }
  SECTION("Shorten the preceding text") {
    REQUIRE(h.editor.replaceText({{0, 2}, {0, 10}}, kSmile.cluster).handled);
    check(4, 7);
    REQUIRE(h.editor.undo().handled);
    check(10, 13);
    REQUIRE(h.editor.redo().handled);
    check(4, 7);
  }
  SECTION("Insert at the first point") {
    REQUIRE(h.editor.replaceText({{0, 10}, {0, 10}}, kSmile.cluster).handled);
    check(10, 15);
    REQUIRE(h.editor.undo().handled);
    check(10, 13);
    REQUIRE(h.editor.redo().handled);
    check(10, 15);
  }
}

TEST_CASE("Removing a line drops its diagnostics without erasing the next line's warning",
          "[core][ide][decoration]") {
  EditHarness h("head\nbad()\nwarn()\ntail");
  const ce::Diagnostic warning{0, 4, ce::DiagnosticSeverity::DIAG_WARNING};
  h.editor.setLineDiagnostics(1, {{0, 3, ce::DiagnosticSeverity::DIAG_ERROR}});
  h.editor.setLineDiagnostics(2, {warning});
  REQUIRE(h.editor.deleteText({{1, 0}, {2, 0}}).handled);
  REQUIRE(h.doc->getU8Text() == "head\nwarn()\ntail");
  const auto& decorations = h.doc->getDecorations();
  CHECK(decorations.getLineDiagnostics(1) == ce::Vector<ce::Diagnostic>{warning});
  CHECK(decorations.getLineDiagnostics(2).empty());
}

TEST_CASE("Formatting above a folded function shifts its decorations together", "[core][ide][fold][decoration]") {
  EditHarness h("header\nfn() {\n  call();\n}\ntail");
  h.editor.setFoldRegions({{1, 3}});
  REQUIRE(h.editor.foldAt(1).handled);
  h.editor.setLineCodeLens(1, {{0, "run", "Run"}});
  h.editor.setLineInlayHints(2, {ce::InlayHint::Text(7, "arg:")});
  h.editor.setLineDiagnostics(2, {{2, 4, ce::DiagnosticSeverity::DIAG_WARNING}});
  const auto check = [&](size_t start) {
    const auto& decorations = h.doc->getDecorations();
    CHECK(decorations.getFoldRegions() == ce::Vector<ce::FoldRegion>{{start, start + 2, true}});
    CHECK_FALSE(h.editor.isLineVisible(start + 1));
    CHECK(decorations.getLineCodeLens(start) == ce::Vector<ce::CodeLensItem>{{0, "run", "Run"}});
    CHECK(decorations.getLineInlayHints(start + 1) == ce::Vector<ce::InlayHint>{ce::InlayHint::Text(7, "arg:")});
    CHECK(decorations.getLineDiagnostics(start + 1) ==
          ce::Vector<ce::Diagnostic>{{2, 4, ce::DiagnosticSeverity::DIAG_WARNING}});
  };
  check(1);
  REQUIRE(h.editor.applyTextEdits({
      {{{0, 0}, {0, 0}}, "import lib;\n"},
      {{{0, 6}, {0, 6}}, "\n"},
  }).handled);
  REQUIRE(h.doc->getU8Text() == "import lib;\nheader\n\nfn() {\n  call();\n}\ntail");
  check(3);
  REQUIRE(h.editor.undo().handled);
  check(1);
  REQUIRE(h.editor.redo().handled);
  check(3);
}

TEST_CASE("Document highlights expire across all lines when the text changes", "[core][decoration]") {
  const std::string original = "a target\nother\ntarget";
  EditHarness h(original);
  const auto& decorations = h.doc->getDecorations();
  const ce::Vector<ce::DocumentHighlight> read{{2, 6, ce::DocumentHighlightKind::READ}};
  const ce::Vector<ce::DocumentHighlight> write{{0, 6, ce::DocumentHighlightKind::WRITE}};
  const auto checkCleared = [&] {
    for (std::size_t line = 0; line < h.doc->getLineCount(); ++line) {
      CAPTURE(line);
      CHECK(decorations.getLineDocumentHighlights(line).empty());
    }
  };
  h.editor.setBatchLineDocumentHighlights({{0, read}, {2, write}});
  REQUIRE(decorations.getLineDocumentHighlights(0) == read);
  REQUIRE(decorations.getLineDocumentHighlights(2) == write);

  SECTION("Inserting or deleting a prefix invalidates even unchanged occurrences") {
    const bool remove = GENERATE(false, true);
    CAPTURE(remove);
    REQUIRE(h.editor.replaceText({{0, 0}, {0, remove ? 2U : 0U}}, remove ? "" : "prefix: ").handled);
    REQUIRE(h.doc->getLineSliceU8(0, remove ? 0 : 10, 6) == "target");
    checkCleared();
  }
  SECTION("Empty insertions and identical replacements preserve highlights") {
    CHECK(h.editor.replaceText({{0, 0}, {0, 0}}, "").text_changes.empty());
    CHECK(decorations.getLineDocumentHighlights(0) == read);
    CHECK(decorations.getLineDocumentHighlights(2) == write);
    CHECK(h.editor.replaceText({{0, 2}, {0, 8}}, "target").text_changes.empty());
    CHECK(h.doc->getU8Text() == original);
    CHECK(decorations.getLineDocumentHighlights(0) == read);
    CHECK(decorations.getLineDocumentHighlights(2) == write);
  }
  SECTION("Editing another line, Undo and Redo each invalidate fresh highlights") {
    REQUIRE(h.editor.replaceText({{1, 0}, {1, 5}}, "two\nlines").handled);
    REQUIRE(h.doc->getLineCount() == 4);
    checkCleared();

    h.editor.setLineDocumentHighlights(0, {{2, 6, ce::DocumentHighlightKind::READ}});
    REQUIRE(decorations.getLineDocumentHighlights(0) == read);
    REQUIRE(h.editor.undo().handled);
    REQUIRE(h.doc->getU8Text() == original);
    checkCleared();

    h.editor.setLineDocumentHighlights(2, {{0, 6, ce::DocumentHighlightKind::WRITE}});
    REQUIRE(decorations.getLineDocumentHighlights(2) == write);
    REQUIRE(h.editor.redo().handled);
    REQUIRE(h.doc->getU8Text() == "a target\ntwo\nlines\ntarget");
    checkCleared();
  }
}

TEST_CASE("Inlay hints and phantom text survive splitting and rejoining a line", "[core][decoration]") {
  EditHarness h("abcdef\nuntouched");
  const auto& decorations = h.doc->getDecorations();
  h.editor.setLineInlayHints(0, {ce::InlayHint::Text(1, "left"), ce::InlayHint::Text(4, "right")});
  h.editor.setLinePhantomTexts(0, {{2, "before"}, {5, "after"}});
  REQUIRE(h.editor.replaceText({{0, 3}, {0, 3}}, "\n ").handled);
  REQUIRE(h.doc->getU8Text() == "abc\n def\nuntouched");
  CHECK(decorations.getLineInlayHints(0) == ce::Vector<ce::InlayHint>{ce::InlayHint::Text(1, "left")});
  CHECK(decorations.getLineInlayHints(1) == ce::Vector<ce::InlayHint>{ce::InlayHint::Text(2, "right")});
  CHECK(decorations.getLinePhantomTexts(0) == ce::Vector<ce::PhantomText>{{2, "before"}});
  CHECK(decorations.getLinePhantomTexts(1) == ce::Vector<ce::PhantomText>{{3, "after"}});

  REQUIRE(h.editor.replaceText({{0, 3}, {1, 1}}, "").handled);
  REQUIRE(h.doc->getU8Text() == "abcdef\nuntouched");
  CHECK(decorations.getLineInlayHints(0) ==
        ce::Vector<ce::InlayHint>{ce::InlayHint::Text(1, "left"), ce::InlayHint::Text(4, "right")});
  CHECK(decorations.getLinePhantomTexts(0) == ce::Vector<ce::PhantomText>{{2, "before"}, {5, "after"}});
  CHECK(decorations.getLineInlayHints(1).empty());
  CHECK(decorations.getLinePhantomTexts(1).empty());
}

TEST_CASE("Clearing layout decorations restores scrolling and hit testing", "[core][decoration][layout]") {
  EditHarness h("abcdefghijklmnopqrstuvwxyz0123456789\none\ntwo\nthree\nfour\nfive\nsix", {200.0F, 80.0F});
  const auto baseline = h.editor.getScrollMetrics();
  const ce::TextPosition position{0, 5};
  const auto rect = h.editor.getPositionScreenRect(position);
  REQUIRE(baseline.max_scroll_x > 0);
  REQUIRE(baseline.max_scroll_y > 0);

  SECTION("Code lens") {
    h.editor.setLineCodeLens(0, {{0, "run", "Run"}});
    h.editor.buildRenderModel(h.model);
    REQUIRE(h.editor.getScrollMetrics().content_height > baseline.content_height);
    REQUIRE(h.editor.getPositionScreenRect(position).y > rect.y);
    h.editor.clearCodeLens();
  }
  SECTION("Inlay hint") {
    h.editor.setLineInlayHints(0, {ce::InlayHint::Text(2, "hint")});
    h.editor.buildRenderModel(h.model);
    REQUIRE(h.editor.getScrollMetrics().content_width > baseline.content_width);
    REQUIRE(h.editor.getPositionScreenRect(position).x > rect.x);
    h.editor.clearInlayHints();
  }
  SECTION("Phantom text") {
    h.editor.setLinePhantomTexts(0, {{2, "ghost"}});
    h.editor.buildRenderModel(h.model);
    REQUIRE(h.editor.getScrollMetrics().content_width > baseline.content_width);
    REQUIRE(h.editor.getPositionScreenRect(position).x > rect.x);
    h.editor.clearPhantomTexts();
  }

  h.editor.buildRenderModel(h.model);
  const auto restored = h.editor.getScrollMetrics();
  CHECK(restored.content_width == Catch::Approx(baseline.content_width));
  CHECK(restored.content_height == Catch::Approx(baseline.content_height));
  CHECK(restored.max_scroll_x == Catch::Approx(baseline.max_scroll_x));
  CHECK(restored.max_scroll_y == Catch::Approx(baseline.max_scroll_y));
  CHECK(h.editor.getPositionScreenRect(position).x == Catch::Approx(rect.x));
  CHECK(h.editor.getPositionScreenRect(position).y == Catch::Approx(rect.y));
  ce::GestureEvent click;
  click.points.push_back({rect.x + 1.0F, rect.y + rect.height * 0.5F});
  click.type = ce::EventType::MOUSE_DOWN;
  h.editor.handleGestureEvent(click);
  click.type = ce::EventType::MOUSE_UP;
  h.editor.handleGestureEvent(click);
  CHECK(h.editor.getCursorPosition() == position);
}

namespace {

struct ClearedLayout {
  ce::ScrollMetrics baseline;
  ce::ScrollMetrics restored;
};

ClearedLayout ClearFoldDecorations(bool collapsed) {
  std::string text;
  for (int i = 0; i < 60; ++i) {
    text += "line\n";
  }
  EditHarness h(text, {240.0F, 120.0F});
  h.editor.setFoldArrowMode(ce::FoldArrowMode::AUTO);
  h.editor.buildRenderModel(h.model);
  const auto baseline = h.editor.getScrollMetrics();
  const auto row = h.editor.getPositionScreenRect({4, 0});
  h.editor.setFoldRegions({{1, 30, false}});
  if (collapsed) REQUIRE(h.editor.foldAt(1).handled);
  h.editor.buildRenderModel(h.model);
  REQUIRE(h.editor.isLineVisible(4) == !collapsed);
  const auto decorated = h.editor.getScrollMetrics();
  REQUIRE(decorated.text_area_x > baseline.text_area_x);
  if (collapsed) {
    REQUIRE(decorated.content_height < baseline.content_height);
    REQUIRE(decorated.max_scroll_y < baseline.max_scroll_y);
  }

  REQUIRE(h.editor.clearAllDecorations().handled);
  h.editor.buildRenderModel(h.model);
  CHECK(h.doc->getDecorations().getFoldRegions().empty());
  CHECK(h.doc->getDecorations().getCollapsedIntervals().empty());
  CHECK(h.editor.isLineVisible(4));
  CHECK(h.editor.getPositionScreenRect({4, 0}).y == Catch::Approx(row.y));
  return {baseline, h.editor.getScrollMetrics()};
}

ClearedLayout ClearOffscreenCodeLens(bool folded) {
  std::string text = "row";
  for (int i = 1; i < 60; ++i) text += "\nrow";
  EditHarness h(text, {240.0F, 120.0F});
  const auto baseline = h.editor.getScrollMetrics();
  if (folded) {
    h.editor.setFoldRegions({{1, 20, false}});
    REQUIRE(h.editor.foldAt(1).handled);
    REQUIRE_FALSE(h.editor.isLineVisible(10));
    REQUIRE(h.editor.getScrollMetrics().content_height < baseline.content_height);
  }
  const auto before_lens = h.editor.getScrollMetrics();
  h.editor.setLineCodeLens(36, {{0, "run", "Run"}});
  const auto decorated = h.editor.getScrollMetrics();
  REQUIRE(decorated.content_height > before_lens.content_height);
  h.editor.setScroll(0, decorated.max_scroll_y);
  h.editor.buildRenderModel(h.model);
  REQUIRE(h.editor.getVisibleLineRange().start > 36);
  REQUIRE(h.editor.getScrollMetrics().scroll_y == Catch::Approx(decorated.max_scroll_y));

  REQUIRE(h.editor.clearAllDecorations().handled);
  h.editor.buildRenderModel(h.model);
  const auto restored = h.editor.getScrollMetrics();
  CHECK(h.doc->getDecorations().getLineCodeLens(36).empty());
  CHECK(h.doc->getDecorations().getFoldRegions().empty());
  CHECK(h.editor.isLineVisible(10));
  CHECK(restored.scroll_y <= restored.max_scroll_y);
  return {baseline, restored};
}

}  // namespace

TEST_CASE("Clearing all decorations removes fold regions and restores line visibility", "[core][decoration][fold]") {
  const bool collapsed = GENERATE(false, true);
  CAPTURE(collapsed);
  const auto [baseline, restored] = ClearFoldDecorations(collapsed);
  if (!collapsed) CHECK(restored.content_height == Catch::Approx(baseline.content_height));
}

TEST_CASE("Clearing all decorations removes offscreen CodeLens data with or without folds",
          "[core][decoration][layout]") {
  const bool folded = GENERATE(false, true);
  CAPTURE(folded);
  ClearOffscreenCodeLens(folded);
}

TEST_CASE("Clearing all decorations releases the automatic fold gutter", "[core][decoration][fold]") {
  const bool collapsed = GENERATE(false, true);
  CAPTURE(collapsed);
  const auto [baseline, restored] = ClearFoldDecorations(collapsed);
  CHECK(restored.text_area_x == Catch::Approx(baseline.text_area_x));
  CHECK(restored.text_area_width == Catch::Approx(baseline.text_area_width));
}

TEST_CASE("Clearing all decorations restores the height of folded lines", "[core][decoration][fold]") {
  const auto [baseline, restored] = ClearFoldDecorations(true);
  CHECK(restored.content_height == Catch::Approx(baseline.content_height));
  CHECK(restored.max_scroll_y == Catch::Approx(baseline.max_scroll_y));
}

TEST_CASE("Clearing all decorations removes offscreen CodeLens height at the bottom of the document",
          "[core][decoration][layout]") {
  const auto [baseline, restored] = ClearOffscreenCodeLens(false);
  CHECK(restored.content_height == Catch::Approx(baseline.content_height));
  CHECK(restored.max_scroll_y == Catch::Approx(baseline.max_scroll_y));
  CHECK(restored.scroll_y == Catch::Approx(baseline.max_scroll_y));
}

TEST_CASE("Clearing all decorations restores document height after both folding and adding CodeLens",
          "[core][decoration][layout][fold]") {
  const auto [baseline, restored] = ClearOffscreenCodeLens(true);
  CHECK(restored.content_height == Catch::Approx(baseline.content_height));
  CHECK(restored.max_scroll_y == Catch::Approx(baseline.max_scroll_y));
}

TEST_CASE("Clearing all decorations respects fixed fold arrow modes", "[core][decoration][fold]") {
  const auto mode = GENERATE(ce::FoldArrowMode::ALWAYS, ce::FoldArrowMode::HIDDEN);
  CAPTURE(mode);
  EditHarness h("head\nbody\ntail", {240.0F, 120.0F});
  const auto without_arrows = h.editor.getScrollMetrics().text_area_x;
  h.editor.setFoldArrowMode(mode);
  h.editor.buildRenderModel(h.model);
  const auto baseline = h.editor.getScrollMetrics();
  REQUIRE((baseline.text_area_x > without_arrows) == (mode == ce::FoldArrowMode::ALWAYS));
  h.editor.setFoldRegions({{0, 2, false}});
  REQUIRE(h.editor.foldAt(0).handled);
  h.editor.buildRenderModel(h.model);
  REQUIRE(h.editor.getScrollMetrics().text_area_x == Catch::Approx(baseline.text_area_x));

  h.editor.clearAllDecorations();
  h.editor.buildRenderModel(h.model);
  CHECK(h.editor.getLayoutMetrics().fold_arrow_mode == mode);
  CHECK(h.editor.getScrollMetrics().text_area_x == Catch::Approx(baseline.text_area_x));
  CHECK(h.editor.getScrollMetrics().text_area_width == Catch::Approx(baseline.text_area_width));
}

TEST_CASE("Clearing all decorations keeps a scrolled long line in view", "[core][decoration][long_line]") {
  EditHarness h(std::string(16'384, 'x') + "\nhead\nbody\ntail", {320.0F, 120.0F});
  h.editor.setFoldArrowMode(ce::FoldArrowMode::HIDDEN);
  h.editor.setFoldRegions({{1, 3, false}});
  REQUIRE(h.editor.foldAt(1).handled);
  h.editor.setLineLinks(0, {{6000, 4, "url"}});
  h.editor.gotoPosition(0, 6000);
  h.editor.buildRenderModel(h.model);
  const auto before = h.editor.getScrollMetrics();
  const auto caret = h.editor.getCursorScreenRect();
  REQUIRE(before.scroll_x > before.viewport_size.width);
  REQUIRE(caret.x >= before.text_area_x);
  REQUIRE(caret.x < before.viewport_size.width);
  REQUIRE(h.editor.getLinkTargetAt(0, 6000) == "url");

  h.editor.clearAllDecorations();
  h.editor.buildRenderModel(h.model);
  const auto after = h.editor.getScrollMetrics();
  CHECK(h.editor.getLinkTargetAt(0, 6000).empty());
  CHECK(h.editor.getCursorPosition() == ce::TextPosition{0, 6000});
  CHECK(after.scroll_x == Catch::Approx(before.scroll_x));
  CHECK(after.scroll_x <= after.max_scroll_x);
  CHECK(h.editor.getCursorScreenRect().x == Catch::Approx(caret.x));
}

TEST_CASE("Virtual rows follow the available text width before an offscreen line is rendered",
          "[core][layout][wrap][long_line]") {
  EditHarness h(std::string(98, '\n') + std::string(65'536, 'x'), {620.0F, 120.0F});
  h.editor.setWrapMode(ce::WrapMode::CHAR_BREAK);
  const auto before = h.editor.getScrollMetrics();
  const auto row = h.editor.getPositionScreenRect({0, 0}).height;
  SECTION("Padding") { h.editor.setContentStartPadding(40); }
  SECTION("Gutter icons") { h.editor.setMaxGutterIcons(2); }
  SECTION("Fold arrows") { h.editor.setFoldArrowMode(ce::FoldArrowMode::ALWAYS); }
  SECTION("Gutter visibility") { h.editor.setGutterVisible(false); }
  SECTION("Resize") { h.editor.setViewport({530.0F, 120.0F}); }
  SECTION("Line numbers grow to three digits") {
    REQUIRE(h.editor.insertText("\n").handled);
    REQUIRE(h.doc->getLineCount() == 100);
  }
  const auto after = h.editor.getScrollMetrics();
  REQUIRE(after.text_area_width != before.text_area_width);
  const auto columns = static_cast<size_t>(after.text_area_width / 8);
  const auto rows = h.doc->getLineCount() - 1 + (65'536 + columns - 1) / columns;
  CHECK(after.content_height == Catch::Approx(rows * row));
  h.editor.buildRenderModel(h.model);
  CHECK(h.editor.getScrollMetrics().content_height == after.content_height);
}

TEST_CASE("Removing the final fold by editing releases only the automatic gutter",
          "[core][layout][fold][editing]") {
  EditHarness h("a\nb\nc\nd\ne");
  const auto mode = GENERATE(ce::FoldArrowMode::AUTO, ce::FoldArrowMode::ALWAYS, ce::FoldArrowMode::HIDDEN);
  h.editor.setFoldArrowMode(mode);
  const auto x = h.editor.getScrollMetrics().text_area_x;
  h.editor.setFoldRegions({{1, 3, false}});
  REQUIRE(h.editor.replaceText({{1, 0}, {4, 0}}, "").handled);
  REQUIRE(h.doc->getDecorations().getFoldRegions().empty());
  CHECK_FALSE(h.editor.getLayoutMetrics().has_fold_regions);
  CHECK(h.editor.getScrollMetrics().text_area_x == x);
}

TEST_CASE("Invalidating line geometry retains horizontal scroll while the text is still wide",
          "[core][layout][scroll]") {
  EditHarness h(std::string(9000, 'x'), {240.0F, 120.0F});
  h.editor.setLineLinks(0, {{6000, 4, "url"}});
  h.editor.gotoPosition(0, 6000);
  h.editor.buildRenderModel(h.model);
  const auto before = h.editor.getScrollMetrics();
  REQUIRE(before.scroll_x > 1000);
  SECTION("Viewport resize") { h.editor.setViewport({300.0F, 120.0F}); }
  SECTION("Link removal") { h.editor.clearLinks(); }
  SECTION("Unchanged wrapping") { h.editor.setWrapMode(ce::WrapMode::NONE); }
  h.editor.buildRenderModel(h.model);
  CHECK(h.model.scroll_x == Catch::Approx(before.scroll_x));
  CHECK(h.model.scroll_x <= h.editor.getScrollMetrics().max_scroll_x);
}

TEST_CASE("Clearing all decorations keeps the visible text when the fold gutter widens virtual rows",
          "[core][decoration][wrap][long_line]") {
  EditHarness h(std::string(65'536, 'x') + "\nhead\nbody\ntail", {620.0F, 140.0F});
  h.editor.setWrapMode(ce::WrapMode::CHAR_BREAK);
  h.editor.setFoldArrowMode(ce::FoldArrowMode::AUTO);
  h.editor.setFoldRegions({{1, 3, false}});
  REQUIRE(h.editor.gotoPosition(0, 60'000).handled);
  h.editor.buildRenderModel(h.model);
  const auto before = h.editor.getScrollMetrics();
  REQUIRE(before.scroll_y > 1000);

  const auto cleared = h.editor.clearAllDecorations();
  h.editor.buildRenderModel(h.model);
  CHECK(h.editor.getScrollMetrics().text_area_width > before.text_area_width);
  CHECK(h.editor.getCursorPosition() == ce::TextPosition{0, 60'000});
  CHECK(h.editor.getCursorScreenRect().y >= 0);
  CHECK(h.editor.getCursorScreenRect().y < before.viewport_size.height);
  CHECK(h.model.scroll_y == cleared.scroll_y_after);
}

TEST_CASE("Clearing folded rows above the viewport preserves the first visible line and its offset",
          "[core][decoration][wrap][fold]") {
  const auto mode = GENERATE(ce::WrapMode::NONE, ce::WrapMode::CHAR_BREAK);
  CAPTURE(mode);
  EditHarness h(std::string(100, '\n'), {240.0F, 120.0F});
  h.editor.setWrapMode(mode);
  h.editor.setFoldArrowMode(ce::FoldArrowMode::HIDDEN);
  h.editor.setFoldRegions({{1, 10, true}, {20, 30, true}, {80, 90, true}});
  REQUIRE(h.editor.scrollToLine(50, ce::ScrollBehavior::GOTO_TOP).handled);
  h.editor.setScroll(0, h.editor.getScrollMetrics().scroll_y + 4);
  h.editor.buildRenderModel(h.model);
  REQUIRE(h.editor.getVisibleLineRange().start == 50);
  const auto row = h.editor.getPositionScreenRect({50, 0});

  const auto cleared = h.editor.clearAllDecorations();
  h.editor.buildRenderModel(h.model);
  CHECK(cleared.scroll_y_after == Catch::Approx(cleared.scroll_y_before + 19 * row.height));
  CHECK(h.editor.getVisibleLineRange().start == 50);
  CHECK(h.editor.getPositionScreenRect({50, 0}).y == Catch::Approx(row.y).margin(0.01));
}

TEST_CASE("Clearing decorations retains diff spacers and clearing the diff releases its columns",
          "[core][layout][diff][decoration]") {
  EditHarness h(std::string(80, '\n'), {420.0F, 120.0F});
  const auto before = h.editor.getScrollMetrics();
  const auto row = h.editor.getPositionScreenRect({0, 0}).height;
  ce::DiffPresentation diff;
  diff.active = true;
  diff.show_dual_line_numbers = true;
  diff.show_gutter_markers = true;
  diff.spacers_before_line[40] = 3;
  h.editor.setDiffPresentation(std::move(diff));
  const auto diff_width = h.editor.getScrollMetrics().text_area_width;
  REQUIRE(diff_width < before.text_area_width);
  h.editor.setLineCodeLens(40, {{0, "test", "Test"}});
  CHECK(h.editor.getScrollMetrics().content_height == Catch::Approx(before.content_height + 4 * row));
  h.editor.setFoldRegions({{2, 30, true}});
  h.editor.clearAllDecorations();
  CHECK(h.editor.getScrollMetrics().content_height == Catch::Approx(before.content_height + 3 * row));
  CHECK(h.editor.getScrollMetrics().text_area_width == diff_width);
  h.editor.clearDiff();
  CHECK(h.editor.getScrollMetrics().text_area_width == before.text_area_width);
  CHECK(h.editor.getScrollMetrics().content_height == before.content_height);
}

TEST_CASE("Clearing an inactive diff preserves measured wrap heights", "[core][layout][diff][wrap]") {
  EditHarness h(std::string(150, 'a'), {180.0F, 120.0F});
  h.editor.setWrapMode(ce::WrapMode::CHAR_BREAK);
  h.editor.buildRenderModel(h.model);
  const auto height = h.editor.getScrollMetrics().content_height;
  REQUIRE(height > 120);
  CHECK_FALSE(h.editor.clearDiff().needs_redraw);
  CHECK(h.editor.getScrollMetrics().content_height == height);
}

TEST_CASE("Multiline phantom text and CodeLens can be removed independently offscreen",
          "[core][decoration][layout]") {
  EditHarness h("foo" + std::string(60, '\n'));
  h.editor.setWrapMode(GENERATE(ce::WrapMode::NONE, ce::WrapMode::CHAR_BREAK));
  h.editor.buildRenderModel(h.model);
  const auto height = h.editor.getScrollMetrics().content_height;
  const auto row = h.editor.getPositionScreenRect({0, 0}).height;
  h.editor.setLineCodeLens(0, {{0, "test", "Test"}});
  h.editor.setLinePhantomTexts(0, {{3, "x\ny\nz"}});
  h.editor.buildRenderModel(h.model);
  REQUIRE(h.editor.getScrollMetrics().content_height == Catch::Approx(height + 3 * row));
  h.editor.scrollToLine(40, ce::ScrollBehavior::GOTO_TOP);
  SECTION("All decorations") { h.editor.clearAllDecorations(); }
  SECTION("Phantom first") {
    h.editor.clearPhantomTexts();
    CHECK(h.editor.getScrollMetrics().content_height == Catch::Approx(height + row));
    h.editor.clearCodeLens();
  }
  SECTION("Lens first") {
    h.editor.clearCodeLens();
    CHECK(h.editor.getScrollMetrics().content_height == Catch::Approx(height + 2 * row));
    h.editor.clearPhantomTexts();
  }
  CHECK(h.editor.getScrollMetrics().content_height == Catch::Approx(height));
}

TEST_CASE("Offscreen phantom edits preserve text wraps across later measurements",
          "[core][layout][wrap][decoration]") {
  EditHarness h(std::string(600, 'x') + std::string(100, '\n'), {220.0F, 110.0F});
  h.editor.setWrapMode(ce::WrapMode::CHAR_BREAK);
  h.editor.buildRenderModel(h.model);
  const auto row = h.editor.getPositionScreenRect({0, 0}).height;
  REQUIRE(h.editor.getPositionScreenRect({1, 0}).y > 20 * row);
  h.editor.setCursorPosition({50, 0});
  h.editor.scrollToLine(50, ce::ScrollBehavior::GOTO_TOP);
  const auto before = h.editor.getScrollMetrics();
  const auto check = [&](int extra) {
    h.editor.buildRenderModel(h.model);
    CHECK(h.editor.getScrollMetrics().content_height == Catch::Approx(before.content_height + extra * row));
    CHECK(h.model.scroll_y == Catch::Approx(before.scroll_y + extra * row));
    CHECK(h.editor.getPositionScreenRect({50, 0}).y == Catch::Approx(0).margin(0.01));
    h.editor.getPositionScreenRect({0, 0});
    h.editor.buildRenderModel(h.model);
    CHECK(h.editor.getVisibleLineRange().start == 50);
    CHECK(h.editor.getPositionScreenRect({50, 0}).y == Catch::Approx(0).margin(0.01));
  };
  h.editor.setLinePhantomTexts(0, {{1, "a"}});
  check(0);
  h.editor.setBatchLinePhantomTexts({{0, {{1, "b\nc\nd\n"}}}});
  check(2);
  h.editor.setLinePhantomTexts(0, {{1, "e\nf"}});
  check(1);
  SECTION("Remove line") { h.editor.setLinePhantomTexts(0, {}); }
  SECTION("Clear phantom text") { h.editor.clearPhantomTexts(); }
  SECTION("Clear all") { h.editor.clearAllDecorations(); }
  check(0);
}

TEST_CASE("Wrapped phantom continuation rows survive cache invalidation until removed",
          "[core][layout][wrap][decoration]") {
  EditHarness h(std::string(600, 'x') + std::string(120, '\n'), {220.0F, 110.0F});
  h.editor.setWrapMode(ce::WrapMode::CHAR_BREAK);
  h.editor.setLineCodeLens(0, {{0, "run", "Run"}});
  h.editor.buildRenderModel(h.model);
  const auto row = h.editor.getPositionScreenRect({0, 0}).height;
  const auto height = h.editor.getScrollMetrics().content_height;
  h.editor.setLinePhantomTexts(0, {{0, "\n" + std::string(200, 'p')}});
  h.editor.buildRenderModel(h.model);
  REQUIRE(h.editor.getScrollMetrics().content_height > height + 2 * row);
  h.editor.scrollToLine(80, ce::ScrollBehavior::GOTO_TOP);
  h.editor.clearLinks();
  SECTION("Replace another line without discarding existing measurements") {
    const auto before = h.editor.getScrollMetrics();
    h.editor.replaceAllPhantomTexts({{0, {{0, "\n" + std::string(200, 'p')}}}, {4, {{0, "a\nb"}}}});
    CHECK(h.editor.getScrollMetrics().content_height == Catch::Approx(before.content_height + row));
    CHECK(h.editor.getScrollMetrics().scroll_y == Catch::Approx(before.scroll_y + row));
    CHECK_FALSE(h.editor.replaceAllPhantomTexts({{0, {{0, "\n" + std::string(200, 'p')}}},
                                                {4, {{0, "a\nb"}}}}).needs_redraw);
    h.editor.replaceAllPhantomTexts({});
    CHECK(h.editor.getScrollMetrics().content_height == Catch::Approx(height));
  }
  SECTION("Keep CodeLens") {
    h.editor.clearPhantomTexts();
    CHECK(h.editor.getScrollMetrics().content_height == Catch::Approx(height));
    CHECK_FALSE(h.editor.clearPhantomTexts().needs_redraw);
  }
  SECTION("Clear both") {
    h.editor.clearAllDecorations();
    CHECK(h.editor.getScrollMetrics().content_height == Catch::Approx(height - row));
    CHECK_FALSE(h.editor.clearCodeLens().needs_redraw);
  }
}

TEST_CASE("Measured phantom height follows its line across edits", "[core][layout][wrap][decoration]") {
  EditHarness h(std::string(100, '\n'), {220.0F, 110.0F});
  h.editor.setWrapMode(ce::WrapMode::CHAR_BREAK);
  h.editor.buildRenderModel(h.model);
  const auto row = h.editor.getPositionScreenRect({0, 0}).height;
  const auto height = h.editor.getScrollMetrics().content_height;
  h.editor.setLinePhantomTexts(3, {{0, "\n" + std::string(200, 'p')}});
  h.editor.buildRenderModel(h.model);
  REQUIRE(h.editor.getScrollMetrics().content_height > height + 2 * row);
  REQUIRE(h.editor.replaceText({{0, 0}, {0, 0}}, "\n").handled);
  h.editor.clearLinks();
  h.editor.clearPhantomTexts();
  CHECK(h.editor.getScrollMetrics().content_height == Catch::Approx(height + row));
}

TEST_CASE("Revealing folded rows restores only the active sources of extra height",
          "[core][layout][fold][decoration][diff]") {
  EditHarness h(std::string(80, '\n') + std::string(65536, 'x') + std::string(20, '\n'), {230.0F, 110.0F});
  h.editor.setWrapMode(ce::WrapMode::CHAR_BREAK);
  h.editor.setFoldArrowMode(ce::FoldArrowMode::HIDDEN);
  ce::DiffPresentation diff;
  diff.active = true;
  diff.spacers_before_line[75] = 3;
  h.editor.setDiffPresentation(std::move(diff));
  h.editor.buildRenderModel(h.model);
  const auto row = h.editor.getPositionScreenRect({0, 0}).height;
  const auto height = h.editor.getScrollMetrics().content_height;
  REQUIRE(height > 1000 * row);
  h.editor.setFoldRegions({{70, 90, true}});
  const auto folded = h.editor.getScrollMetrics().content_height;
  REQUIRE(folded < 100 * row);
  h.editor.setLineCodeLens(75, {{0, "run", "Run"}});
  h.editor.setLinePhantomTexts(75, {{0, "hint\nmore"}});
  CHECK(h.editor.getScrollMetrics().content_height == Catch::Approx(folded));
  SECTION("Reveal decorations and diff") {
    h.editor.unfoldAt(70);
    CHECK(h.editor.getScrollMetrics().content_height == Catch::Approx(height + 2 * row));
  }
  SECTION("Keep only diff and virtual rows") {
    h.editor.clearAllDecorations();
    CHECK(h.editor.getScrollMetrics().content_height == Catch::Approx(height));
  }
}

TEST_CASE("Fold updates preserve offscreen heights after layout cache invalidation",
          "[core][layout][wrap][fold]") {
  const auto mode = GENERATE(ce::WrapMode::CHAR_BREAK, ce::WrapMode::NONE);
  EditHarness h(std::string(600, 'x') + std::string(120, '\n'), {220.0F, 110.0F});
  h.editor.setWrapMode(mode);
  h.editor.setFoldArrowMode(ce::FoldArrowMode::HIDDEN);
  if (mode == ce::WrapMode::NONE) h.editor.setLinePhantomTexts(0, {{0, "a\nb\nc"}});
  h.editor.setFoldRegions({{70, 90, true}, {75, 80, true}});
  h.editor.buildRenderModel(h.model);
  const auto row = h.editor.getPositionScreenRect({0, 0}).height;
  REQUIRE(h.editor.getPositionScreenRect({1, 0}).y > 2 * row);
  h.editor.setCursorPosition({50, 0});
  h.editor.scrollToLine(50, ce::ScrollBehavior::GOTO_TOP);
  h.editor.clearLinks();
  const auto before = h.editor.getScrollMetrics();
  int revealed = 20;
  int removed = 0;
  SECTION("Unfold nested regions") { h.editor.unfoldAll(); }
  SECTION("Unfold the outer region") {
    h.editor.toggleFoldAt(70);
    revealed = 15;
    CHECK_FALSE(h.editor.isLineVisible(76));
  }
  SECTION("Replace the fold list") { h.editor.setFoldRegions({}); }
  SECTION("Clear decorations") {
    h.editor.clearAllDecorations();
    if (mode == ce::WrapMode::NONE) removed = 2;
  }
  CHECK(h.editor.getScrollMetrics().content_height == Catch::Approx(before.content_height + (revealed - removed) * row));
  CHECK(h.editor.getScrollMetrics().scroll_y == Catch::Approx(before.scroll_y - removed * row));
  h.editor.getPositionScreenRect({0, 0});
  h.editor.buildRenderModel(h.model);
  CHECK(h.editor.getVisibleLineRange().start == 50);
  CHECK(h.editor.getPositionScreenRect({50, 0}).y == Catch::Approx(0).margin(0.01));
}

TEST_CASE("Repeated inline decorations retain measured wraps without requesting a redraw",
          "[core][decoration][wrap]") {
  EditHarness h(std::string(150, 'a'), {180.0F, 120.0F});
  h.editor.setWrapMode(ce::WrapMode::CHAR_BREAK);
  h.editor.setLineInlayHints(0, {ce::InlayHint::Text(5, "hint")});
  h.editor.setLinePhantomTexts(0, {{1, "preview"}});
  h.editor.buildRenderModel(h.model);
  const auto height = h.editor.getScrollMetrics().content_height;
  REQUIRE(height > 120);
  CHECK_FALSE(h.editor.setBatchLinePhantomTexts({{0, {{1, "preview"}}}}).needs_redraw);
  CHECK_FALSE(h.editor.setLineInlayHints(0, {ce::InlayHint::Text(5, "hint")}).needs_redraw);
  CHECK(h.editor.getScrollMetrics().content_height == height);
}

TEST_CASE("Removing CodeLens above the viewport keeps the reading position across update paths",
          "[core][layout][decoration][codelens]") {
  const auto mode = GENERATE(ce::WrapMode::NONE, ce::WrapMode::WORD_BREAK);
  CAPTURE(mode);
  EditHarness h(std::string(50, '\n') + "target" + std::string(50, '\n'), {240.0F, 120.0F});
  h.editor.setWrapMode(mode);
  h.editor.setLineCodeLens(10, {{0, "test", "Test"}});
  h.editor.scrollToLine(50, ce::ScrollBehavior::GOTO_TOP);
  h.editor.setScroll(0, h.editor.getScrollMetrics().scroll_y + 5);
  h.editor.buildRenderModel(h.model);
  const auto before = h.editor.getPositionScreenRect({50, 0});
  REQUIRE(before.y == Catch::Approx(-5).margin(0.01));
  const auto height = h.editor.getScrollMetrics().content_height;

  SECTION("Single line") { h.editor.setLineCodeLens(10, {}); }
  SECTION("Batch") { h.editor.setBatchLineCodeLens({{10, {}}, {20, {}}}); }
  SECTION("All lenses") { h.editor.clearCodeLens(); }
  SECTION("All decorations") { h.editor.clearAllDecorations(); }

  h.editor.buildRenderModel(h.model);
  CHECK(h.doc->getDecorations().getLineCodeLens(10).empty());
  CHECK(h.editor.getScrollMetrics().content_height == Catch::Approx(height - before.height));
  CHECK(h.editor.getVisibleLineRange().start == 50);
  CHECK(h.editor.getPositionScreenRect({50, 0}).y == Catch::Approx(before.y).margin(0.01));
  CHECK(h.model.scroll_y == h.editor.getScrollMetrics().scroll_y);
}

TEST_CASE("Clearing decorations preserves both scroll axes on a wide line below a fold",
          "[core][layout][scroll][long_line]") {
  EditHarness h(std::string(50, '\n') + std::string(16'384, 'x') + std::string(50, '\n'), {320, 120});
  h.editor.setFoldArrowMode(ce::FoldArrowMode::HIDDEN);
  h.editor.setFoldRegions({{4, 24, true}});
  h.editor.gotoPosition(50, 6000);
  h.editor.buildRenderModel(h.model);
  const auto before = h.editor.getCursorScreenRect();
  const auto scroll = h.editor.getScrollMetrics();
  REQUIRE(scroll.scroll_x > 1000);
  REQUIRE(scroll.scroll_y > 0);
  h.editor.clearAllDecorations();
  h.editor.buildRenderModel(h.model);
  CHECK(h.model.scroll_x == Catch::Approx(scroll.scroll_x));
  CHECK(h.editor.getCursorScreenRect().x == Catch::Approx(before.x));
  CHECK(h.editor.getCursorScreenRect().y == Catch::Approx(before.y).margin(0.01));
}

TEST_CASE("Wrapped highlights cover each visible row once and include the next logical line",
          "[core][layout][wrap][decoration]") {
  EditHarness h(std::string(40, 'x') + "\nend", {240.0F, 180.0F});
  h.editor.setWrapMode(ce::WrapMode::CHAR_BREAK);
  ce::CoreRenderStyles styles;
  styles.document_highlight_read.background_color = 0x44FFFFFF;
  h.editor.setRenderStyles(styles);
  h.editor.setLineCodeLens(0, {{0, "run", "Run"}});
  h.editor.setLineDocumentHighlights(0, {{0, 40, ce::DocumentHighlightKind::READ}});
  h.editor.setLineDocumentHighlights(1, {{0, 3, ce::DocumentHighlightKind::READ}});
  h.editor.buildRenderModel(h.model);
  const auto row = h.editor.getPositionScreenRect({0, 0}).height;
  std::vector<float> tops;
  for (const auto& effect : h.model.range_effects) {
    if (effect.kind == ce::RangeEffectKind::DOCUMENT_HIGHLIGHT_READ) tops.push_back(effect.rect.y);
  }
  std::sort(tops.begin(), tops.end());
  REQUIRE(tops.size() == 3);
  for (size_t i = 0; i < tops.size(); ++i) CHECK(tops[i] == Catch::Approx((i + 1) * row));
}

TEST_CASE("Passive updates stop affecting the viewport after the next explicit scroll",
          "[core][layout][scroll][fold]") {
  EditHarness h(std::string(120, '\n'), {240.0F, 120.0F});
  h.editor.setFoldRegions({{5, 15, false}});
  h.editor.scrollToLine(60, ce::ScrollBehavior::GOTO_TOP);
  const auto before = h.editor.getPositionScreenRect({60, 0});
  REQUIRE(h.editor.foldAt(5).handled);
  CHECK(h.editor.getPositionScreenRect({60, 0}).y == Catch::Approx(before.y).margin(0.01));
  REQUIRE(h.editor.unfoldAll().handled);
  CHECK(h.editor.getPositionScreenRect({60, 0}).y == Catch::Approx(before.y).margin(0.01));
  h.editor.setBatchLineCodeLens({{1, {{0, "a", "Run"}}}, {5, {{0, "b", "Debug"}}}});
  h.editor.setScroll(0, 77);
  for (int i = 0; i < 3; ++i) {
    h.editor.buildRenderModel(h.model);
    CHECK(h.model.scroll_y == Catch::Approx(77));
  }
}

TEST_CASE("Building a render model does not report scroll changes already handled by the editor",
          "[core][layout][scroll]") {
  EditHarness h(std::string(80, '\n'), {240.0F, 120.0F});
  h.editor.setWrapMode(GENERATE(ce::WrapMode::NONE, ce::WrapMode::CHAR_BREAK));
  const double end = h.editor.getScrollMetrics().max_scroll_y;
  REQUIRE(end > 0);
  REQUIRE(h.editor.setScroll(0, end + 100).scroll_changed);
  REQUIRE(h.editor.getViewState().scroll_y == end);

  SECTION("The scroll command already clamped the position to the exact limit") {
    CHECK_FALSE(h.editor.buildRenderModel(h.model));
    CHECK(h.model.scroll_y == end);
    CHECK_FALSE(h.model.lines.empty());
  }
  SECTION("A temporarily hidden viewport has no valid scroll bounds") {
    h.editor.setViewport({240.0F, 0.0F});
    CHECK_FALSE(h.editor.buildRenderModel(h.model));
    CHECK(h.editor.getViewState().scroll_y == end);
    CHECK(h.model.lines.empty());
  }
}

TEST_CASE("Remeasuring offscreen wraps after a gutter change leaves a usable viewport",
          "[core][layout][wrap][scroll]") {
  std::string text;
  for (int i = 0; i < 30; ++i) text += std::string(130, 'x') + "\n";
  EditHarness h(text + std::string(80, '\n'), {220.0F, 110.0F});
  h.editor.setWrapMode(ce::WrapMode::CHAR_BREAK);
  h.editor.setFoldRegions({{97, 102, false}});
  for (size_t i = 0; i < 30; ++i) h.editor.getPositionScreenRect({i, 0});
  h.editor.setCursorPosition({85, 0});
  h.editor.scrollToLine(85, ce::ScrollBehavior::GOTO_TOP);
  CHECK_FALSE(h.editor.buildRenderModel(h.model));
  const auto before = h.editor.getScrollMetrics();
  h.editor.clearAllDecorations();
  CHECK_FALSE(h.editor.buildRenderModel(h.model));
  CHECK(h.editor.getScrollMetrics().text_area_width > before.text_area_width);

  // Guide and diff queries can measure lines above the viewport after the first frame.
  for (size_t i = 0; i < 30; ++i) h.editor.getPositionScreenRect({i, 0});
  const auto stale = h.editor.getScrollMetrics();
  REQUIRE(stale.scroll_y > stale.max_scroll_y);
  REQUIRE(h.editor.buildRenderModel(h.model));
  const auto after = h.editor.getScrollMetrics();
  CHECK(after.content_height < before.content_height);
  CHECK(after.scroll_y == after.max_scroll_y);
  CHECK_FALSE(h.model.lines.empty());
  CHECK_FALSE(h.editor.getVisibleLineRange().isEmpty());
  CHECK(h.model.scroll_y == after.scroll_y);
  CHECK_FALSE(h.editor.buildRenderModel(h.model));
  CHECK(h.model.scroll_y == after.scroll_y);
}

namespace {

std::string WrappedRows() {
  std::string text(200, 'x');
  for (int i = 0; i < 50; ++i) text += "\nrow";
  return text;
}

struct WrappedDecorationHarness : EditHarness {
  WrappedDecorationHarness() : EditHarness(WrappedRows(), {180.0F, 120.0F}) {
    editor.setWrapMode(ce::WrapMode::CHAR_BREAK);
    editor.buildRenderModel(model);
    REQUIRE(editor.getPositionScreenRect({1, 0}).y > editor.getScrollMetrics().viewport_size.height);
  }

  void clearWithFoldGutter() {
    const auto width = editor.getScrollMetrics().text_area_width;
    const auto second_line_y = editor.getPositionScreenRect({1, 0}).y;
    editor.setFoldRegions({{10, 20, false}});
    editor.buildRenderModel(model);
    REQUIRE(editor.getScrollMetrics().text_area_width < width);
    REQUIRE(editor.getPositionScreenRect({1, 0}).y > second_line_y);
    editor.setScroll(0, 40);
    editor.buildRenderModel(model);
    REQUIRE(editor.getScrollMetrics().scroll_y == Catch::Approx(40));
    REQUIRE(editor.clearAllDecorations().handled);
    editor.buildRenderModel(model);
  }

  ClearedLayout clearBelowWrappedLine(bool offscreen_lens) {
    editor.setLineDiagnostics(10, {{0, 3, ce::DiagnosticSeverity::DIAG_WARNING}});
    editor.setCursorPosition({10, 0});
    REQUIRE(editor.scrollToLine(10, ce::ScrollBehavior::GOTO_TOP).handled);
    editor.buildRenderModel(model);
    const auto visible = editor.getVisibleLineRange();
    REQUIRE(visible.start > 0);
    REQUIRE(visible.contains(10));
    const auto before = editor.getScrollMetrics();
    const auto row = editor.getPositionScreenRect({10, 0});
    REQUIRE(row.y == Catch::Approx(0).margin(0.01));
    REQUIRE_FALSE(doc->getDecorations().getLineDiagnostics(10).empty());
    if (offscreen_lens) {
      REQUIRE(visible.end < 40);
      editor.setLineCodeLens(40, {{0, "run", "Run"}});
      REQUIRE(editor.getScrollMetrics().content_height > before.content_height);
    }

    REQUIRE(editor.clearAllDecorations().handled);
    editor.buildRenderModel(model);
    const auto after = editor.getScrollMetrics();
    CHECK(doc->getDecorations().getLineDiagnostics(10).empty());
    CHECK(doc->getDecorations().getLineCodeLens(40).empty());
    CHECK(editor.getVisibleLineRange() == visible);
    CHECK(after.scroll_y == Catch::Approx(before.scroll_y));
    CHECK(editor.getPositionScreenRect({10, 0}).y == Catch::Approx(row.y).margin(0.01));
    return {before, after};
  }
};

}  // namespace

TEST_CASE("Adding and removing CodeLens only changes the extra row of a measured wrap",
          "[core][layout][wrap][codelens]") {
  WrappedDecorationHarness h;
  const auto baseline = h.editor.getScrollMetrics().content_height;
  const auto row = h.editor.getPositionScreenRect({0, 0}).height;
  h.editor.setLineCodeLens(0, {{0, "run", "Run"}});
  CHECK(h.editor.getScrollMetrics().content_height == Catch::Approx(baseline + row));
  h.editor.buildRenderModel(h.model);
  REQUIRE(h.editor.getScrollMetrics().content_height == Catch::Approx(baseline + row));
  h.editor.setBatchLineCodeLens({{0, {}}});
  CHECK(h.editor.getScrollMetrics().content_height == Catch::Approx(baseline));
}

TEST_CASE("Repeated CodeLens updates preserve measured wraps without requesting a redraw",
          "[core][decoration][codelens][wrap]") {
  const bool batch = GENERATE(false, true);
  const bool populated = GENERATE(false, true);
  CAPTURE(batch, populated);
  WrappedDecorationHarness h;
  ce::Vector<ce::CodeLensItem> items;
  if (populated) {
    items.push_back({0, "run", "Run"});
    h.editor.setLineCodeLens(0, {{0, "run", "Run"}});
    h.editor.buildRenderModel(h.model);
  }
  const auto before = h.editor.getScrollMetrics();
  const auto result = batch ? h.editor.setBatchLineCodeLens({{0, std::move(items)}})
                            : h.editor.setLineCodeLens(0, std::move(items));
  CHECK(result.handled);
  CHECK_FALSE(result.decoration_changed);
  CHECK_FALSE(result.needs_redraw);
  CHECK(h.editor.getScrollMetrics().content_height == Catch::Approx(before.content_height));
}

TEST_CASE("Replacing CodeLens commands refreshes the label and hit target without losing measured wraps",
          "[core][decoration][codelens][wrap]") {
  WrappedDecorationHarness h;
  h.editor.setLineCodeLens(0, {{0, "run", "Run"}});
  h.editor.buildRenderModel(h.model);
  const auto height = h.editor.getScrollMetrics().content_height;

  const auto changed = h.editor.setBatchLineCodeLens({{0, {{0, "test", "Test"}, {4, "debug", "Debug"}}}});
  CHECK(changed.decoration_changed);
  CHECK(changed.needs_redraw);
  CHECK(h.editor.getScrollMetrics().content_height == Catch::Approx(height));
  h.editor.buildRenderModel(h.model);
  REQUIRE_FALSE(h.model.lines.empty());
  const auto& lens = h.model.lines.front();
  REQUIRE(lens.kind == ce::VisualLineKind::CODELENS);
  REQUIRE_FALSE(lens.runs.empty());
  CHECK(lens.runs.front().utf8_text == "Test");
  CHECK(lens.runs.back().utf8_text == "Debug");
  CHECK(h.editor.getScrollMetrics().content_height == Catch::Approx(height));

  ce::GestureEvent click;
  click.type = ce::EventType::MOUSE_DOWN;
  click.points.push_back({lens.runs.front().x + 4, lens.runs.front().y - 4});
  const auto hit = h.editor.handleGestureEvent(click).hit_target;
  CHECK(hit.type == ce::HitTargetType::CODELENS);
  CHECK(hit.command_id == "test");
}

TEST_CASE("Mixed CodeLens batches apply every addition and removal and keep unaffected row heights",
          "[core][decoration][codelens][wrap]") {
  WrappedDecorationHarness h;
  const auto row = h.editor.getPositionScreenRect({0, 0}).height;
  const auto baseline = h.editor.getScrollMetrics();
  REQUIRE(h.editor.getVisibleLineRange().end < 10);
  h.editor.setLineCodeLens(10, {{0, "old", "Old"}});
  CHECK(h.editor.getScrollMetrics().content_height == Catch::Approx(baseline.content_height + row));

  const auto batch = h.editor.setBatchLineCodeLens(
      {{10, {}}, {0, {}}, {20, {{0, "run", "Run"}}}, {30, {{0, "test", "Test"}}}});
  CHECK(batch.decoration_changed);
  CHECK(batch.needs_redraw);
  const auto& decorations = h.doc->getDecorations();
  CHECK(decorations.getLineCodeLens(10).empty());
  CHECK(decorations.getLineCodeLens(20) == ce::Vector<ce::CodeLensItem>{{0, "run", "Run"}});
  CHECK(decorations.getLineCodeLens(30) == ce::Vector<ce::CodeLensItem>{{0, "test", "Test"}});
  const auto after = h.editor.getScrollMetrics();
  CHECK(after.content_height == Catch::Approx(baseline.content_height + 2 * row));
  CHECK(after.max_scroll_y == Catch::Approx(baseline.max_scroll_y + 2 * row));
  h.editor.setLineCodeLens(20, {});
  h.editor.setLineCodeLens(30, {});
  CHECK(h.editor.getScrollMetrics().content_height == Catch::Approx(baseline.content_height));
}

TEST_CASE("Empty CodeLens refresh keeps the current virtual wrap chunk in view",
          "[core][decoration][codelens][wrap][long_line]") {
  EditHarness h(std::string(65'536, 'x'), {480.0F, 140.0F});
  h.editor.setWrapMode(ce::WrapMode::WORD_BREAK);
  REQUIRE(h.editor.gotoPosition(0, 60'000).handled);
  h.editor.buildRenderModel(h.model);
  const auto before = h.editor.getScrollMetrics();
  const auto caret = h.editor.getCursorScreenRect();
  REQUIRE(before.scroll_y > 1000);
  REQUIRE(caret.y >= 0);
  REQUIRE(caret.y < before.viewport_size.height);
  const auto update = h.editor.setBatchLineCodeLens({{0, {}}});
  CHECK_FALSE(update.needs_redraw);
  h.editor.buildRenderModel(h.model);
  CHECK(h.editor.getScrollMetrics().content_height == Catch::Approx(before.content_height));
  CHECK(h.model.scroll_y == Catch::Approx(before.scroll_y));
  CHECK(h.editor.getCursorScreenRect().y == Catch::Approx(caret.y));
}

TEST_CASE("Clearing all decorations preserves scroll position after removing a fold gutter",
          "[core][decoration][wrap][fold]") {
  WrappedDecorationHarness h;
  h.clearWithFoldGutter();
  CHECK(h.doc->getDecorations().getFoldRegions().empty());
  CHECK(h.editor.getScrollMetrics().scroll_y == Catch::Approx(40));
}

TEST_CASE("Clearing all decorations below a wrapped line preserves the visible rows",
          "[core][decoration][wrap]") {
  const bool offscreen_lens = GENERATE(false, true);
  CAPTURE(offscreen_lens);
  WrappedDecorationHarness h;
  const auto [before, after] = h.clearBelowWrappedLine(offscreen_lens);
  if (!offscreen_lens) {
    CHECK(after.content_height == Catch::Approx(before.content_height));
    CHECK(after.max_scroll_y == Catch::Approx(before.max_scroll_y));
  }
}

TEST_CASE("Clearing all decorations reflows wrapped lines at the original gutter width",
          "[core][decoration][wrap][fold]") {
  WrappedDecorationHarness h;
  const auto baseline = h.editor.getScrollMetrics();
  const auto second_line_y = h.editor.getPositionScreenRect({1, 0}).y;
  h.clearWithFoldGutter();
  const auto restored = h.editor.getScrollMetrics();
  CHECK(restored.text_area_width == Catch::Approx(baseline.text_area_width));
  CHECK(restored.content_height == Catch::Approx(baseline.content_height));
  CHECK(restored.max_scroll_y == Catch::Approx(baseline.max_scroll_y));
  CHECK(h.editor.getPositionScreenRect({1, 0}).y == Catch::Approx(second_line_y - 40));
}

TEST_CASE("Clearing all decorations removes offscreen CodeLens height below a wrapped line",
          "[core][decoration][wrap]") {
  WrappedDecorationHarness h;
  const auto [before, after] = h.clearBelowWrappedLine(true);
  CHECK(after.content_height == Catch::Approx(before.content_height));
  CHECK(after.max_scroll_y == Catch::Approx(before.max_scroll_y));
}

namespace {

struct FoldedCode : EditHarness {
  FoldedCode() : EditHarness("outer {\n  if {\n    target();\n  }\n}\nnext {\n  other();\n}") {
    editor.setFoldRegions({{0, 4}, {1, 3}, {5, 7}});
    REQUIRE(editor.foldAt(1).handled);
    REQUIRE(editor.foldAt(0).handled);
    REQUIRE(editor.foldAt(5).handled);
    REQUIRE_FALSE(editor.isLineVisible(2));
    REQUIRE_FALSE(editor.isLineVisible(6));
  }
};

}  // namespace

TEST_CASE("Go to definition reveals a nested target without opening unrelated folds", "[core][ide][fold]") {
  FoldedCode h;
  REQUIRE(h.editor.gotoPosition(2, 4).handled);
  CHECK(h.editor.getCursorPosition() == ce::TextPosition{2, 4});
  CHECK(h.editor.isLineVisible(1));
  CHECK(h.editor.isLineVisible(2));
  CHECK_FALSE(h.editor.isLineVisible(6));
  CHECK_FALSE(h.editor.canUndo());
}

TEST_CASE("A clamped jump reveals the final line and respects its UTF-16 length", "[core][fold][navigation]") {
  EditHarness h("start\n  inner\nend");
  REQUIRE(h.editor.setFoldRegions({{0, 2}}).handled);
  REQUIRE(h.editor.foldAt(0).handled);
  REQUIRE(h.editor.gotoPosition(999, 999).handled);
  CHECK(h.editor.getCursorPosition() == ce::TextPosition{2, 3});
  CHECK(h.editor.isLineVisible(2));
  CHECK_FALSE(h.editor.canUndo());
}

TEST_CASE("Navigating to a folded header preserves its own collapse state", "[core][fold][navigation]") {
  FoldedCode h;
  SECTION("Go to inner header") {
    REQUIRE(h.editor.gotoPosition(1, 2).handled);
  }
  SECTION("Search for inner header") {
    REQUIRE(h.editor.search({.pattern = "if"}).handled);
    REQUIRE(h.editor.findNextSearchMatch().handled);
  }
  CHECK(h.editor.isLineVisible(1));
  CHECK_FALSE(h.editor.isLineVisible(2));
  CHECK_FALSE(h.editor.isLineVisible(6));
}

TEST_CASE("Searching inside nested folds reveals the selected occurrence", "[core][ide][fold][search]") {
  FoldedCode h;
  REQUIRE(h.editor.search({.pattern = "target"}).handled);
  REQUIRE(h.editor.getSearchState().match_count == 1);
  SECTION("Find next") { REQUIRE(h.editor.findNextSearchMatch().handled); }
  SECTION("Find previous") { REQUIRE(h.editor.findPreviousSearchMatch().handled); }
  CHECK(h.editor.getSelectedText() == "target");
  CHECK(h.editor.getSelection() == ce::TextRange{{2, 4}, {2, 10}});
  CHECK(h.editor.isLineVisible(2));
  CHECK_FALSE(h.editor.isLineVisible(6));
}

TEST_CASE("Replace All edits a hidden match and preserves surrounding functions on undo", "[core][ide][fold][search]") {
  FoldedCode h;
  const auto original = h.doc->getU8Text();
  REQUIRE(h.editor.search({.pattern = "target"}).handled);
  REQUIRE(h.editor.replaceAllSearchMatches("renamed").handled);
  CHECK(h.doc->getU8Text() == "outer {\n  if {\n    renamed();\n  }\n}\nnext {\n  other();\n}");
  CHECK(h.editor.isLineVisible(2));
  CHECK_FALSE(h.editor.isLineVisible(6));
  REQUIRE(h.editor.undo().handled);
  CHECK(h.doc->getU8Text() == original);
  CHECK_FALSE(h.editor.canUndo());
}

TEST_CASE("Deleting a selection across a fold includes all hidden lines in history", "[core][ide][fold][undo]") {
  FoldedCode h;
  const auto original = h.doc->getU8Text();
  const ce::TextRange block{{5, 0}, {0, 0}};
  REQUIRE(h.editor.setSelection(block).handled);
  REQUIRE(h.editor.getSelectedText() == "outer {\n  if {\n    target();\n  }\n}\n");
  REQUIRE(h.editor.deleteForward().handled);
  REQUIRE(h.doc->getU8Text() == "next {\n  other();\n}");
  REQUIRE(h.editor.undo().handled);
  CHECK(h.doc->getU8Text() == original);
  CHECK(h.editor.getSelection() == block);
  REQUIRE(h.editor.redo().handled);
  CHECK(h.doc->getU8Text() == "next {\n  other();\n}");
}

TEST_CASE("Vertical navigation preserves the preferred column across a short line", "[core][navigation]") {
  EditHarness h("abcdefghij\nx\n0123456789");
  REQUIRE(h.editor.setCursorPosition({0, 7}).handled);
  REQUIRE(h.pressKey(ce::KeyCode::DOWN).handled);
  REQUIRE(h.editor.getCursorPosition() == ce::TextPosition{1, 1});
  REQUIRE(h.pressKey(ce::KeyCode::DOWN).handled);
  REQUIRE(h.editor.getCursorPosition() == ce::TextPosition{2, 7});
  REQUIRE(h.pressKey(ce::KeyCode::LEFT).handled);
  REQUIRE(h.pressKey(ce::KeyCode::UP).handled);
  REQUIRE(h.editor.getCursorPosition() == ce::TextPosition{1, 1});
  REQUIRE(h.pressKey(ce::KeyCode::UP).handled);
  REQUIRE(h.editor.getCursorPosition() == ce::TextPosition{0, 6});
  REQUIRE_FALSE(h.editor.hasSelection());
}

TEST_CASE("Shift arrows extend and shrink by whole graphemes and line breaks", "[core][navigation][unicode]") {
  const std::string emoji = kSmile.cluster;
  const std::string both = emoji + kAccent.cluster;
  EditHarness h("A" + both + "\r\nZ");
  const ce::TextPosition anchor{0, 1};
  REQUIRE(h.editor.setCursorPosition(anchor).handled);
  const auto step = [&](ce::KeyCode key, ce::TextPosition position, const std::string& text) {
    REQUIRE(h.pressKey(key, ce::KeyModifier::SHIFT).handled);
    REQUIRE(h.editor.getCursorPosition() == position);
    REQUIRE(h.editor.getSelection() == ce::TextRange{anchor, position});
    REQUIRE(h.editor.getSelectedText() == text);
  };
  step(ce::KeyCode::RIGHT, {0, 3}, emoji);
  step(ce::KeyCode::RIGHT, {0, 5}, both);
  step(ce::KeyCode::RIGHT, {1, 0}, both + "\r\n");
  step(ce::KeyCode::LEFT, {0, 5}, both);
  step(ce::KeyCode::LEFT, {0, 3}, emoji);
  step(ce::KeyCode::LEFT, anchor, "");
  REQUIRE_FALSE(h.editor.hasSelection());
}

TEST_CASE("Plain arrows collapse either selection direction to the corresponding edge", "[core][navigation]") {
  const bool reverse = GENERATE(false, true);
  const auto key = GENERATE(ce::KeyCode::LEFT, ce::KeyCode::RIGHT);
  CAPTURE(reverse, key);
  EditHarness h("abc\ndef");
  const ce::TextPosition left{0, 1};
  const ce::TextPosition right{1, 2};
  REQUIRE(h.editor.setSelection(reverse ? ce::TextRange{right, left} : ce::TextRange{left, right}).handled);
  REQUIRE(h.editor.getSelectedText() == "bc\nde");
  REQUIRE(h.pressKey(key).handled);
  REQUIRE_FALSE(h.editor.hasSelection());
  REQUIRE(h.editor.getCursorPosition() == (key == ce::KeyCode::LEFT ? left : right));
  REQUIRE_FALSE(h.editor.canUndo());
}

TEST_CASE("Home, End and page keys move or extend selections within the document", "[core][navigation]") {
  std::string text = "abcd";
  for (int i = 0; i < 24; ++i) text += "\nabcd";
  EditHarness h(text, {320.0F, 120.0F});
  SECTION("Line boundaries") {
    REQUIRE(h.editor.setCursorPosition({2, 2}).handled);
    REQUIRE(h.pressKey(ce::KeyCode::HOME, ce::KeyModifier::SHIFT).handled);
    REQUIRE(h.editor.getSelection() == ce::TextRange{{2, 2}, {2, 0}});
    REQUIRE(h.editor.getSelectedText() == "ab");
    REQUIRE(h.pressKey(ce::KeyCode::END).handled);
    REQUIRE_FALSE(h.editor.hasSelection());
    REQUIRE(h.editor.getCursorPosition() == ce::TextPosition{2, 4});
    REQUIRE(h.pressKey(ce::KeyCode::HOME).handled);
    REQUIRE(h.editor.getCursorPosition() == ce::TextPosition{2, 0});
    REQUIRE(h.pressKey(ce::KeyCode::END, ce::KeyModifier::SHIFT).handled);
    REQUIRE(h.editor.getSelectedText() == "abcd");
  }
  SECTION("Page boundaries") {
    const ce::TextPosition start{0, 2};
    REQUIRE(h.editor.setCursorPosition(start).handled);
    const float row = h.editor.getPositionScreenRect({1, 0}).y - h.editor.getPositionScreenRect({0, 0}).y;
    REQUIRE(row > 0);
    const auto rows = static_cast<std::size_t>(120.0F / row);
    REQUIRE(h.pressKey(ce::KeyCode::PAGE_DOWN, ce::KeyModifier::SHIFT).handled);
    REQUIRE(h.editor.getSelection() == ce::TextRange{start, {rows, 2}});
    REQUIRE(h.editor.getScrollMetrics().scroll_y > 0);
    const auto rect = h.editor.getCursorScreenRect();
    REQUIRE(rect.y >= 0);
    REQUIRE(rect.y + rect.height <= 120.01F);
    REQUIRE(h.pressKey(ce::KeyCode::PAGE_UP, ce::KeyModifier::SHIFT).handled);
    REQUIRE_FALSE(h.editor.hasSelection());
    REQUIRE(h.editor.getCursorPosition() == start);
    REQUIRE(h.pressKey(ce::KeyCode::PAGE_UP).handled);
    REQUIRE(h.editor.getCursorPosition().line == 0);
    REQUIRE(h.editor.setCursorPosition({23, 2}).handled);
    REQUIRE(h.pressKey(ce::KeyCode::PAGE_DOWN).handled);
    REQUIRE(h.editor.getCursorPosition().line == 24);
    REQUIRE_FALSE(h.editor.hasSelection());
  }
}

TEST_CASE("Select All preserves the viewport or reveals the selection end as configured", "[core][navigation]") {
  const bool reveal = GENERATE(false, true);
  CAPTURE(reveal);
  std::string text;
  for (int i = 0; i < 10000; ++i) text += "line\n";
  text += kSmile.cluster;
  ce::EditorCore editor(std::make_shared<EditingTestMeasurer>(),
                        ce::CoreOptions{.reveal_selection_end_on_select_all = reveal});
  editor.setViewport({320.0F, 120.0F});
  editor.loadDocument(std::make_shared<ce::CoreDocument>(text));
  REQUIRE(editor.scrollToLine(5000, ce::ScrollBehavior::GOTO_TOP).handled);
  const double before = editor.getScrollMetrics().scroll_y;
  REQUIRE(before > 0);
  REQUIRE(editor.selectAll().handled);
  REQUIRE(editor.getSelection() == ce::TextRange{{0, 0}, {10000, 2}});
  REQUIRE(editor.getSelectedText() == text);
  if (reveal) {
    REQUIRE(editor.getScrollMetrics().scroll_y > before);
    const auto end = editor.getCursorScreenRect();
    REQUIRE(end.y >= 0);
    REQUIRE(end.y + end.height <= 120.01F);
  } else {
    REQUIRE(editor.getScrollMetrics().scroll_y == before);
  }
}

TEST_CASE("EditorCore soft-wrap CaretAffinity distinguishes UPSTREAM and DOWNSTREAM at visual row boundaries",
          "[core][editing][affinity][wrap]") {
  // Narrow viewport forces the 36-char line to wrap into multiple visual rows.
  EditHarness h("0123456789abcdefghijABCDEFGHIJ012345", {160.0F, 200.0F});
  h.editor.setWrapMode(ce::WrapMode::CHAR_BREAK);
  h.editor.buildRenderModel(h.model);

  REQUIRE(h.model.lines.size() >= 2);
  REQUIRE(h.model.lines[0].logical_line == 0);
  REQUIRE(h.model.lines[1].logical_line == 0);
  REQUIRE(h.model.lines[0].wrap_index == 0);
  REQUIRE(h.model.lines[1].wrap_index == 1);
  REQUIRE_FALSE(h.model.lines[1].runs.empty());

  const std::size_t wrap_col = h.model.lines[1].runs[0].column;
  REQUIRE(wrap_col > 1);
  REQUIRE(wrap_col < 36);

  // Step right from (wrap_col - 1) onto the wrap boundary -> lands at UPSTREAM (end of visual row 0).
  h.editor.setCursorPosition({0, wrap_col - 1});
  h.editor.moveCursorRight();
  REQUIRE(h.editor.getCursorPosition() == ce::TextPosition{0, wrap_col});
  REQUIRE(h.editor.getCaretAffinity() == ce::CaretAffinity::UPSTREAM);

  h.editor.buildRenderModel(h.model);
  const ce::PointF upstream_pos = h.model.cursor.position;

  // Step right again -> stays at same logical wrap_col, transitions to DOWNSTREAM (start of visual row 1).
  h.editor.moveCursorRight();
  REQUIRE(h.editor.getCursorPosition() == ce::TextPosition{0, wrap_col});
  REQUIRE(h.editor.getCaretAffinity() == ce::CaretAffinity::DOWNSTREAM);

  h.editor.buildRenderModel(h.model);
  const ce::PointF downstream_pos = h.model.cursor.position;
  REQUIRE(downstream_pos.y > upstream_pos.y + 4.0F);
  REQUIRE(downstream_pos.x < upstream_pos.x - 8.0F);

  // Step left from (wrap_col, DOWNSTREAM) -> stays at wrap_col, switches back to UPSTREAM on visual row 0.
  h.editor.moveCursorLeft();
  REQUIRE(h.editor.getCursorPosition() == ce::TextPosition{0, wrap_col});
  REQUIRE(h.editor.getCaretAffinity() == ce::CaretAffinity::UPSTREAM);

  h.editor.buildRenderModel(h.model);
  REQUIRE(h.model.cursor.position.y == Catch::Approx(upstream_pos.y));
  REQUIRE(h.model.cursor.position.x == Catch::Approx(upstream_pos.x));

  // Step left once more -> moves back to (wrap_col - 1, DOWNSTREAM).
  h.editor.moveCursorLeft();
  REQUIRE(h.editor.getCursorPosition() == ce::TextPosition{0, wrap_col - 1});
  REQUIRE(h.editor.getCaretAffinity() == ce::CaretAffinity::DOWNSTREAM);

  // Visual vertical navigation across wrapped rows of the same logical line.
  h.editor.setCursorPosition({0, 2});
  h.editor.buildRenderModel(h.model);
  const float row0_y = h.model.cursor.position.y;
  h.editor.moveCursorDown();
  h.editor.buildRenderModel(h.model);
  REQUIRE(h.editor.getCursorPosition().line == 0);
  REQUIRE(h.editor.getCursorPosition().column >= wrap_col);
  REQUIRE(h.model.cursor.position.y > row0_y + 4.0F);

  h.editor.moveCursorUp();
  h.editor.buildRenderModel(h.model);
  REQUIRE(h.editor.getCursorPosition().column < wrap_col);
  REQUIRE(h.model.cursor.position.y == Catch::Approx(row0_y));
}
