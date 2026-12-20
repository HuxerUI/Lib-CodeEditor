#include "transport.h"

#include <charconv>
#include <stdexcept>

namespace huxerui::codeeditor::detail {

std::string MessageReader::Read(ServerProcess& process) {
  constexpr std::size_t max_header = 8192;
  constexpr std::size_t max_message = 64 * 1024 * 1024;
  auto receive = [&] {
    char chunk[8192];
    const auto size = process.Read(chunk, sizeof(chunk));
    if (!size) throw std::runtime_error("Language server closed stdout");
    pending_.append(chunk, size);
  };
  std::size_t end;
  while ((end = pending_.find("\r\n\r\n")) == std::string::npos) {
    if (pending_.size() > max_header) throw std::runtime_error("LSP header too large");
    receive();
  }
  if (end > max_header) throw std::runtime_error("LSP header too large");

  std::size_t length = 0;
  for (std::size_t start = 0; start < end;) {
    const auto next = pending_.find("\r\n", start);
    std::string_view field(pending_.data() + start, next - start);
    start = next + 2;
    constexpr std::string_view key = "Content-Length:";
    if (!field.starts_with(key)) continue;
    field.remove_prefix(key.size());
    while (field.starts_with(' ')) field.remove_prefix(1);
    const auto* last = field.data() + field.size();
    if (length) throw std::runtime_error("Duplicate LSP Content-Length");
    const auto parsed = std::from_chars(field.data(), last, length);
    if (parsed.ec != std::errc{} || parsed.ptr != last || !length || length > max_message) {
      throw std::runtime_error("Invalid LSP Content-Length");
    }
  }
  if (!length) throw std::runtime_error("Missing LSP Content-Length");
  const auto body = end + 4;
  while (pending_.size() < body + length) receive();
  auto message = pending_.substr(body, length);
  pending_.erase(0, body + length);
  return message;
}

void WriteMessage(ServerProcess& process, std::string_view body) {
  process.Write("Content-Length: " + std::to_string(body.size()) + "\r\n\r\n");
  process.Write(body);
}

}  // namespace huxerui::codeeditor::detail
