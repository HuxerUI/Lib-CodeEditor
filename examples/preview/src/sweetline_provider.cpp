#include "sweetline_provider.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <limits>
#include <optional>
#include <stop_token>
#include <string_view>

#include <sweetline/sweetline.h>

namespace demo {
namespace {

namespace ce = huxerui::codeeditor;
namespace sl = sweetline;

constexpr std::uint32_t kMaxFullFoldLines = 25000;
constexpr std::uint32_t kDefaultReadColumnCap = 24576;

void RegisterEngineStyles(sl::Engine& engine) {
  const auto bind = [&engine](const char* key, ce::EditorStyle style) {
    engine.registerStyle(key, static_cast<int32_t>(style));
  };
  bind("keyword", ce::EditorStyle::Keyword);
  bind("type", ce::EditorStyle::Type);
  bind("class", ce::EditorStyle::Class);
  bind("method", ce::EditorStyle::Function);
  bind("function", ce::EditorStyle::Function);
  bind("variable", ce::EditorStyle::Variable);
  bind("field", ce::EditorStyle::Variable);
  bind("string", ce::EditorStyle::String);
  bind("number", ce::EditorStyle::Number);
  bind("comment", ce::EditorStyle::Comment);
  bind("preprocessor", ce::EditorStyle::Preprocessor);
  bind("macro", ce::EditorStyle::Preprocessor);
  bind("builtin", ce::EditorStyle::Builtin);
  bind("punctuation", ce::EditorStyle::Punctuation);
  bind("annotation", ce::EditorStyle::Annotation);
  bind("url", ce::EditorStyle::Url);
}

std::uint32_t CountLineBreaks(std::string_view text) {
  std::uint32_t breaks = 0;
  for (std::size_t i = 0; i < text.size(); ++i) {
    if (text[i] == '\r') {
      ++breaks;
      if (i + 1 < text.size() && text[i + 1] == '\n') {
        ++i;
      }
    } else if (text[i] == '\n') {
      ++breaks;
    }
  }
  return breaks;
}

std::size_t FindIgnoreCase(std::string_view hay, std::string_view sub) {
  if (sub.empty() || hay.size() < sub.size()) {
    return std::string_view::npos;
  }
  for (std::size_t index = 0; index + sub.size() <= hay.size(); ++index) {
    bool matched = true;
    for (std::size_t offset = 0; offset < sub.size(); ++offset) {
      const unsigned char left = static_cast<unsigned char>(hay[index + offset]);
      const unsigned char right = static_cast<unsigned char>(sub[offset]);
      if (std::tolower(left) != std::tolower(right)) {
        matched = false;
        break;
      }
    }
    if (matched) {
      return index;
    }
  }
  return std::string_view::npos;
}

int32_t HexNibble(char ch) {
  if (ch >= '0' && ch <= '9') return ch - '0';
  if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
  if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
  return -1;
}

// Parses #RGB, #RRGGBB, "#RGB", "#RRGGBB", or 0xAARRGGBB literals into 0xAARRGGBB.
bool ParseColorLiteral(std::string_view literal, int32_t& value) {
  if (literal.size() >= 2 &&
      ((literal.front() == '"' && literal.back() == '"') || (literal.front() == '\'' && literal.back() == '\''))) {
    literal = literal.substr(1, literal.size() - 2);
  }
  if (literal.size() == 10 && literal[0] == '0' && (literal[1] == 'x' || literal[1] == 'X')) {
    std::uint32_t argb = 0;
    for (std::size_t i = 2; i < 10; ++i) {
      const int32_t nibble = HexNibble(literal[i]);
      if (nibble < 0) return false;
      argb = (argb << 4) | static_cast<std::uint32_t>(nibble);
    }
    if ((argb & 0xFF000000u) == 0u) return false;
    value = static_cast<int32_t>(argb);
    return true;
  }
  if (literal.size() < 4 || literal.front() != '#') {
    return false;
  }
  const std::string_view digits = literal.substr(1);
  std::uint32_t rgb = 0;
  if (digits.size() == 3) {
    for (const char ch : digits) {
      const int32_t nibble = HexNibble(ch);
      if (nibble < 0) return false;
      rgb = (rgb << 8) | static_cast<std::uint32_t>((nibble << 4) | nibble);
    }
    value = static_cast<int32_t>(0xFF000000u | rgb);
    return true;
  }
  if (digits.size() == 6) {
    for (const char ch : digits) {
      const int32_t nibble = HexNibble(ch);
      if (nibble < 0) return false;
      rgb = (rgb << 4) | static_cast<std::uint32_t>(nibble);
    }
    value = static_cast<int32_t>(0xFF000000u | rgb);
    return true;
  }
  return false;
}

// Monotonic UTF-16 code-unit cursor over a UTF-8 line for O(L) token slicing.
struct Utf16LineCursor {
  std::string text;
  std::size_t byte_pos = 0;
  std::uint32_t u16_pos = 0;
  bool is_ascii = true;

  explicit Utf16LineCursor(std::string line) : text(std::move(line)) {
    for (const unsigned char ch : text) {
      if (ch >= 0x80u) {
        is_ascii = false;
        break;
      }
    }
  }

  std::size_t AdvanceToU16(std::uint32_t target_u16) {
    if (is_ascii) {
      return std::min<std::size_t>(target_u16, text.size());
    }
    if (target_u16 < u16_pos) {
      byte_pos = 0;
      u16_pos = 0;
    }
    while (byte_pos < text.size() && u16_pos < target_u16) {
      const unsigned char b0 = static_cast<unsigned char>(text[byte_pos]);
      if (b0 < 0x80u) {
        byte_pos += 1;
        u16_pos += 1;
      } else if ((b0 & 0xE0u) == 0xC0u) {
        byte_pos = std::min(text.size(), byte_pos + 2);
        u16_pos += 1;
      } else if ((b0 & 0xF0u) == 0xE0u) {
        byte_pos = std::min(text.size(), byte_pos + 3);
        u16_pos += 1;
      } else if ((b0 & 0xF8u) == 0xF0u) {
        byte_pos = std::min(text.size(), byte_pos + 4);
        u16_pos += 2;
      } else {
        byte_pos += 1;
        u16_pos += 1;
      }
    }
    return byte_pos;
  }

  std::string_view Slice(std::uint32_t start_u16, std::uint32_t length_u16) {
    if (length_u16 == 0 || text.empty()) {
      return {};
    }
    const std::size_t begin_byte = AdvanceToU16(start_u16);
    const std::size_t end_byte = AdvanceToU16(start_u16 + length_u16);
    if (begin_byte >= end_byte || end_byte > text.size()) {
      return {};
    }
    return std::string_view(text).substr(begin_byte, end_byte - begin_byte);
  }
};

// Zero-copy adapter backed directly by CodeEditor's O(1) COW DocumentSnapshot.
class SnapshotLineSource final : public sl::LineSource {
 public:
  explicit SnapshotLineSource(std::uint32_t max_read_columns) : max_read_columns_(max_read_columns) {}

  void SetSnapshot(ce::DocumentSnapshot snapshot) {
    snapshot_ = std::move(snapshot);
    line_count_ = static_cast<std::uint32_t>(
        std::min<std::size_t>(snapshot_.IsValid() ? snapshot_.GetLineCount() : 0,
                              std::numeric_limits<std::uint32_t>::max()));
  }

  const ce::DocumentSnapshot& Snapshot() const { return snapshot_; }

  std::uint32_t lineCount() const override { return line_count_; }

  bool readLine(std::uint32_t line, std::string_view& out_view, sl::U8String& scratch) const override {
    if (line >= line_count_ || !snapshot_.IsValid()) {
      return false;
    }
    if (max_read_columns_ > 0 && snapshot_.GetLineColumns(line) > max_read_columns_) {
      scratch = snapshot_.GetLineSlice(line, 0, max_read_columns_);
    } else {
      scratch = snapshot_.GetLineText(line);
    }
    out_view = scratch;
    return true;
  }

 private:
  ce::DocumentSnapshot snapshot_;
  std::uint32_t line_count_ = 0;
  std::uint32_t max_read_columns_ = kDefaultReadColumnCap;
};

ce::LineDecorations<ce::StyleSpan> ExtractSyntaxSpans(const sl::HighlightResult& highlight) {
  ce::LineDecorations<ce::StyleSpan> out;
  for (std::size_t rel = 0; rel < highlight.lines.size(); ++rel) {
    const auto tokens = highlight.tokensOfLine(rel);
    if (tokens.empty()) {
      continue;
    }
    std::vector<ce::StyleSpan> spans;
    spans.reserve(tokens.size());
    for (const sl::Token& token : tokens) {
      if (token.style_id == 0 || token.length == 0) {
        continue;
      }
      spans.push_back({token.start, token.length, static_cast<std::uint32_t>(token.style_id)});
    }
    if (!spans.empty()) {
      out.emplace(static_cast<std::size_t>(highlight.start_line) + rel, std::move(spans));
    }
  }
  return out;
}

SyntaxTruncationStatus ExtractTruncationStatus(const sl::HighlightResult& highlight, std::uint32_t limit_bytes) {
  SyntaxTruncationStatus status;
  status.limit_bytes = limit_bytes;
  for (std::size_t rel = 0; rel < highlight.lines.size(); ++rel) {
    if (highlight.lines[rel].isTruncated()) {
      if (!status.truncated) {
        status.truncated = true;
        status.first_line = static_cast<std::size_t>(highlight.start_line) + rel;
      }
      ++status.truncated_lines;
    }
  }
  return status;
}

std::vector<ce::IndentGuide> ExtractIndentGuides(const sl::IndentGuideResult& guides) {
  std::vector<ce::IndentGuide> out;
  out.reserve(guides.guide_lines.size());
  for (const sl::IndentGuideLine& guide : guides.guide_lines) {
    if (guide.start_line < 0 || guide.end_line < guide.start_line) {
      continue;
    }
    const auto column = static_cast<std::size_t>(std::max(0, guide.column));
    out.push_back({{static_cast<std::size_t>(guide.start_line), column},
                   {static_cast<std::size_t>(guide.end_line), column}});
  }
  return out;
}

void AddShowcaseGuides(const ce::DecorationContext& context, ce::DecorationResult& result) {
  result.bracket_guides.mode = ce::ApplyMode::ReplaceAll;
  result.flow_guides.mode = ce::ApplyMode::ReplaceAll;
  result.separator_guides.mode = ce::ApplyMode::ReplaceAll;
  std::optional<ce::BracketGuide> branches;
  std::optional<ce::TextPosition> loop;
  const auto range = context.requested_line_range;
  for (auto line = range.start; line <= range.end; ++line) {
    const auto text = context.document.GetLineSlice(line, 0, 96);
    if (text == "// Frame statistics" || text == "// Rendering") {
      result.separator_guides.values.push_back(
          {line, ce::SeparatorStyle::DOUBLE, 13, static_cast<std::uint32_t>(text.size())});
    }

    const auto column = text.find_first_not_of(" \t");
    if (column == std::string::npos) continue;
    const auto code = std::string_view(text).substr(column);
    const ce::TextPosition position{static_cast<std::size_t>(line), column};
    if (branches && column <= branches->parent.column) {
      if (column == branches->parent.column && code == "}" && !branches->children.empty()) {
        branches->end = position;
        // The bracket guide already draws the vertical line for this block.
        std::erase_if(result.indent_guides.values, [&](const ce::IndentGuide& guide) {
          return guide.start == branches->parent && guide.end == branches->end;
        });
        result.bracket_guides.values.push_back(std::move(*branches));
      }
      branches.reset();
    }
    if (code.starts_with("switch (") && code.ends_with('{')) {
      branches.emplace().parent = position;
    } else if (branches && ((code.starts_with("case ") && code.ends_with(':')) || code == "default:")) {
      branches->children.push_back(position);
    }

    if (loop && column <= loop->column) loop.reset();
    if (code.starts_with("for (")) {
      loop = position;
    } else if (loop && code == "continue;") {
      // Both ends share the loop's indentation, with the arrow pointing back to the header.
      result.flow_guides.values.push_back({*loop, {position.line, loop->column}});
    }
  }
}

std::vector<ce::FoldRegion> ExtractFoldRegions(const sl::IndentGuideResult& guides) {
  std::vector<ce::FoldRegion> out;
  out.reserve(guides.guide_lines.size());
  for (const sl::IndentGuideLine& guide : guides.guide_lines) {
    if (guide.start_line >= 0 && guide.end_line > guide.start_line) {
      out.push_back({static_cast<std::size_t>(guide.start_line), static_cast<std::size_t>(guide.end_line)});
    }
  }
  return out;
}

}  // namespace

struct SweetLineDecorationProvider::Analysis {
  std::string syntax_json;
  bool showcase_guides = false;
  SweetLineProviderOptions options;
  std::atomic<bool> syntax_enabled{true};
  std::unique_ptr<sl::Engine> engine;
  sl::SharedPtr<const sl::Syntax> syntax;
  sl::SharedPtr<SnapshotLineSource> source;
  sl::UniquePtr<sl::Analyzer> analyzer;
  sl::HighlightResult highlight_buf;
  sl::IndentGuideResult indent_buf;
  sl::IndentGuideResult fold_buf;
  sl::BracketResult bracket_buf;
  std::uint64_t document_generation = 0;
  std::optional<std::uint64_t> revision;
  std::optional<std::vector<ce::FoldRegion>> cached_full_folds;

  std::optional<SyntaxTruncationStatus> AnalyzeAndPublish(
      const ce::DecorationContext& context, const ce::DecorationReceiver& receiver,
      const std::vector<std::pair<std::size_t, std::string>>& extra_gutter_icons, std::stop_token stop = {});
};

SweetLineDecorationProvider::SweetLineDecorationProvider(std::string syntax_json, std::string document_key,
                                                         GutterIconSource gutter_icons,
                                                         SweetLineProviderOptions options,
                                                         TruncationCallback on_truncation_changed)
    : analysis_(std::make_shared<Analysis>()),
      gutter_icons_(std::move(gutter_icons)),
      on_truncation_changed_(std::move(on_truncation_changed)) {
  analysis_->syntax_json = std::move(syntax_json);
  analysis_->showcase_guides = options.enable_rich_decorations && document_key == "showcase.cpp";
  analysis_->options = options;
  analysis_->syntax_enabled.store(options.enable_syntax, std::memory_order_relaxed);
}

void SweetLineDecorationProvider::SetSyntaxEnabled(bool enabled) {
  analysis_->syntax_enabled.store(enabled, std::memory_order_relaxed);
  if (!enabled && last_truncation_.truncated) {
    last_truncation_ = SyntaxTruncationStatus{false, 0, 0, analysis_->options.max_line_bytes};
    if (on_truncation_changed_) {
      on_truncation_changed_(last_truncation_);
    }
  }
}

void SweetLineDecorationProvider::SetTruncationCallback(TruncationCallback callback) {
  on_truncation_changed_ = std::move(callback);
}

std::set<ce::DecorationType> SweetLineDecorationProvider::GetCapabilities() const {
  using Type = ce::DecorationType;
  if (analysis_->syntax_json.empty()) {
    return {Type::GutterIcon};
  }
  if (!analysis_->options.enable_rich_decorations) {
    return {Type::SyntaxHighlight, Type::IndentGuide, Type::FoldRegion, Type::OverlayHighlight, Type::GutterIcon};
  }
  std::set<Type> types{Type::SyntaxHighlight, Type::OverlayHighlight, Type::IndentGuide, Type::FoldRegion,
                       Type::DocumentHighlight, Type::Diagnostic, Type::InlayHint, Type::CodeLens, Type::Link,
                       Type::GutterIcon};
  if (analysis_->showcase_guides) {
    types.insert(Type::BracketGuide);
    types.insert(Type::FlowGuide);
    types.insert(Type::SeparatorGuide);
  }
  return types;
}

std::optional<SyntaxTruncationStatus> SweetLineDecorationProvider::Analysis::AnalyzeAndPublish(
    const ce::DecorationContext& context, const ce::DecorationReceiver& receiver,
    const std::vector<std::pair<std::size_t, std::string>>& extra_gutter_icons, std::stop_token stop) {
  if (stop.stop_requested() || receiver.IsCancelled() || !context.document.IsValid() ||
      context.visible_line_range.isEmpty()) {
    return std::nullopt;
  }

  // Plain-text or syntax-disabled mode: clear syntax families and keep breakpoints.
  if (!syntax_enabled.load(std::memory_order_relaxed) || syntax_json.empty()) {
    ce::DecorationResult minimal;
    minimal.syntax_spans.mode = ce::ApplyMode::ReplaceAll;
    minimal.overlay_spans.mode = ce::ApplyMode::ReplaceAll;
    minimal.indent_guides.mode = ce::ApplyMode::ReplaceAll;
    minimal.bracket_guides.mode = ce::ApplyMode::ReplaceAll;
    minimal.flow_guides.mode = ce::ApplyMode::ReplaceAll;
    minimal.separator_guides.mode = ce::ApplyMode::ReplaceAll;
    minimal.fold_regions.mode = ce::ApplyMode::ReplaceAll;
    minimal.document_highlights.mode = ce::ApplyMode::ReplaceAll;
    minimal.inlay_hints.mode = ce::ApplyMode::ReplaceAll;
    minimal.diagnostics.mode = ce::ApplyMode::ReplaceAll;
    minimal.code_lens_items.mode = ce::ApplyMode::ReplaceAll;
    minimal.links.mode = ce::ApplyMode::ReplaceAll;
    minimal.gutter_icons.mode = ce::ApplyMode::ReplaceRange;
    for (const auto& [line, icon] : extra_gutter_icons) {
      minimal.gutter_icons.values[line].push_back(ce::GutterIcon{icon});
    }
    receiver.Accept(std::move(minimal));
    return SyntaxTruncationStatus{false, 0, 0, options.max_line_bytes};
  }

  std::atomic<bool> cancelled{stop.stop_requested() || receiver.IsCancelled()};
  std::stop_callback stop_cb(stop, [&cancelled] { cancelled.store(true, std::memory_order_relaxed); });
  const auto is_cancelled = [&] {
    if (cancelled.load(std::memory_order_relaxed) || receiver.IsCancelled()) {
      cancelled.store(true, std::memory_order_relaxed);
      return true;
    }
    return false;
  };

  if (!engine) {
    auto next = std::make_unique<sl::Engine>();
    RegisterEngineStyles(*next);
    syntax = next->compileJson(syntax_json);
    engine = std::move(next);
  }
  if (!syntax || is_cancelled()) {
    return std::nullopt;
  }

  const std::uint32_t read_cap =
      options.max_line_bytes > 0 ? std::max<std::uint32_t>(options.max_line_bytes + 4096U, kDefaultReadColumnCap) : 0U;
  if (!source) {
    source = std::make_shared<SnapshotLineSource>(read_cap);
  }

  const bool same_doc = analyzer && context.document_generation == document_generation;
  const bool revision_changed = !revision || !same_doc || *revision != context.text_revision;
  source->SetSnapshot(context.document);

  if (revision_changed) {
    const bool incremental = same_doc && revision == context.previous_text_revision && !context.text_changes.empty();
    cached_full_folds.reset();
    if (incremental) {
      std::vector<sl::LineEdit> edits;
      edits.reserve(context.text_changes.size());
      for (const ce::TextChange& change : context.text_changes) {
        const auto start_line = static_cast<std::uint32_t>(change.range.start.line);
        const auto old_end_line = static_cast<std::uint32_t>(change.range.end.line);
        const auto new_end_line = start_line + CountLineBreaks(change.new_text);
        edits.push_back(sl::LineEdit{start_line, old_end_line, new_end_line});
      }
      sl::Budget local_budget{32, 0, 2000, &cancelled};
      analyzer->applyEdits(edits.data(), edits.size(), local_budget);
    } else {
      sl::AnalyzerConfig config;
      config.max_line_bytes = options.max_line_bytes;
      config.approximate_lookback = 64;
      config.enable_indent_guides = true;
      config.enable_bracket_pairs = true;
      analyzer = engine->createAnalyzer(syntax, source, config);
    }
    document_generation = context.document_generation;
    revision = context.text_revision;
  }

  if (!analyzer || is_cancelled()) {
    return std::nullopt;
  }

  const auto visible = context.visible_line_range;
  const auto total_lines = source->lineCount();
  if (total_lines == 0) {
    return SyntaxTruncationStatus{false, 0, 0, options.max_line_bytes};
  }
  const auto vis_start = static_cast<std::uint32_t>(std::max<std::int32_t>(0, visible.start));
  const auto vis_count = static_cast<std::uint32_t>(std::max<std::int32_t>(0, visible.length()));
  const auto vis_end = vis_count > 0 ? std::min<std::uint32_t>(total_lines - 1, vis_start + vis_count - 1) : vis_start;

  // Stage 1: Instant viewport syntax + indent guides (< 1 ms even on 1M lines).
  sl::HighlightQueryOptions query_opts;
  query_opts.column_unit = sl::ColumnUnit::UTF16_CODE_UNITS;
  query_opts.mode = sl::HighlightMode::APPROXIMATE;
  query_opts.budget = sl::Budget{0, 0, 6000, &cancelled};
  analyzer->queryHighlight(vis_start, vis_count, highlight_buf, query_opts);
  if (is_cancelled()) {
    return std::nullopt;
  }
  SyntaxTruncationStatus truncation = ExtractTruncationStatus(highlight_buf, options.max_line_bytes);

  sl::Budget guide_budget{0, 0, 4000, &cancelled};
  analyzer->queryIndentGuides(vis_start, vis_count, indent_buf, guide_budget);
  if (is_cancelled()) {
    return std::nullopt;
  }

  {
    ce::DecorationResult fast_stage;
    fast_stage.syntax_spans.mode = ce::ApplyMode::ReplaceRange;
    fast_stage.syntax_spans.values = ExtractSyntaxSpans(highlight_buf);
    fast_stage.indent_guides.mode = ce::ApplyMode::ReplaceAll;
    fast_stage.indent_guides.values = ExtractIndentGuides(indent_buf);
    if (showcase_guides) AddShowcaseGuides(context, fast_stage);
    if (!receiver.Accept(std::move(fast_stage))) {
      return std::nullopt;
    }
  }

  if (!context.viewport_settled || is_cancelled()) {
    return truncation;
  }

  // Stage 2: Settled viewport enrichments (rainbow brackets, folds, token adornments).
  ce::DecorationResult rich_stage;

  // Rainbow brackets over visible lines.
  sl::Budget bracket_budget{0, 0, 6000, &cancelled};
  analyzer->queryBracketPairs(vis_start, vis_count, bracket_buf, sl::ColumnUnit::UTF16_CODE_UNITS, bracket_budget);
  if (is_cancelled()) {
    return truncation;
  }

  rich_stage.overlay_spans.mode = ce::ApplyMode::ReplaceRange;
  for (std::size_t rel = 0; rel < bracket_buf.lines.size(); ++rel) {
    const sl::LineBrackets& line_pairs = bracket_buf.lines[rel];
    if (line_pairs.tokens.empty()) {
      continue;
    }
    std::vector<ce::StyleSpan> rainbow;
    rainbow.reserve(line_pairs.tokens.size());
    for (const sl::BracketToken& token : line_pairs.tokens) {
      if (token.range.start.line != token.range.end.line) {
        continue;
      }
      const std::uint32_t col = token.range.start.column;
      const std::uint32_t len = token.range.end.column - token.range.start.column;
      if (len == 0) {
        continue;
      }
      const std::uint32_t depth = static_cast<std::uint32_t>(std::max(0, token.depth)) % 8U;
      rainbow.push_back({col, len, static_cast<std::uint32_t>(ce::EditorStyle::RainbowFirst) + depth});
    }
    if (!rainbow.empty()) {
      rich_stage.overlay_spans.values.emplace(static_cast<std::size_t>(bracket_buf.start_line) + rel,
                                              std::move(rainbow));
    }
  }

  // Fold regions: full-document cache for normal files, local window for huge files.
  if (total_lines <= kMaxFullFoldLines) {
    if (!cached_full_folds) {
      sl::Budget full_fold_budget{0, 0, 20000, &cancelled};
      analyzer->queryIndentGuides(0, total_lines, fold_buf, full_fold_budget);
      if (is_cancelled()) {
        return truncation;
      }
      cached_full_folds = ExtractFoldRegions(fold_buf);
    }
    rich_stage.fold_regions = {*cached_full_folds, ce::ApplyMode::ReplaceAll};
  } else {
    const auto req_start = static_cast<std::uint32_t>(std::max<std::int32_t>(0, context.requested_line_range.start));
    const auto req_count = static_cast<std::uint32_t>(std::max<std::int32_t>(0, context.requested_line_range.length()));
    sl::Budget local_fold_budget{0, 0, 5000, &cancelled};
    analyzer->queryIndentGuides(req_start, req_count, fold_buf, local_fold_budget);
    if (is_cancelled()) {
      return truncation;
    }
    rich_stage.fold_regions = {ExtractFoldRegions(fold_buf), ce::ApplyMode::ReplaceAll};
  }

  rich_stage.gutter_icons.mode = ce::ApplyMode::ReplaceRange;
  if (options.enable_rich_decorations) {
    rich_stage.document_highlights.mode = ce::ApplyMode::ReplaceRange;
    rich_stage.inlay_hints.mode = ce::ApplyMode::ReplaceRange;
    rich_stage.diagnostics.mode = ce::ApplyMode::ReplaceRange;
    rich_stage.code_lens_items.mode = ce::ApplyMode::ReplaceRange;
    rich_stage.links.mode = ce::ApplyMode::ReplaceRange;

    // Cache visible line texts once for O(L) monotonic UTF-16 token slicing.
    std::vector<Utf16LineCursor> line_cursors;
    line_cursors.reserve(highlight_buf.lines.size());
    for (std::size_t rel = 0; rel < highlight_buf.lines.size(); ++rel) {
      const std::size_t line = static_cast<std::size_t>(highlight_buf.start_line) + rel;
      std::string text;
      if (context.document.GetLineColumns(line) > kDefaultReadColumnCap) {
        text = context.document.GetLineSlice(line, 0, kDefaultReadColumnCap);
      } else {
        text = context.document.GetLineText(line);
      }
      line_cursors.emplace_back(std::move(text));
    }

    // Identify word under cursor for occurrence highlighting.
    std::string active_word;
    for (std::size_t rel = 0; rel < highlight_buf.lines.size(); ++rel) {
      const std::size_t line = static_cast<std::size_t>(highlight_buf.start_line) + rel;
      if (line != context.cursor_position.line) {
        continue;
      }
      const auto tokens = highlight_buf.tokensOfLine(rel);
      for (const sl::Token& token : tokens) {
        if (token.start <= context.cursor_position.column &&
            context.cursor_position.column <= token.start + token.length) {
          const std::string_view literal = line_cursors[rel].Slice(token.start, token.length);
          const bool identifier = !literal.empty() &&
              ((literal.front() >= 'A' && literal.front() <= 'Z') ||
               (literal.front() >= 'a' && literal.front() <= 'z') || literal.front() == '_');
          if (identifier) {
            active_word = std::string(literal);
          }
          break;
        }
      }
      break;
    }

    for (std::size_t rel = 0; rel < highlight_buf.lines.size(); ++rel) {
      const std::size_t line = static_cast<std::size_t>(highlight_buf.start_line) + rel;
      const auto tokens = highlight_buf.tokensOfLine(rel);
      if (tokens.empty()) {
        continue;
      }
      Utf16LineCursor& cursor = line_cursors[rel];
      std::vector<ce::DocumentHighlight> highlights;
      std::vector<ce::InlayHint> inlays;
      std::vector<ce::Diagnostic> diagnostics;
      std::vector<ce::CodeLensItem> lenses;
      std::vector<ce::LinkSpan> links;
      std::vector<ce::GutterIcon> icons;

      bool line_has_type_icon = false;
      bool line_has_lens = false;
      const std::string_view trimmed_line = [&]() -> std::string_view {
        std::string_view sv(cursor.text);
        while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t')) sv.remove_prefix(1);
        return sv;
      }();
      const bool is_type_decl_line =
          trimmed_line.starts_with("class ") || trimmed_line.starts_with("struct ") ||
          trimmed_line.starts_with("enum ") || trimmed_line.starts_with("interface ") ||
          trimmed_line.starts_with("object ") || trimmed_line.starts_with("data class ") ||
          trimmed_line.starts_with("value class ") || trimmed_line.starts_with("public class ") ||
          trimmed_line.starts_with("public final class ");

      for (const sl::Token& token : tokens) {
        if (token.length == 0) {
          continue;
        }
        const std::string_view literal = cursor.Slice(token.start, token.length);
        if (!active_word.empty() && literal == active_word) {
          highlights.push_back({token.start, token.length, ce::DocumentHighlightKind::TEXT});
        }

        const auto style = static_cast<ce::EditorStyle>(token.style_id);
        if (style == ce::EditorStyle::Comment) {
          if (const std::size_t fixme = FindIgnoreCase(literal, "FIXME"); fixme != std::string_view::npos) {
            diagnostics.push_back({token.start + static_cast<std::uint32_t>(fixme), 5,
                                   ce::DiagnosticSeverity::DIAG_ERROR});
          } else if (const std::size_t todo = FindIgnoreCase(literal, "TODO"); todo != std::string_view::npos) {
            diagnostics.push_back({token.start + static_cast<std::uint32_t>(todo), 4,
                                   ce::DiagnosticSeverity::DIAG_WARNING});
          }
        } else if (style == ce::EditorStyle::String || style == ce::EditorStyle::Number) {
          int32_t argb = 0;
          if (ParseColorLiteral(literal, argb)) {
            inlays.push_back(ce::InlayHint::Color(token.start, argb));
          }
        } else if (style == ce::EditorStyle::Url) {
          if (!literal.empty()) {
            links.push_back({token.start, token.length, std::string(literal)});
          }
        } else if (style == ce::EditorStyle::Class && is_type_decl_line && !line_has_type_icon) {
          line_has_type_icon = true;
          icons.push_back({kTypeGutterIcon});
          if (!line_has_lens) {
            line_has_lens = true;
            lenses.push_back({static_cast<int32_t>(token.start), "inspect", "Inspect"});
          }
        } else if (style == ce::EditorStyle::Function && literal == "main" && !line_has_lens) {
          line_has_lens = true;
          lenses.push_back({static_cast<int32_t>(token.start), "run", "Run"});
          if (!line_has_type_icon) {
            line_has_type_icon = true;
            icons.push_back({kTypeGutterIcon});
          }
        } else if (style == ce::EditorStyle::Annotation && !line_has_type_icon) {
          line_has_type_icon = true;
          icons.push_back({kAnnotationGutterIcon});
        }
      }

      if (!highlights.empty()) rich_stage.document_highlights.values.emplace(line, std::move(highlights));
      if (!inlays.empty()) rich_stage.inlay_hints.values.emplace(line, std::move(inlays));
      if (!diagnostics.empty()) rich_stage.diagnostics.values.emplace(line, std::move(diagnostics));
      if (!lenses.empty()) rich_stage.code_lens_items.values.emplace(line, std::move(lenses));
      if (!links.empty()) rich_stage.links.values.emplace(line, std::move(links));
      if (!icons.empty()) rich_stage.gutter_icons.values.emplace(line, std::move(icons));
    }
  }

  for (const auto& [line, icon] : extra_gutter_icons) {
    auto& icons = rich_stage.gutter_icons.values[line];
    icons.insert(icons.begin(), ce::GutterIcon{icon});
  }

  if (!receiver.Accept(std::move(rich_stage))) {
    return truncation;
  }

  // Stage 3: If Stage 1 used approximate lookback (e.g. jumped straight to line 900,000),
  // cooperatively converge exact lexical state up to the viewport and refine spans if needed.
  if (highlight_buf.is_approximate && !is_cancelled()) {
    constexpr int kMaxExactChunks = 16;
    for (int chunk = 0; chunk < kMaxExactChunks && !is_cancelled(); ++chunk) {
      sl::Budget chunk_budget{0, 0, 15000, &cancelled};
      const sl::AdvanceResult adv = analyzer->advanceHighlight(vis_end, chunk_budget);
      if (adv.status == sl::AdvanceStatus::CANCELLED || is_cancelled()) {
        return truncation;
      }
      if (adv.exact_frontier_line > vis_end || adv.status == sl::AdvanceStatus::COMPLETE) {
        sl::HighlightQueryOptions exact_opts;
        exact_opts.column_unit = sl::ColumnUnit::UTF16_CODE_UNITS;
        exact_opts.mode = sl::HighlightMode::EXACT;
        exact_opts.budget = sl::Budget{0, 0, 6000, &cancelled};
        analyzer->queryHighlight(vis_start, vis_count, highlight_buf, exact_opts);
        if (!is_cancelled() && !highlight_buf.is_approximate) {
          truncation = ExtractTruncationStatus(highlight_buf, options.max_line_bytes);
          ce::DecorationResult refined;
          refined.syntax_spans.mode = ce::ApplyMode::ReplaceRange;
          refined.syntax_spans.values = ExtractSyntaxSpans(highlight_buf);
          receiver.Accept(std::move(refined));
        }
        return truncation;
      }
    }
  }
  return truncation;
}

huxerui::Task<void> SweetLineDecorationProvider::ProvideDecorations(ce::DecorationContext context,
                                                                    ce::DecorationReceiver receiver) {
  std::vector<std::pair<std::size_t, std::string>> extra_gutter_icons;
  if (gutter_icons_ && !context.visible_line_range.isEmpty()) {
    extra_gutter_icons = gutter_icons_(static_cast<std::size_t>(context.visible_line_range.start),
                                       static_cast<std::size_t>(context.visible_line_range.end));
  }
  std::optional<SyntaxTruncationStatus> status;
#if defined(__EMSCRIPTEN__) && !defined(__EMSCRIPTEN_PTHREADS__)
  status = analysis_->AnalyzeAndPublish(context, receiver, extra_gutter_icons);
#else
  status = co_await worker_.Run(
      [](std::stop_token stop, std::shared_ptr<Analysis> analysis, ce::DecorationContext request,
         ce::DecorationReceiver target, std::vector<std::pair<std::size_t, std::string>> icons) {
        return analysis->AnalyzeAndPublish(request, target, icons, stop);
      },
      analysis_, std::move(context), receiver, std::move(extra_gutter_icons));
#endif
  if (status && !receiver.IsCancelled() && *status != last_truncation_) {
    last_truncation_ = *status;
    if (on_truncation_changed_) {
      on_truncation_changed_(last_truncation_);
    }
  }
}

}  // namespace demo
