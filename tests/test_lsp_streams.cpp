#include "lsp_test.h"

#include <cstring>

#include "lsp/session.h"

namespace {

using namespace huxerui;
using namespace std::chrono_literals;
using lsp_test::Run;
namespace ce = huxerui::codeeditor;
using ce::detail::Json;

// An in-memory peer can respond before the corresponding write completes.
struct Peer {
  std::string incoming;
  std::vector<std::string> methods;
  bool finished = false;
  bool aborted = false;
  std::string stall;
  bool stalled = false;
  bool disconnect = false;
  bool eof = false;
  bool hold_hover = false;
  Json delayed;

  void Reply(const Json& request, Json result) {
    auto body = Json{{"jsonrpc", "2.0"}, {"id", request.at("id")}, {"result", std::move(result)}}.dump();
    incoming += ce::detail::MessageHeader(body.size()) + body;
  }

  AsyncInputStream Reader() {
    return AsyncInputStream::FromReader([this](std::stop_token, std::size_t maximum) -> Task<IoResult<Bytes>> {
      while (incoming.empty() && !eof) co_await Delay(2ms);
      Bytes bytes(std::min({maximum, incoming.size(), std::size_t{17}}));
      std::memcpy(bytes.data(), incoming.data(), bytes.size());
      incoming.erase(0, bytes.size());
      co_return IoResult<Bytes>::Success(std::move(bytes));
    });
  }

  AsyncOutputStream Writer() {
    return AsyncOutputStream::FromWriter([this](std::stop_token, Bytes bytes) -> Task<IoResult<void>> {
      ce::detail::MessageReader reader;
      reader.Append({reinterpret_cast<const char*>(bytes.data()), bytes.size()});
      const auto request = Json::parse(reader.Next().value());
      const auto method = request.at("method").get<std::string>();
      methods.push_back(method);
      if (method == stall) {
        stalled = true;
        co_await Delay(1h);
      }
      if (method == "initialize") {
        Reply(request, {{"capabilities", {{"hoverProvider", true}, {"textDocumentSync", 2}}}});
      } else if (method == "textDocument/hover") {
        if (disconnect) eof = true;
        else if (hold_hover) delayed = request;
        else Reply(request, {{"contents", "type \xF0\x9F\x99\x82"}});
      } else if (method == "shutdown") {
        Reply(request, nullptr);
        co_await Delay(40ms);
      }
      co_return IoResult<void>::Success();
    }, [this](std::stop_token) -> Task<IoResult<void>> {
      if (stall == "close") {
        stalled = true;
        co_await Delay(1h);
      }
      finished = true;
      co_return IoResult<void>::Success();
    }, [this] { aborted = true; });
  }

  ce::LspStreams Streams() { return {Reader(), Writer()}; }
};

TEST_CASE("Async streams synchronize a document and serialize exit after the shutdown write", "[lsp][streams]") {
  Peer peer;
  lsp_test::Editor view;
  Run([&]() -> Task<void> {
    ce::LspClient client;
    co_await client.StartAsync(peer.Streams());
    REQUIRE(client.IsRunning());
    REQUIRE(view.controller.LoadDocument(ce::Document("int value;")));
    auto& binding = view.binding.emplace(client, view.controller);
    REQUIRE(binding.OpenDocument(Uri("file:///sample.cpp"), "cpp"));
    auto text = co_await binding.HoverAsync({0, 5});
    CHECK(text == "type \xF0\x9F\x99\x82");
    co_await client.StopAsync();
    CHECK_FALSE(client.IsRunning());
    CHECK_FALSE(binding.IsOpen());
    CHECK(peer.finished);
    CHECK_FALSE(peer.aborted);
    CHECK(peer.methods == std::vector<std::string>{"initialize", "initialized", "textDocument/didOpen",
                                                   "textDocument/hover", "shutdown", "exit"});
  }, &view);
}

TEST_CASE("An LSP session owns a connection exposing borrowed streams", "[lsp][streams]") {
  struct Connection {
    AsyncInputStream input;
    AsyncOutputStream output;
    bool& closed;

    AsyncInputStream& Input() { return input; }
    AsyncOutputStream& Output() { return output; }
    void Close() noexcept { closed = true; }
  };

  Peer peer;
  bool closed = false;
  Run([&]() -> Task<void> {
    ce::LspClient client;
    auto streams = ce::LspStreams::FromConnection(Connection{peer.Reader(), peer.Writer(), closed});
    co_await client.StartAsync(std::move(streams));
    CHECK_FALSE(closed);
    co_await client.StopAsync();
    CHECK(closed);
    CHECK(peer.finished);
  });
}

TEST_CASE("Stdio requires an executable and streams reject process configuration", "[lsp][streams]") {
  Peer peer;
  Run([&]() -> Task<void> {
    ce::LspClient client;
    ce::LspClient process({.executable = "unused"});
    bool rejected = false;
    try {
      co_await client.StartAsync();
    } catch (const std::invalid_argument&) {
      rejected = true;
    }
    REQUIRE(rejected);
    rejected = false;
    try {
      co_await process.StartAsync(peer.Streams());
    } catch (const std::invalid_argument&) {
      rejected = true;
    }
    CHECK(rejected);
    CHECK(peer.methods.empty());
    CHECK_FALSE(process.IsRunning());
  });
}

TEST_CASE("Stalled initialization, shutdown, exit and stream close are bounded", "[lsp][streams]") {
  Peer peer;
  peer.stall = GENERATE("initialize", "shutdown", "exit", "close");
  CAPTURE(peer.stall);
  Peer next;
  Run([&]() -> Task<void> {
    ce::LspClient client({.request_timeout = 300ms});
    std::string failure;
    try {
      co_await client.StartAsync(peer.Streams());
      co_await client.StopAsync();
    } catch (const std::runtime_error& error) {
      failure = error.what();
    }
    CHECK(failure.find("timed out") != std::string::npos);
    CHECK_FALSE(client.IsRunning());
    CHECK_FALSE(peer.finished);
    REQUIRE(peer.stalled);
    co_await client.StartAsync(next.Streams());
    REQUIRE(client.IsRunning());
    co_await client.StopAsync();
    CHECK(next.finished);
  }, nullptr, 10ms);
  CHECK(peer.aborted);
}

TEST_CASE("A failed stream write terminates initialization with the transport error", "[lsp][streams]") {
  Peer peer;
  Run([&]() -> Task<void> {
    ce::LspClient client;
    auto output = AsyncOutputStream::FromWriter([](std::stop_token, Bytes) -> Task<IoResult<void>> {
      co_return IoResult<void>::Failure({IoErrorCode::Io, "broken output"});
    });
    std::string error;
    try {
      co_await client.StartAsync(ce::LspStreams(peer.Reader(), std::move(output)));
    } catch (const std::runtime_error& failure) {
      error = failure.what();
    }
    CHECK(error == "broken output");
    CHECK_FALSE(client.IsRunning());
  });
}

TEST_CASE("Cancelling one stream request accepts a late reply without closing the session", "[lsp][streams]") {
  Peer peer;
  peer.hold_hover = true;
  lsp_test::Editor view;
  Run([&]() -> Task<void> {
    ce::LspClient client;
    co_await client.StartAsync(peer.Streams());
    REQUIRE(view.controller.LoadDocument(ce::Document("int value;")));
    auto& binding = view.binding.emplace(client, view.controller);
    REQUIRE(binding.OpenDocument(Uri("file:///sample.cpp"), "cpp"));
    bool resumed = false;
    auto task = UseApplicationTaskScope().Launch([&]() -> Task<void> {
      co_await binding.HoverAsync({0, 5});
      resumed = true;
    });
    while (peer.delayed.is_null()) co_await Delay(2ms);
    task.Cancel();
    while (peer.methods.back() != "$/cancelRequest") co_await Delay(2ms);
    peer.Reply(peer.delayed, {{"contents", "obsolete"}});
    peer.hold_hover = false;
    auto current = co_await binding.HoverAsync({0, 5});
    CHECK(current.starts_with("type"));
    CHECK_FALSE(resumed);
    CHECK(client.IsRunning());
    co_await client.StopAsync();
  }, &view);
}

TEST_CASE("Stream EOF detaches documents and fails outstanding requests", "[lsp][streams]") {
  Peer peer;
  peer.disconnect = true;
  lsp_test::Editor view;
  Run([&]() -> Task<void> {
    ce::LspClient client;
    co_await client.StartAsync(peer.Streams());
    REQUIRE(view.controller.LoadDocument(ce::Document("int value;")));
    auto& binding = view.binding.emplace(client, view.controller);
    REQUIRE(binding.OpenDocument(Uri("file:///sample.cpp"), "cpp"));
    std::string error;
    try {
      co_await binding.HoverAsync({0, 5});
    } catch (const std::runtime_error& failure) {
      error = failure.what();
    }
    CHECK(error.find("closed") != std::string::npos);
    CHECK_FALSE(client.IsRunning());
    CHECK_FALSE(binding.IsOpen());
    co_await client.StopAsync();
  }, &view);
  CHECK(peer.aborted);
}

TEST_CASE("Cancelling a stream start releases pending I/O and allows reuse", "[lsp][streams]") {
  Peer peer;
  peer.stall = "initialize";
  Peer next;
  Run([&]() -> Task<void> {
    ce::LspClient client;
    auto start = UseApplicationTaskScope().Launch(client.StartAsync(peer.Streams()));
    while (!peer.stalled) co_await Delay(2ms);
    start.Cancel();
    while (!peer.aborted) co_await Delay(2ms);
    CHECK_FALSE(client.IsRunning());
    co_await client.StartAsync(next.Streams());
    CHECK(client.IsRunning());
    // Destruction must also cancel the pending read without waiting for the peer.
  });
  CHECK(next.aborted);
}

}  // namespace
