#include <catch2/catch_amalgamated.hpp>

#include <huxerui/codeeditor.h>
#include <huxerui/huxerui.h>
#include <huxerui/testing/ui_test.h>

#include "core/diff.h"
#include "core/document.h"
#include "core/editor_core.h"
#include "core/utility.h"

#include <string>
#include <vector>

namespace {

namespace ce = huxerui::codeeditor;
using namespace huxerui;
using namespace huxerui::testing;

class BenchMeasurer final : public ce::CoreTextMeasurer {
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

std::string MakeCodeDocument(std::size_t line_count) {
  std::string out;
  out.reserve(line_count * 48);
  for (std::size_t i = 0; i < line_count; ++i) {
    out += "int value_";
    out += std::to_string(i);
    out += " = compute_step(alpha, beta, ";
    out += std::to_string(i);
    out += ");\n";
  }
  return out;
}

std::string MakeMixedUnicodeText(std::size_t repeats) {
  std::string out;
  out.reserve(repeats * 40);
  for (std::size_t i = 0; i < repeats; ++i) {
    out += "const auto msg = \"Hello \xE4\xB8\x96\xE7\x95\x8C \xF0\x9F\x99\x82\";\n";
  }
  return out;
}

thread_local std::function<View()> bench_root;

class BenchApp {
 public:
  explicit BenchApp(std::function<View()> view) { bench_root = std::move(view); }
  ~BenchApp() { bench_root = {}; }

  const Application app{[] { return bench_root(); }, {.show_debug_overlay = false}};
};

}  // namespace

TEST_CASE("Benchmark UTF-8 and UTF-16 conversion", "[benchmark][unicode]") {
  const std::string ascii_source = MakeCodeDocument(2000);
  const std::string unicode_source = MakeMixedUnicodeText(1000);

  ce::U16String ascii_u16;
  ce::StrUtil::convertUTF8ToUTF16(ascii_source, ascii_u16);
  ce::U16String unicode_u16;
  ce::StrUtil::convertUTF8ToUTF16(unicode_source, unicode_u16);

  BENCHMARK("UTF-8 -> UTF-16 (2k ASCII code lines)") {
    ce::U16String out;
    ce::StrUtil::convertUTF8ToUTF16(ascii_source, out);
    return out.size();
  };

  BENCHMARK("UTF-16 -> UTF-8 (2k ASCII code lines)") {
    std::string out;
    ce::StrUtil::convertUTF16ToUTF8(ascii_u16, out);
    return out.size();
  };

  BENCHMARK("UTF-8 -> UTF-16 (1k mixed CJK/Emoji lines)") {
    ce::U16String out;
    ce::StrUtil::convertUTF8ToUTF16(unicode_source, out);
    return out.size();
  };

  BENCHMARK("UTF-16 -> UTF-8 (1k mixed CJK/Emoji lines)") {
    std::string out;
    ce::StrUtil::convertUTF16ToUTF8(unicode_u16, out);
    return out.size();
  };
}

TEST_CASE("Benchmark document loading, editing, and render model rebuild", "[benchmark][core]") {
  const std::string large_text = MakeCodeDocument(10000);

  BENCHMARK("Load 10k-line LineArrayDocument") {
    auto doc = std::make_shared<ce::LineArrayDocument>(large_text);
    return doc->getLineCount();
  };

  auto measurer = std::make_shared<BenchMeasurer>();
  ce::EditorCore editor(measurer, ce::CoreOptions{});
  editor.setViewport({1080.0F, 720.0F});
  auto doc = std::make_shared<ce::LineArrayDocument>(large_text);
  editor.loadDocument(doc);

  // Populate realistic syntax spans, diagnostics, and string-ID gutter icons for the first 200 lines.
  ce::Vector<std::pair<size_t, ce::Vector<ce::StyleSpan>>> spans;
  ce::Vector<std::pair<size_t, ce::Vector<ce::GutterIcon>>> icons;
  for (std::size_t line = 0; line < 200; ++line) {
    spans.push_back({line, {{0, 3, 1}, {4, 8, 9}, {15, 12, 8}}});
    if (line % 10 == 0) icons.push_back({line, {{"breakpoint"}}});
  }
  editor.setBatchLineSpans(ce::SpanLayer::SYNTAX, std::move(spans));
  editor.setBatchLineGutterIcons(std::move(icons));

  ce::EditorRenderModel reusable_model;
  editor.buildRenderModel(reusable_model);

  float scroll_y = 0.0F;
  BENCHMARK("Scroll + buildRenderModel (10k lines, reused model)") {
    scroll_y = scroll_y > 8000.0F ? 0.0F : scroll_y + 32.0F;
    editor.setScroll(0.0F, scroll_y);
    editor.buildRenderModel(reusable_model);
    return reusable_model.lines.size();
  };

  BENCHMARK("Insert + Undo cycle (10k lines)") {
    editor.setCursorPosition({5000, 10});
    editor.insertText("fast_edit");
    editor.undo();
    return doc->getLineCount();
  };
}

TEST_CASE("Benchmark search and inline diff", "[benchmark][search][diff]") {
  const std::string text_5k = MakeCodeDocument(5000);
  auto measurer = std::make_shared<BenchMeasurer>();
  ce::EditorCore editor(measurer, ce::CoreOptions{});
  editor.setViewport({1080.0F, 720.0F});
  editor.loadDocument(std::make_shared<ce::LineArrayDocument>(text_5k));

  BENCHMARK("Literal search across 5k lines") {
    editor.search({.pattern = "compute_step"});
    return editor.getSearchState().match_count;
  };

  BENCHMARK("Regex search across 5k lines") {
    editor.search({.pattern = "value_[0-9]+", .options = {.use_regex = true}});
    return editor.getSearchState().match_count;
  };

  const std::string original_10k = MakeCodeDocument(10000);
  std::string modified_10k = original_10k;
  for (std::size_t line = 250; line < 9750; line += 500) {
    const std::string needle = "value_" + std::to_string(line);
    const auto pos = modified_10k.find(needle);
    if (pos != std::string::npos) {
      modified_10k.replace(pos, needle.size(), "renamed_" + std::to_string(line));
    }
  }

  BENCHMARK("ComputeDiff Histogram + word diff (10k lines, 19 hunks)") {
    auto diff = ce::ComputeDiff(original_10k, modified_10k, {.algorithm = ce::DiffAlgorithm::Histogram});
    return diff.hunks.size();
  };

  BENCHMARK("ComputeDiff Myers + word diff (10k lines, 19 hunks)") {
    auto diff = ce::ComputeDiff(original_10k, modified_10k, {.algorithm = ce::DiffAlgorithm::Myers});
    return diff.hunks.size();
  };
}

TEST_CASE("Benchmark HuxerUI windowless UI typing and scrolling frames", "[benchmark][ui]") {
  const ce::EditorController editor;
  const std::string doc_text = MakeCodeDocument(2000);
  const BenchApp app([&] {
    return ce::CodeEditor(editor, {.document = doc_text});
  });

  UiTest ui(app.app, {.viewport = {960, 640}});
  ui.UpdateWindowLifecycleState(WindowLifecycleState::Active);
  ui.TapAt({120, 20}, {.device_kind = PointerDeviceKind::Mouse});
  ui.Pump();

  BENCHMARK("UI scroll + Pump frame (2k lines)") {
    ui.SendScroll({.position = {300, 300}, .delta_y = 60.0F});
    ui.Pump();
    return editor.GetScrollMetrics()->scroll_y;
  };

  BENCHMARK("UI InsertText + Undo + Pump frame (2k lines)") {
    editor.InsertText("x");
    ui.Pump();
    editor.Undo();
    ui.Pump();
    return editor.GetTotalLineCount();
  };
}
