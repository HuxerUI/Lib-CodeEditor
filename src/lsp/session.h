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
  const Json& Capabilities() const { return capabilities_; }

 private:
  enum class Phase { Idle, Starting, Ready, Stopping, Exiting };
  struct Pending {
    CallbackCompletion<Json> reply;
    TaskHandle timeout;
  };

  void Send(Json message);
  void Enqueue(std::function<Json()> make);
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

}  // namespace huxerui::codeeditor::detail
