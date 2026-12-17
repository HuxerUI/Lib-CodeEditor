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

// SweetLine v2 zero-copy incremental decoration provider for the preview app.
class SweetLineDecorationProvider final : public huxerui::codeeditor::DecorationProvider {
 public:
  using GutterIconSource =
      std::function<std::vector<std::pair<std::size_t, std::string>>(std::size_t start_line, std::size_t end_line)>;

  SweetLineDecorationProvider(std::string syntax_json, std::string document_key, GutterIconSource gutter_icons,
                              SweetLineProviderOptions options = {});

  void SetSyntaxEnabled(bool enabled);

  std::set<huxerui::codeeditor::DecorationType> GetCapabilities() const override;
  huxerui::Task<void> ProvideDecorations(huxerui::codeeditor::DecorationContext context,
                                         huxerui::codeeditor::DecorationReceiver receiver) override;

 private:
  struct Analysis;
  std::shared_ptr<Analysis> analysis_;
  huxerui::WorkerSequence worker_;
  GutterIconSource gutter_icons_;
};

}  // namespace demo
