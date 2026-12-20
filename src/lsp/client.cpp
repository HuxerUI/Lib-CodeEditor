#include <huxerui/codeeditor/lsp.h>

#include "session.h"

#include <stdexcept>
#include <utility>

namespace huxerui::codeeditor {
namespace detail {
namespace {

Json ReadMessage(MessageReader& reader, ServerProcess& process) {
  for (;;) {
    if (auto body = reader.Next()) return Json::parse(*body);
    char chunk[8192];
    reader.Append({chunk, process.Read(chunk, sizeof(chunk))});
  }
}

void WriteMessage(ServerProcess& process, std::string_view body) {
  process.Write(MessageHeader(body.size()));
  process.Write(body);
}

// Task cancellation destroys the suspended frame without entering a catch clause.
struct CloseOnExit {
  LspSession* session;
  ~CloseOnExit() {
    if (session) session->Close();
  }
};

}  // namespace

LspSession::LspSession(LspClientOptions options) : options_(std::move(options)) {}

Task<void> LspSession::Start() {
  phase_ = Phase::Starting;
  CloseOnExit cleanup{this};
  tasks_ = UseApplicationTaskScope();
  auto process = co_await io_.Run(ServerProcess::Launch, options_.executable, options_.arguments);
  if (Closed()) throw std::runtime_error("LSP start cancelled");
  process_ = process;
  tasks_.Launch([session = shared_from_this(), process]() -> Task<void> {
    // The application scope can end before the host releases its bindings.
    // Cancelling the reader must also stop the process and detach its documents.
    CloseOnExit cleanup{session.get()};
    auto reader = std::make_shared<MessageReader>();
    try {
      while (!session->Closed()) {
        auto message = co_await session->io_.Run([reader, process] { return ReadMessage(*reader, *process); });
        if (session->Closed()) co_return;
        session->Dispatch(std::move(message));
      }
    } catch (...) {
      // A graceful exit owns the final close until WaitForExit finishes.
      if (session->phase_ == Phase::Exiting) cleanup.session = nullptr;
      else session->Close(std::current_exception());
    }
  });

  Json action_kinds = {"", "quickfix", "refactor", "refactor.extract", "refactor.inline", "refactor.rewrite",
                       "source", "source.organizeImports", "source.fixAll"};
  Json symbol_kinds = Json::array();
  for (int kind = 1; kind <= static_cast<int>(LspSymbolKind::TypeParameter); ++kind) symbol_kinds.push_back(kind);
  Json text_document = {
      {"synchronization", {{"didSave", true}}},
      {"semanticTokens", SemanticTokenCapabilities()},
      {"inlayHint", Json::object()},
      {"documentHighlight", Json::object()},
      {"codeLens", Json::object()},
      {"rename", {{"prepareSupport", true}, {"prepareSupportDefaultBehavior", 1}}},
      {"rangeFormatting", Json::object()},
      {"foldingRange", {{"lineFoldingOnly", true}}},
      {"documentSymbol", {{"hierarchicalDocumentSymbolSupport", true}, {"symbolKind", {{"valueSet", symbol_kinds}}}}},
      {"publishDiagnostics", {{"versionSupport", true}, {"dataSupport", true}}},
      {"codeAction", {{"codeActionLiteralSupport", {{"codeActionKind", {{"valueSet", std::move(action_kinds)}}}}},
                      {"isPreferredSupport", true}, {"disabledSupport", true}, {"dataSupport", true},
                      {"resolveSupport", {{"properties", {"edit"}}}}}},
      {"completion", {{"contextSupport", true}, {"completionItem", {
                          {"snippetSupport", true}, {"documentationFormat", {"plaintext", "markdown"}},
                          {"resolveSupport", {{"properties", {"detail", "documentation", "additionalTextEdits"}}}}}}}},
      {"signatureHelp", {{"contextSupport", true},
                         {"signatureInformation", {{"documentationFormat", {"plaintext", "markdown"}},
                                                   {"parameterInformation", {{"labelOffsetSupport", true}}},
                                                   {"activeParameterSupport", true}}}}},
      {"hover", {{"contentFormat", {"plaintext", "markdown"}}}},
      {"typeDefinition", {{"linkSupport", true}}},
      {"implementation", {{"linkSupport", true}}},
      {"definition", {{"linkSupport", true}}}};
  Json workspace = {{"workspaceEdit", {{"documentChanges", true}}},
                    {"symbol", {{"symbolKind", {{"valueSet", std::move(symbol_kinds)}}}}},
                    {"semanticTokens", {{"refreshSupport", true}}},
                    {"inlayHint", {{"refreshSupport", true}}}};
  Json params = {{"processId", nullptr}, {"rootUri", nullptr},
                 {"capabilities", {{"general", {{"positionEncodings", {"utf-16"}}}},
                                   {"workspace", std::move(workspace)},
                                   {"textDocument", std::move(text_document)}}}};
  if (options_.root_uri) params["rootUri"] = std::string(options_.root_uri->ToString());
  auto result = co_await Request("initialize", std::move(params));
  capabilities_ = result.at("capabilities");
  if (capabilities_.value("positionEncoding", "utf-16") != "utf-16") {
    throw std::runtime_error("LSP server did not negotiate UTF-16 positions");
  }
  Notify("initialized", Json::object());
  phase_ = Phase::Ready;
  cleanup.session = nullptr;
}

Task<void> LspSession::Stop() {
  if (Closed()) co_return;
  if (phase_ == Phase::Starting) {
    Close();
    co_return;
  }
  if (!Running()) throw std::logic_error("LSP shutdown already pending");
  phase_ = Phase::Stopping;
  CloseOnExit cleanup{this};
  co_await Request("shutdown", nullptr);
  if (Closed()) throw std::runtime_error("Language server closed before exit");
  phase_ = Phase::Exiting;
  co_await io_.Run([process = process_] {
    WriteMessage(*process, R"({"jsonrpc":"2.0","method":"exit"})");
    process->WaitForExit();
  });
}

void LspSession::Close(std::exception_ptr error) {
  if (Closed()) return;
  phase_ = Phase::Idle;
  if (process_) process_->Abort();
  process_.reset();
  for (auto& [uri, weak] : std::exchange(documents, {})) {
    if (auto document = weak.lock()) document->Close();
  }
  outgoing_.clear();
  if (!error) error = std::make_exception_ptr(std::runtime_error("Language server stopped"));
  for (auto& [id, request] : pending_) {
    request.timeout.Cancel();
    request.reply.Fail(error);
  }
  pending_.clear();
}

void LspSession::Enqueue(std::function<Json()> make) {
  if (!process_) throw std::runtime_error("No language server");
  outgoing_.push_back(std::move(make));
  // The first entry stays queued until written. Later changes and requests cannot overtake it.
  if (outgoing_.size() != 1) return;
  tasks_.Launch([weak = weak_from_this(), process = process_, io = io_]() -> Task<void> {
    try {
      while (auto session = weak.lock()) {
        if (session->outgoing_.empty()) break;
        auto make_message = std::move(session->outgoing_.front());
        co_await io.Run([process, make = std::move(make_message)] { WriteMessage(*process, make().dump()); });
        if (session->Closed()) break;
        session->outgoing_.pop_front();
      }
    } catch (...) {
      if (auto session = weak.lock()) session->Close(std::current_exception());
    }
  });
}

void LspSession::Send(Json message) {
  message["jsonrpc"] = "2.0";
  Enqueue([message = std::move(message)]() mutable { return std::move(message); });
}

void LspSession::Notify(std::string method, Json params) {
  Send({{"method", std::move(method)}, {"params", std::move(params)}});
}

Task<Json> LspSession::Request(std::string method, Json params) {
  return AwaitCallback<Json>([self = shared_from_this(), method = std::move(method), params = std::move(params)]
                             (CallbackCompletion<Json> reply) mutable {
    const int id = self->next_id_++;
    const auto weak = self->weak_from_this();
    self->Send({{"id", id}, {"method", std::move(method)}, {"params", std::move(params)}});
    auto timer = self->tasks_.Launch([weak, id, delay = self->options_.request_timeout]() -> Task<void> {
      co_await Delay(delay);
      if (auto session = weak.lock()) session->Cancel(id);
    });
    self->pending_.emplace(id, Pending{reply, timer});
    return [weak, id]() noexcept {
      if (auto session = weak.lock()) session->Cancel(id);
    };
  });
}

void LspSession::Cancel(int id) {
  auto request = pending_.extract(id);
  if (!request) return;
  request.mapped().timeout.Cancel();
  request.mapped().reply.Fail(std::make_exception_ptr(std::runtime_error("LSP request timed out")));
  try {
    Notify("$/cancelRequest", {{"id", id}});
  } catch (...) {
    Close(std::current_exception());
  }
}

void LspSession::Dispatch(Json message) {
  if (message.at("jsonrpc") != "2.0") throw std::runtime_error("Invalid JSON-RPC version");
  if (message.contains("method")) {
    if (message["method"] == "textDocument/publishDiagnostics" && Running()) {
      auto& params = message.at("params");
      auto it = documents.find(params.at("uri").get<std::string>());
      if (it != documents.end()) {
        if (auto document = it->second.lock()) document->Publish(params);
      }
      return;
    }
    if (message.contains("id")) {
      const bool semantic = message["method"] == "workspace/semanticTokens/refresh";
      if (Running() && (semantic || message["method"] == "workspace/inlayHint/refresh")) {
        Send({{"id", message["id"]}, {"result", nullptr}});
        const auto type = semantic ? DecorationType::SemanticHighlight : DecorationType::InlayHint;
        for (const auto& [uri, weak] : documents) {
          if (auto doc = weak.lock(); doc && doc->Current()) doc->RefreshDecorations(type);
        }
        return;
      }
      Send({{"id", message["id"]}, {"error", {{"code", -32601}, {"message", "Method not supported"}}}});
    }
    return;
  }
  if (!message.contains("id") || !message["id"].is_number_integer()) return;
  auto request = pending_.extract(message["id"].get<int>());
  if (!request) return;
  request.mapped().timeout.Cancel();
  if (message.contains("result")) {
    request.mapped().reply.Complete(std::move(message["result"]));
  } else {
    request.mapped().reply.Fail(std::make_exception_ptr(std::runtime_error(message["error"].dump())));
  }
}

}  // namespace detail

LspClient::LspClient(LspClientOptions options) : options_(std::move(options)) {
  if (options_.executable.empty() || options_.request_timeout.count() <= 0) {
    throw std::invalid_argument("A server executable and positive LSP request timeout are required");
  }
}

LspClient::~LspClient() {
  if (session_) session_->Close();
}

Task<void> LspClient::StartAsync() {
  if (session_ && !session_->Closed()) throw std::logic_error("Language server already started");
  auto session = std::make_shared<detail::LspSession>(options_);
  session_ = session;
  co_await session->Start();
}

Task<void> LspClient::StopAsync() {
  if (auto session = session_) co_await session->Stop();
}

bool LspClient::IsRunning() const noexcept { return session_ && session_->Running(); }

}  // namespace huxerui::codeeditor
