#include <huxerui/codeeditor/lsp.h>

#include "session.h"

#include <cstring>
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

Task<Json> ReadStreamMessage(MessageReader& reader, AsyncInputStream& input, const WorkerExecutor& io) {
  while (true) {
    if (auto body = reader.Next()) {
      co_return co_await io.Run([](std::string text) { return Json::parse(text); }, std::move(*body));
    }
    auto bytes = co_await input.ReadAsync(64 * 1024);
    if (!bytes.Succeeded()) throw std::runtime_error(bytes.Error().message);
    reader.Append({reinterpret_cast<const char*>(bytes->data()), bytes->size()});
  }
}

Bytes EncodeMessage(std::function<Json()> make) {
  const auto body = make().dump();
  const auto header = MessageHeader(body.size());
  Bytes bytes(header.size() + body.size());
  std::memcpy(bytes.data(), header.data(), header.size());
  std::memcpy(bytes.data() + header.size(), body.data(), body.size());
  return bytes;
}

// Task cancellation destroys the suspended frame without entering a catch clause.
struct CloseOnExit {
  LspSession* session;
  TaskHandle deadline;
  ~CloseOnExit() {
    deadline.Cancel();
    if (session) session->Close();
  }
};

}  // namespace

LspSession::LspSession(LspClientOptions options) : options_(std::move(options)) {}

Task<void> LspSession::Start(std::optional<LspStreams> streams) {
  phase_ = Phase::Starting;
  CloseOnExit cleanup{this};
  tasks_ = UseApplicationTaskScope();
  if (streams) {
    if (!streams->input_ || !streams->output_) throw std::invalid_argument("LSP streams already moved");
    streams_ = std::move(streams);
  } else {
#ifdef CODEEDITOR_LSP_STDIO
    auto process = co_await io_.Run(ServerProcess::Launch, options_.executable, options_.arguments);
    if (Closed()) throw std::runtime_error("LSP start cancelled");
    process_ = std::move(process);
#else
    throw std::logic_error("LSP stdio is unavailable in this build. Use StartAsync(LspStreams).");
#endif
  }
  reader_ = tasks_.Launch([session = shared_from_this(), process = process_,
                           input = streams_ ? streams_->input_ : nullptr]() -> Task<void> {
    // The application scope may be cancelled before the host releases its bindings.
    CloseOnExit cleanup{session.get()};
    auto reader = std::make_shared<MessageReader>();
    try {
      while (!session->Closed()) {
        auto message = input ? co_await ReadStreamMessage(*reader, *input, session->io_)
                             : co_await session->io_.Run([reader, process] { return ReadMessage(*reader, *process); });
        if (session->Closed()) co_return;
        session->Dispatch(std::move(message));
      }
    } catch (...) {
      session->reader_ = {};
      // The peer may close as soon as it receives exit, before the writer has resumed.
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
  // There is no request timer after shutdown replies. Bound both the last write and output finalization.
  cleanup.deadline = tasks_.Launch([weak = weak_from_this(), delay = options_.request_timeout]() -> Task<void> {
    co_await Delay(delay);
    if (auto session = weak.lock(); session && session->phase_ == Phase::Exiting) {
      session->Close(std::make_exception_ptr(std::runtime_error("LSP exit timed out")));
    }
  });
  // Serialize exit with all earlier writes, including a shutdown write whose reply arrived first.
  co_await AwaitCallback<void>([this](CallbackCompletion<void> done) {
    Send({{"method", "exit"}});
    exit_ = done;
    return nullptr;
  });
}

void LspSession::Close(std::exception_ptr error) {
  if (Closed()) return;
  phase_ = Phase::Idle;
  if (process_) process_->Abort();
  process_.reset();
  if (streams_ && streams_->close_) streams_->close_();
  reader_.Cancel();
  writer_.Cancel();
  streams_.reset();
  for (auto& [uri, weak] : std::exchange(documents, {})) {
    if (auto document = weak.lock()) document->Close();
  }
  outgoing_.clear();
  if (!error) error = std::make_exception_ptr(std::runtime_error("Language server stopped"));
  if (exit_) std::exchange(exit_, std::nullopt)->Fail(error);
  for (auto& [id, request] : pending_) {
    request.timeout.Cancel();
    request.reply.Fail(error);
  }
  pending_.clear();
}

void LspSession::Enqueue(std::function<Json()> make) {
  if (Closed()) throw std::runtime_error("No language server");
  if (exit_) return;
  outgoing_.push_back(std::move(make));
  // The first entry stays queued until written. Later changes and requests cannot overtake it.
  if (outgoing_.size() != 1) return;
  writer_ = tasks_.Launch([session = shared_from_this(), process = process_,
                           output = streams_ ? streams_->output_ : nullptr]() -> Task<void> {
    try {
      while (!session->outgoing_.empty()) {
        auto make = std::move(session->outgoing_.front());
        if (output) {
          auto bytes = co_await session->io_.Run(EncodeMessage, std::move(make));
          if (session->Closed()) co_return;
          auto written = co_await output->WriteAsync(std::move(bytes));
          if (!written.Succeeded()) throw std::runtime_error(written.Error().message);
        } else {
          co_await session->io_.Run([process, make = std::move(make)] { WriteMessage(*process, make().dump()); });
        }
        if (session->Closed()) co_return;
        session->outgoing_.pop_front();
      }
      if (!session->exit_) co_return;
      if (output) {
        auto closed = co_await output->CloseAsync();
        if (!closed.Succeeded()) throw std::runtime_error(closed.Error().message);
      } else {
        co_await session->io_.Run([process] { process->WaitForExit(); });
      }
      if (session->exit_) session->exit_->Complete();
    } catch (...) {
      session->writer_ = {};
      session->Close(std::current_exception());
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

LspStreams::LspStreams(AsyncInputStream input, AsyncOutputStream output)
    : input_(std::make_shared<AsyncInputStream>(std::move(input))),
      output_(std::make_shared<AsyncOutputStream>(std::move(output))) {}

LspClient::LspClient(LspClientOptions options) : options_(std::move(options)) {
  if (options_.request_timeout.count() <= 0) throw std::invalid_argument("A positive LSP request timeout is required");
}

LspClient::~LspClient() {
  if (session_) session_->Close();
}

Task<void> LspClient::StartAsync() {
  return Start(std::nullopt);
}

Task<void> LspClient::StartAsync(LspStreams streams) {
  return Start(std::move(streams));
}

Task<void> LspClient::Start(std::optional<LspStreams> streams) {
  if (streams && (!options_.executable.empty() || !options_.arguments.empty())) {
    throw std::invalid_argument("LSP streams cannot be combined with process options");
  }
  if (!streams && options_.executable.empty()) throw std::invalid_argument("An LSP executable is required for stdio");
  if (session_ && !session_->Closed()) throw std::logic_error("Language server already started");
  auto session = std::make_shared<detail::LspSession>(options_);
  session_ = session;
  co_await session->Start(std::move(streams));
}

Task<void> LspClient::StopAsync() {
  if (auto session = session_) co_await session->Stop();
}

bool LspClient::IsRunning() const noexcept { return session_ && session_->Running(); }

}  // namespace huxerui::codeeditor
