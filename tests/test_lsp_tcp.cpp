#include "lsp_test.h"

#include <huxerui/local_network_tcp.h>

#include <cstring>

#include "lsp/session.h"

namespace {

using namespace huxerui;
using namespace std::chrono_literals;
namespace ce = huxerui::codeeditor;
namespace net = huxerui::localnetwork;
using ce::detail::Json;

struct Server {
  bool disconnect = false;
  int hover_id = 0;
  bool cancelled = false;
  bool shutdown = false;
  bool exited = false;
  std::exception_ptr error;

  Task<void> Serve(net::TcpConnection connection) {
    try {
      ce::detail::MessageReader reader;
      for (;;) {
        auto bytes = co_await connection.Input().ReadAsync(8192);
        if (!bytes.Succeeded()) throw std::runtime_error(bytes.Error().message);
        reader.Append({reinterpret_cast<const char*>(bytes->data()), bytes->size()});
        while (auto body = reader.Next()) {
          const auto request = Json::parse(*body);
          const auto& method = request.at("method");
          Json result;
          if (method == "initialize") {
            result = {{"capabilities", {{"textDocumentSync", 2}, {"hoverProvider", true}}}};
          } else if (method == "textDocument/hover") {
            if (disconnect) co_return;
            if (!hover_id) {
              hover_id = request.at("id").get<int>();
              continue;
            }
            result = {{"contents", "connected"}};
          } else if (method == "$/cancelRequest") {
            cancelled = request.at("params").at("id") == hover_id;
            continue;
          } else if (method == "shutdown") {
            shutdown = true;
          } else if (method == "exit") {
            exited = true;
            co_return;
          } else {
            continue;
          }
          const auto reply = Json{{"jsonrpc", "2.0"}, {"id", request.at("id")}, {"result", result}}.dump();
          const auto frame = ce::detail::MessageHeader(reply.size()) + reply;
          Bytes payload(frame.size());
          std::memcpy(payload.data(), frame.data(), frame.size());
          auto sent = co_await connection.Output().WriteAsync(std::move(payload));
          if (!sent.Succeeded()) throw std::runtime_error(sent.Error().message);
        }
      }
    } catch (...) {
      error = std::current_exception();
    }
  }
};

TEST_CASE("LocalNetwork TCP distinguishes disconnect from request cancellation and graceful exit", "[lsp][tcp]") {
  Server server;
  server.disconnect = GENERATE(false, true);
  CAPTURE(server.disconnect);
  lsp_test::Editor view;
  lsp_test::Run([&]() -> Task<void> {
    auto listener = co_await net::ListenTcpAsync({"127.0.0.1", 0});
    REQUIRE(listener.Succeeded());
    auto dial = co_await net::DialTcpAsync(listener->LocalEndpoint());
    REQUIRE(dial.Succeeded());
    auto accepted = co_await listener->AcceptAsync();
    REQUIRE(accepted.Succeeded());
    listener->Close();
    auto tasks = UseApplicationTaskScope();
    tasks.Launch(server.Serve(std::move(accepted).Value()));

    ce::LspClient client;
    co_await client.StartAsync(ce::LspStreams::FromConnection(std::move(dial).Value()));
    REQUIRE(view.controller.LoadDocument(ce::Document("int value;")));
    auto& binding = view.binding.emplace(client, view.controller);
    REQUIRE(binding.OpenDocument(Uri("file:///loopback.cpp"), "cpp"));
    if (server.disconnect) {
      bool failed = false;
      try {
        co_await binding.HoverAsync({0, 4});
      } catch (const std::runtime_error&) {
        failed = true;
      }
      CHECK(failed);
      CHECK_FALSE(client.IsRunning());
      CHECK_FALSE(binding.IsOpen());
      CHECK_FALSE(server.error);
      co_return;
    }
    auto hover = tasks.Launch([&]() -> Task<void> {
      co_await binding.HoverAsync({0, 4});
    });
    while (!server.hover_id && !server.error) co_await Delay(2ms);
    if (server.error) std::rethrow_exception(server.error);
    hover.Cancel();
    auto text = co_await binding.HoverAsync({0, 5});
    CHECK(server.cancelled);
    CHECK(text == "connected");
    co_await client.StopAsync();
    while (!server.exited && !server.error) co_await Delay(2ms);
    if (server.error) std::rethrow_exception(server.error);
    CHECK(server.shutdown);
    CHECK(server.exited);
    CHECK_FALSE(binding.IsOpen());
  }, &view);
}

}  // namespace
