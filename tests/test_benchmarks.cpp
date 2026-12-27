#include <catch2/catch_amalgamated.hpp>

#include <huxerui/codeeditor.h>
#include <huxerui/huxerui.h>
#include <huxerui/testing/ui_test.h>

#include "core/diff.h"
#include "core/document.h"
#include "core/editor_core.h"
#include "core/utility.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#if defined(__APPLE__)
#include <mach/mach.h>
#include <sys/resource.h>
#elif defined(__linux__)
#include <sys/resource.h>
#endif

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

// Fail a sample instead of reporting a fast no-op if an edit or its undo stops applying.
void UndoBenchmarkEdit(ce::EditorCore& editor, const ce::EditorActionResult& edit, std::size_t expected = 1) {
  if (edit.text_changes.size() != expected || editor.undo().text_changes.size() != expected) {
    throw std::runtime_error("Unexpected change count in edit/undo benchmark");
  }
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

  BENCHMARK("Load 10k-line CoreDocument") {
    auto doc = std::make_shared<ce::CoreDocument>(large_text);
    return doc->getLineCount();
  };

  auto measurer = std::make_shared<BenchMeasurer>();
  ce::EditorCore editor(measurer, ce::CoreOptions{});
  editor.setViewport({1080.0F, 720.0F});
  auto doc = std::make_shared<ce::CoreDocument>(large_text);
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

TEST_CASE("Benchmark editor command cycles", "[benchmark][editing]") {
  ce::EditorCore editor(std::make_shared<BenchMeasurer>(), ce::CoreOptions{});
  editor.setViewport({960, 480});
  const auto doc = std::make_shared<ce::CoreDocument>("head\n  value\nend");
  editor.loadDocument(doc);
  editor.setCursorPosition({1, 2});

  BENCHMARK("Move line down + Undo") {
    UndoBenchmarkEdit(editor, editor.moveLineDown());
  };

  const std::string paste(256 * 1024, 'x');
  BENCHMARK("Paste 256 KiB + Undo") {
    UndoBenchmarkEdit(editor, editor.insertLiteralText(paste));
  };
  REQUIRE(doc->getU8Text() == "head\n  value\nend");

  const auto session = editor.beginImeSession(ce::ImeMutationModel::COMMAND);
  REQUIRE(session.result_code == ce::ImeResultCode::OK);
  const ce::ImeCommandBatch short_text{
      session.session_id, {{.kind = ce::ImeCommandKind::UPDATE_COMPOSITION, .text = "ni"}}};
  const ce::ImeCommandBatch long_text{
      session.session_id, {{.kind = ce::ImeCommandKind::UPDATE_COMPOSITION, .text = "nihao"}}};
  bool extend = false;
  BENCHMARK("IME composition update (alternating ni and nihao)") {
    extend = !extend;
    const auto result = editor.applyImeCommands(extend ? long_text : short_text);
    if (result.ime_state.result_code != ce::ImeResultCode::OK || result.text_changes.empty()) {
      throw std::runtime_error("IME benchmark did not update the composition");
    }
    return result.ime_state.state_revision;
  };
  editor.endImeSession(session.session_id);

  constexpr std::size_t count = 300;
  std::string source;
  std::vector<ce::TextEdit> edits;
  for (std::size_t line = 0; line < count; ++line) {
    source += "foo();\n";
    edits.push_back({{{line, 0}, {line, 3}}, "renamed"});
  }
  const auto batch_doc = std::make_shared<ce::CoreDocument>(source);
  editor.loadDocument(batch_doc);
  BENCHMARK_ADVANCED("Rename 300 occurrences + Undo")(Catch::Benchmark::Chronometer meter) {
    std::vector<std::vector<ce::TextEdit>> batches(meter.runs(), edits);
    meter.measure([&](int i) {
      UndoBenchmarkEdit(editor, editor.applyTextEdits(std::move(batches[i])), count);
    });
  };
  REQUIRE(batch_doc->getU8Text() == source);
}

TEST_CASE("Benchmark editing in large documents and ultra-long lines", "[.large-file][editing]") {
  ce::EditorCore editor(std::make_shared<BenchMeasurer>(), ce::CoreOptions{});
  editor.setViewport({960, 480});
  editor.loadDocument(std::make_shared<ce::CoreDocument>(MakeCodeDocument(1'000'000)));
  editor.setCursorPosition({500'000, 5});
  BENCHMARK("Insert + Undo (middle of 1M lines)") {
    UndoBenchmarkEdit(editor, editor.insertText("x"));
  };
  REQUIRE(editor.getCursorPosition() == ce::TextPosition{500'000, 5});

  constexpr std::size_t bytes = 10 * 1024 * 1024;
  const auto doc = std::make_shared<ce::CoreDocument>(std::string(bytes, 'x'));
  editor.loadDocument(doc);
  editor.setCursorPosition({0, bytes / 2});
  BENCHMARK("Insert + Undo (middle of 10 MiB line)") {
    UndoBenchmarkEdit(editor, editor.insertText("x"));
  };
  BENCHMARK("Backspace + Undo (middle of 10 MiB line)") {
    UndoBenchmarkEdit(editor, editor.backspace());
  };

  editor.setWrapMode(ce::WrapMode::CHAR_BREAK);
  editor.ensureCursorVisible();
  ce::EditorRenderModel model;
  editor.buildRenderModel(model);
  BENCHMARK("Insert + frame + Undo + frame (wrapped 10 MiB line)") {
    const auto edit = editor.insertText("x");
    editor.buildRenderModel(model);
    UndoBenchmarkEdit(editor, edit);
    editor.buildRenderModel(model);
    return model.lines.size();
  };
  REQUIRE(editor.getCursorPosition() == ce::TextPosition{0, bytes / 2});
  REQUIRE(doc->getLineColumns(0) == bytes);
  REQUIRE_FALSE(model.lines.empty());
}

TEST_CASE("Benchmark search and inline diff", "[benchmark][search][diff]") {
  const std::string text_5k = MakeCodeDocument(5000);
  auto measurer = std::make_shared<BenchMeasurer>();
  ce::EditorCore editor(measurer, ce::CoreOptions{});
  editor.setViewport({1080.0F, 720.0F});
  editor.loadDocument(std::make_shared<ce::CoreDocument>(text_5k));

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

namespace {

double CurrentMemoryMB() {
#if defined(__APPLE__)
  task_vm_info_data_t vm_info{};
  mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
  if (task_info(mach_task_self(), TASK_VM_INFO, reinterpret_cast<task_info_t>(&vm_info), &count) == KERN_SUCCESS) {
    return static_cast<double>(vm_info.phys_footprint) / (1024.0 * 1024.0);
  }
#elif defined(__linux__)
  rusage usage{};
  if (getrusage(RUSAGE_SELF, &usage) == 0) {
    return static_cast<double>(usage.ru_maxrss) / 1024.0;
  }
#endif
  return 0.0;
}

template <class Fn>
double MeasureMs(Fn&& fn) {
  const auto t0 = std::chrono::steady_clock::now();
  fn();
  const auto t1 = std::chrono::steady_clock::now();
  return std::chrono::duration<double, std::milli>(t1 - t0).count();
}

struct TempFileGuard {
  std::filesystem::path path;
  ~TempFileGuard() {
    std::error_code ec;
    std::filesystem::remove(path, ec);
  }
};

class ConfigurableMeasurer final : public ce::CoreTextMeasurer {
 public:
  explicit ConfigurableMeasurer(float line_height)
      : ascent_(-line_height * 0.75F), descent_(line_height * 0.25F) {}

  float measureWidth(std::string_view utf8_text, int32_t) override {
    return static_cast<float>(utf8_text.size()) * 8.0F;
  }

  float measureInlayHintWidth(std::string_view utf8_text) override {
    return static_cast<float>(utf8_text.size()) * 7.0F;
  }

  float measureIconWidth(std::string_view) override { return 16.0F; }
  ce::CoreFontMetrics getFontMetrics() override { return {ascent_, descent_}; }

 private:
  float ascent_;
  float descent_;
};

class NoOpDecorationProvider final : public ce::DecorationProvider {
 public:
  std::set<ce::DecorationType> GetCapabilities() const override {
    return {ce::DecorationType::SyntaxHighlight};
  }

  Task<void> ProvideDecorations(ce::DecorationContext context, ce::DecorationReceiver receiver) override {
    ++invocations;
    last_snapshot_bytes = context.document.IsValid() ? context.document.GetByteLength() : 0;
    ce::DecorationResult result;
    result.syntax_spans.mode = ce::ApplyMode::Merge;
    receiver.Accept(std::move(result));
    co_return;
  }

  std::size_t invocations = 0;
  std::size_t last_snapshot_bytes = 0;
};

}  // namespace

TEST_CASE("Quantify 1,000,000-line baseline performance and memory", "[.large-file]") {
  constexpr std::size_t kLines = 1'000'000;
  const std::string source = MakeCodeDocument(kLines);
  const double file_mb = static_cast<double>(source.size()) / (1024.0 * 1024.0);

  TempFileGuard temp_file{std::filesystem::temp_directory_path() / "codeeditor_bench_1m.cpp"};
  const File source_file(temp_file.path.u8string());
  {
    std::ofstream ofs(temp_file.path, std::ios::binary | std::ios::trunc);
    REQUIRE(ofs.good());
    ofs.write(source.data(), static_cast<std::streamsize>(source.size()));
    REQUIRE(ofs.good());
  }

  // Measure the core on mapped bytes independently of the editor's file loading policy.
  const auto open_mapped = [&] {
    auto mapping = source_file.MapReadOnly();
    REQUIRE(mapping.Succeeded());
    auto owner = std::make_shared<BufferReference>(std::move(mapping).Value());
    const auto bytes = owner->AsBytes();
    return std::make_shared<ce::CoreDocument>(
        ce::TextBufferPage{reinterpret_cast<const char*>(bytes.data()), bytes.size(), std::move(owner)});
  };

  std::printf("\n==================== 1,000,000-LINE BENCHMARK REPORT ====================\n");
  std::printf("Lines: %zu | Raw size: %.2f MB | sizeof(PieceTreeSpan): %zu B | sizeof(PieceTreeNode): %zu B\n",
              kLines, file_mb, sizeof(ce::PieceTreeSpan), sizeof(ce::PieceTreeNode));
  std::printf("Initial phys_footprint (with source string in RAM): %.2f MB\n", CurrentMemoryMB());
  std::fflush(stdout);

  // -------------------------------------------------------------------------
  // 1. Load & Initial Open
  // -------------------------------------------------------------------------
  std::printf("\n[1] Load & First Frame\n");
  {
    const double mem_before = CurrentMemoryMB();
    std::shared_ptr<ce::CoreDocument> doc;
    const double load_ms = MeasureMs([&] { doc = std::make_shared<ce::CoreDocument>(source); });
    const double mem_after = CurrentMemoryMB();
    REQUIRE(doc->getLineCount() == kLines + 1);

    auto measurer = std::make_shared<ConfigurableMeasurer>(20.0F);
    ce::EditorCore editor(measurer, ce::CoreOptions{});
    editor.setViewport({1280.0F, 800.0F});
    ce::EditorRenderModel model;
    const double first_frame_ms = MeasureMs([&] {
      editor.loadDocument(doc);
      editor.buildRenderModel(model);
    });
    const double mem_rendered = CurrentMemoryMB();
    std::printf("  CoreDocument(string) : load = %8.2f ms | first_frame = %7.2f ms | mem_delta = +%6.2f MB (post-frame +%6.2f MB)\n",
                load_ms, first_frame_ms, mem_after - mem_before, mem_rendered - mem_before);
    std::fflush(stdout);
  }

  {
    const double mem_before = CurrentMemoryMB();
    std::shared_ptr<ce::CoreDocument> doc;
    const double load_ms = MeasureMs([&] { doc = open_mapped(); });
    const double mem_after = CurrentMemoryMB();
    REQUIRE(doc->getByteLength() == source.size());
    REQUIRE(doc->getLineCount() == kLines + 1);

    auto measurer = std::make_shared<ConfigurableMeasurer>(20.0F);
    ce::EditorCore editor(measurer, ce::CoreOptions{});
    editor.setViewport({1280.0F, 800.0F});
    ce::EditorRenderModel model;
    const double first_frame_ms = MeasureMs([&] {
      editor.loadDocument(doc);
      editor.buildRenderModel(model);
    });
    const double mem_rendered = CurrentMemoryMB();
    std::printf("  CoreDocument(mmap)   : load = %8.2f ms | first_frame = %7.2f ms | mem_delta = +%6.2f MB (post-frame +%6.2f MB)\n",
                load_ms, first_frame_ms, mem_after - mem_before, mem_rendered - mem_before);
    std::fflush(stdout);
  }

  // -------------------------------------------------------------------------
  // 2. Jump & Scroll Near Bottom (Line 999,000)
  // -------------------------------------------------------------------------
  std::printf("\n[2] Jump & Scroll Near Line 999,000\n");
  {
    auto doc = open_mapped();
    auto measurer = std::make_shared<ConfigurableMeasurer>(20.0F);
    ce::EditorCore editor(measurer, ce::CoreOptions{});
    editor.setViewport({1280.0F, 800.0F});
    editor.loadDocument(doc);
    ce::EditorRenderModel model;
    editor.buildRenderModel(model);

    const double line_h = static_cast<double>(editor.getLayoutMetrics().font_height) * 1.2;
    const double bottom_y = 999000.0 * line_h;
    const double jump_setscroll_ms = MeasureMs([&] {
      editor.setScroll(0.0, bottom_y);
      editor.buildRenderModel(model);
    });
    const auto first_vis_after_jump = model.lines.empty() ? 0 : model.lines.front().line_number;

    constexpr int kScrollSteps = 10;
    const double scroll_down_ms = MeasureMs([&] {
      for (int step = 1; step <= kScrollSteps; ++step) {
        editor.setScroll(0.0, bottom_y + static_cast<double>(step) * line_h);
        editor.buildRenderModel(model);
      }
    });

    const double scroll_up_ms = MeasureMs([&] {
      for (int step = 1; step <= kScrollSteps; ++step) {
        editor.setScroll(0.0, bottom_y - static_cast<double>(step) * line_h);
        editor.buildRenderModel(model);
      }
    });

    std::printf("  PieceTree(mmap) setScroll(999k) + frame : %8.2f ms (first_vis_line=%d)\n",
                jump_setscroll_ms, first_vis_after_jump);
    std::printf("  PieceTree(mmap) scroll DOWN 1x%d @999k  : total = %8.2f ms | avg = %7.3f ms/frame\n",
                kScrollSteps, scroll_down_ms, scroll_down_ms / kScrollSteps);
    std::printf("  PieceTree(mmap) scroll UP   1x%d @999k  : total = %8.2f ms | avg = %7.3f ms/frame\n",
                kScrollSteps, scroll_up_ms, scroll_up_ms / kScrollSteps);
    std::fflush(stdout);
  }

  for (std::size_t target : {100'000UL, 300'000UL, 999'000UL}) {
    const double mem_before = CurrentMemoryMB();
    auto doc = open_mapped();
    auto measurer = std::make_shared<ConfigurableMeasurer>(20.0F);
    ce::EditorCore editor(measurer, ce::CoreOptions{});
    editor.setViewport({1280.0F, 800.0F});
    editor.loadDocument(doc);
    const double mem_loaded = CurrentMemoryMB();
    const double ms = MeasureMs([&] { editor.scrollToLine(target, ce::ScrollBehavior::GOTO_TOP); });
    const double mem_after = CurrentMemoryMB();
    std::printf("  PieceTree scrollToLine(%7zu)         : %8.3f ms | layout cache mem_delta = +%6.2f MB (total +%6.2f MB)\n",
                target, ms, mem_after - mem_loaded, mem_after - mem_before);
    std::fflush(stdout);
  }

  // -------------------------------------------------------------------------
  // 3. Editing Latency (Core) on 1,000,000 Lines
  // -------------------------------------------------------------------------
  std::printf("\n[3] Core Editing Latency (1,000,000 Lines)\n");
  {
    auto doc = open_mapped();
    auto measurer = std::make_shared<ConfigurableMeasurer>(20.0F);
    ce::EditorCore editor(measurer, ce::CoreOptions{});
    editor.setViewport({1280.0F, 800.0F});
    editor.loadDocument(doc);
    ce::EditorRenderModel model;
    editor.buildRenderModel(model);

    constexpr int kOps = 10;
    editor.setCursorPosition({10, 5});
    const double char_top_ms = MeasureMs([&] {
      for (int i = 0; i < kOps; ++i) {
        editor.insertText("a");
        editor.buildRenderModel(model);
      }
    });

    const double nl_top_ms = MeasureMs([&] {
      for (int i = 0; i < kOps; ++i) {
        editor.insertText("\n");
        editor.buildRenderModel(model);
      }
    });

    const double bs_top_ms = MeasureMs([&] {
      for (int i = 0; i < kOps; ++i) {
        editor.backspace();
        editor.buildRenderModel(model);
      }
    });

    // Edit near bottom (line 999,000) right after top edits
    const double line_h = static_cast<double>(editor.getLayoutMetrics().font_height) * 1.2;
    editor.setScroll(0.0, 999000.0 * line_h);
    editor.buildRenderModel(model);
    editor.setCursorPosition({999000, 5});
    constexpr int kBottomOps = 10;
    const double char_bottom_ms = MeasureMs([&] {
      for (int i = 0; i < kBottomOps; ++i) {
        editor.insertText("b");
        editor.buildRenderModel(model);
      }
    });

    // Fragment PieceTree with 500 scattered edits across lines 10..510, then time edits at line 10
    for (std::size_t i = 0; i < 500; ++i) {
      editor.setCursorPosition({10 + i, 4});
      editor.insertText("x");
    }
    editor.setScroll(0.0, 0.0);
    editor.setCursorPosition({10, 5});
    const double char_frag_ms = MeasureMs([&] {
      for (int i = 0; i < kOps; ++i) {
        editor.insertText("z");
        editor.buildRenderModel(model);
      }
    });

    std::printf("  PieceTree insert 'a'  @line 10  + frame : avg = %7.3f ms/op (x%d)\n", char_top_ms / kOps, kOps);
    std::printf("  PieceTree insert '\\n' @line 10  + frame : avg = %7.3f ms/op (x%d)\n", nl_top_ms / kOps, kOps);
    std::printf("  PieceTree backspace   @line 10  + frame : avg = %7.3f ms/op (x%d)\n", bs_top_ms / kOps, kOps);
    std::printf("  PieceTree insert 'b'  @line 999k+ frame : avg = %7.3f ms/op (x%d)\n", char_bottom_ms / kBottomOps, kBottomOps);
    std::printf("  PieceTree insert 'z'  @line 10 (500 frags): avg = %7.3f ms/op (x%d)\n", char_frag_ms / kOps, kOps);
    std::fflush(stdout);
  }

  // -------------------------------------------------------------------------
  // 4. Decorations & Folds Overhead (1M spans + 50k fold regions)
  // -------------------------------------------------------------------------
  std::printf("\n[4] Decorations & Fold Regions Overhead (1,000,000 Lines)\n");
  {
    auto doc = open_mapped();
    auto measurer = std::make_shared<ConfigurableMeasurer>(20.0F);
    ce::EditorCore editor(measurer, ce::CoreOptions{});
    editor.setViewport({1280.0F, 800.0F});
    editor.loadDocument(doc);

    const double mem_before = CurrentMemoryMB();
    ce::Vector<std::pair<size_t, ce::Vector<ce::StyleSpan>>> spans;
    spans.reserve(kLines);
    for (std::size_t line = 0; line < kLines; ++line) {
      spans.push_back({line, {{0, 3, 1}, {4, 10, 2}, {17, 12, 3}}});
    }
    ce::Vector<ce::FoldRegion> folds;
    folds.reserve(50'000);
    for (std::size_t i = 0; i < 50'000; ++i) {
      folds.push_back({i * 20, i * 20 + 15, false});
    }
    const double populate_ms = MeasureMs([&] {
      editor.setBatchLineSpans(ce::SpanLayer::SYNTAX, std::move(spans));
      editor.setFoldRegions(std::move(folds));
    });
    const double mem_after = CurrentMemoryMB();

    ce::EditorRenderModel model;
    editor.setScroll(0.0, 500000.0 * 20.0);
    editor.buildRenderModel(model);
    constexpr int kFrames = 10;
    const double frame_with_folds_ms = MeasureMs([&] {
      for (int i = 0; i < kFrames; ++i) {
        editor.setScroll(0.0, (500000.0 + static_cast<double>(i)) * 20.0);
        editor.buildRenderModel(model);
      }
    });

    editor.setScroll(0.0, 0.0);
    editor.setCursorPosition({10, 5});
    constexpr int kEditOps = 10;
    const double nl_with_deco_ms = MeasureMs([&] {
      for (int i = 0; i < kEditOps; ++i) {
        editor.insertText("\n");
        editor.buildRenderModel(model);
      }
    });

    std::printf("  Populate 1M syntax lines + 50k folds    : %8.2f ms | mem_delta = +%6.2f MB\n",
                populate_ms, mem_after - mem_before);
    std::printf("  Render frame @500k w/ 50k folds (B-Tree): avg = %7.3f ms/frame (x%d)\n",
                frame_with_folds_ms / kFrames, kFrames);
    std::printf("  Insert '\\n' @line 10 w/ 1M spans+50k fold: avg = %7.3f ms/op (x%d)\n",
                nl_with_deco_ms / kEditOps, kEditOps);
    std::fflush(stdout);
  }

  // -------------------------------------------------------------------------
  // 5. IME / Char-Index Conversion Overhead
  // -------------------------------------------------------------------------
  std::printf("\n[5] IME / Global UTF-16 Offset Queries (1,000,000 Lines)\n");
  {
    auto doc = open_mapped();
    doc->insertU8Text({10, 0}, "x");

    const double mem_before = CurrentMemoryMB();
    std::size_t char_idx = 0;
    const double pos_to_idx_ms = MeasureMs([&] {
      char_idx = doc->getCharIndexFromPosition({999'000, 5});
    });
    const double mem_mid = CurrentMemoryMB();

    ce::TextPosition pos{};
    const double idx_to_pos_ms = MeasureMs([&] {
      pos = doc->getPositionFromCharIndex(char_idx / 2);
    });
    const double mem_after = CurrentMemoryMB();
    REQUIRE(pos.line > 0);

    std::printf("  PieceTree getCharIndexFromPosition(999k): %8.4f ms | mem_delta = +%6.2f MB (char_idx=%zu)\n",
                pos_to_idx_ms, mem_mid - mem_before, char_idx);
    std::printf("  PieceTree getPositionFromCharIndex(mid) : %8.4f ms | mem_delta = +%6.2f MB (line=%zu, col=%zu)\n",
                idx_to_pos_ms, mem_after - mem_mid, pos.line, pos.column);
    std::fflush(stdout);
  }

  // -------------------------------------------------------------------------
  // 6. Double-Precision Vertical Coordinate Accuracy at Line 999,000
  // -------------------------------------------------------------------------
  std::printf("\n[6] Double-Precision Vertical Scroll Accuracy at Line 999,000\n");
  for (float lh : {20.0F, 21.3F, 28.0F}) {
    auto doc = open_mapped();
    auto measurer = std::make_shared<ConfigurableMeasurer>(lh);
    ce::EditorCore editor(measurer, ce::CoreOptions{});
    editor.setViewport({1280.0F, 800.0F});
    editor.loadDocument(doc);
    const double exact_lh = static_cast<double>(editor.getLayoutMetrics().font_height) * 1.2;
    const double target_y = 999000.0 * exact_lh;
    editor.setScroll(0.0, target_y);
    const double y0 = editor.getScrollMetrics().scroll_y;
    editor.setScroll(0.0, target_y + 1.0);
    const double y1 = editor.getScrollMetrics().scroll_y;
    ce::EditorRenderModel model;
    editor.buildRenderModel(model);
    const int first_vis = model.lines.empty() ? -1 : model.lines.front().line_number;
    std::printf("  line_height = %4.1f px : scroll_y = %12.2f | (y+1.0 - y) = %.6f px | first_vis_line = %d\n",
                lh, y0, y1 - y0, first_vis);
    REQUIRE(y1 - y0 == Catch::Approx(1.0).margin(1e-6));
  }
  std::fflush(stdout);

  // -------------------------------------------------------------------------
  // 7. Full HuxerUI CodeEditor UI Layer (UiTest) on 1,000,000 Lines
  // -------------------------------------------------------------------------
  std::printf("\n[7] Full HuxerUI CodeEditor UI Layer (Document::Open 1M lines)\n");
  {
    const ce::EditorController editor;
    const double mem_before = CurrentMemoryMB();
    const auto open_start = std::chrono::steady_clock::now();
    auto opened = ce::Document::Open(source_file);
    const double open_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - open_start).count();
    const double mem_opened = CurrentMemoryMB();
    REQUIRE(opened.Succeeded());
    const ce::Document file_doc = std::move(opened).Value();
    REQUIRE(file_doc.GetByteLength() == source.size());
    const BenchApp app([&] {
      return ce::CodeEditor(editor, {.document = file_doc});
    });

    UiTest ui(app.app, {.viewport = {1280, 800}});
    const double mount_ms = MeasureMs([&] {
      ui.UpdateWindowLifecycleState(WindowLifecycleState::Active);
      ui.Pump();
    });
    const double mem_mounted = CurrentMemoryMB();
    REQUIRE(editor.GetTotalLineCount() == kLines + 1);

    REQUIRE(ui.FindSemantics(UiSemanticSelector::Role(SemanticRole::TextField)).Exists());

    ui.TapAt({120, 20}, {.device_kind = PointerDeviceKind::Mouse});
    ui.Pump();

    // Measure pure full-doc GetText() cost for reference
    const double get_text_ms = MeasureMs([&] {
      volatile std::size_t sz = editor.GetDocument()->GetText().size();
      (void)sz;
    });

    // Scroll BEFORE adding any DecorationProvider
    constexpr int kUiScrolls = 10;
    double scroll_send_no_prov_ms = 0.0;
    double scroll_pump_no_prov_ms = 0.0;
    for (int i = 0; i < kUiScrolls; ++i) {
      scroll_send_no_prov_ms += MeasureMs([&] { ui.SendScroll({.position = {400, 400}, .delta_y = 60.0F}); });
      scroll_pump_no_prov_ms += MeasureMs([&] { ui.Pump(); });
    }

    // Typing BEFORE adding any DecorationProvider (split InsertText vs Pump)
    constexpr int kUiOps = 5;
    double insert_only_ms = 0.0;
    double pump_after_insert_ms = 0.0;
    for (int i = 0; i < kUiOps; ++i) {
      insert_only_ms += MeasureMs([&] { editor.InsertText("a"); });
      pump_after_insert_ms += MeasureMs([&] { ui.Pump(); });
    }

    auto provider = std::make_shared<NoOpDecorationProvider>();
    editor.AddDecorationProvider(provider);
    ui.Pump();
    double insert_prov_ms = 0.0;
    double pump_prov_ms = 0.0;
    for (int i = 0; i < kUiOps; ++i) {
      insert_prov_ms += MeasureMs([&] { editor.InsertText("b"); });
      pump_prov_ms += MeasureMs([&] { ui.Pump(); });
    }

    double scroll_send_prov_ms = 0.0;
    double scroll_pump_prov_ms = 0.0;
    for (int i = 0; i < kUiScrolls; ++i) {
      scroll_send_prov_ms += MeasureMs([&] { ui.SendScroll({.position = {400, 400}, .delta_y = 60.0F}); });
      scroll_pump_prov_ms += MeasureMs([&] { ui.Pump(); });
    }

    std::printf("  Document::Open (Auto)                    : %8.2f ms | mem_delta = +%6.2f MB\n",
                open_ms, mem_opened - mem_before);
    std::printf("  UI Mount + first Pump                    : %8.2f ms | mem_delta = +%6.2f MB\n",
                mount_ms, mem_mounted - mem_opened);
    std::printf("  Document::GetText() raw cost (51.3 MB)   : %8.2f ms\n", get_text_ms);
    std::printf("  UI SendScroll + Pump (no provider)       : send = %6.2f ms | pump = %6.2f ms | total = %7.2f ms/frame (x%d)\n",
                scroll_send_no_prov_ms / kUiScrolls, scroll_pump_no_prov_ms / kUiScrolls,
                (scroll_send_no_prov_ms + scroll_pump_no_prov_ms) / kUiScrolls, kUiScrolls);
    std::printf("  UI InsertText + Pump (no provider)       : edit = %6.2f ms | pump = %6.2f ms | total = %7.2f ms/key   (x%d)\n",
                insert_only_ms / kUiOps, pump_after_insert_ms / kUiOps,
                (insert_only_ms + pump_after_insert_ms) / kUiOps, kUiOps);
    std::printf("  UI InsertText + Pump (w/ DecoProvider)   : edit = %6.2f ms | pump = %6.2f ms | total = %7.2f ms/key   (x%d, snapshot=%zu B, calls=%zu)\n",
                insert_prov_ms / kUiOps, pump_prov_ms / kUiOps,
                (insert_prov_ms + pump_prov_ms) / kUiOps, kUiOps, provider->last_snapshot_bytes, provider->invocations);
    std::printf("  UI SendScroll + Pump (w/ DecoProvider)   : send = %6.2f ms | pump = %6.2f ms | total = %7.2f ms/frame (x%d)\n",
                scroll_send_prov_ms / kUiScrolls, scroll_pump_prov_ms / kUiScrolls,
                (scroll_send_prov_ms + scroll_pump_prov_ms) / kUiScrolls, kUiScrolls);
    std::fflush(stdout);
  }

  // -------------------------------------------------------------------------
  // 8. 10 MB Single-Line Minified JSON (WrapMode::NONE + WrapMode::CHAR_BREAK)
  // -------------------------------------------------------------------------
  std::printf("\n[8] 10 MB Single-Line Minified JSON\n");
  {
    constexpr std::size_t kTargetBytes = 10 * 1024 * 1024;
    std::string json;
    json.reserve(kTargetBytes + 64);
    json.push_back('[');
    for (std::size_t i = 0; json.size() < kTargetBytes; ++i) {
      if (i > 0) json.push_back(',');
      json += "{\"id\":";
      json += std::to_string(i);
      json += ",\"name\":\"item_value\",\"active\":true}";
    }
    json.push_back(']');

    const double mem_before = CurrentMemoryMB();
    std::shared_ptr<ce::CoreDocument> doc;
    const double load_ms = MeasureMs([&] { doc = std::make_shared<ce::CoreDocument>(json); });
    const double mem_after = CurrentMemoryMB();

    auto measurer = std::make_shared<ConfigurableMeasurer>(20.0F);
    ce::EditorCore editor(measurer, ce::CoreOptions{});
    editor.setViewport({1280.0F, 800.0F});
    ce::EditorRenderModel model;
    const double first_frame_none_ms = MeasureMs([&] {
      editor.loadDocument(doc);
      editor.buildRenderModel(model);
    });
    const auto first_frame_lines = model.lines.size();

    const double pan_mid_ms = MeasureMs([&] {
      editor.setScroll(5'000'000.0 * 8.0, 0.0);
      editor.buildRenderModel(model);
    });

    editor.setCursorPosition({0, 5'000'000});
    constexpr int kJsonEdits = 10;
    const double edit_mid_ms = MeasureMs([&] {
      for (int i = 0; i < kJsonEdits; ++i) {
        editor.insertText("x");
        editor.buildRenderModel(model);
      }
    });

    editor.setWrapMode(ce::WrapMode::CHAR_BREAK);
    editor.setScroll(0.0, 0.0);
    const double first_frame_wrap_ms = MeasureMs([&] {
      editor.buildRenderModel(model);
    });
    const auto first_frame_rows = model.lines.size();

    constexpr int kWrapScrolls = 10;
    const double wrap_scroll_ms = MeasureMs([&] {
      for (int i = 1; i <= kWrapScrolls; ++i) {
        editor.setScroll(0.0, 200'000.0 + static_cast<double>(i) * 40.0);
        editor.buildRenderModel(model);
      }
    });

    // Populate dual-layer spans (4,700 SYNTAX + 700 OVERLAY across cols 0..16384, matching SweetLine v2 + brackets)
    ce::Vector<ce::StyleSpan> syntax_spans;
    syntax_spans.reserve(4700);
    for (uint32_t c = 0; c < 16'384 && syntax_spans.size() < 4700; c += 3) {
      syntax_spans.push_back({c, 2, (c % 9 == 0) ? 1U : 2U});
    }
    ce::Vector<ce::StyleSpan> overlay_spans;
    overlay_spans.reserve(700);
    for (uint32_t c = 0; c < 16'384 && overlay_spans.size() < 700; c += 23) {
      overlay_spans.push_back({c, 1, 3});
    }
    editor.registerTextStyle(1, {static_cast<int32_t>(0xFF569CD6U), 0, ce::FONT_STYLE_NORMAL});
    editor.registerTextStyle(2, {static_cast<int32_t>(0xFFCE9178U), 0, ce::FONT_STYLE_NORMAL});
    editor.registerTextStyle(3, {static_cast<int32_t>(0xFFFFD700U), 0, ce::FONT_STYLE_BOLD});
    editor.setLineSpans(0, ce::SpanLayer::SYNTAX, std::move(syntax_spans));
    editor.setLineSpans(0, ce::SpanLayer::OVERLAY, std::move(overlay_spans));

    editor.setScroll(0.0, 0.0);
    const double first_frame_wrap_spans_ms = MeasureMs([&] {
      editor.buildRenderModel(model);
    });

    const double wrap_spans_scroll_top_ms = MeasureMs([&] {
      for (int i = 1; i <= kWrapScrolls; ++i) {
        editor.setScroll(0.0, static_cast<double>(i) * 400.0);
        editor.buildRenderModel(model);
      }
    });

    const double wrap_spans_scroll_mid_ms = MeasureMs([&] {
      for (int i = 1; i <= kWrapScrolls; ++i) {
        editor.setScroll(0.0, 200'000.0 + static_cast<double>(i) * 400.0);
        editor.buildRenderModel(model);
      }
    });

    std::printf("  10 MB single-line load (%.2f MB)        : %8.2f ms | mem_delta = +%6.2f MB\n",
                static_cast<double>(json.size()) / (1024.0 * 1024.0), load_ms, mem_after - mem_before);
    std::printf("  WrapMode::NONE first frame              : %8.3f ms (lines=%zu)\n",
                first_frame_none_ms, first_frame_lines);
    std::printf("  WrapMode::NONE pan to col 5,000,000     : %8.3f ms\n", pan_mid_ms);
    std::printf("  WrapMode::NONE insert 'x' @col 5M+frame : avg = %7.3f ms/op (x%d)\n",
                edit_mid_ms / kJsonEdits, kJsonEdits);
    std::printf("  WrapMode::CHAR_BREAK first frame        : %8.3f ms (vis_rows=%zu)\n",
                first_frame_wrap_ms, first_frame_rows);
    std::printf("  WrapMode::CHAR_BREAK scroll @y=200k     : avg = %7.3f ms/frame (x%d)\n",
                wrap_scroll_ms / kWrapScrolls, kWrapScrolls);
    std::printf("  WrapMode::CHAR_BREAK w/ 2-layer spans   : first = %6.3f ms | @top = %6.3f ms | @y=200k = %6.3f ms\n",
                first_frame_wrap_spans_ms, wrap_spans_scroll_top_ms / kWrapScrolls,
                wrap_spans_scroll_mid_ms / kWrapScrolls);
    std::fflush(stdout);
  }

  std::printf("========================================================================\n\n");
  std::fflush(stdout);
}
