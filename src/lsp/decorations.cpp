#include "session.h"

#include <huxerui/codeeditor/theme.h>

#include <algorithm>
#include <stdexcept>

namespace huxerui::codeeditor::detail {
namespace {

constexpr std::pair<std::string_view, EditorStyle> token_styles[] = {
    {"namespace", EditorStyle::Type},       {"type", EditorStyle::Type},
    {"class", EditorStyle::Class},          {"enum", EditorStyle::Type},
    {"interface", EditorStyle::Type},       {"struct", EditorStyle::Class},
    {"typeParameter", EditorStyle::Type},   {"parameter", EditorStyle::Variable},
    {"variable", EditorStyle::Variable},    {"property", EditorStyle::Variable},
    {"enumMember", EditorStyle::Builtin},   {"event", EditorStyle::Variable},
    {"function", EditorStyle::Function},    {"method", EditorStyle::Function},
    {"macro", EditorStyle::Preprocessor},   {"keyword", EditorStyle::Keyword},
    {"modifier", EditorStyle::Keyword},     {"comment", EditorStyle::Comment},
    {"string", EditorStyle::String},        {"number", EditorStyle::Number},
    {"regexp", EditorStyle::String},        {"operator", EditorStyle::Punctuation},
    {"decorator", EditorStyle::Annotation}};

bool Enabled(const Json& options, const char* key) {
  const auto it = options.find(key);
  return it != options.end() && (it->is_object() || *it == true);
}

TextRange LineRange(const DocumentSnapshot& document, IntRange lines) {
  const auto last = static_cast<std::size_t>(lines.end);
  return {{static_cast<std::size_t>(lines.start), 0}, {last, document.GetLineColumns(last)}};
}

}  // namespace

// Independent provider instances let the editor cancel both tasks on a viewport
// change without making one family wait for the other family's response.
class ViewportDecorations final : public DecorationProvider {
 public:
  ViewportDecorations(std::weak_ptr<LspDocument> doc, DecorationType type, bool full = false, Json types = {})
      : document_(std::move(doc)), type_(type), full_(full), types_(std::move(types)) {}

  std::set<DecorationType> GetCapabilities() const override { return {type_}; }

  bool Invalidate(DecorationType type) {
    if (type != type_) return false;
    covered_ = {};
    return true;
  }

  Task<void> ProvideDecorations(DecorationContext context, DecorationReceiver receiver) override {
    const auto doc = document_.lock();
    if (!doc || !doc->Current() || receiver.IsCancelled() || context.visible_line_range.isEmpty()) co_return;
    const auto visible = context.visible_line_range;
    DocumentRequest request{doc};
    if (version_ != request.version || !covered_.contains(visible.start) || !covered_.contains(visible.end)) {
      if (!context.viewport_settled) co_return;
      const auto lines = context.requested_line_range;
      if (full_ && context.document.GetByteLength() > doc->options.max_full_semantic_bytes) {
        // Clear once when crossing the limit. A full clear invalidates layout on every line.
        if (!version_) co_return;
        DecorationResult clear;
        clear.semantic_spans.mode = ApplyMode::ReplaceAll;
        receiver.Accept(std::move(clear));
        version_ = 0;
        spans_.clear();
        co_return;
      }
      Json params = Json::object();
      if (!full_) params["range"] = Range(LineRange(context.document, lines));
      if (type_ == DecorationType::InlayHint) {
        auto reply = co_await request.Send("inlayHintProvider", "textDocument/inlayHint", std::move(params));
        if (!request.Current() || receiver.IsCancelled()) co_return;
        hints_ = co_await RunWorker(DecodeInlayHints, context.document, std::move(reply));
      } else {
        auto reply = co_await request.Send("semanticTokensProvider",
            full_ ? "textDocument/semanticTokens/full" : "textDocument/semanticTokens/range", std::move(params));
        if (!request.Current() || receiver.IsCancelled()) co_return;
        spans_ = co_await RunWorker(DecodeSemanticTokens, context.document, types_, std::move(reply));
      }
      if (!request.Current() || receiver.IsCancelled()) co_return;
      version_ = request.version;
      covered_ = full_ ? IntRange{0, INT32_MAX} : lines;
    }

    // Cache the requested window including overscan. Replace only visible lines,
    // including lines which have lost all decorations since the preceding revision.
    DecorationResult result;
    auto copy_visible = [visible](auto& update, const auto& cache) {
      update.mode = ApplyMode::ReplaceRange;
      update.values.insert(cache.lower_bound(visible.start), cache.upper_bound(visible.end));
    };
    if (type_ == DecorationType::InlayHint) copy_visible(result.inlay_hints, hints_);
    else copy_visible(result.semantic_spans, spans_);
    receiver.Accept(std::move(result));
  }

 private:
  std::weak_ptr<LspDocument> document_;
  DecorationType type_;
  bool full_;
  Json types_;
  int version_ = 0;
  IntRange covered_;
  LineDecorations<StyleSpan> spans_;
  LineDecorations<InlayHint> hints_;
};

namespace {

std::shared_ptr<ViewportDecorations> CreateSemanticProvider(LspDocument& doc) {
  if (!doc.options.semantic_highlighting || !doc.session->Supports("semanticTokensProvider")) return {};
  const auto& provider = doc.session->Capabilities().at("semanticTokensProvider");
  const bool range = Enabled(provider, "range");
  if (!range && (!doc.options.max_full_semantic_bytes || !Enabled(provider, "full"))) return {};
  const auto legend = provider.find("legend");
  if (legend == provider.end()) return {};
  const auto types = legend->find("tokenTypes");
  if (types == legend->end() || !types->is_array()) return {};
  return std::make_shared<ViewportDecorations>(doc.weak_from_this(), DecorationType::SemanticHighlight, !range, *types);
}

}  // namespace

Json SemanticTokenCapabilities() {
  Json types = Json::array();
  for (const auto& token : token_styles) types.push_back(token.first);
  return {{"requests", {{"range", true}, {"full", true}}}, {"formats", {"relative"}},
          {"tokenTypes", std::move(types)}, {"tokenModifiers", Json::array()},
          {"multilineTokenSupport", false}, {"overlappingTokenSupport", false}, {"augmentsSyntaxTokens", true}};
}

LineDecorations<StyleSpan> DecodeSemanticTokens(const DocumentSnapshot& snapshot, const Json& types, const Json& reply) {
  LineDecorations<StyleSpan> spans;
  if (reply.is_null()) return spans;
  const auto& data = reply.at("data");
  if (!data.is_array() || data.size() % 5) throw std::runtime_error("Invalid LSP semantic token data");

  // Token indices follow the server's legend, which may include unknown or duplicate names.
  std::vector<std::uint32_t> styles(types.size());
  for (std::size_t i = 0; i < types.size(); ++i) {
    for (const auto& [name, style] : token_styles) {
      if (name == types[i].get_ref<const std::string&>()) {
        styles[i] = static_cast<std::uint32_t>(style);
        break;
      }
    }
  }

  auto field = [&](std::size_t offset) {
    const auto& value = data[offset];
    if (!value.is_number_integer() || value < 0 || value > INT32_MAX) {
      throw std::runtime_error("Invalid LSP semantic token field");
    }
    return value.get<std::size_t>();
  };
  const auto count = snapshot.GetLineCount();
  std::size_t line = 0, column = 0, width = 0;
  for (std::size_t i = 0; i < data.size(); i += 5) {
    // The first delta is relative to the document origin even for range requests.
    const auto delta = field(i);
    line += delta;
    if (line >= count) break;
    if (i == 0 || delta) width = snapshot.GetLineColumns(line);
    column = (delta ? 0 : column) + field(i + 1);
    const auto length = field(i + 2);
    const auto type = field(i + 3);
    if (type >= styles.size() || !styles[type] || column >= width || !length) continue;
    spans[line].push_back({static_cast<std::uint32_t>(column),
                           static_cast<std::uint32_t>(std::min(length, width - column)), styles[type]});
  }
  return spans;
}

LineDecorations<InlayHint> DecodeInlayHints(const DocumentSnapshot& snapshot, const Json& reply) {
  LineDecorations<InlayHint> hints;
  for (const auto& hint : reply) {
    const auto position = ReadPosition(hint.at("position"));
    if (position.line >= snapshot.GetLineCount() || position.column > snapshot.GetLineColumns(position.line)) continue;
    const auto& label = hint.at("label");
    std::string text;
    if (label.is_array()) {
      for (const auto& part : label) text += part.at("value").get_ref<const std::string&>();
    } else {
      text = label.get<std::string>();
    }
    if (text.empty()) continue;
    if (hint.value("paddingLeft", false)) text.insert(text.begin(), ' ');
    if (hint.value("paddingRight", false)) text += ' ';
    hints[position.line].push_back(InlayHint::Text(static_cast<std::uint32_t>(position.column), std::move(text)));
  }
  for (auto& [line, items] : hints) {
    // Hints at the same position must retain the order chosen by the server.
    std::ranges::stable_sort(items, {}, &InlayHint::column);
  }
  return hints;
}

void LspDocument::InstallDecorations() {
  if (auto provider = CreateSemanticProvider(*this)) decorations.push_back(std::move(provider));
  if (options.inlay_hints && session->Supports("inlayHintProvider")) {
    decorations.push_back(std::make_shared<ViewportDecorations>(weak_from_this(), DecorationType::InlayHint));
  }
  for (const auto& provider : decorations) editor.AddDecorationProvider(provider);
}

void LspDocument::RefreshDecorations(DecorationType type) {
  // Indexing may change decorations without changing the text. Only retire
  // the requested family's cache, keeping the other valid for the next frame.
  for (const auto& provider : decorations) {
    if (provider->Invalidate(type)) editor.RequestDecorationRefresh();
  }
}

void LspDocument::RemoveDecorations() {
  for (const auto& provider : decorations) editor.RemoveDecorationProvider(provider);
  decorations.clear();
}

}  // namespace huxerui::codeeditor::detail
