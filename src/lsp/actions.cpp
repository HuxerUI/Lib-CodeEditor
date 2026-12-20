#include "session.h"

#include <algorithm>
#include <stdexcept>

namespace huxerui::codeeditor {
namespace detail {

TextEdit ReadEdit(const Json& edit) {
  return {ReadRange(edit.at("range")), edit.at("newText").get<std::string>()};
}

namespace {

std::optional<std::vector<LspFileEdits>> ReadWorkspaceEdit(const Json& reply) {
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
      // applying only the text edits would lose part of the proposed workspace edit.
      if (change.contains("kind")) return std::nullopt;
      const auto& file = change.at("textDocument");
      std::optional<int> version;
      if (file.contains("version") && !file.at("version").is_null()) version = file.at("version").get<int>();
      append(file.at("uri").get<std::string>(), version, change.at("edits"));
    }
  } else if (reply.contains("changes")) {
    for (const auto& [uri, edits] : reply.at("changes").items()) append(uri, std::nullopt, edits);
  }
  return files;
}

bool ApplyLocalEdits(const LspDocument& doc, std::vector<TextEdit> edits) {
  if (edits.empty() || !doc.Current()) return false;
  for (const auto& edit : edits) {
    if (!FitsDocument(*doc.active, edit.range)) return false;
  }
  return doc.editor.ApplyTextEdits(std::move(edits));
}

Task<bool> Format(DocumentRequest request, unsigned tab_size, bool insert_spaces,
                  std::optional<TextRange> range = std::nullopt) {
  if (!tab_size) throw std::invalid_argument("Formatting requires a positive tab size");
  Json params = {{"options", {{"tabSize", tab_size}, {"insertSpaces", insert_spaces}}}};
  if (range) {
    if (!request.Current() || range->isCollapsed() || !FitsDocument(*request.doc->active, *range)) co_return false;
    params["range"] = Range(*range);
  }
  const auto reply = co_await request.Send(range ? "documentRangeFormattingProvider" : "documentFormattingProvider",
                                           range ? "textDocument/rangeFormatting" : "textDocument/formatting",
                                           std::move(params));
  if (!request.Current() || reply.empty()) co_return false;
  std::vector<TextEdit> edits;
  edits.reserve(reply.size());
  for (const auto& entry : reply) edits.push_back(ReadEdit(entry));
  co_return ApplyLocalEdits(*request.doc, std::move(edits));
}

bool SupportsPrepareRename(const LspDocument& doc) {
  if (!doc.Current()) return false;
  const auto& caps = doc.session->Capabilities();
  const auto provider = caps.find("renameProvider");
  return provider != caps.end() && provider->is_object() && provider->value("prepareProvider", false);
}

Task<std::optional<LspRenamePreparation>> PrepareRename(DocumentRequest request, TextPosition position) {
  if (!request.Current() || !SupportsPrepareRename(*request.doc) ||
      !FitsDocument(*request.doc->active, {position, position})) co_return std::nullopt;
  Json params = {{"position", Position(position)}};
  const auto reply = co_await request.Send("renameProvider", "textDocument/prepareRename", std::move(params));
  if (!request.Current() || reply.is_null()) co_return std::nullopt;
  LspRenamePreparation result;
  if (reply.value("defaultBehavior", false)) co_return result;
  if (reply.contains("defaultBehavior")) co_return std::nullopt;
  result.range = ReadRange(reply.contains("range") ? reply.at("range") : reply);
  if (!FitsDocument(*request.doc->active, *result.range)) co_return std::nullopt;
  if (reply.contains("placeholder")) result.placeholder = reply.at("placeholder").get<std::string>();
  co_return result;
}

Task<std::vector<LspFileEdits>> Rename(DocumentRequest request, TextPosition position, std::string new_name) {
  Json params = {{"position", Position(position)}, {"newName", std::move(new_name)}};
  const auto reply = co_await request.Send("renameProvider", "textDocument/rename", std::move(params));
  auto files = ReadWorkspaceEdit(reply);
  if (!files) throw std::runtime_error("Unsupported LSP file operation");
  co_return std::move(*files);
}

bool Relevant(TextRange range, TextRange diagnostic) {
  // A missing token often produces an empty diagnostic at the end of a selection.
  if (range.isCollapsed()) return diagnostic.start <= range.start && range.start <= diagnostic.end;
  if (diagnostic.isCollapsed()) return range.start <= diagnostic.start && diagnostic.start <= range.end;
  return range.overlaps(diagnostic);
}

}  // namespace

// An action may outlive both the menu and its editor. Keep the original
// payload only for deferred edits and never retain a session through a menu.
struct CodeActionState {
  std::weak_ptr<LspDocument> source;
  int version;
  Json unresolved;

  bool Matches(const std::shared_ptr<LspDocument>& doc) const {
    return source.lock() == doc && version == doc->version && doc->Current();
  }

  static LspCodeAction Read(const DocumentRequest& request, Json entry, bool can_resolve) {
    LspCodeAction action;
    action.title = entry.at("title").get<std::string>();
    action.kind = entry.value("kind", "");
    action.is_preferred = entry.value("isPreferred", false);
    if (entry.contains("disabled")) action.disabled_reason = entry.at("disabled").at("reason").get<std::string>();
    if (entry.contains("command")) {
      const auto& command = entry.at("command");
      action.command = (command.is_string() ? command : command.at("command")).get<std::string>();
    }
    auto state = std::make_shared<CodeActionState>();
    state->source = request.doc;
    state->version = request.version;
    if (entry.contains("edit")) {
      auto files = ReadWorkspaceEdit(entry.at("edit"));
      if (files) action.edits = std::move(*files);
      else action.disabled_reason = "Unsupported LSP file operation";
    } else if (can_resolve && !action.disabled_reason && !action.command) {
      state->unresolved = std::move(entry);
    }
    action.state_ = std::move(state);
    return action;
  }

  static Task<std::optional<LspCodeAction>> Resolve(DocumentRequest request, LspCodeAction action) {
    if (!action.state_ || !action.state_->Matches(request.doc)) co_return std::nullopt;
    if (!action.NeedsResolve()) co_return action;
    auto reply = co_await request.doc->session->Request("codeAction/resolve", action.state_->unresolved);
    if (!request.Current() || reply.is_null()) co_return std::nullopt;
    co_return Read(request, std::move(reply), false);
  }
};

Task<std::vector<LspCodeAction>> CodeActions(DocumentRequest request, TextRange range, std::string only) {
  std::vector<LspCodeAction> actions;
  if (!request.Current() || !request.doc->session->Supports("codeActionProvider") ||
      !FitsDocument(*request.doc->active, range)) co_return actions;
  Json diagnostics = Json::array();
  for (const auto& item : request.doc->diagnostic_items) {
    if (Relevant(range, ReadRange(item.at("range")))) diagnostics.push_back(item);
  }
  Json context = {{"diagnostics", std::move(diagnostics)}, {"triggerKind", 1}};
  if (!only.empty()) context["only"] = Json::array({only});
  Json params = {{"range", Range(range)}, {"context", std::move(context)}};
  auto reply = co_await request.Send("codeActionProvider", "textDocument/codeAction", std::move(params));
  if (!request.Current() || reply.is_null()) co_return actions;
  const auto& provider = request.doc->session->Capabilities().at("codeActionProvider");
  const bool resolve = provider.is_object() && provider.value("resolveProvider", false);
  for (auto& entry : reply) {
    const auto kind = entry.value("kind", "");
    if (!only.empty() && kind != only && !kind.starts_with(only + ".")) continue;
    actions.push_back(CodeActionState::Read(request, std::move(entry), resolve));
  }
  co_return actions;
}

}  // namespace detail

Task<bool> LspEditorBinding::FormatAsync(unsigned tab_size, bool insert_spaces) const {
  return detail::Format({document_}, tab_size, insert_spaces);
}

Task<bool> LspEditorBinding::FormatRangeAsync(TextRange range, unsigned tab_size, bool insert_spaces) const {
  return detail::Format({document_}, tab_size, insert_spaces, range.normalized());
}

bool LspEditorBinding::SupportsPrepareRename() const {
  return detail::SupportsPrepareRename(*document_);
}

Task<std::optional<LspRenamePreparation>> LspEditorBinding::PrepareRenameAsync(TextPosition position) const {
  return detail::PrepareRename({document_}, position);
}

Task<std::vector<LspFileEdits>> LspEditorBinding::RenameAsync(TextPosition position, std::string new_name) const {
  return detail::Rename({document_}, position, std::move(new_name));
}

bool LspCodeAction::NeedsResolve() const {
  return state_ && !state_->unresolved.is_null();
}

Task<std::vector<LspCodeAction>> LspEditorBinding::CodeActionsAsync(TextRange range, std::string only) const {
  return detail::CodeActions({document_}, range.normalized(), std::move(only));
}

Task<std::optional<LspCodeAction>> LspEditorBinding::ResolveCodeActionAsync(LspCodeAction action) const {
  return detail::CodeActionState::Resolve({document_}, std::move(action));
}

bool LspEditorBinding::ApplyCodeAction(const LspCodeAction& action) const {
  if (!action.state_ || !action.state_->Matches(document_) || action.disabled_reason || action.command ||
      action.NeedsResolve() || action.edits.size() != 1) return false;
  const auto& file = action.edits.front();
  if (file.uri.ToString() != document_->uri || (file.version && *file.version != document_->version)) return false;
  return detail::ApplyLocalEdits(*document_, file.edits);
}

}  // namespace huxerui::codeeditor
