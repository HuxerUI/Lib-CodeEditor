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

TextEdit ReadEdit(const Json& edit) {
  return {ReadRange(edit.at("range")), edit.at("newText").get<std::string>()};
}

// The editor normally clamps out-of-bounds positions. Never redirect a server
// edit to a different line or column when its coordinates do not match.
bool FitsDocument(const Document& document, TextRange range) {
  // Slice endpoints round down to a code point boundary. The preceding unit
  // is empty past the end of the line or halfway through a surrogate pair.
  auto valid = [&](TextPosition pos) {
    return pos.column == 0 || !document.GetLineSlice(pos.line, pos.column - 1, 1).empty();
  };
  return range.end.line < document.GetLineCount() && valid(range.start) && valid(range.end);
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

Task<bool> Format(DocumentRequest request, unsigned tab_size, bool insert_spaces) {
  if (!tab_size) throw std::invalid_argument("Formatting requires a positive tab size");
  Json params = {{"options", {{"tabSize", tab_size}, {"insertSpaces", insert_spaces}}}};
  const auto reply = co_await request.Send("documentFormattingProvider", "textDocument/formatting", std::move(params));
  if (!request.Current() || reply.empty()) co_return false;
  std::vector<TextEdit> edits;
  edits.reserve(reply.size());
  for (const auto& entry : reply) {
    auto edit = ReadEdit(entry);
    if (!FitsDocument(*request.doc->active, edit.range)) co_return false;
    edits.push_back(std::move(edit));
  }
  co_return request.doc->editor.ApplyTextEdits(std::move(edits));
}

Task<std::vector<LspFileEdits>> Rename(DocumentRequest request, TextPosition position, std::string new_name) {
  Json params = {{"position", Position(position)}, {"newName", std::move(new_name)}};
  const auto reply = co_await request.Send("renameProvider", "textDocument/rename", std::move(params));
  std::vector<LspFileEdits> files;
  auto append = [&](const std::string& uri, std::optional<int> version, const Json& edits) {
    LspFileEdits file{Uri(uri), version, {}};
    file.edits.reserve(edits.size());
    for (const auto& edit : edits) file.edits.push_back(ReadEdit(edit));
    files.push_back(std::move(file));
  };
  if (reply.contains("documentChanges")) {
    for (const auto& change : reply.at("documentChanges")) {
      // Resource operations are not negotiated. Reject the entire result if
      // applying only the text edits would lose part of the proposed rename.
      if (change.contains("kind")) throw std::runtime_error("Unsupported LSP file operation");
      const auto& file = change.at("textDocument");
      std::optional<int> version;
      if (file.contains("version") && !file.at("version").is_null()) version = file.at("version").get<int>();
      append(file.at("uri").get<std::string>(), version, change.at("edits"));
    }
  } else if (reply.contains("changes")) {
    for (const auto& [uri, edits] : reply.at("changes").items()) append(uri, std::nullopt, edits);
  }
  co_return files;
}

}  // namespace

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
  const auto reply = co_await request.Send("completionProvider", "textDocument/completion", std::move(params));
  CompletionResult result;
  if (reply.is_null() || !request.Current()) co_return result;
  result.is_incomplete = reply.is_object() && reply.value("isIncomplete", false);
  const auto& items = reply.is_array() ? reply : reply.at("items");
  result.items.reserve(items.size());
  std::optional<std::string> prefix;
  for (const auto& entry : items) {
    CompletionItem item;
    item.label = entry.at("label").get<std::string>();
    item.detail = entry.value("detail", "");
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
    result.items.push_back(std::move(item));
  }
  co_return result;
}

}  // namespace detail

Task<std::string> LspEditorBinding::HoverAsync(TextPosition position) const {
  return detail::Hover({document_}, position);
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

Task<std::vector<LspLocation>> LspEditorBinding::ReferencesAsync(TextPosition position, bool include_declaration) const {
  return detail::Locations({document_}, "referencesProvider", "textDocument/references",
                           {{"position", detail::Position(position)},
                            {"context", {{"includeDeclaration", include_declaration}}}});
}

Task<bool> LspEditorBinding::FormatAsync(unsigned tab_size, bool insert_spaces) const {
  return detail::Format({document_}, tab_size, insert_spaces);
}

Task<std::vector<LspFileEdits>> LspEditorBinding::RenameAsync(TextPosition position, std::string new_name) const {
  return detail::Rename({document_}, position, std::move(new_name));
}

}  // namespace huxerui::codeeditor
