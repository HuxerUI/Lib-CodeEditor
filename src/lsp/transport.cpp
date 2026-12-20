#include "transport.h"

#include <charconv>
#include <stdexcept>
#include <utility>

namespace huxerui::codeeditor::detail {

namespace {

constexpr std::size_t max_header = 8192;
constexpr std::size_t max_message = 64 * 1024 * 1024;
constexpr std::string_view separator = "\r\n\r\n";

std::size_t BodySize(std::string_view header) {
  std::size_t length = 0;
  while (!header.empty()) {
    const auto next = header.find("\r\n");
    auto field = header.substr(0, next);
    header.remove_prefix(next == header.npos ? header.size() : next + 2);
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
  return length;
}

}  // namespace

void MessageReader::Append(std::string_view bytes) {
  if (bytes.empty()) throw std::runtime_error("Language server closed its input stream");
  pending_.append(bytes);
}

std::optional<std::string> MessageReader::Next() {
  if (!body_size_) {
    const auto end = pending_.find(separator);
    if (end == std::string::npos) {
      // The delimiter itself may arrive split across reads at the header limit.
      if (pending_.size() >= max_header + separator.size()) throw std::runtime_error("LSP header too large");
      return std::nullopt;
    }
    if (end > max_header) throw std::runtime_error("LSP header too large");
    body_size_ = BodySize(std::string_view(pending_).substr(0, end));
    pending_.erase(0, end + separator.size());
  }
  if (pending_.size() < body_size_) return std::nullopt;
  if (pending_.size() == body_size_) {
    body_size_ = 0;
    return std::exchange(pending_, {});
  }
  auto message = pending_.substr(0, body_size_);
  pending_.erase(0, body_size_);
  body_size_ = 0;
  return message;
}

std::string MessageHeader(std::size_t size) {
  return "Content-Length: " + std::to_string(size) + "\r\n\r\n";
}

}  // namespace huxerui::codeeditor::detail
