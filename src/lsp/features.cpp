#include "session.h"

#include <algorithm>
#include <stdexcept>

namespace huxerui::codeeditor {
namespace detail {

Task<Json> DocumentRequest::Send(const char* capability, const char* method, Json params) const {
  if (!Current() || !doc->session->Supports(capability)) co_return Json(nullptr);
  params["textDocument"] = {{"uri", doc->uri}};
  auto reply = co_await doc->session->Request(method, std::move(params));
  if (!Current()) co_return Json(nullptr);
  co_return std::move(reply);
}

namespace {

CompletionItemKind CompletionKind(int kind) {
  using Kind = CompletionItemKind;
  switch (kind) {
    case 2: case 3: case 4: return Kind::Function;
    case 5: case 10: return Kind::Property;
    case 6: case 12: case 20: case 21: return Kind::Variable;
    case 7: case 13: case 22: return Kind::Class;
    case 8: return Kind::Interface;
    case 9: return Kind::Module;
    case 14: return Kind::Keyword;
    case 15: return Kind::Snippet;
    default: return Kind::Text;
  }
}

bool HasTrigger(const Json& provider, const char* key, std::string_view character) {
  const auto triggers = provider.find(key);
  if (triggers == provider.end()) return false;
  return std::any_of(triggers->begin(), triggers->end(), [character](const Json& value) {
    return value.is_string() && value.get_ref<const std::string&>() == character;
  });
}

const std::string& MarkupText(const Json& value) {
  return (value.is_string() ? value : value.at("value")).get_ref<const std::string&>();
}

Task<std::string> Hover(DocumentRequest request, TextPosition position) {
  Json params = {{"position", Position(position)}};
  const auto reply = co_await request.Send("hoverProvider", "textDocument/hover", std::move(params));
  if (reply.is_null()) co_return std::string{};
  const auto& contents = reply.at("contents");
  std::string text;
  auto append = [&](const Json& part) {
    if (!text.empty()) text += "\n\n";
    text += MarkupText(part);
  };
  if (contents.is_array()) {
    for (const auto& part : contents) append(part);
  } else {
    append(contents);
  }
  co_return text;
}

LspParameter ReadParameter(const Json& entry) {
  LspParameter parameter;
  const auto& label = entry.at("label");
  if (label.is_string()) {
    parameter.label = label.get<std::string>();
  } else {
    if (!label.is_array() || label.size() != 2 || !label[0].is_number_integer() || !label[1].is_number_integer() ||
        label[0] < 0 || label[0] > label[1] || label[1] > INT32_MAX) {
      throw std::runtime_error("Invalid LSP signature parameter offsets");
    }
    parameter.label = LspParameterOffsets{label[0].get<std::size_t>(), label[1].get<std::size_t>()};
  }
  if (entry.contains("documentation")) parameter.documentation = MarkupText(entry.at("documentation"));
  return parameter;
}

Task<std::optional<LspSignatureHelp>> SignatureHelp(DocumentRequest request, TextPosition position,
                                                     std::string character, bool retrigger) {
  // A refresh without a trigger character follows a content or caret change.
  const int kind = !character.empty() ? 2 : retrigger ? 3 : 1;
  Json context = {{"triggerKind", kind}, {"isRetrigger", retrigger}};
  if (!character.empty()) context["triggerCharacter"] = std::move(character);
  Json params = {{"position", Position(position)}, {"context", std::move(context)}};
  const auto reply = co_await request.Send("signatureHelpProvider", "textDocument/signatureHelp", std::move(params));
  if (reply.is_null() || reply.at("signatures").empty()) co_return std::nullopt;
  LspSignatureHelp help;
  const auto& signatures = reply.at("signatures");
  const auto selected = reply.value("activeSignature", std::size_t{0});
  if (selected < signatures.size()) help.active_signature = selected;
  const auto active = reply.value("activeParameter", std::size_t{0});
  for (const auto& entry : signatures) {
    auto& signature = help.signatures.emplace_back();
    signature.label = entry.at("label").get<std::string>();
    if (entry.contains("documentation")) signature.documentation = MarkupText(entry.at("documentation"));
    if (const auto parameters = entry.find("parameters"); parameters != entry.end()) {
      for (const auto& param : *parameters) signature.parameters.push_back(ReadParameter(param));
    }
    if (!signature.parameters.empty()) {
      const auto index = entry.value("activeParameter", active);
      signature.active_parameter = index < signature.parameters.size() ? index : 0;
    }
  }
  co_return help;
}

LspSymbolKind SymbolKind(const Json& entry) {
  const int kind = entry.value("kind", 0);
  return kind > 0 && kind <= static_cast<int>(LspSymbolKind::TypeParameter)
      ? static_cast<LspSymbolKind>(kind) : LspSymbolKind::Unknown;
}

Task<std::vector<LspWorkspaceSymbol>> WorkspaceSymbols(std::shared_ptr<LspSession> session, std::string query) {
  if (!session || !session->Running() || !session->Supports("workspaceSymbolProvider")) {
    co_return std::vector<LspWorkspaceSymbol>{};
  }
  Json params = {{"query", std::move(query)}};
  auto reply = co_await session->Request("workspace/symbol", std::move(params));
  if (reply.empty()) co_return std::vector<LspWorkspaceSymbol>{};
  auto symbols = co_await RunWorker([entries = std::move(reply)] {
    std::vector<LspWorkspaceSymbol> results;
    results.reserve(entries.size());
    for (const auto& entry : entries) {
      const auto& location = entry.at("location");
      // We do not negotiate workspaceSymbol/resolve. A URI alone is not a jump target.
      if (!location.contains("range")) continue;
      results.push_back({entry.at("name").get<std::string>(), SymbolKind(entry), entry.value("containerName", ""),
                         {Uri(location.at("uri").get<std::string>()), ReadRange(location.at("range"))}});
    }
    return results;
  });
  if (!session->Running()) co_return std::vector<LspWorkspaceSymbol>{};
  co_return symbols;
}

std::vector<LspDocumentSymbol> ReadOutline(const Json& entries) {
  std::vector<LspDocumentSymbol> symbols;
  symbols.reserve(entries.size());
  for (const auto& entry : entries) {
    auto& symbol = symbols.emplace_back();
    symbol.name = entry.at("name").get<std::string>();
    symbol.kind = SymbolKind(entry);
    if (entry.contains("location")) {
      // SymbolInformation supplies only one range. Its container name is not a unique parent identifier.
      symbol.range = symbol.selection_range = ReadRange(entry.at("location").at("range"));
      symbol.container_name = entry.value("containerName", "");
    } else {
      symbol.range = ReadRange(entry.at("range"));
      symbol.selection_range = ReadRange(entry.at("selectionRange"));
      symbol.detail = entry.value("detail", "");
      if (entry.contains("children")) symbol.children = ReadOutline(entry.at("children"));
    }
  }
  return symbols;
}

Task<std::vector<LspDocumentSymbol>> DocumentSymbols(DocumentRequest request) {
  auto reply = co_await request.Send("documentSymbolProvider", "textDocument/documentSymbol", Json::object());
  if (reply.empty()) co_return std::vector<LspDocumentSymbol>{};
  auto symbols = co_await RunWorker(ReadOutline, std::move(reply));
  if (!request.Current()) co_return std::vector<LspDocumentSymbol>{};
  co_return symbols;
}

Task<bool> RefreshFolds(DocumentRequest request) {
  // Only a current server response may clear folds. Unsupported requests also return null.
  if (!request.Current() || !request.doc->session->Supports("foldingRangeProvider")) co_return false;
  auto reply = co_await request.Send("foldingRangeProvider", "textDocument/foldingRange", Json::object());
  if (!request.Current()) co_return false;
  const auto count = request.doc->active->GetLineCount();
  auto regions = co_await RunWorker([data = std::move(reply), count] {
    std::vector<FoldRegion> regions;
    regions.reserve(data.size());
    for (const auto& entry : data) {
      const auto start = entry.at("startLine").get<std::size_t>();
      const auto end = entry.at("endLine").get<std::size_t>();
      if (start < end && end < count) regions.push_back({start, end});
    }
    return regions;
  });
  if (!request.Current()) co_return false;
  // Register lazily on the first valid server reply so servers without folding support
  // never touch application-owned FoldRegion providers.
  if (!request.doc->fold_provider) {
    request.doc->fold_provider =
        std::make_shared<PushDecorationProvider>(std::set<DecorationType>{DecorationType::FoldRegion});
    if (!request.doc->editor.AddDecorationProvider(request.doc->fold_provider)) {
      request.doc->fold_provider.reset();
      co_return false;
    }
  }
  DecorationResult result;
  result.fold_regions.values = std::move(regions);
  request.doc->fold_provider->Publish(std::move(result));
  co_return true;
}

Task<CompletionDetails> ResolveCompletion(std::weak_ptr<LspDocument> source, int version,
                                         std::shared_ptr<const Json> entry) {
  const auto doc = source.lock();
  if (!doc || !doc->Current() || version != doc->version) throw std::runtime_error("Stale LSP completion");
  const auto reply = co_await doc->session->Request("completionItem/resolve", *entry);
  if (!doc->Current() || version != doc->version) throw std::runtime_error("Stale LSP completion");
  CompletionDetails details;
  details.detail = reply.value("detail", "");
  if (reply.contains("documentation")) details.documentation = MarkupText(reply.at("documentation"));
  if (reply.contains("additionalTextEdits")) {
    for (const auto& extra : reply.at("additionalTextEdits")) {
      auto edit = ReadEdit(extra);
      if (!FitsDocument(*doc->active, edit.range)) throw std::runtime_error("Invalid LSP completion edit");
      details.additional_text_edits.push_back(std::move(edit));
    }
  }
  co_return details;
}

Task<std::vector<LspLocation>> Locations(DocumentRequest request, const char* capability, const char* method, Json params) {
  const auto reply = co_await request.Send(capability, method, std::move(params));
  std::vector<LspLocation> targets;
  auto append = [&](const Json& entry) {
    const bool link = entry.contains("targetUri");
    targets.push_back({Uri(entry.at(link ? "targetUri" : "uri").get<std::string>()),
                       ReadRange(entry.at(link ? "targetSelectionRange" : "range"))});
  };
  if (reply.is_array()) {
    for (const auto& entry : reply) append(entry);
  } else if (!reply.is_null()) {
    append(reply);
  }
  co_return targets;
}

}  // namespace

struct CodeLensState {
  std::weak_ptr<LspDocument> source;
  int version;
  Json unresolved;

  static void ReadCommand(LspCodeLens& lens, const Json& command) {
    lens.item = CodeLensItem{static_cast<std::int32_t>(lens.range.start.column),
                             command.at("command").get<std::string>(), command.at("title").get<std::string>()};
    if (command.contains("arguments")) lens.arguments_json = command.at("arguments").dump();
  }

  static Task<std::vector<LspCodeLens>> Query(DocumentRequest request) {
    auto reply = co_await request.Send("codeLensProvider", "textDocument/codeLens", Json::object());
    if (!request.Current() || reply.empty()) co_return std::vector<LspCodeLens>{};
    const auto& provider = request.doc->session->Capabilities().at("codeLensProvider");
    const bool resolve = provider.is_object() && provider.value("resolveProvider", false);
    // The protocol returns the entire document. Decode against a snapshot without resolving offscreen commands.
    auto lenses = co_await RunWorker([entries = std::move(reply), snapshot = request.doc->active->CreateSnapshot(),
                                      source = std::weak_ptr(request.doc), version = request.version, resolve]() mutable {
      std::vector<LspCodeLens> results;
      results.reserve(entries.size());
      for (auto& entry : entries) {
        const auto range = ReadRange(entry.at("range"));
        if (range.start.line != range.end.line || !FitsDocument(snapshot, range)) continue;
        const auto command = entry.find("command");
        const bool deferred = command == entry.end() || command->is_null();
        if (deferred && !resolve) continue;
        auto& lens = results.emplace_back();
        lens.range = range;
        auto state = std::make_shared<CodeLensState>();
        state->source = source;
        state->version = version;
        if (deferred) state->unresolved = std::move(entry);
        else ReadCommand(lens, *command);
        lens.state_ = std::move(state);
      }
      return results;
    });
    if (!request.Current()) co_return std::vector<LspCodeLens>{};
    co_return lenses;
  }

  static Task<std::optional<LspCodeLens>> Resolve(DocumentRequest request, LspCodeLens lens) {
    const auto& state = lens.state_;
    if (!state || state->source.lock() != request.doc || state->version != request.version || !request.Current()) {
      co_return std::nullopt;
    }
    if (lens.item) co_return lens;
    const auto reply = co_await request.doc->session->Request("codeLens/resolve", state->unresolved);
    if (!request.Current() || !reply.contains("command") || reply.at("command").is_null() ||
        ReadRange(reply.at("range")) != lens.range) {
      co_return std::nullopt;
    }
    ReadCommand(lens, reply.at("command"));
    co_return lens;
  }
};

bool LspDocument::IsTriggerCharacter(std::string_view character) const {
  if (!Current()) return false;
  return HasTrigger(session->Capabilities().at("completionProvider"), "triggerCharacters", character);
}

Task<CompletionResult> LspDocument::ProvideCompletions(CompletionContext context) {
  DocumentRequest request{shared_from_this()};
  Json trigger = {{"triggerKind", static_cast<int>(context.trigger_kind) + 1}};
  if (context.trigger_kind == CompletionTriggerKind::Character) {
    trigger["triggerCharacter"] = context.trigger_character;
  }
  const auto caret = context.cursor_position;
  Json params = {{"position", Position(caret)}, {"context", std::move(trigger)}};
  auto reply = co_await request.Send("completionProvider", "textDocument/completion", std::move(params));
  CompletionResult result;
  if (reply.is_null() || !request.Current()) co_return result;
  result.is_incomplete = reply.is_object() && reply.value("isIncomplete", false);
  const bool resolve = session->Capabilities().at("completionProvider").value("resolveProvider", false);
  // Share the wire list across candidates so sorting and merging never copy opaque server data.
  auto list = std::make_shared<const Json>(reply.is_array() ? std::move(reply) : std::move(reply.at("items")));
  const auto& items = *list;
  result.items.reserve(items.size());
  std::optional<std::string> prefix;
  for (const auto& entry : items) {
    CompletionItem item;
    item.label = entry.at("label").get<std::string>();
    item.detail = entry.value("detail", "");
    if (entry.contains("documentation")) item.documentation = MarkupText(entry.at("documentation"));
    item.kind = CompletionKind(entry.value("kind", 1));
    item.filter_text = entry.value("filterText", "");
    item.sort_key = entry.value("sortText", "");
    if (entry.value("insertTextFormat", 1) == 2) item.insert_text_format = InsertTextFormat::Snippet;
    if (entry.contains("textEdit")) {
      item.text_edit = ReadEdit(entry.at("textEdit"));
      const auto range = item.text_edit->range;
      if (range.start.line != range.end.line || caret < range.start || range.end < caret ||
          !FitsDocument(*active, range)) continue;
    } else {
      // The editor's word range can also describe punctuation. Only replace a
      // matching prefix, so a trigger such as '.' survives accepting the item.
      item.insert_text = entry.value("insertText", item.label);
      const auto start = context.word_range.start;
      if (start.line == caret.line && start.column < caret.column && caret <= context.word_range.end) {
        if (!prefix) prefix = active->GetLineSlice(caret.line, start.column, caret.column - start.column);
        const auto& match = item.filter_text.empty() ? item.label : item.filter_text;
        if (match.starts_with(*prefix)) item.text_edit = TextEdit{{start, caret}, *item.insert_text};
      }
    }
    if (const auto extra = entry.find("additionalTextEdits"); extra != entry.end()) {
      for (const auto& edit : *extra) item.additional_text_edits.push_back(ReadEdit(edit));
      if (!std::ranges::all_of(item.additional_text_edits, [&](const TextEdit& edit) {
            return FitsDocument(*active, edit.range);
          })) continue;
    }
    if (resolve) {
      item.resolve = [weak = weak_from_this(), revision = request.version, original = std::shared_ptr<const Json>(list, &entry)] {
        return ResolveCompletion(weak, revision, original);
      };
    }
    result.items.push_back(std::move(item));
  }
  co_return result;
}

}  // namespace detail

Task<std::vector<LspWorkspaceSymbol>> LspClient::WorkspaceSymbolsAsync(std::string query) const {
  return detail::WorkspaceSymbols(session_, std::move(query));
}

Task<std::string> LspEditorBinding::HoverAsync(TextPosition position) const {
  return detail::Hover({document_}, position);
}

Task<std::vector<LspDocumentSymbol>> LspEditorBinding::DocumentSymbolsAsync() const {
  return detail::DocumentSymbols({document_});
}

Task<bool> LspEditorBinding::RefreshFoldingRangesAsync() const {
  return detail::RefreshFolds({document_});
}

Task<std::vector<LspCodeLens>> LspEditorBinding::CodeLensesAsync() const {
  return detail::CodeLensState::Query({document_});
}

Task<std::optional<LspCodeLens>> LspEditorBinding::ResolveCodeLensAsync(LspCodeLens lens) const {
  return detail::CodeLensState::Resolve({document_}, std::move(lens));
}

bool LspEditorBinding::IsSignatureHelpTrigger(std::string_view input, bool retrigger) const {
  if (!IsOpen() || !document_->session->Supports("signatureHelpProvider")) return false;
  const auto& provider = document_->session->Capabilities().at("signatureHelpProvider");
  return detail::HasTrigger(provider, "triggerCharacters", input) ||
         (retrigger && detail::HasTrigger(provider, "retriggerCharacters", input));
}

Task<std::optional<LspSignatureHelp>> LspEditorBinding::SignatureHelpAsync(TextPosition position,
    std::string trigger_character, bool retrigger) const {
  return detail::SignatureHelp({document_}, position, std::move(trigger_character), retrigger);
}

Task<std::vector<LspLocation>> LspEditorBinding::DefinitionAsync(TextPosition position) const {
  return detail::Locations({document_}, "definitionProvider", "textDocument/definition",
                           {{"position", detail::Position(position)}});
}

Task<std::vector<LspLocation>> LspEditorBinding::TypeDefinitionAsync(TextPosition position) const {
  return detail::Locations({document_}, "typeDefinitionProvider", "textDocument/typeDefinition",
                           {{"position", detail::Position(position)}});
}

Task<std::vector<LspLocation>> LspEditorBinding::ImplementationAsync(TextPosition position) const {
  return detail::Locations({document_}, "implementationProvider", "textDocument/implementation",
                           {{"position", detail::Position(position)}});
}

Task<std::vector<LspLocation>> LspEditorBinding::ReferencesAsync(TextPosition position, bool include_declaration) const {
  return detail::Locations({document_}, "referencesProvider", "textDocument/references",
                           {{"position", detail::Position(position)},
                            {"context", {{"includeDeclaration", include_declaration}}}});
}

}  // namespace huxerui::codeeditor
