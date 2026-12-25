#include "session.h"

#include <algorithm>
#include <stdexcept>

namespace huxerui::codeeditor {
namespace detail {

Json Position(TextPosition pos) {
  return {{"line", pos.line}, {"character", pos.column}};
}

Json Range(TextRange range) {
  return {{"start", Position(range.start)}, {"end", Position(range.end)}};
}

TextPosition ReadPosition(const Json& value) {
  auto index = [](const Json& field) {
    if (!field.is_number_integer() || field < 0 || field > INT32_MAX) {
      throw std::runtime_error("Invalid LSP position");
    }
    return field.get<std::size_t>();
  };
  return {index(value.at("line")), index(value.at("character"))};
}

TextRange ReadRange(const Json& value) {
  TextRange range{ReadPosition(value.at("start")), ReadPosition(value.at("end"))};
  if (range.end < range.start) throw std::runtime_error("Reversed LSP range");
  return range;
}

bool LspDocument::Current() const {
  return active && session->Running() && editor.GetDocument() == active;
}

void LspDocument::ClearDiagnostics() {
  diagnostic_items = nullptr;
  if (diagnostics.empty()) return;
  diagnostics.clear();
  if (diagnostic_provider && editor.GetDocument() == active) diagnostic_provider->Clear();
}

void LspDocument::Close() {
  if (!active) return;
  ClearDiagnostics();
  RemoveDecorations();
  if (session->Supports("completionProvider")) editor.RemoveCompletionProvider(shared_from_this());
  active.reset();
  session->documents.erase(uri);
  if (session->Running()) session->Notify("textDocument/didClose", {{"textDocument", {{"uri", uri}}}});
}

void LspDocument::Publish(Json& params) {
  if (!Current() || (params.contains("version") && params["version"] != version)) return;
  std::vector<LspDiagnostic> next;
  LineDecorations<Diagnostic> lines;
  for (const auto& item : params.at("diagnostics")) {
    const auto range = ReadRange(item.at("range"));
    if (range.end.line >= active->GetLineCount()) continue;
    const auto severity = static_cast<DiagnosticSeverity>(std::clamp(item.value("severity", 1), 1, 4) - 1);
    next.push_back({range, severity, item.at("message").get<std::string>()});
    for (auto line = range.start.line; line <= range.end.line; ++line) {
      const auto width = active->GetLineColumns(line);
      const auto from = line == range.start.line ? range.start.column : 0;
      const auto to = line == range.end.line ? std::min(width, range.end.column) : width;
      if (to > from) {
        lines[line].push_back({static_cast<uint32_t>(from), static_cast<uint32_t>(to - from), severity});
      }
    }
  }
  // Each publication replaces the previous diagnostics, including an empty publication.
  diagnostics = std::move(next);
  // Some servers identify fixes through opaque diagnostic data and source codes.
  diagnostic_items = session->Supports("codeActionProvider") ? std::move(params.at("diagnostics")) : Json(nullptr);
  if (diagnostic_provider) {
    DecorationResult result;
    result.diagnostics.values = std::move(lines);
    diagnostic_provider->Publish(std::move(result));
  }
}

}  // namespace detail

LspEditorBinding::LspEditorBinding(LspClient& client, EditorController editor, LspEditorOptions options) {
  if (!client.IsRunning()) throw std::logic_error("Start the LSP client before binding an editor");
  document_ = std::make_shared<detail::LspDocument>(client.session_, std::move(editor), options);
}

LspEditorBinding::~LspEditorBinding() { CloseDocument(); }

bool LspEditorBinding::OpenDocument(Uri uri, std::string language_id) {
  auto& doc = *document_;
  auto& session = *doc.session;
  CloseDocument();
  auto active = doc.editor.GetDocument();
  if (!active || !session.Running() || session.documents.contains(uri.ToString())) return false;
  if (session.MaxDocumentBytes() && active->GetByteLength() > session.MaxDocumentBytes()) return false;
  const auto sync = session.Capabilities().value("textDocumentSync", detail::Json(0));
  doc.sync_kind = sync.is_object() ? sync.value("change", 0) : sync.get<int>();
  if (doc.sync_kind != 1 && doc.sync_kind != 2) return false;
  doc.uri = uri.ToString();
  doc.active = std::move(active);
  doc.version = session.next_version++;
  session.documents[doc.uri] = document_;
  // Capture only the immutable snapshot on the application thread. Materialize UTF-8 in send order.
  session.Enqueue([snapshot = doc.active->CreateSnapshot(), name = doc.uri, version = doc.version,
                   language = std::move(language_id)] {
    detail::Json file = {{"uri", name}, {"languageId", language}, {"version", version}, {"text", snapshot.GetText()}};
    return detail::Json{{"jsonrpc", "2.0"}, {"method", "textDocument/didOpen"},
                        {"params", {{"textDocument", std::move(file)}}}};
  });
  if (session.Supports("completionProvider")) doc.editor.AddCompletionProvider(document_);
  doc.InstallDecorations();
  return true;
}

void LspEditorBinding::OnTextChanged(const TextChangedEvent& event) {
  auto& doc = *document_;
  if (!doc.active || event.changes.empty()) return;
  auto& session = *doc.session;
  if (!doc.Current() || (session.MaxDocumentBytes() && doc.active->GetByteLength() > session.MaxDocumentBytes())) {
    CloseDocument();
    return;
  }
  doc.ClearDiagnostics();
  doc.version = session.next_version++;
  DocumentSnapshot full;
  std::vector<TextEdit> edits;
  if (doc.sync_kind == 1) {
    full = doc.active->CreateSnapshot();
  } else {
    edits.reserve(event.changes.size());
    for (const auto& change : event.changes) edits.push_back({change.range, change.new_text});
  }
  session.Enqueue([name = doc.uri, version = doc.version, full = std::move(full), edits = std::move(edits)]() mutable {
    detail::Json changes = detail::Json::array();
    if (edits.empty()) changes.push_back({{"text", full.GetText()}});
    for (auto& edit : edits) {
      changes.push_back({{"range", detail::Range(edit.range)}, {"text", std::move(edit.new_text)}});
    }
    detail::Json params = {{"textDocument", {{"uri", name}, {"version", version}}},
                           {"contentChanges", std::move(changes)}};
    return detail::Json{{"jsonrpc", "2.0"}, {"method", "textDocument/didChange"}, {"params", std::move(params)}};
  });
}

bool LspEditorBinding::OnDocumentSaved(int saved_version) {
  const auto& doc = *document_;
  if (!doc.Current() || saved_version != doc.version) return false;
  const auto& sync = doc.session->Capabilities().at("textDocumentSync");
  const auto save = sync.find("save");
  if (save == sync.end() || (!save->is_object() && *save != true)) return false;
  if (save->is_object() && save->value("includeText", false)) {
    // A later edit can arrive before the writer runs. Only send the saved snapshot.
    doc.session->Enqueue([uri = doc.uri, snapshot = doc.active->CreateSnapshot()] {
      return detail::Json{{"jsonrpc", "2.0"}, {"method", "textDocument/didSave"},
                          {"params", {{"textDocument", {{"uri", uri}}}, {"text", snapshot.GetText()}}}};
    });
  } else {
    doc.session->Notify("textDocument/didSave", {{"textDocument", {{"uri", doc.uri}}}});
  }
  return true;
}

void LspEditorBinding::CloseDocument() { document_->Close(); }

bool LspEditorBinding::IsOpen() const { return document_->Current(); }

int LspEditorBinding::GetVersion() const { return IsOpen() ? document_->version : 0; }

const std::vector<LspDiagnostic>& LspEditorBinding::GetDiagnostics() const { return document_->diagnostics; }

}  // namespace huxerui::codeeditor
