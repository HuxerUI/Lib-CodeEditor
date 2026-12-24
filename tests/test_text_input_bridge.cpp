#include <catch2/catch_amalgamated.hpp>

#include "codeeditor/text_input_bridge.h"
#include "core/document.h"
#include "core/editor_core.h"
#include "core/utility.h"

#include <chrono>
#include <limits>
#include <memory>
#include <string>
#include <vector>

namespace {

using namespace huxerui;
namespace ce = huxerui::codeeditor;

class StubMeasurer final : public ce::CoreTextMeasurer {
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

struct BridgeHarness {
  std::shared_ptr<StubMeasurer> measurer = std::make_shared<StubMeasurer>();
  std::shared_ptr<ce::EditorCore> core = std::make_shared<ce::EditorCore>(measurer, ce::CoreOptions{});
  std::shared_ptr<ce::CoreDocument> document;
  std::shared_ptr<ce::detail::TextInputBridge> bridge;
  ce::EditorRenderModel model;

  explicit BridgeHarness(std::string text) {
    document = std::make_shared<ce::CoreDocument>(std::move(text));
    core->setViewport({640.0F, 480.0F});
    core->loadDocument(document);
    core->buildRenderModel(model);
    bridge = std::make_shared<ce::detail::TextInputBridge>(
        core, document,
        [](const ce::EditorActionResult&) {},
        [](const KeyEvent&) { return false; },
        [](Point) -> std::optional<std::pair<ce::TextPosition, ce::CaretAffinity>> { return std::nullopt; },
        [](const ce::TextRange&) { return std::vector<Rect>{}; });
  }
};

std::string BuildLargeCodeDocument(std::size_t line_count) {
  std::string out;
  out.reserve(line_count * 44);
  for (std::size_t i = 0; i < line_count; ++i) {
    out += "int line_";
    out += std::to_string(i);
    out += " = compute_value(alpha, beta);\n";
  }
  return out;
}

}  // namespace

TEST_CASE("TextInputBridge bounds oversized IME context queries while keeping small queries exact", "[ui][ime][large]") {
  // 1. Small documents still return complete text when queried with INT32_MAX (e.g. Android getExtractedText).
  {
    BridgeHarness small("hello world\nsecond line");
    const auto state = small.bridge->BeginTextInput(1);
    REQUIRE(state.session_id == 1);

    const auto full = small.bridge->QueryTextInputContext(1, 0, std::numeric_limits<std::int32_t>::max());
    REQUIRE(full.result_code == TextInputResultCode::Ok);
    REQUIRE(full.slice_start == 0);
    REQUIRE(full.total_length == 23);
    REQUIRE(full.text == "hello world\nsecond line");

    // Validation semantics remain unchanged for stale sessions and out-of-bounds offsets.
    REQUIRE(small.bridge->QueryTextInputContext(99, 0, 10).result_code == TextInputResultCode::SessionMismatch);
    REQUIRE(small.bridge->QueryTextInputContext(1, -1, 10).result_code == TextInputResultCode::Rejected);
    REQUIRE(small.bridge->QueryTextInputContext(1, 0, -1).result_code == TextInputResultCode::Rejected);
    REQUIRE(small.bridge->QueryTextInputContext(1, 24, 1).result_code == TextInputResultCode::Rejected);
  }

  // 2. Large document (~100K lines, ~4.5 MB): simulate Android getExtractedText(0, INT_MAX) and
  //    getCursorCapsMode(0, selStart) at caret line 50,000.
  // Each byte of this ASCII fixture corresponds to one logical UTF-16 unit.
  const auto reference = BuildLargeCodeDocument(100'000);
  BridgeHarness large(reference);
  const auto total_u16 = static_cast<TextOffset>(reference.size());
  REQUIRE(total_u16 > 4'000'000);

  large.core->setCursorPosition({50'000, 10});
  const auto begin = large.bridge->BeginTextInput(7);
  const TextOffset caret = begin.selection.active;
  REQUIRE(caret == static_cast<TextOffset>(reference.find("int line_50000 ") + 10));
  REQUIRE(caret > 2'000'000);

  // Android getExtractedText(0, INT32_MAX): must return a bounded caret-centered window in sub-millisecond time.
  const auto t0 = std::chrono::steady_clock::now();
  const auto extracted = large.bridge->QueryTextInputContext(7, 0, std::numeric_limits<std::int32_t>::max());
  const auto elapsed_extracted_ms =
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  REQUIRE(extracted.result_code == TextInputResultCode::Ok);
  REQUIRE(extracted.total_length == total_u16);
  const auto extracted_u16 = static_cast<TextOffset>(ce::StrUtil::utf16Length(extracted.text));
  REQUIRE(extracted_u16 == 8192);
  REQUIRE(extracted.slice_start > 0);
  REQUIRE(extracted.slice_start <= caret);
  REQUIRE(caret <= extracted.slice_start + extracted_u16);
  REQUIRE(extracted.selection.active == caret);
  REQUIRE(elapsed_extracted_ms < 50.0);

  REQUIRE(extracted.text == reference.substr(extracted.slice_start, 8192));

  // Android getCursorCapsMode(0, selStart): must clamp to a bounded suffix immediately before the caret.
  const auto t1 = std::chrono::steady_clock::now();
  const auto caps_prefix = large.bridge->QueryTextInputContext(7, 0, caret);
  const auto elapsed_caps_ms =
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t1).count();
  REQUIRE(caps_prefix.result_code == TextInputResultCode::Ok);
  const auto caps_u16 = static_cast<TextOffset>(ce::StrUtil::utf16Length(caps_prefix.text));
  REQUIRE(caps_u16 == 8192);
  REQUIRE(caps_prefix.slice_start + caps_u16 == caret);
  REQUIRE(caps_prefix.text == reference.substr(caret - 8192, 8192));
  REQUIRE(elapsed_caps_ms < 50.0);

  // Regular small surrounding queries (getTextBeforeCursor / getTextAfterCursor) stay exact.
  const auto before = large.bridge->QueryTextInputContext(7, caret - 64, 64);
  REQUIRE(before.result_code == TextInputResultCode::Ok);
  REQUIRE(before.slice_start == caret - 64);
  REQUIRE(before.text == reference.substr(caret - 64, 64));
  REQUIRE(static_cast<TextOffset>(ce::StrUtil::utf16Length(before.text)) == 64);

  const auto after = large.bridge->QueryTextInputContext(7, caret, 64);
  REQUIRE(after.result_code == TextInputResultCode::Ok);
  REQUIRE(after.slice_start == caret);
  REQUIRE(after.text == reference.substr(caret, 64));
  REQUIRE(static_cast<TextOffset>(ce::StrUtil::utf16Length(after.text)) == 64);

  // Caret at document start with getExtractedText(0, INT32_MAX) returns leading [0, 8192).
  large.core->setCursorPosition({0, 5});
  const auto leading = large.bridge->QueryTextInputContext(7, 0, std::numeric_limits<std::int32_t>::max());
  REQUIRE(leading.result_code == TextInputResultCode::Ok);
  REQUIRE(leading.slice_start == 0);
  REQUIRE(leading.text == reference.substr(0, 8192));
  REQUIRE(static_cast<TextOffset>(ce::StrUtil::utf16Length(leading.text)) == 8192);

  // Select All over the entire 4.5 MB document still returns a bounded slice containing the active caret.
  large.core->selectAll();
  const auto all_sel = large.bridge->QueryTextInputContext(7, 0, std::numeric_limits<std::int32_t>::max());
  REQUIRE(all_sel.result_code == TextInputResultCode::Ok);
  const auto all_sel_u16 = static_cast<TextOffset>(ce::StrUtil::utf16Length(all_sel.text));
  REQUIRE(all_sel_u16 == 8192);
  REQUIRE(all_sel.selection.active == total_u16);
  REQUIRE(all_sel.text == reference.substr(reference.size() - 8192));
  REQUIRE(all_sel.slice_start <= all_sel.selection.active);
  REQUIRE(all_sel.selection.active <= all_sel.slice_start + all_sel_u16);
}

TEST_CASE("TextInputBridge preserves surrogate boundaries and avoids full-line decode on ultra-long lines",
          "[ui][ime][unicode][large]") {
  // 1. Document of 6,000 four-byte emoji (12,000 UTF-16 code units > 8,192 cap).
  std::string emojis;
  emojis.reserve(6'000 * 4);
  for (std::size_t i = 0; i < 6'000; ++i) {
    emojis += "\xF0\x9F\x98\x80";  // U+1F600
  }
  BridgeHarness emoji_doc(std::move(emojis));
  emoji_doc.core->setCursorPosition({0, 6'000});  // middle of document
  emoji_doc.bridge->BeginTextInput(3);

  const auto ctx = emoji_doc.bridge->QueryTextInputContext(3, 0, std::numeric_limits<std::int32_t>::max());
  REQUIRE(ctx.result_code == TextInputResultCode::Ok);
  REQUIRE(ctx.total_length == 12'000);
  REQUIRE(ctx.slice_start % 2 == 0);
  const auto ctx_u16 = static_cast<TextOffset>(ce::StrUtil::utf16Length(ctx.text));
  REQUIRE(ctx_u16 > 0);
  REQUIRE(ctx_u16 <= 8192);
  REQUIRE(ctx_u16 % 2 == 0);
  REQUIRE(ctx.slice_start + ctx_u16 <= ctx.total_length);

  // 2. 2 MB single line with one emoji at offset 1,000,000: QueryTextInputGeometry must reject a split
  //    surrogate and resolve valid offsets in O(log N) without decoding the full 2 MB line.
  std::string mega_line(2'000'000, 'a');
  mega_line.replace(1'000'000, 4, "\xF0\x9F\x98\x80");
  BridgeHarness mega(std::move(mega_line));
  mega.core->gotoPosition(0, 1'000'002);
  mega.core->buildRenderModel(mega.model);
  mega.bridge->BeginTextInput(5);

  const auto t0 = std::chrono::steady_clock::now();
  const auto split_geom = mega.bridge->QueryTextInputGeometry(5, {1'000'001, 1'000'001});
  const auto valid_geom = mega.bridge->QueryTextInputGeometry(5, {1'000'002, 1'000'002});
  const auto elapsed_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();

  REQUIRE(split_geom.result_code == TextInputResultCode::Rejected);
  REQUIRE(valid_geom.result_code == TextInputResultCode::Ok);
  REQUIRE(valid_geom.caret.height > 0.0F);
  REQUIRE(elapsed_ms < 50.0);
}

TEST_CASE("TextInputBridge synchronizes linked editing across composition, commit, cancel, and surrounding delete",
          "[ui][ime][linked_editing]") {
  BridgeHarness harness("");
  REQUIRE(harness.core->insertSnippet("let ${1:val} = ${1:val} + ${2:num}; $0").handled);
  REQUIRE(harness.core->isInLinkedEditing());
  REQUIRE(harness.document->getU8Text() == "let val = val + num; ");

  const auto state = harness.bridge->BeginTextInput(11);
  REQUIRE(state.session_id == 11);
  REQUIRE(state.selection == TextSelection{4, 7});

  // 1) Live composition updates synchronize every mirror and expose composition range through TextInputBridge.
  const auto comp_res = harness.bridge->ApplyTextInput({
      11,
      {TextInputCommand{.kind = TextInputCommandKind::UpdateComposition, .text = "tmp"}},
  });
  REQUIRE(comp_res.result_code == TextInputResultCode::Ok);
  REQUIRE(harness.core->hasComposition());
  REQUIRE(harness.core->isInLinkedEditing());
  REQUIRE(harness.document->getU8Text() == "let tmp = tmp + num; ");
  REQUIRE(harness.bridge->State().composition == huxerui::TextRange{4, 7});

  // 2) CancelComposition rolls back every mirror and keeps linked editing active.
  const auto cancel_res = harness.bridge->ApplyTextInput({
      11,
      {TextInputCommand{.kind = TextInputCommandKind::CancelComposition}},
  });
  REQUIRE(cancel_res.result_code == TextInputResultCode::Ok);
  REQUIRE_FALSE(harness.core->hasComposition());
  REQUIRE(harness.core->isInLinkedEditing());
  REQUIRE(harness.document->getU8Text() == "let val = val + num; ");
  REQUIRE_FALSE(harness.bridge->State().composition.has_value());

  // 3) Composition + CommitText updates all mirrors and keeps linked editing active for follow-up DeleteSurrounding.
  REQUIRE(harness.bridge->ApplyTextInput({
      11,
      {TextInputCommand{.kind = TextInputCommandKind::UpdateComposition, .text = "cou"}},
  }).result_code == TextInputResultCode::Ok);
  const auto commit_res = harness.bridge->ApplyTextInput({
      11,
      {TextInputCommand{.kind = TextInputCommandKind::CommitText, .text = "count"}},
  });
  REQUIRE(commit_res.result_code == TextInputResultCode::Ok);
  REQUIRE_FALSE(harness.core->hasComposition());
  REQUIRE(harness.core->isInLinkedEditing());
  REQUIRE(harness.document->getU8Text() == "let count = count + num; ");
  REQUIRE(harness.bridge->State().selection == TextSelection{9, 9});

  // 4) DeleteSurrounding inside primary range deletes symmetrically across all mirrors.
  const auto del_res = harness.bridge->ApplyTextInput({
      11,
      {TextInputCommand{.kind = TextInputCommandKind::DeleteSurrounding, .delete_before = 2}},
  });
  REQUIRE(del_res.result_code == TextInputResultCode::Ok);
  REQUIRE(harness.core->isInLinkedEditing());
  REQUIRE(harness.document->getU8Text() == "let cou = cou + num; ");

  const auto ctx = harness.bridge->QueryTextInputContext(11, 0, 128);
  REQUIRE(ctx.result_code == TextInputResultCode::Ok);
  REQUIRE(ctx.text == "let cou = cou + num; ");
  REQUIRE(ctx.selection == TextSelection{7, 7});

  // 5) Direct CommitText outside the primary range cancels linked editing while applying the text cleanly.
  const auto outside_res = harness.bridge->ApplyTextInput({
      11,
      {
          TextInputCommand{.kind = TextInputCommandKind::SetSelection, .selection_after = TextSelection{0, 3}},
          TextInputCommand{.kind = TextInputCommandKind::CommitText, .text = "var"},
      },
  });
  REQUIRE(outside_res.result_code == TextInputResultCode::Ok);
  REQUIRE_FALSE(harness.core->isInLinkedEditing());
  REQUIRE(harness.document->getU8Text() == "var cou = cou + num; ");
}

TEST_CASE("TextInputBridge sanitizes ill-formed UTF-8 and NUL bytes while preserving UTF-16 alignment",
          "[ui][ime][unicode]") {
  const std::string raw = std::string("hi") + std::string("\0", 1) + "\xFF\xFE\x80\xE4\xB8" + "\xF0\x9F\x99\x82" + "!";
  BridgeHarness harness(raw);
  const auto expected_u16 = static_cast<TextOffset>(ce::StrUtil::utf16Length(raw));
  const auto state = harness.bridge->BeginTextInput(19);
  REQUIRE(state.session_id == 19);

  const auto ctx = harness.bridge->QueryTextInputContext(19, 0, expected_u16);
  REQUIRE(ctx.result_code == TextInputResultCode::Ok);
  REQUIRE(ctx.slice_start == 0);
  REQUIRE(ctx.total_length == expected_u16);
  REQUIRE(ce::StrUtil::isValidUTF8(ctx.text, false));
  REQUIRE(ctx.text.find('\0') == std::string::npos);
  REQUIRE(static_cast<TextOffset>(ce::StrUtil::utf16Length(ctx.text)) == expected_u16);
  REQUIRE(ctx.text.find("\xF0\x9F\x99\x82") != std::string::npos);
}
