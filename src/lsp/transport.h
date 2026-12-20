#pragma once

#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace huxerui::codeeditor::detail {

/// Blocking operations run on separate reader and writer workers. Abort may be called from either side.
class ServerProcess {
 public:
  virtual ~ServerProcess() = default;

  static std::shared_ptr<ServerProcess> Launch(const std::string& program, const std::vector<std::string>& args);

  virtual std::size_t Read(char* buffer, std::size_t capacity) = 0;

  virtual void Write(std::string_view bytes) = 0;

  virtual void Abort() noexcept = 0;

  virtual void WaitForExit() = 0;
};

/// One stdout stream can yield partial headers, partial UTF-8 or several messages in one read.
class MessageReader {
 public:
  std::string Read(ServerProcess& process);

 private:
  std::string pending_;
};

void WriteMessage(ServerProcess& process, std::string_view body);

}  // namespace huxerui::codeeditor::detail
