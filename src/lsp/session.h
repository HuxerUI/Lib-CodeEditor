#pragma once

#include <huxerui/codeeditor/lsp.h>
#include <nlohmann/json.hpp>

#include <deque>
#include <functional>
#include <unordered_map>

#include "transport.h"

namespace huxerui::codeeditor::detail {

using Json = nlohmann::json;

/// Protocol state lives on the application thread. Only owned payloads cross the worker boundary.
class LspSession : public std::enable_shared_from_this<LspSession> {
 public:
  explicit LspSession(LspClientOptions options);

  Task<void> Start();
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
  Json capabilities_;
  int next_id_ = 1;
  std::unordered_map<int, Pending> pending_;
  std::deque<std::function<Json()>> outgoing_;
};

class LspDocument final : public CompletionProvider, public std::enable_shared_from_this<LspDocument> {
 public:
  LspDocument(std::shared_ptr<LspSession> connection, EditorController controller)
      : session(std::move(connection)), editor(std::move(controller)) {}

  bool Current() const;
  void Close();
  void ClearDiagnostics();
  void Publish(const Json& params);

  bool IsTriggerCharacter(std::string_view character) const override;
  bool NeedsLineText() const noexcept override { return false; }
  Task<CompletionResult> ProvideCompletions(CompletionContext context) override;

  std::shared_ptr<LspSession> session;
  EditorController editor;
  std::optional<Document> active;
  std::string uri;
  int version = 0;
  int sync_kind = 0;
  std::vector<LspDiagnostic> diagnostics;
};

Json Position(TextPosition pos);
Json Range(TextRange range);
TextPosition ReadPosition(const Json& value);
TextRange ReadRange(const Json& value);

}  // namespace huxerui::codeeditor::detail
