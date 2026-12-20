#pragma once

#include <memory>
#include <optional>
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

/// Feed nonempty byte chunks, draining complete bodies before the next read. Empty input means EOF.
class MessageReader {
 public:
  void Append(std::string_view bytes);
  std::optional<std::string> Next();

 private:
  std::string pending_;
  std::size_t body_size_ = 0;
};

std::string MessageHeader(std::size_t size);

}  // namespace huxerui::codeeditor::detail
