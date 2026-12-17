#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <huxerui/codeeditor.h>

namespace demo {

inline constexpr const char* kTypeGutterIcon = "type";
inline constexpr const char* kBreakpointGutterIcon = "breakpoint";
inline constexpr const char* kAnnotationGutterIcon = "annotation";

struct SweetLineProviderOptions {
  bool enable_syntax = true;
  bool enable_rich_decorations = true;
  std::uint32_t max_line_bytes = 16384;
};

struct SyntaxTruncationStatus {
  bool truncated = false;
  std::size_t first_line = 0;
  std::size_t truncated_lines = 0;
  std::uint32_t limit_bytes = 0;

  bool operator==(const SyntaxTruncationStatus&) const = default;
};

// SweetLine v2 zero-copy incremental decoration provider for the preview app.
class SweetLineDecorationProvider final : public huxerui::codeeditor::DecorationProvider {
 public:
  using GutterIconSource =
      std::function<std::vector<std::pair<std::size_t, std::string>>(std::size_t start_line, std::size_t end_line)>;
  using TruncationCallback = std::function<void(const SyntaxTruncationStatus&)>;

  SweetLineDecorationProvider(std::string syntax_json, std::string document_key, GutterIconSource gutter_icons,
                              SweetLineProviderOptions options = {}, TruncationCallback on_truncation_changed = {});

  void SetSyntaxEnabled(bool enabled);
  void SetTruncationCallback(TruncationCallback callback);
  const SyntaxTruncationStatus& LastTruncationStatus() const noexcept { return last_truncation_; }

  std::set<huxerui::codeeditor::DecorationType> GetCapabilities() const override;
  huxerui::Task<void> ProvideDecorations(huxerui::codeeditor::DecorationContext context,
                                         huxerui::codeeditor::DecorationReceiver receiver) override;

 private:
  struct Analysis;
  std::shared_ptr<Analysis> analysis_;
  huxerui::WorkerSequence worker_;
  GutterIconSource gutter_icons_;
  TruncationCallback on_truncation_changed_;
  SyntaxTruncationStatus last_truncation_;
};

}  // namespace demo
