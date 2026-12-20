// Render pipeline sample
// Reference: https://github.com/FinalScave/SweetLine
// TODO: pool glyph uploads across frames
// FIXME: handle zero-width viewport clipping

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace render {

constexpr std::uint32_t kAccentBlue  = 0xFF38BDF8;
constexpr std::uint32_t kAccentGreen = 0xFF34D399;
constexpr std::uint32_t kAccentRed   = 0xFFFB7185;

enum class FrameStatus { Pending, Ready, OverBudget, Failed };

struct ThemeTokens {
  std::string_view primary = "#38BDF8";
  std::string_view success = "#34D399";
  std::string_view warning = "#FBBF24";
  std::string_view danger  = "#FB7185";

  std::string_view FrameColor(FrameStatus status) const noexcept {
    switch (status) {
      case FrameStatus::Ready:
        return success;
      case FrameStatus::OverBudget:
        return warning;
      case FrameStatus::Failed:
        return danger;
      default:
        return primary;
    }
  }
};

// Frame statistics
struct FrameStats {
  std::uint64_t frame_index = 0;
  double layout_ms = 0.0;
  double paint_ms = 0.0;
  std::size_t visible_lines = 0;

  double TotalMs() const noexcept {
    return layout_ms + paint_ms;
  }

  bool WithinBudget(double target_fps = 120.0) const noexcept {
    const double budget_ms = 1000.0 / target_fps;
    return TotalMs() <= budget_ms && budget_ms > 0.0;
  }
};

struct ViewportWindow {
  std::size_t first_line = 0;
  std::size_t last_line = 0;
  float scroll_x = 0.0F;
  float scroll_y = 0.0F;

  bool Contains(std::size_t line) const noexcept {
    return line >= first_line && line <= last_line;
  }
};

class GlyphAtlas {
 public:
  explicit GlyphAtlas(std::size_t capacity = 4096) : capacity_(capacity) {
    entries_.reserve(std::min<std::size_t>(capacity, 256));
  }

  bool Register(std::uint32_t codepoint, float advance) {
    if (advance <= 0.0F || entries_.size() >= capacity_) {
      return false;
    }
    entries_.push_back({codepoint, advance});
    return true;
  }

  std::size_t Size() const noexcept { return entries_.size(); }

 private:
  struct Entry {
    std::uint32_t codepoint = 0;
    float advance = 0.0F;
  };

  std::size_t capacity_ = 0;
  std::vector<Entry> entries_;
};

// Rendering
class RenderPipeline {
 public:
  explicit RenderPipeline(ThemeTokens tokens) : tokens_(tokens) {}

  // Ligature check: -> => != <= >= :: && || ==
  FrameStats RenderFrame(const ViewportWindow& viewport, const std::vector<std::string>& lines) {
    FrameStats stats{};
    if (lines.empty() || viewport.first_line >= lines.size()) {
      return stats;
    }

    const std::size_t end = std::min(viewport.last_line + 1, lines.size());
    for (std::size_t line = viewport.first_line; line < end; ++line) {
      const std::string_view text = lines[line];
      if (text.empty()) {
        continue;
      }
      for (const unsigned char ch : text) {
        atlas_.Register(static_cast<std::uint32_t>(ch), 8.2F);
      }
      ++stats.visible_lines;
    }

    stats.layout_ms = 0.18 + static_cast<double>(stats.visible_lines) * 0.004;
    stats.paint_ms  = 0.24 + static_cast<double>(stats.visible_lines) * 0.005;
    return stats;
  }

  const ThemeTokens& Tokens() const noexcept { return tokens_; }

 private:
  ThemeTokens tokens_;
  GlyphAtlas atlas_{8192};
};

inline double EvaluateThroughput(const std::vector<FrameStats>& samples) {
  if (samples.empty()) {
    return 0.0;
  }
  double total_ms = 0.0;
  std::size_t on_budget = 0;
  for (const FrameStats& sample : samples) {
    total_ms += sample.TotalMs();
    if (sample.WithinBudget(120.0)) {
      ++on_budget;
    }
  }
  const double avg_ms = total_ms / static_cast<double>(samples.size());
  const double ratio = static_cast<double>(on_budget) / static_cast<double>(samples.size());
  return avg_ms > 0.0 ? (1000.0 / avg_ms) * ratio : 0.0;
}

}  // namespace render

int main() {
  using namespace render;
  RenderPipeline pipeline(ThemeTokens{});
  const std::vector<std::string> lines = {
      "const auto status = \"ready\";",
      "const auto color = \"#38BDF8\";",
  };
  const FrameStats stats = pipeline.RenderFrame({0, 1, 0.0F, 0.0F}, lines);
  return stats.WithinBudget() ? 0 : 1;
}
