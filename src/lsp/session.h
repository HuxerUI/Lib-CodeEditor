#pragma once

#include <huxerui/codeeditor/lsp.h>
#include <nlohmann/json.hpp>

#include <deque>
#include <functional>
#include <unordered_map>

#include "transport.h"

namespace huxerui::codeeditor::detail {

using Json = nlohmann::json;
class ViewportDecorations;

/// Protocol state lives on the application thread. Only owned payloads cross the worker boundary.
class LspSession : public std::enable_shared_from_this<LspSession> {
 public:
  explicit LspSession(LspClientOptions options);

  Task<void> Start(std::optional<LspStreams> streams);
  Task<void> Stop();
  void Close(std::exception_ptr error = {});
  bool Running() const { return phase_ == Phase::Ready; }
  bool Closed() const { return phase_ == Phase::Idle; }

  Task<Json> Request(std::string method, Json params);
  void Notify(std::string method, Json params);
  void Enqueue(std::function<Json()> make);
  const Json& Capabilities() const { return capabilities_; }
  bool Supports(std::string_view name) const {
    const auto it = capabilities_.find(name);
    return it != capabilities_.end() && (it->is_object() || *it == true);
  }
  std::size_t MaxDocumentBytes() const { return options_.max_document_bytes; }

  // Versions keep increasing even when a URI is closed and reopened.
  int next_version = 1;
  std::unordered_map<std::string, std::weak_ptr<LspDocument>> documents;

 private:
  enum class Phase { Idle, Starting, Ready, Stopping, Exiting };
  struct Pending {
    CallbackCompletion<Json> reply;
    TaskHandle timeout;
  };

  void Send(Json message);
  void Dispatch(Json message);
  void Cancel(int id);

  LspClientOptions options_;
  Phase phase_ = Phase::Idle;
  TaskScope tasks_;
  WorkerExecutor io_ = WorkerExecutor::ThreadPool(2);
  std::shared_ptr<ServerProcess> process_;
  std::optional<LspStreams> streams_;
  TaskHandle reader_;
  TaskHandle writer_;
  std::optional<CallbackCompletion<void>> exit_;
  Json capabilities_;
  int next_id_ = 1;
  std::unordered_map<int, Pending> pending_;
  std::deque<std::function<Json()>> outgoing_;
};

class LspDocument final : public CompletionProvider, public std::enable_shared_from_this<LspDocument> {
 public:
  LspDocument(std::shared_ptr<LspSession> connection, EditorController controller, LspEditorOptions options)
      : session(std::move(connection)), editor(std::move(controller)), options(options) {}

  bool Current() const;
  void Close();
  void ClearDiagnostics();
  void Publish(Json& params);
  void InstallDecorations();
  void RefreshDecorations(DecorationType type);
  void RemoveDecorations();

  bool IsTriggerCharacter(std::string_view character) const override;
  bool NeedsLineText() const noexcept override { return false; }
  Task<CompletionResult> ProvideCompletions(CompletionContext context) override;

  std::shared_ptr<LspSession> session;
  EditorController editor;
  LspEditorOptions options;
  std::vector<std::shared_ptr<ViewportDecorations>> decorations;
  std::shared_ptr<DecorationProvider> occurrences;
  std::shared_ptr<PushDecorationProvider> diagnostic_provider;
  std::shared_ptr<PushDecorationProvider> fold_provider;
  std::optional<Document> active;
  std::string uri;
  int version = 0;
  int sync_kind = 0;
  std::vector<LspDiagnostic> diagnostics;
  Json diagnostic_items;
};

// A lazy task can start after a document switch, and the same binding can reopen
// the same URI while awaiting a reply. Capture the version when creating the task.
struct DocumentRequest {
  std::shared_ptr<LspDocument> doc;
  int version = doc->version;

  bool Current() const { return doc->version == version && doc->Current(); }
  Task<Json> Send(const char* capability, const char* method, Json params) const;
};

Json SemanticTokenCapabilities();
LineDecorations<StyleSpan> DecodeSemanticTokens(const DocumentSnapshot& snapshot, const Json& types, const Json& reply);
LineDecorations<InlayHint> DecodeInlayHints(const DocumentSnapshot& snapshot, const Json& reply);

TextEdit ReadEdit(const Json& edit);

// The editor normally clamps out-of-bounds positions. Never redirect a server
// edit to a different line or column when its coordinates do not match.
bool FitsDocument(const auto& document, TextRange range) {
  // Slice endpoints round down to a code point boundary. The preceding unit
  // is empty past the end of the line or halfway through a surrogate pair.
  auto valid = [&](TextPosition pos) {
    return pos.column == 0 || !document.GetLineSlice(pos.line, pos.column - 1, 1).empty();
  };
  return range.end.line < document.GetLineCount() && valid(range.start) && valid(range.end);
}

Json Position(TextPosition pos);
Json Range(TextRange range);
TextPosition ReadPosition(const Json& value);
TextRange ReadRange(const Json& value);

}  // namespace huxerui::codeeditor::detail
