#include <catch2/catch_amalgamated.hpp>

#include <huxerui/codeeditor/lsp.h>
#include <huxerui/huxerui.h>
#include <huxerui/testing/ui_test.h>

#include <thread>

#include "lsp/transport.h"

namespace {

using namespace huxerui;
using namespace std::chrono_literals;
namespace ce = huxerui::codeeditor;

class MemoryPipe final : public ce::detail::ServerProcess {
 public:
  std::string bytes;
  std::size_t chunk = 8192;

  std::size_t Read(char* data, std::size_t size) override {
    auto n = bytes.copy(data, std::min(size, chunk));
    bytes.erase(0, n);
    return n;
  }

  void Write(std::string_view data) override { bytes += data; }

  void Abort() noexcept override {}

  void WaitForExit() override {}
};

void Run(std::function<Task<void>()> scenario) {
  bool done = false;
  std::exception_ptr failure;
  Application app{[]() -> View { return Text("LSP"); }, {.application_hooks = {[&](ApplicationContext&) {
    UseApplicationTaskScope().Launch([&]() -> Task<void> {
      try {
        co_await scenario();
      } catch (...) {
        failure = std::current_exception();
      }
      done = true;
    });
  }}}};
  testing::UiTest ui(app);
  const auto deadline = std::chrono::steady_clock::now() + 20s;
  while (!done && std::chrono::steady_clock::now() < deadline) {
    ui.Pump(2ms);
    std::this_thread::sleep_for(2ms);
  }
  REQUIRE(done);
  if (failure) std::rethrow_exception(failure);
}

TEST_CASE("LSP frames use byte lengths and survive fragmented and adjacent reads", "[lsp]") {
  MemoryPipe pipe;
  pipe.chunk = GENERATE(1u, 19u, 8192u);
  const std::string body = "\"\xF0\x9F\x99\x82\"";
  ce::detail::WriteMessage(pipe, body);
  REQUIRE(pipe.bytes == "Content-Length: 6\r\n\r\n" + body);
  pipe.bytes += "Content-Type: application/vscode-jsonrpc; charset=utf-8\r\nContent-Length: 2\r\n\r\n{}";
  ce::detail::MessageReader reader;
  CHECK(reader.Read(pipe) == body);
  CHECK(reader.Read(pipe) == "{}");
}

TEST_CASE("LSP rejects invalid lengths and truncated messages", "[lsp]") {
  MemoryPipe pipe;
  pipe.bytes = GENERATE("Content-Length: -1\r\n\r\n", "Content-Length: 2x\r\n\r\n{}",
                        "Content-Length: 2\r\nContent-Length: 2\r\n\r\n{}",
                        "Content-Length: 999999999\r\n\r\n", "Content-Length: 3\r\n\r\n{}",
                        "Content-Type: text/plain\r\n\r\n{}");
  ce::detail::MessageReader reader;
  REQUIRE_THROWS_AS(reader.Read(pipe), std::runtime_error);
}

TEST_CASE("A failed language server launch leaves the client stopped", "[lsp]") {
  Run([]() -> Task<void> {
    ce::LspClient client({.executable = "nonexistent-codeeditor-test-server-4ec1d"});
    bool failed = false;
    try {
      co_await client.StartAsync();
    } catch (const std::exception&) {
      failed = true;
    }
    REQUIRE(failed);
    CHECK_FALSE(client.IsRunning());
    co_await client.StopAsync();
  });
}

#ifdef CODEEDITOR_PYTHON
TEST_CASE("Initialization cannot hang on a stalled or disconnected language server", "[lsp]") {
  const std::string mode = GENERATE("stall", "disconnect", "encoding");
  CAPTURE(mode);
  Run([&]() -> Task<void> {
    ce::LspClient client({.executable = CODEEDITOR_PYTHON, .arguments = {CODEEDITOR_LSP_SERVER, mode},
                          .request_timeout = mode == "stall" ? 200ms : 5s});
    std::string error;
    try {
      co_await client.StartAsync();
    } catch (const std::exception& e) {
      error = e.what();
    }
    CHECK_FALSE(error.empty());
    if (mode == "stall") CHECK(error.find("timed out") != std::string::npos);
    if (mode == "encoding") CHECK(error.find("UTF-16") != std::string::npos);
    CHECK_FALSE(client.IsRunning());
  });
}
#endif

#ifdef CODEEDITOR_CLANGD
TEST_CASE("A real clangd session initializes and exits cleanly", "[lsp][clangd]") {
  Run([]() -> Task<void> {
    ce::LspClient client({.executable = CODEEDITOR_CLANGD, .arguments = {"--background-index=false"}});
    for (int i = 0; i < 2; ++i) {
      co_await client.StartAsync();
      REQUIRE(client.IsRunning());
      co_await client.StopAsync();
      CHECK_FALSE(client.IsRunning());
    }
  });
}
#endif

}  // namespace
