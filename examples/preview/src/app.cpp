#include <huxerui/huxerui.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <huxerui/codeeditor.h>
#include <huxerui/external_drop.h>

#include <app_resources.h>

#include "demo_samples.h"
#include "lsp_demo.h"
#include "sweetline_provider.h"

using namespace huxerui;

namespace {

namespace ce = huxerui::codeeditor;

using ce::CompletionContext;
using ce::CompletionItem;
using ce::CompletionItemKind;

constexpr char kForSnippet[] = "for (int ${1:i} = 0; ${1:i} < ${2:n}; ++${1:i}) {\n\t$0\n}";

bool IsDemoIdentifierCharacter(char16_t character) {
  return (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') ||
         (character >= '0' && character <= '9') || character == '_';
}

std::vector<CompletionItem> CollectDemoCompletions(const CompletionContext& context) {
  struct Candidate {
    const char* label;
    const char* detail;
    const char* insert_text;
    CompletionItemKind kind;
    const char* sort_key;
    bool snippet = false;
  };
  static constexpr Candidate kCandidates[] = {
      {"std::string", "class", "std::string", CompletionItemKind::Class, "a_string"},
      {"std::string_view", "class", "std::string_view", CompletionItemKind::Class, "b_string_view"},
      {"std::vector", "template class", "std::vector<>", CompletionItemKind::Class, "c_vector"},
      {"std::uint32_t", "type", "std::uint32_t", CompletionItemKind::Class, "d_uint32"},
      {"if", "snippet", "if (${1:condition}) {\n\t$0\n}", CompletionItemKind::Snippet, "e_if", true},
      {"for", "snippet", kForSnippet, CompletionItemKind::Snippet, "f_for", true},
      {"class", "snippet - class definition",
       "class ${1:ClassName} {\n public:\n\t${1:ClassName}() {$2}\n\t~${1:ClassName}() = default;\n$0\n};",
       CompletionItemKind::Snippet, "g_class", true},
      {"return", "keyword", "return ", CompletionItemKind::Keyword, "h_return"},
  };
  static constexpr Candidate kMemberCandidates[] = {
      {"length", "size_t", "length()", CompletionItemKind::Property, "a_length"},
      {"push_back", "void push_back(T)", "push_back()", CompletionItemKind::Function, "b_push_back"},
      {"reserve", "void reserve(size_t)", "reserve()", CompletionItemKind::Function, "c_reserve"},
      {"begin", "iterator", "begin()", CompletionItemKind::Function, "d_begin"},
      {"end", "iterator", "end()", CompletionItemKind::Function, "e_end"},
      {"size", "size_t", "size()", CompletionItemKind::Function, "f_size"},
  };

  std::u16string line;
  const auto& utf8 = context.line_text;
  for (std::size_t i = 0; i < utf8.size();) {
    const unsigned char b0 = static_cast<unsigned char>(utf8[i]);
    char32_t cp = 0xFFFD;
    if (b0 < 0x80) {
      cp = b0;
      ++i;
    } else if ((b0 & 0xE0) == 0xC0 && i + 1 < utf8.size()) {
      cp = ((b0 & 0x1F) << 6) | (static_cast<unsigned char>(utf8[i + 1]) & 0x3F);
      i += 2;
    } else if ((b0 & 0xF0) == 0xE0 && i + 2 < utf8.size()) {
      cp = ((b0 & 0x0F) << 12) | ((static_cast<unsigned char>(utf8[i + 1]) & 0x3F) << 6) |
           (static_cast<unsigned char>(utf8[i + 2]) & 0x3F);
      i += 3;
    } else if ((b0 & 0xF8) == 0xF0 && i + 3 < utf8.size()) {
      cp = ((b0 & 0x07) << 18) | ((static_cast<unsigned char>(utf8[i + 1]) & 0x3F) << 12) |
           ((static_cast<unsigned char>(utf8[i + 2]) & 0x3F) << 6) | (static_cast<unsigned char>(utf8[i + 3]) & 0x3F);
      i += 4;
    } else {
      ++i;
    }
    if (cp <= 0xFFFF) {
      line.push_back(static_cast<char16_t>(cp));
    } else {
      cp -= 0x10000;
      line.push_back(static_cast<char16_t>(0xD800 + (cp >> 10)));
      line.push_back(static_cast<char16_t>(0xDC00 + (cp & 0x3FF)));
    }
  }
  const auto caret = context.cursor_position;
  if (caret.column > line.size()) return {};
  ce::TextRange replacement = context.word_range;
  if (replacement.start.column >= line.size() || !IsDemoIdentifierCharacter(line[replacement.start.column])) {
    replacement = {caret, caret};
  }
  const auto start = replacement.start.column;
  if (start > caret.column || replacement.end.column > line.size() || replacement.end.column < caret.column) return {};

  const bool member_access = start > 0 && line[start - 1] == '.';
  std::string prefix;
  for (std::size_t i = start; i < caret.column; ++i) {
    if (line[i] < 0x80) prefix.push_back(static_cast<char>(line[i]));
  }
  if (!member_access && prefix.empty() && context.trigger_kind != ce::CompletionTriggerKind::Invoked) return {};

  const auto candidates = member_access ? std::span<const Candidate>(kMemberCandidates)
                                        : std::span<const Candidate>(kCandidates);
  std::vector<CompletionItem> items;
  for (const Candidate& candidate : candidates) {
    if (!std::string_view(candidate.label).starts_with(prefix)) continue;
    items.push_back({
        .label = candidate.label,
        .detail = candidate.detail,
        .insert_text_format = candidate.snippet ? ce::InsertTextFormat::Snippet : ce::InsertTextFormat::PlainText,
        .text_edit = ce::TextEdit{replacement, candidate.insert_text},
        .sort_key = candidate.sort_key,
        .kind = candidate.kind,
    });
  }
  return items;
}

class DemoCompletionProvider final : public ce::CompletionProvider {
 public:
  bool IsTriggerCharacter(std::string_view character) const override {
    return character == "." || (character.size() == 1 && IsDemoIdentifierCharacter(character.front()));
  }

  Task<ce::CompletionResult> ProvideCompletions(CompletionContext context) override {
    co_return ce::CompletionResult{CollectDemoCompletions(context), true};
  }
};

ce::CompletionItemRenderer DemoCompletionRows(const ce::EditorTheme& theme) {
  return [label = theme.completion_label_color, detail = theme.completion_detail_color, accent = theme.cursor_color](
             const CompletionItem& item, bool selected) {
    View row = Column {
      Text(item.label).Style({Font::Monospace(12.0F), selected ? accent : label}),
      item.detail.empty() ? View{} : Text(item.detail).Style({Font::System(10.0F), detail}),
    }.With(Padding(EdgeInsets::Symmetric(12.0F, 0.0F)), Spacing(1.0F), ClipChildren());
    if (item.documentation.empty()) return row;
    return std::move(row).With(Tooltip(item.documentation));
  };
}

Color WithOpacity(Color color, float alpha) {
  color.alpha = alpha;
  return color;
}

struct SemanticColors {
  Color added;
  Color removed;
  Color modified;
  Color warning;
  Color sidebar_bg;
};

SemanticColors WorkbenchSemantics(bool dark) {
  if (dark) {
    return {
        .added = Color::Rgb(115, 201, 145),
        .removed = Color::Rgb(224, 108, 117),
        .modified = Color::Rgb(122, 162, 247),
        .warning = Color::Rgb(224, 175, 104),
        .sidebar_bg = Color::Rgb(22, 25, 30),
    };
  }
  return {
      .added = Color::Rgb(26, 127, 55),
      .removed = Color::Rgb(207, 34, 46),
      .modified = Color::Rgb(9, 105, 218),
      .warning = Color::Rgb(217, 119, 6),
      .sidebar_bg = Color::Rgb(243, 245, 248),
  };
}

// Restrained native editor palette aligned to EditorTheme::Dark() and EditorTheme::Light().
ThemeDefinition PreviewTheme(bool dark) {
  auto theme = dark ? HuxerDarkThemeSpec() : HuxerLightThemeSpec();
  auto& colors = theme.colors;
  const auto sem = WorkbenchSemantics(dark);
  if (dark) {
    colors.primary = Color::Rgb(122, 162, 247);
    colors.on_primary = Color::Rgb(15, 23, 42);
    colors.primary_container = Color::Rgb(38, 49, 71);
    colors.on_primary_container = Color::Rgb(215, 222, 233);
    colors.background = sem.sidebar_bg;
    colors.surface = Color::Rgb(27, 30, 36);
    colors.surface_container_low = sem.sidebar_bg;
    colors.surface_container = Color::Rgb(24, 27, 33);
    colors.surface_container_high = Color::Rgb(35, 39, 48);
    colors.surface_container_highest = Color::Rgb(44, 49, 60);
    colors.on_surface = Color::Rgb(212, 219, 230);
    colors.on_surface_variant = Color::Rgb(128, 138, 156);
    colors.outline = Color::Rgb(40, 45, 55);
    colors.error = Color::Rgb(224, 108, 117);
  } else {
    colors.primary = Color::Rgb(37, 99, 235);
    colors.on_primary = Color::White();
    colors.primary_container = Color::Rgb(224, 234, 252);
    colors.on_primary_container = Color::Rgb(30, 64, 175);
    colors.background = sem.sidebar_bg;
    colors.surface = Color::Rgb(250, 251, 253);
    colors.surface_container_low = sem.sidebar_bg;
    colors.surface_container = Color::Rgb(245, 247, 250);
    colors.surface_container_high = Color::Rgb(233, 237, 243);
    colors.surface_container_highest = Color::Rgb(222, 227, 236);
    colors.on_surface = Color::Rgb(31, 41, 55);
    colors.on_surface_variant = Color::Rgb(107, 114, 128);
    colors.outline = Color::Rgb(224, 228, 235);
    colors.error = Color::Rgb(207, 34, 46);
  }
  theme.typography.body_medium = 12.5F;
  theme.typography.label_large = 12.0F;
  theme.interactions.focus_ring.color = colors.primary;

  auto definition = HuxerThemeDefinition(theme, {.glass = false});
  definition.Set(DividerStyle{.color = colors.outline});
  definition.Set(SystemBarsAppearance{
      .status_bar_background = colors.surface_container,
      .navigation_bar_background = colors.surface_container,
      .status_bar_content = dark ? SystemBarContentBrightness::Light : SystemBarContentBrightness::Dark,
      .navigation_bar_content = dark ? SystemBarContentBrightness::Light : SystemBarContentBrightness::Dark,
  });
  definition.Set(ButtonStyle{
      .normal = {
          .background = colors.surface_container_high,
          .foreground = colors.on_surface,
          .corner_radii = CornerRadii{5.0F},
      },
      .disabled = {
          .background = colors.surface_container,
          .foreground = WithOpacity(colors.on_surface_variant, 0.45F),
      },
      .label_style = TextStyle{Font::System(12.0F), colors.on_surface},
      .padding = EdgeInsets::Symmetric(9.0F, 4.0F),
      .minimum_height = 26.0F,
      .indication = theme.interactions.indication,
  });
  definition.Set(IconButtonStyle{
      .normal = {
          .foreground = colors.on_surface_variant,
          .corner_radii = CornerRadii{5.0F},
      },
      .disabled = {
          .foreground = WithOpacity(colors.on_surface_variant, 0.35F),
      },
      .icon_size = 15.0F,
      .minimum_interactive_size = 26.0F,
      .state_layer_size = 24.0F,
      .indication = theme.interactions.indication,
  });
  definition.Set(ChipStyle{
      .normal = {
          .background = Color::Transparent(),
          .foreground = colors.on_surface_variant,
          .border = Border{colors.outline, 1.0F},
          .corner_radii = CornerRadii{4.0F},
      },
      .selected = {
          .background = colors.surface_container_highest,
          .foreground = colors.on_surface,
          .border = Border{colors.outline, 1.0F},
      },
      .label_style = TextStyle{Font::System(11.5F), colors.on_surface_variant},
      .padding = EdgeInsets::Symmetric(7.0F, 2.0F),
      .minimum_height = 22.0F,
      .indication = theme.interactions.indication,
      .selected_indication = theme.interactions.indication,
  });
  definition.Set(SegmentedButtonStyle{
      .corner_radii = CornerRadii{5.0F},
      .background = Color::Transparent(),
      .selected_background = colors.surface_container_highest,
      .label_style = TextStyle{Font::System(11.5F), colors.on_surface_variant},
      .selected_label = colors.on_surface,
      .border = {colors.outline, 1.0F},
      .selected_border = {colors.outline, 1.0F},
      .padding = EdgeInsets::Symmetric(9.0F, 2.0F),
      .icon_size = 13.0F,
      .icon_spacing = 4.0F,
      .minimum_segment_width = 48.0F,
      .minimum_height = 24.0F,
      .indication = theme.interactions.indication,
      .selected_indication = theme.interactions.indication,
  });
  definition.Set(DrawerStyle{
      .surface = {
          .background = sem.sidebar_bg,
          .shadow = Shadow{.color = Color::Rgb(0, 0, 0, dark ? 0.40F : 0.14F), .blur_radius = 16.0F},
      },
      .scrim = Color::Rgb(0, 0, 0, dark ? 0.50F : 0.25F),
      .preferred_width = 216.0F,
      .minimum_width = 188.0F,
      .minimum_content_width = 500.0F,
      .modal_content_reveal = 56.0F,
      .edge_drag_width = 20.0F,
      .corner_radius = 10.0F,
  });
  definition.Set(MenuStyle{
      .surface = {
          .background = colors.surface_container_high,
          .corner_radii = CornerRadii{8.0F},
          .shadow = Shadow{Color::Rgb(0, 0, 0, dark ? 0.40F : 0.18F), {}, 16.0F, 0.0F},
      },
      .foreground = colors.on_surface,
      .icon_tint = colors.on_surface_variant,
      .item_indication = theme.interactions.indication,
      .separator_color = colors.outline,
      .separator_mode = MenuSeparatorMode::BetweenSections,
      .item_padding = EdgeInsets::Symmetric(10.0F, 5.0F),
      .minimum_item_height = 26.0F,
  });
  auto fields = TextFieldStyle::Default();
  fields.label_placement = TextFieldLabelPlacement::Hidden;
  fields.standard = {
      .background = colors.surface,
      .border = colors.outline,
      .hovered_border = WithOpacity(colors.on_surface_variant, 0.65F),
      .focused_border = colors.primary,
      .corner_radii = CornerRadii{5.0F},
      .minimum_height = 26.0F,
  };
  fields.text_style = TextStyle{Font::System(12.0F), colors.on_surface};
  fields.placeholder_style = TextStyle{Font::System(12.0F), colors.on_surface_variant};
  fields.padding = EdgeInsets::Symmetric(7.0F, 3.0F);
  fields.caret = colors.primary;
  fields.selection = WithOpacity(colors.primary, 0.28F);
  fields.composition = colors.primary;
  definition.Set(fields);
  return definition;
}

VectorAsset OutlineIcon(Path path, float stroke_width = 1.35F) {
  return VectorAsset::Create({16.0F, 16.0F}, [path = std::move(path), stroke_width](VectorBuilder& builder) {
    builder.StrokePath(path, Color::White(),
                       StrokeStyle{.width = stroke_width, .cap = StrokeCap::Round, .join = StrokeJoin::Round});
  });
}

const auto kSidebarIcon = OutlineIcon(
    Path().MoveTo({2.5F, 3.0F}).LineTo({13.5F, 3.0F}).LineTo({13.5F, 13.0F}).LineTo({2.5F, 13.0F}).Close()
        .MoveTo({6.0F, 3.0F}).LineTo({6.0F, 13.0F}));
const auto kFileIcon = OutlineIcon(
    Path().MoveTo({4.0F, 2.5F}).LineTo({9.5F, 2.5F}).LineTo({12.5F, 5.5F}).LineTo({12.5F, 13.5F})
        .LineTo({4.0F, 13.5F}).Close()
        .MoveTo({9.5F, 2.5F}).LineTo({9.5F, 5.5F}).LineTo({12.5F, 5.5F}), 1.2F);
const auto kDiffFileIcon = OutlineIcon(
    Path().MoveTo({3.0F, 3.0F}).LineTo({13.0F, 3.0F}).LineTo({13.0F, 13.0F}).LineTo({3.0F, 13.0F}).Close()
        .MoveTo({8.0F, 3.0F}).LineTo({8.0F, 13.0F}), 1.2F);
const auto kUndoIcon = OutlineIcon(
    Path().MoveTo({6.0F, 3.5F}).LineTo({2.5F, 7.0F}).LineTo({6.0F, 10.5F})
        .MoveTo({2.5F, 7.0F}).LineTo({10.0F, 7.0F}).CubicTo({14.5F, 7.0F}, {14.5F, 12.5F}, {10.5F, 12.5F}));
const auto kRedoIcon = OutlineIcon(
    Path().MoveTo({10.0F, 3.5F}).LineTo({13.5F, 7.0F}).LineTo({10.0F, 10.5F})
        .MoveTo({13.5F, 7.0F}).LineTo({6.0F, 7.0F}).CubicTo({1.5F, 7.0F}, {1.5F, 12.5F}, {5.5F, 12.5F}));
const auto kFindIcon = OutlineIcon(
    Path().MoveTo({10.8F, 6.8F})
        .ArcTo({4.2F, 4.2F}, 0, ArcSize::Small, ArcDirection::Clockwise, {2.4F, 6.8F})
        .ArcTo({4.2F, 4.2F}, 0, ArcSize::Small, ArcDirection::Clockwise, {10.8F, 6.8F})
        .MoveTo({10.0F, 10.0F}).LineTo({13.6F, 13.6F}));
const auto kGotoIcon = OutlineIcon(
    Path().MoveTo({2.5F, 4.5F}).LineTo({13.5F, 4.5F})
        .MoveTo({2.5F, 8.0F}).LineTo({8.0F, 8.0F})
        .MoveTo({2.5F, 11.5F}).LineTo({8.0F, 11.5F})
        .MoveTo({10.5F, 9.0F}).LineTo({13.5F, 11.0F}).LineTo({10.5F, 13.0F}));
const auto kPreviousIcon = OutlineIcon(Path().MoveTo({4.0F, 10.0F}).LineTo({8.0F, 6.0F}).LineTo({12.0F, 10.0F}));
const auto kNextIcon = OutlineIcon(Path().MoveTo({4.0F, 6.0F}).LineTo({8.0F, 10.0F}).LineTo({12.0F, 6.0F}));
const auto kCloseIcon = OutlineIcon(Path().MoveTo({4.2F, 4.2F}).LineTo({11.8F, 11.8F})
                                        .MoveTo({11.8F, 4.2F}).LineTo({4.2F, 11.8F}));
const auto kRevertIcon = OutlineIcon(
    Path().MoveTo({4.5F, 4.5F}).LineTo({2.5F, 7.0F}).LineTo({5.0F, 9.0F})
        .MoveTo({3.0F, 7.0F}).CubicTo({6.0F, 3.0F}, {13.0F, 4.0F}, {13.0F, 8.5F})
        .CubicTo({13.0F, 12.0F}, {9.0F, 13.5F}, {6.0F, 12.0F}));
const auto kCollapseIcon = OutlineIcon(
    Path().MoveTo({4.0F, 4.5F}).LineTo({8.0F, 7.2F}).LineTo({12.0F, 4.5F})
        .MoveTo({4.0F, 11.5F}).LineTo({8.0F, 8.8F}).LineTo({12.0F, 11.5F}));
const auto kSunIcon = OutlineIcon(
    Path().MoveTo({10.5F, 8.0F})
        .ArcTo({2.5F, 2.5F}, 0, ArcSize::Small, ArcDirection::Clockwise, {5.5F, 8.0F})
        .ArcTo({2.5F, 2.5F}, 0, ArcSize::Small, ArcDirection::Clockwise, {10.5F, 8.0F})
        .MoveTo({8.0F, 2.0F}).LineTo({8.0F, 3.4F})
        .MoveTo({8.0F, 12.6F}).LineTo({8.0F, 14.0F})
        .MoveTo({2.0F, 8.0F}).LineTo({3.4F, 8.0F})
        .MoveTo({12.6F, 8.0F}).LineTo({14.0F, 8.0F})
        .MoveTo({3.8F, 3.8F}).LineTo({4.8F, 4.8F})
        .MoveTo({11.2F, 11.2F}).LineTo({12.2F, 12.2F})
        .MoveTo({12.2F, 3.8F}).LineTo({11.2F, 4.8F})
        .MoveTo({4.8F, 11.2F}).LineTo({3.8F, 12.2F}));
const auto kMoonIcon = OutlineIcon(
    Path().MoveTo({11.8F, 10.6F})
        .CubicTo({8.4F, 11.6F}, {5.2F, 8.6F}, {6.2F, 4.6F})
        .CubicTo({6.5F, 3.6F}, {7.0F, 2.9F}, {7.6F, 2.4F})
        .CubicTo({4.2F, 2.8F}, {2.2F, 6.2F}, {3.2F, 9.6F})
        .CubicTo({4.2F, 12.8F}, {7.8F, 14.4F}, {11.0F, 12.8F})
        .CubicTo({11.8F, 12.4F}, {12.4F, 11.6F}, {12.8F, 10.8F})
        .Close());
const auto kFolderOpenIcon = OutlineIcon(
    Path().MoveTo({2.2F, 5.2F}).LineTo({2.2F, 12.4F}).LineTo({13.8F, 12.4F}).LineTo({13.8F, 6.2F})
        .LineTo({8.0F, 6.2F}).LineTo({6.6F, 4.4F}).LineTo({2.2F, 4.4F}).Close());
const auto kSettingsIcon = OutlineIcon(
    Path().MoveTo({2.0F, 4.0F}).LineTo({6.0F, 4.0F}).MoveTo({9.0F, 4.0F}).LineTo({14.0F, 4.0F})
        .MoveTo({6.0F, 2.2F}).LineTo({6.0F, 5.8F})
        .MoveTo({2.0F, 8.0F}).LineTo({10.0F, 8.0F}).MoveTo({13.0F, 8.0F}).LineTo({14.0F, 8.0F})
        .MoveTo({10.0F, 6.2F}).LineTo({10.0F, 9.8F})
        .MoveTo({2.0F, 12.0F}).LineTo({5.0F, 12.0F}).MoveTo({8.0F, 12.0F}).LineTo({14.0F, 12.0F})
        .MoveTo({5.0F, 10.2F}).LineTo({5.0F, 13.8F}));
const auto kActionsIcon = VectorAsset::Create({16.0F, 16.0F}, [](VectorBuilder& builder) {
  for (const float x : {3.0F, 7.0F, 11.0F}) {
    builder.FillPath(Path::RoundedRect({x, 7.0F, 2.0F, 2.0F}, CornerRadii{1.0F}), Color::White());
  }
});

View ToolIcon(const VectorAsset& icon, const char* label, std::function<void()> action, bool enabled = true) {
  return IconButton(icon, label).OnClick(std::move(action)).With(Enabled(enabled), Tooltip(label));
}

enum class SearchMode { Closed, Find, Replace };

struct SearchFilters {
  bool match_case = false;
  bool whole_word = false;
  bool regex = false;
  bool operator==(const SearchFilters&) const = default;
};

struct DemoSearch {
  State<ce::EditorController> editor;
  ViewHandle find_button;
  ViewHandle field_focus;
  State<SearchMode> mode;
  State<TextEditingValue> query;
  State<TextEditingValue> replacement;
  State<SearchFilters> filters;
  State<std::optional<ce::SearchState>> result;
  State<std::string> status;

  ce::EditorController Editor() const { return editor.Get(); }

  SearchMode Mode() const { return mode; }

  void Open(SearchMode next) const {
    const bool visible = Mode() != SearchMode::Closed;
    mode = next;
    if (visible) field_focus.RequestFocus();
  }

  void Close() const {
    mode = SearchMode::Closed;
    Editor().ClearSearch();
    result = std::nullopt;
    find_button.RequestFocus();
  }

  void Refresh() const {
    if (Mode() == SearchMode::Closed || query->composition) return;
    const auto ed = Editor();
    if (query->text.empty()) {
      ed.ClearSearch();
    } else {
      ed.Search({.pattern = query->text,
                 .options = {.case_sensitive = filters->match_case, .whole_word = filters->whole_word,
                             .use_regex = filters->regex}});
    }
    result = ed.GetSearchState();
  }

  void Navigate(bool forward) const {
    if (query->composition) return;
    const auto ed = Editor();
    if (forward) {
      ed.FindNextSearchMatch();
    } else {
      ed.FindPreviousSearchMatch();
    }
    result = ed.GetSearchState();
  }

  void Replace(bool all) const {
    if (query->composition || replacement->composition) return;
    const auto ed = Editor();
    const auto matches = ed.GetSearchState();
    if (!matches || matches->pattern != query->text || matches->match_count == 0) return;
    if (all) {
      if (ed.ReplaceAllSearchMatches(replacement->text)) {
        status = "Replaced " + std::to_string(matches->match_count) +
            (matches->match_count == 1 ? " match" : " matches");
      }
    } else if (ed.ReplaceCurrentSearchMatch(replacement->text)) {
      status = "Replaced current match";
    }
  }
};

struct DemoSettings {
  bool dark = true;
  bool syntax_enabled = true;
  bool maple = false;
  bool ligatures = true;
  bool wrap = false;
  bool sticky = ce::EditorSettings{}.gutter_sticky;
  bool custom_completion_rows = false;

  bool operator==(const DemoSettings&) const = default;
};

struct EditHistory {
  bool can_undo = false;
  bool can_redo = false;

  bool operator==(const EditHistory&) const = default;
};

struct DiffSummaryStats {
  std::size_t hunks = 0;
  std::size_t added = 0;
  std::size_t deleted = 0;
  std::size_t modified = 0;
  bool ready = false;

  bool operator==(const DiffSummaryStats&) const = default;
};

View SearchFilter(const DemoSearch& search, const char* label, const char* tooltip, bool SearchFilters::*filter) {
  const SearchFilters& filters = search.filters;
  return Chip(label, filters.*filter)
      .OnChanged([filters = search.filters, filter](bool enabled) {
        filters.Update([filter, enabled](SearchFilters& next) { next.*filter = enabled; });
      })
      .With(Tooltip(tooltip));
}

[[huxerui::composable]]
View SearchPanel(DemoSearch search, State<std::size_t> document_revision, bool dark) {
  Lifecycle([focus = search.field_focus] { focus.RequestFocus(); });
  const SearchFilters& options = search.filters;
  Lifecycle([search] { search.Refresh(); }, search.query->text, search.query->composition.has_value(),
            options, document_revision);

  const auto& colors = UseTheme().colors;
  const bool compact = UseViewportClass() == ViewportClass::Compact;
  const bool replacing = search.Mode() == SearchMode::Replace;
  const std::optional<ce::SearchState>& matches = search.result;
  const bool can_navigate = matches && matches->pattern == search.query->text && matches->match_count > 0 &&
      !search.query->composition;
  const bool can_replace = can_navigate && !search.replacement->composition;
  std::string count;
  std::string error;
  if (matches && !search.query->text.empty()) {
    if (!matches->error_message.empty()) {
      error = matches->error_message;
    } else if (matches->has_current_match) {
      count = std::to_string(matches->current_index + 1) + " / " + std::to_string(matches->match_count);
    } else if (matches->match_count == 0) {
      count = "No results";
    } else {
      count = std::to_string(matches->match_count);
    }
  }

  const auto query = TextField(search.query)
      .Label("Find")
      .Placeholder("Find")
      .InputConfiguration({.action = TextInputAction::Search, .autocorrect = false})
      .OnChanged([value = search.query](const TextEditingValue& next) { value = next; })
      .OnSubmitted([search] { search.Navigate(true); })
      .On<ViewEvents::KeyIntercept>([search](const KeyEvent& event) {
        if (event.type != KeyEventType::Down || event.key != Key::Enter || !event.modifiers.shift ||
            search.query->composition) {
          return false;
        }
        search.Navigate(false);
        return true;
      })
      .With(search.field_focus, Grow(), Semantics{.role = SemanticRole::SearchField});

  const View filters = Row {
    SearchFilter(search, "Aa", "Match case", &SearchFilters::match_case),
    SearchFilter(search, "W", "Match whole word", &SearchFilters::whole_word),
    SearchFilter(search, ".*", "Regular expression", &SearchFilters::regex),
  }.With(Spacing(3.0F), CrossAlign(CrossAxisAlignment::Center));

  const View match_count = Text(count)
      .Align(TextAlign::Trailing)
      .Style({Font::Monospace(11.0F), matches && matches->match_count == 0 && !search.query->text.empty()
                                          ? colors.error : colors.on_surface_variant})
      .With(Frame{.min_width = 56.0F}, Semantics{.live_region = SemanticLiveRegion::Polite});

  const View replace_toggle = Chip("Replace", replacing)
      .OnChanged([mode = search.mode](bool enabled) { mode = enabled ? SearchMode::Replace : SearchMode::Find; })
      .With(Tooltip("Toggle replace"));

  auto card = Column {
    Row {
      query,
      compact ? View{} : filters,
      compact ? View{} : match_count,
      ToolIcon(kPreviousIcon, "Previous match (Shift+Enter)", [search] { search.Navigate(false); }, can_navigate),
      ToolIcon(kNextIcon, "Next match (Enter)", [search] { search.Navigate(true); }, can_navigate),
      compact ? View{} : replace_toggle,
      ToolIcon(kCloseIcon, "Close (Esc)", [search] { search.Close(); }),
    }.With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Center)),
    compact ? Row {
      filters, Spacer().With(Grow()), match_count, replace_toggle,
    }.With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Center)) : View{},
    replacing ? Row {
      TextField(search.replacement)
          .Label("Replace")
          .Placeholder("Replace")
          .InputConfiguration({.autocorrect = false})
          .OnChanged([value = search.replacement](const TextEditingValue& next) { value = next; })
          .OnSubmitted([search] { search.Replace(false); })
          .With(Grow()),
      Button("Replace").OnClick([search] { search.Replace(false); })
          .With(Enabled(can_replace && matches->has_current_match)),
      Button("All").OnClick([search] { search.Replace(true); }).With(Enabled(can_replace)),
    }.With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Center)) : View{},
    error.empty() ? View{} : Text(error).Style({Font::System(11.0F), colors.error}),
  }.With(Padding(EdgeInsets::Symmetric(8.0F, 6.0F)), Spacing(5.0F),
         CrossAlign(CrossAxisAlignment::Stretch),
         Background(colors.surface_container_high),
         Border{.color = colors.outline, .width = 1.0F},
         CornerRadius(6.0F),
         Shadow{.color = Color::Rgb(0, 0, 0, dark ? 0.36F : 0.12F), .blur_radius = 12.0F});

  if (compact) {
    return std::move(card).With(Frame{.max_width = 480.0F});
  }
  return std::move(card).With(Frame{.width = 460.0F});
}

[[huxerui::composable]]
View GotoLinePanel(State<bool> open, State<TextEditingValue> input, ViewHandle field_focus,
                   ce::EditorController editor, std::size_t total_lines, State<std::string> status, bool dark) {
  Lifecycle([field_focus] { field_focus.RequestFocus(); });
  const auto& colors = UseTheme().colors;
  const auto max_line = std::max<std::size_t>(1, total_lines);

  const auto jump_to = [open, editor, max_line, status](std::size_t one_based_line) {
    const std::size_t target = std::clamp<std::size_t>(one_based_line, 1, max_line);
    editor.GotoPosition({target - 1, 0});
    editor.ScrollToLine(target - 1, ce::ScrollBehavior::GOTO_CENTER);
    status = "Ln " + demo::FormatCount(target);
    open = false;
  };

  const auto submit = [input, jump_to, max_line] {
    std::size_t value = 0;
    bool has_digit = false;
    for (const char ch : input->text) {
      if (ch >= '0' && ch <= '9') {
        has_digit = true;
        if (value > max_line / 10) {
          value = max_line;
          break;
        }
        value = value * 10 + static_cast<std::size_t>(ch - '0');
        if (value >= max_line) {
          value = max_line;
          break;
        }
      }
    }
    if (has_digit && value > 0) {
      jump_to(value);
    }
  };

  return Column {
    Row {
      TextField(input)
          .Label("Go to line")
          .Placeholder("Go to line (1–" + demo::FormatCount(max_line) + ")")
          .InputConfiguration({.autocorrect = false})
          .OnChanged([input](const TextEditingValue& next) { input = next; })
          .OnSubmitted(submit)
          .With(field_focus, Grow()),
      Button("Go").OnClick(submit),
      ToolIcon(kCloseIcon, "Close (Esc)", [open] { open = false; }),
    }.With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Center)),
    Row {
      Button("Top").OnClick([jump_to] { jump_to(1); }),
      Button("Middle").OnClick([jump_to, max_line] { jump_to(std::max<std::size_t>(1, max_line / 2)); }),
      Button("Bottom").OnClick([jump_to, max_line] { jump_to(max_line); }),
      Spacer().With(Grow()),
      Text(demo::FormatCount(max_line) + " lines").Style({Font::Monospace(10.5F), colors.on_surface_variant}),
    }.With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Center)),
  }.With(Frame{.width = 296.0F}, Padding(EdgeInsets::Symmetric(8.0F, 6.0F)), Spacing(5.0F),
         CrossAlign(CrossAxisAlignment::Stretch),
         Background(colors.surface_container_high),
         Border{.color = colors.outline, .width = 1.0F},
         CornerRadius(6.0F),
         Shadow{.color = Color::Rgb(0, 0, 0, dark ? 0.36F : 0.12F), .blur_radius = 12.0F});
}

[[huxerui::composable]]
View FileRow(std::string name, std::string meta, bool is_diff, bool selected, std::function<void()> on_select) {
  const auto hovered = UseState(false);
  const auto& colors = UseTheme().colors;
  const Color bg = selected ? colors.surface_container_highest
                            : hovered.Get() ? colors.surface_container_high
                                            : Color::Transparent();
  const Color text_color = selected ? colors.on_surface : WithOpacity(colors.on_surface, 0.84F);
  const Color icon_color = selected ? colors.on_surface : colors.on_surface_variant;

  return Row {
    Image(is_diff ? kDiffFileIcon : kFileIcon).Tint(icon_color).With(Frame{.width = 13.0F, .height = 13.0F}),
    Text(std::move(name))
        .Style({Font::System(12.5F).WithWeight(selected ? FontWeight::Medium : FontWeight::Regular), text_color})
        .LineLimit(1)
        .Overflow(TextOverflow::Ellipsis)
        .With(Grow()),
    meta.empty() ? View{}
                 : Text(std::move(meta))
                       .Style({Font::Monospace(10.5F), colors.on_surface_variant})
                       .LineLimit(1),
  }.With(Frame{.height = 26.0F},
         Padding(EdgeInsets::Symmetric(8.0F, 0.0F)),
         Spacing(7.0F),
         CrossAlign(CrossAxisAlignment::Center),
         Background(bg),
         CornerRadius(5.0F),
         PointerCursor(PointerCursorKind::Hand))
      .OnClick(std::move(on_select))
      .On<ViewEvents::Hover>([hovered](const HoverEvent& event) {
        if (event.type == HoverEventType::Enter) hovered = true;
        else if (event.type == HoverEventType::Leave) hovered = false;
      });
}

[[huxerui::composable]]
View ExplorerSidebar(std::string active_id, std::optional<std::string> local_title,
                     std::optional<std::string> local_meta, std::string local_id,
                     std::function<void(std::size_t)> on_select_builtin,
                     std::function<void()> on_open_local, bool can_open_local, bool dark) {
  const auto& colors = UseTheme().colors;
  const auto sem = WorkbenchSemantics(dark);
  const auto& samples = demo::BuiltinSamples();

  const auto folder_heading = [&colors](const char* label, float top_pad) {
    return Text(label)
        .Style({Font::System(11.0F).WithWeight(FontWeight::Medium), colors.on_surface_variant})
        .With(Padding(EdgeInsets{.top = top_pad, .right = 8.0F, .bottom = 3.0F, .left = 8.0F}));
  };

  std::vector<View> rows;
  const auto add_group = [&](demo::SampleGroup group, const char* heading, float top_pad) {
    rows.push_back(folder_heading(heading, top_pad));
    for (std::size_t index = 0; index < samples.size(); ++index) {
      const auto& sample = samples[index];
      if (sample.group != group) continue;
      rows.push_back(FileRow(sample.name, sample.meta, sample.is_diff, active_id == sample.id,
                             [on_select_builtin, index] { on_select_builtin(index); })
                         .Key(sample.id));
    }
  };

  add_group(demo::SampleGroup::Examples, "examples", 4.0F);
  add_group(demo::SampleGroup::Diff, "diff", 12.0F);
  add_group(demo::SampleGroup::Large, "large", 12.0F);

  if (local_title) {
    rows.push_back(folder_heading("local", 12.0F));
    rows.push_back(FileRow(*local_title, local_meta.value_or(""), false, active_id == local_id, [] {})
                       .Key("local-file-row"));
  }

  return Row {
    Column {
      Row {
        Text("FILES").Style({Font::System(10.5F).WithWeight(FontWeight::SemiBold), colors.on_surface_variant}),
        Spacer().With(Grow()),
        ToolIcon(kFolderOpenIcon, "Open file (Cmd/Ctrl+O)", std::move(on_open_local), can_open_local),
      }.With(Frame{.height = 32.0F},
             Padding(EdgeInsets{.top = 0.0F, .right = 6.0F, .bottom = 0.0F, .left = 12.0F}),
             CrossAlign(CrossAxisAlignment::Center)),
      ScrollView(Column(std::move(rows))
                     .With(Padding(EdgeInsets{.top = 2.0F, .right = 6.0F, .bottom = 10.0F, .left = 6.0F}),
                           Spacing(1.0F), CrossAlign(CrossAxisAlignment::Stretch)))
          .FillViewport()
          .With(Grow(), ScrollBar()),
    }.With(Grow(), Background(sem.sidebar_bg), CrossAlign(CrossAxisAlignment::Stretch)),
    Divider(Axis::Vertical),
  }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch));
}

[[huxerui::composable]]
View StatusAction(std::string label, Color text_color, std::string tooltip, std::function<void()> action) {
  const auto hovered = UseState(false);
  const auto& colors = UseTheme().colors;
  return Text(std::move(label))
      .Style({Font::System(11.0F), hovered.Get() ? colors.on_surface : text_color})
      .LineLimit(1)
      .With(Padding(EdgeInsets::Symmetric(5.0F, 2.0F)),
            Background(hovered.Get() ? colors.surface_container_high : Color::Transparent()),
            CornerRadius(3.0F),
            PointerCursor(PointerCursorKind::Hand),
            Tooltip(std::move(tooltip)))
      .OnClick(std::move(action))
      .On<ViewEvents::Hover>([hovered](const HoverEvent& event) {
        if (event.type == HoverEventType::Enter) hovered = true;
        else if (event.type == HoverEventType::Leave) hovered = false;
      });
}

[[huxerui::composable]]
View WorkbenchTitleBar(
    State<bool> sidebar_open,
    const std::string& folder,
    const std::string& title,
    bool is_diff,
    DemoSearch search,
    State<bool> goto_open,
    State<DemoSettings> settings,
    State<EditHistory> history,
    State<ce::DiffViewMode> diff_view_mode,
    State<ce::DiffAlignmentMode> diff_alignment,
    State<bool> diff_collapse,
    ce::DiffController diff_controller,
    std::function<void(bool)> on_toggle_syntax,
    std::function<void()> on_open_local
) {
  const auto menu = UseMenu();
  const auto tasks = UseTaskScope();
  const auto actions_anchor = UseViewHandle();
  const auto settings_anchor = UseViewHandle();
  const auto& colors = UseTheme().colors;
  const bool compact = UseViewportClass() == ViewportClass::Compact;
  const auto editor = search.Editor();
  const bool dark = settings->dark;

  const auto undo = [editor] { editor.Undo(); };
  const auto redo = [editor] { editor.Redo(); };

  const auto show_actions = [menu, actions_anchor, search, goto_open, editor, tasks, history, compact, undo, redo,
                             on_open_local] {
    std::vector<MenuEntry> items;
    if (compact) {
      items.emplace_back(MenuItem("Undo", undo).Enabled(history->can_undo));
      items.emplace_back(MenuItem("Redo", redo).Enabled(history->can_redo));
      items.emplace_back(MenuSection{});
    }
    items.emplace_back(MenuItem("Open file...", on_open_local));
    items.emplace_back(MenuSection{});
    items.emplace_back(MenuItem("Find and replace", [search] { search.Open(SearchMode::Replace); }));
    items.emplace_back(MenuItem("Go to line...", [goto_open] { goto_open = true; }));
    items.emplace_back(MenuSection{});
    items.emplace_back(MenuItem("Trigger completion", [editor, tasks] {
      tasks.Post([editor] { editor.TriggerCompletion(); });
    }));
    items.emplace_back(MenuItem("Insert for-loop snippet", [editor] { editor.InsertSnippet(kForSnippet); }));
    items.emplace_back(MenuSection{});
    items.emplace_back(MenuItem("Fold all", [editor] { editor.FoldAll(); }));
    items.emplace_back(MenuItem("Unfold all", [editor] { editor.UnfoldAll(); }));
    menu.Show(actions_anchor, std::move(items), {.placement = {.alignment = AnchorAlignment::End}});
  };

  const auto show_settings = [menu, settings_anchor, settings, on_toggle_syntax] {
    const auto toggle = [settings](const char* label, bool DemoSettings::*field) {
      const DemoSettings& current = settings;
      return MenuItem(label, [settings, field] {
        settings.Update([field](DemoSettings& next) { next.*field = !(next.*field); });
      }).Checked(current.*field);
    };
    const bool syntax_on = settings->syntax_enabled;
    menu.Show(settings_anchor, {
        toggle("Dark theme", &DemoSettings::dark),
        MenuItem("Syntax highlighting", [on_toggle_syntax, syntax_on] { on_toggle_syntax(!syntax_on); })
            .Checked(syntax_on),
        MenuSection{},
        toggle("Maple Mono", &DemoSettings::maple),
        toggle("Ligatures", &DemoSettings::ligatures).Enabled(settings->maple),
        MenuSection{},
        toggle("Word wrap", &DemoSettings::wrap),
        toggle("Sticky gutter", &DemoSettings::sticky),
        MenuSection{},
        toggle("Custom completion rows", &DemoSettings::custom_completion_rows),
    }, {.placement = {.alignment = AnchorAlignment::End}});
  };

  const auto separator = Divider(Axis::Vertical).With(Frame{.height = 14.0F});

  View right_controls;
  if (is_diff) {
    const std::size_t mode_idx = diff_view_mode.Get() == ce::DiffViewMode::SideBySide ? 0U : 1U;
    const std::size_t align_idx = diff_alignment.Get() == ce::DiffAlignmentMode::JetBrains ? 0U : 1U;
    const bool collapsed = diff_collapse.Get();

    right_controls = Row {
      SegmentedButton({"Split", "Unified"}, mode_idx).OnChanged([diff_view_mode, diff_controller](std::size_t index) {
        const auto next = index == 0U ? ce::DiffViewMode::SideBySide : ce::DiffViewMode::Unified;
        diff_view_mode = next;
        diff_controller.SetViewMode(next);
      }),
      !compact && mode_idx == 0U
          ? SegmentedButton({"Bezier", "Aligned"}, align_idx)
                .OnChanged([diff_alignment, diff_controller](std::size_t index) {
                  const auto next = index == 0U ? ce::DiffAlignmentMode::JetBrains : ce::DiffAlignmentMode::AlignedSpacers;
                  diff_alignment = next;
                  if (auto cur = diff_controller.GetDiffSettings()) {
                    cur->alignment_mode = next;
                    diff_controller.ApplyDiffSettings(*cur);
                  }
                })
          : View{},
      ToolIcon(kCollapseIcon, collapsed ? "Expand unchanged regions" : "Collapse unchanged regions",
               [diff_collapse, diff_controller] {
                 const bool next = !diff_collapse.Get();
                 diff_collapse = next;
                 if (next) diff_controller.CollapseAllUnchangedRegions();
                 else diff_controller.ExpandAllUnchangedRegions();
               })
          .With(Background(collapsed ? colors.surface_container_highest : Color::Transparent()), CornerRadius(5.0F)),
      separator,
      ToolIcon(kPreviousIcon, "Previous change", [diff_controller] { diff_controller.GoToPreviousHunk(); }),
      ToolIcon(kNextIcon, "Next change", [diff_controller] { diff_controller.GoToNextHunk(); }),
      ToolIcon(kRevertIcon, "Revert all changes", [diff_controller] { diff_controller.RevertAllHunks(); }),
      separator,
      ToolIcon(dark ? kSunIcon : kMoonIcon, dark ? "Light theme" : "Dark theme",
               [settings] { settings.Update([](DemoSettings& next) { next.dark = !next.dark; }); }),
      ToolIcon(kSettingsIcon, "Settings", show_settings).With(settings_anchor),
    }.With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Center));
  } else {
    const auto open_find = [search, goto_open] {
      goto_open = false;
      search.Open(search.Mode() == SearchMode::Replace ? SearchMode::Replace : SearchMode::Find);
    };
    const auto toggle_goto = [goto_open, search] {
      const bool next = !goto_open.Get();
      if (next && search.Mode() != SearchMode::Closed) search.Close();
      goto_open = next;
    };

    right_controls = Row {
      compact ? View{} : Row {
        ToolIcon(kUndoIcon, "Undo", undo, history->can_undo),
        ToolIcon(kRedoIcon, "Redo", redo, history->can_redo),
      }.With(Spacing(1.0F), CrossAlign(CrossAxisAlignment::Center)),
      ToolIcon(kFindIcon, "Find (Cmd/Ctrl+F)", open_find)
          .With(search.find_button,
                Background(search.Mode() == SearchMode::Closed ? Color::Transparent() : colors.surface_container_highest),
                CornerRadius(5.0F)),
      ToolIcon(kGotoIcon, "Go to line (Cmd/Ctrl+G)", toggle_goto)
          .With(Background(goto_open.Get() ? colors.surface_container_highest : Color::Transparent()),
                CornerRadius(5.0F)),
      separator,
      ToolIcon(dark ? kSunIcon : kMoonIcon, dark ? "Light theme" : "Dark theme",
               [settings] { settings.Update([](DemoSettings& next) { next.dark = !next.dark; }); }),
      ToolIcon(kActionsIcon, "Actions", show_actions).With(actions_anchor),
      ToolIcon(kSettingsIcon, "Settings", show_settings).With(settings_anchor),
    }.With(Spacing(3.0F), CrossAlign(CrossAxisAlignment::Center));
  }

  return WindowTitleBar {
    ToolIcon(kSidebarIcon, "Toggle sidebar (Cmd/Ctrl+B)", [sidebar_open] { sidebar_open = !sidebar_open.Get(); }),
    Row {
      compact || folder.empty()
          ? View{}
          : Text(folder + " /").Style({Font::System(12.5F), colors.on_surface_variant}).LineLimit(1),
      Text(title)
          .Style({Font::System(12.5F).WithWeight(FontWeight::Medium), colors.on_surface})
          .LineLimit(1)
          .Overflow(TextOverflow::MiddleEllipsis),
    }.With(Spacing(5.0F), CrossAlign(CrossAxisAlignment::Center)),
    Spacer().With(Grow()),
    std::move(right_controls),
  }.With(Padding(EdgeInsets{.top = 4.0F, .right = 10.0F, .bottom = 4.0F, .left = 10.0F}), Spacing(8.0F),
         Background(colors.surface_container),
         SafeAreaPadding{.top = true, .right = false, .bottom = false, .left = false});
}

[[huxerui::composable]]
View WorkbenchStatusBar(
    const std::string& language,
    std::size_t total_lines,
    std::size_t total_bytes,
    bool is_diff,
    bool wrap_enabled,
    bool syntax_enabled,
    bool has_syntax,
    bool dark,
    State<std::string> status,
    State<ce::TextPosition> cursor,
    State<std::optional<ce::TextRange>> selection,
    State<DiffSummaryStats> diff_stats,
    State<demo::SyntaxTruncationStatus> syntax_truncation,
    View language_server,
    std::function<void()> on_click_position,
    std::function<void()> on_toggle_wrap,
    std::function<void(bool)> on_toggle_syntax
) {
  const auto& colors = UseTheme().colors;
  const auto sem = WorkbenchSemantics(dark);
  const bool compact = UseViewportClass() == ViewportClass::Compact;

  std::string selected;
  if (const std::optional<ce::TextRange>& range = selection; range) {
    if (range->start.line == range->end.line) {
      selected = "(" + demo::FormatCount(range->end.column - range->start.column) + " selected)";
    } else {
      selected = "(" + demo::FormatCount(range->end.line - range->start.line + 1) + " lines)";
    }
  }

  const DiffSummaryStats stats = diff_stats.Get();
  View diff_summary = is_diff && stats.ready
      ? Row {
          Text("+" + std::to_string(stats.added)).Style({Font::Monospace(11.0F), sem.added}),
          Text("-" + std::to_string(stats.deleted)).Style({Font::Monospace(11.0F), sem.removed}),
          Text("~" + std::to_string(stats.modified)).Style({Font::Monospace(11.0F), sem.modified}),
        }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center))
      : View{};

  const std::string metrics = demo::FormatCount(total_lines) + " lines, " + demo::FormatByteSize(total_bytes);
  const std::string pos_label = "Ln " + demo::FormatCount(cursor->line + 1) + ", Col " +
      demo::FormatCount(cursor->column + 1);
  const demo::SyntaxTruncationStatus trunc = syntax_truncation.Get();
  View truncation_badge;
  if (!is_diff && syntax_enabled && has_syntax && trunc.truncated) {
    const std::string cap_label = demo::FormatByteSize(trunc.limit_bytes);
    const std::string detail = "Ln " + demo::FormatCount(trunc.first_line + 1) +
        " syntax highlighting capped at " + cap_label + " for long-line responsiveness";
    truncation_badge = StatusAction(
        compact ? ("HL " + cap_label) : ("HL capped (" + cap_label + ")"),
        sem.warning,
        detail,
        [status, detail] { status = detail; });
  }

  return Row {
    Text(status)
        .LineLimit(1)
        .Overflow(TextOverflow::Ellipsis)
        .With(Grow(), ClipChildren(), Semantics{.live_region = SemanticLiveRegion::Polite}),
    std::move(diff_summary),
    std::move(language_server),
    std::move(truncation_badge),
    compact ? View{} : Text(metrics).Style({Font::System(11.0F), colors.on_surface_variant}),
    !is_diff
        ? StatusAction(pos_label, colors.on_surface_variant, "Go to line (Cmd/Ctrl+G)", std::move(on_click_position))
        : View{},
    compact || is_diff || selected.empty() ? View{} : Text(std::move(selected)),
    compact || is_diff
        ? View{}
        : StatusAction(wrap_enabled ? "Wrap" : "No Wrap", colors.on_surface_variant, "Toggle word wrap",
                       std::move(on_toggle_wrap)),
    compact || !has_syntax
        ? View{}
        : StatusAction(syntax_enabled ? "Highlight" : "Plain", colors.on_surface_variant,
                       "Toggle syntax highlighting", [on_toggle_syntax, syntax_enabled] {
                         on_toggle_syntax(!syntax_enabled);
                       }),
    compact ? View{} : Text("UTF-8"),
    Text(language).Style({Font::System(11.0F), colors.on_surface}),
  }.With(Spacing(10.0F), Padding(EdgeInsets::Symmetric(10.0F, 3.0F)),
         Frame{.height = 24.0F}, FontSize(11.0F), Foreground(colors.on_surface_variant),
         CrossAlign(CrossAxisAlignment::Center), Background(colors.surface_container),
         SafeAreaPadding{.top = false, .right = true, .bottom = true, .left = true});
}

FontFamily LoadMapleFamily(bool ligature) {
  return FontFamily::FromResources({
      ligature ? app::raw::fonts_MapleMono_ttf : app::raw::fonts_MapleMonoNL_ttf,
  });
}

ce::EditorOptions MakeEditorOptions(
    const demo::LoadedSample& sample,
    const DemoSettings& settings,
    const FontFamily& font_family,
    State<std::vector<std::size_t>> breakpoints,
    std::map<std::string, std::shared_ptr<demo::SweetLineDecorationProvider>>& provider_cache,
    const std::shared_ptr<ce::PushDecorationProvider>& breakpoint_backgrounds,
    const std::shared_ptr<DemoCompletionProvider>& completion,
    demo::SweetLineDecorationProvider::TruncationCallback on_truncation_changed
) {
  ce::EditorOptions options;
  if (!sample.language_server) options.completion_providers.push_back(completion);
  auto it = provider_cache.find(sample.id);
  if (it == provider_cache.end()) {
    demo::SweetLineProviderOptions provider_opts;
    provider_opts.enable_syntax = settings.syntax_enabled;
    provider_opts.enable_rich_decorations = sample.rich_decorations;
    auto created = std::make_shared<demo::SweetLineDecorationProvider>(
        sample.syntax_json,
        sample.id,
        [breakpoints](std::size_t start_line, std::size_t end_line) {
          std::vector<std::pair<std::size_t, std::string>> icons;
          const std::vector<std::size_t>& lines = breakpoints;
          for (std::size_t line : lines) {
            if (line >= start_line && line <= end_line) {
              icons.emplace_back(line, demo::kBreakpointGutterIcon);
            }
          }
          return icons;
        },
        provider_opts,
        std::move(on_truncation_changed));
    it = provider_cache.emplace(sample.id, std::move(created)).first;
  } else {
    it->second->SetTruncationCallback(std::move(on_truncation_changed));
    it->second->SetSyntaxEnabled(settings.syntax_enabled);
  }
  options.decoration_providers.push_back(it->second);
  options.decoration_providers.push_back(breakpoint_backgrounds);
  options.theme = settings.dark ? ce::EditorTheme::Dark() : ce::EditorTheme::Light();
  options.settings.font_family = font_family;
  options.settings.wrap_mode = settings.wrap ? ce::WrapMode::WORD_BREAK : ce::WrapMode::NONE;
  options.settings.gutter_sticky = settings.sticky;
  options.settings.current_line_render_mode = ce::CurrentLineRenderMode::BORDER;
  options.settings.max_gutter_icons = 1;
  return options;
}

[[huxerui::composable]]
View EditorWorkbench(State<DemoSettings> settings, DemoSearch search, State<bool> sidebar_open,
                     State<bool> goto_open, State<TextEditingValue> goto_input, ViewHandle goto_focus) {
  using ProvidersByKey = std::map<std::string, std::shared_ptr<demo::SweetLineDecorationProvider>>;
  const auto resources = UseService<Resources>();
  const auto file_picker = UseService<FilePicker>();
  const auto app_handle = UseApplication();
  const auto tasks = UseTaskScope();
  const auto type_icon = UseImage(app::images::ic_gutter_down);
  const auto annotation_icon = UseImage(app::images::ic_gutter_at);

  const auto syntaxes = UseState(std::shared_ptr<demo::SyntaxBundle>{});
  if (!syntaxes.Get()) {
    syntaxes = std::make_shared<demo::SyntaxBundle>(demo::LoadSyntaxBundle(*resources));
  }

  const auto cache_dir = UseState(std::optional<File>{});
  if (!cache_dir.Get().has_value()) {
    try {
      cache_dir = app_handle.Directories().cache_directory;
    } catch (...) {
      cache_dir = std::nullopt;
    }
  }

  const auto active_sample = UseState(std::shared_ptr<demo::LoadedSample>{});
  if (!active_sample.Get()) {
    const auto& initial = demo::BuiltinSamples().front();
    auto loaded = std::make_shared<demo::LoadedSample>(
        demo::LoadBuiltinSample(initial, *resources, *syntaxes.Get(), cache_dir.Get()));
    active_sample = loaded;
    search.status = loaded->title;
  }

  const auto loading_message = UseState(std::string{});
  const auto load_generation = UseState<std::uint64_t>(0);
  const auto local_title = UseState(std::optional<std::string>{});
  const auto local_meta = UseState(std::optional<std::string>{});
  const auto local_id = UseState(std::string{});
  const auto file_drop_hover = UseState(false);

  const std::shared_ptr<ProvidersByKey> providers = UseState(std::make_shared<ProvidersByKey>());
  const std::shared_ptr<ce::PushDecorationProvider> breakpoint_backgrounds = UseState(
      std::make_shared<ce::PushDecorationProvider>(std::set<ce::DecorationType>{ce::DecorationType::LineBackground}));
  const std::shared_ptr<DemoCompletionProvider> completion = UseState(std::make_shared<DemoCompletionProvider>());
#ifdef CODEEDITOR_PREVIEW_LSP
  const auto language_server = UseState(std::shared_ptr<demo::LspDemo>{});
  const demo::LspUi lsp_ui{UsePopup(), UseViewHandle(), UseMenu(), UseViewHandle(), UseDialog()};
#endif
  const auto diff_controller_state = UseState(ce::DiffController{});
  const auto diff_mount_id = UseState<std::size_t>(0);
  const auto editor_mount_id = UseState<std::size_t>(0);
  const auto diff_view_mode = UseState(ce::DiffViewMode::SideBySide);
  const auto diff_alignment = UseState(ce::DiffAlignmentMode::JetBrains);
  const auto diff_collapse = UseState(false);
  const auto diff_stats = UseState(DiffSummaryStats{});
  const auto breakpoints = UseState(std::vector<std::size_t>{});
  const auto history = UseState(EditHistory{});
  const auto cursor = UseState(ce::TextPosition{});
  const auto selection = UseState(std::optional<ce::TextRange>{});
  const auto document_revision = UseState<std::size_t>(0);
  const auto live_line_count = UseState(std::size_t{active_sample.Get()->line_count});
  const auto live_byte_length = UseState(std::size_t{active_sample.Get()->byte_length});
  const auto syntax_truncation = UseState(demo::SyntaxTruncationStatus{});

  const auto sample = active_sample.Get();
  const auto editor = search.Editor();
  const auto diff_controller = diff_controller_state.Get();
  const bool compact = UseViewportClass() == ViewportClass::Compact;
  const bool dark = settings->dark;

  const auto commit_sample = [active_sample, search, goto_open, diff_controller_state, diff_mount_id, editor_mount_id,
                              diff_stats, breakpoints, breakpoint_backgrounds, cursor, selection, history,
                              live_line_count, live_byte_length, syntax_truncation, providers, sidebar_open,
#ifdef CODEEDITOR_PREVIEW_LSP
                              language_server,
#endif
                              compact](std::shared_ptr<demo::LoadedSample> next) {
    const bool was_diff = active_sample.Get() && active_sample.Get()->is_diff;
    const bool next_diff = next->is_diff;
#ifdef CODEEDITOR_PREVIEW_LSP
    if (auto server = language_server.Get()) {
      server->Stop();
      language_server = nullptr;
    }
#endif
    if (search.Mode() != SearchMode::Closed) search.Close();
    goto_open = false;
    breakpoints = std::vector<std::size_t>{};
    breakpoint_backgrounds->Clear();
    cursor = ce::TextPosition{};
    selection = std::nullopt;
    history = EditHistory{};
    diff_stats = DiffSummaryStats{};
    live_line_count = next->line_count;
    live_byte_length = next->byte_length;
    if (const auto pit = providers->find(next->id); pit != providers->end()) {
      syntax_truncation = pit->second->LastTruncationStatus();
    } else {
      syntax_truncation = demo::SyntaxTruncationStatus{};
    }

    if (next_diff) {
      diff_controller_state = ce::DiffController{};
      ++diff_mount_id;
    } else if (was_diff) {
      search.editor = ce::EditorController{};
      ++editor_mount_id;
    }
    active_sample = next;

    if (next->used_mmap) {
      search.status = next->title + " — mmap " + demo::FormatDurationMs(next->load_ms);
    } else {
      search.status = next->title;
    }
    if (compact) {
      sidebar_open = false;
    }
  };

  const auto select_builtin = [active_sample, resources, syntaxes, cache_dir, tasks, load_generation, loading_message,
                               settings, commit_sample](std::size_t index) {
    const auto& descriptor = demo::BuiltinSamples().at(index);
    if (active_sample.Get() && active_sample.Get()->id == descriptor.id && loading_message->empty()) {
      return;
    }
    settings.Update([wrap = descriptor.prefer_wrap](DemoSettings& next) { next.wrap = wrap; });

    const bool heavy_sample = descriptor.group == demo::SampleGroup::Large;
    if (!heavy_sample) {
      ++load_generation;
      loading_message = std::string{};
      auto loaded = std::make_shared<demo::LoadedSample>(
          demo::LoadBuiltinSample(descriptor, *resources, *syntaxes.Get(), cache_dir.Get()));
      commit_sample(std::move(loaded));
      return;
    }

    const std::uint64_t ticket = load_generation.Get() + 1;
    load_generation = ticket;
    loading_message = "Opening " + std::string(descriptor.name) + "...";
    tasks.Launch([descriptor, bundle = syntaxes.Get(), dir = cache_dir.Get(), ticket, load_generation,
                  loading_message, commit_sample, resources]() -> Task<void> {
      auto loaded = co_await RunWorker([descriptor, bundle, dir, resources] {
        return std::make_shared<demo::LoadedSample>(demo::LoadBuiltinSample(descriptor, *resources, *bundle, dir));
      });
      if (load_generation.Get() != ticket) co_return;
      loading_message = std::string{};
      commit_sample(std::move(loaded));
    });
  };

  const auto open_file_reference = [syntaxes, cache_dir, tasks, load_generation, loading_message, local_title,
                                    local_meta, local_id, commit_sample, search](FileReference ref) {
    const std::uint64_t ticket = load_generation.Get() + 1;
    load_generation = ticket;
    const std::string display_name = ref.Name().empty() ? "file" : ref.Name();
    loading_message = "Opening " + display_name + "...";
    tasks.Launch([ref = std::move(ref), display_name, bundle = syntaxes.Get(), dir = cache_dir.Get(), ticket,
                  load_generation, loading_message, local_title, local_meta, local_id, commit_sample,
                  search]() -> Task<void> {
      std::shared_ptr<demo::LoadedSample> loaded;
      std::string error_detail;
      try {
        auto mapped = co_await RunWorker([ref, bundle, ticket] {
          return demo::LoadFileReferenceSample(ref, *bundle, ticket);
        });
        if (mapped.Succeeded()) {
          loaded = std::make_shared<demo::LoadedSample>(std::move(mapped).Value());
        } else {
          error_detail = mapped.Error().message;
          if (mapped.Error().code == IoErrorCode::Unsupported && dir.has_value()) {
            // Stream-copy into a two-slot cache file so non-mappable providers stay bounded in memory
            // without overwriting a previously memory-mapped import while it is still active.
            co_await dir->CreateDirectoriesAsync();
            const File imported = dir->Child("codeeditor_preview_import_" + std::to_string(ticket % 2U) + ".tmp");
            if (co_await ref.ImportToAsync(imported, true)) {
              loaded = co_await RunWorker([imported, display_name, bundle] {
                return std::make_shared<demo::LoadedSample>(
                    demo::LoadLocalFileSample(imported, *bundle, display_name));
              });
            }
          }
          if (!loaded && mapped.Error().code == IoErrorCode::Unsupported && !dir.has_value()) {
            auto read = co_await ref.ReadStringAsync();
            if (read.Succeeded()) {
              loaded = std::make_shared<demo::LoadedSample>(
                  demo::LoadInMemoryLocalSample(display_name, std::move(read.Value()), *bundle));
            } else {
              error_detail = read.Error().message;
            }
          }
        }
      } catch (const std::exception& error) {
        if (load_generation.Get() == ticket) {
          loading_message = std::string{};
          search.status = std::string("Open failed: ") + error.what();
        }
        co_return;
      }
      if (load_generation.Get() != ticket) co_return;
      loading_message = std::string{};
      if (!loaded) {
        search.status = error_detail.empty() ? ("Unable to read " + display_name)
                                             : ("Unable to open " + display_name + ": " + error_detail);
        co_return;
      }
      local_title = loaded->title;
      local_meta = demo::FormatByteSize(loaded->byte_length);
      local_id = loaded->id;
      commit_sample(std::move(loaded));
    });
  };

  const auto open_local_picker = [file_picker, tasks, open_file_reference] {
    if (!file_picker || !file_picker->CanOpenFiles()) return;
    tasks.Launch([file_picker, open_file_reference]() -> Task<void> {
      const auto selected = co_await file_picker->OpenFileAsync();
      if (selected.has_value()) {
        open_file_reference(*selected);
      }
    });
  };

  const auto toggle_syntax = [settings, providers, editor](bool enabled) {
    settings.Update([enabled](DemoSettings& next) { next.syntax_enabled = enabled; });
    for (auto& [key, provider] : *providers) {
      provider->SetSyntaxEnabled(enabled);
    }
    editor.RequestDecorationRefresh();
  };

  const FontFamily font_family = settings->maple ? LoadMapleFamily(settings->ligatures) : FontFamily::Monospace();
  auto options = MakeEditorOptions(
      *sample, settings, font_family, breakpoints, *providers, breakpoint_backgrounds, completion,
      [active_sample, syntax_truncation, sample_id = sample->id](const demo::SyntaxTruncationStatus& status) {
        if (active_sample.Get() && active_sample.Get()->id == sample_id) {
          syntax_truncation = status;
        }
      });
  options.document = sample->document;

  const bool custom_rows = settings->custom_completion_rows;
  const auto renderer = custom_rows ? DemoCompletionRows(*options.theme) : ce::CompletionItemRenderer{};
  Lifecycle([editor, renderer] { editor.SetCompletionItemRenderer(renderer); },
            custom_rows, settings->dark, editor_mount_id.Get());

  const auto text_changed = [editor, history, document_revision, live_line_count, live_byte_length] {
    history = EditHistory{editor.CanUndo(), editor.CanRedo()};
    ++document_revision;
    if (const auto doc = editor.GetDocument(); doc.has_value()) {
      live_line_count = doc->GetLineCount();
      live_byte_length = doc->GetByteLength();
    }
  };

  const bool is_diff = sample->is_diff;
  const bool search_open = !is_diff && search.Mode() != SearchMode::Closed;
  const bool goto_visible = !is_diff && goto_open.Get();
  const auto& colors = UseTheme().colors;

  View server_status;
#ifdef CODEEDITOR_PREVIEW_LSP
  if (auto server = language_server.Get()) server_status = demo::LanguageServerStatus(server);
#endif
  View editor_surface;
  if (is_diff) {
    ce::DiffOptions diff_options;
    diff_options.original.document = sample->diff_original.value_or(ce::Document{});
    diff_options.original.read_only = true;
    diff_options.modified.document = sample->document;
    diff_options.modified.read_only = false;
    diff_options.editor_settings = options.settings;
    diff_options.theme = options.theme;
    diff_options.language_configuration = options.language_configuration;
    diff_options.diff_settings.view_mode = diff_view_mode.Get();
    diff_options.diff_settings.alignment_mode = diff_alignment.Get();
    diff_options.diff_settings.collapse_unchanged_regions = diff_collapse.Get();
    diff_options.decoration_provider_factory = [syntax = sample->syntax_json, key = sample->id, providers,
                                                syntax_on = settings->syntax_enabled](ce::DiffSide side) {
      const std::string side_key = key + (side == ce::DiffSide::Original ? ":orig" : ":mod");
      auto it = providers->find(side_key);
      if (it == providers->end()) {
        demo::SweetLineProviderOptions opts;
        opts.enable_syntax = syntax_on;
        opts.enable_rich_decorations = false;
        auto created = std::make_shared<demo::SweetLineDecorationProvider>(
            syntax, side_key,
            [](std::size_t, std::size_t) { return std::vector<std::pair<std::size_t, std::string>>{}; }, opts);
        it = providers->emplace(side_key, std::move(created)).first;
      } else {
        it->second->SetSyntaxEnabled(syntax_on);
      }
      return std::vector<std::shared_ptr<ce::DecorationProvider>>{it->second};
    };

    editor_surface = ce::DiffEditor(diff_controller, std::move(diff_options))
        .On<ce::DiffEvents::DiffUpdated>([diff_stats, status = search.status](const ce::DiffUpdatedEvent& event) {
          const auto& s = event.result.stats;
          diff_stats = DiffSummaryStats{s.hunk_count, s.added_lines, s.deleted_lines, s.modified_lines, true};
          status = std::to_string(s.hunk_count) + " changes";
        })
        .On<ce::DiffEvents::HunkActionApplied>([status = search.status](const ce::HunkActionEvent& event) {
          status = "Applied change #" + std::to_string(event.hunk_index + 1);
        })
        .With(Grow())
        .Key("preview-diff-" + std::to_string(diff_mount_id.Get()));
  } else {
    editor_surface = ce::CodeEditor(editor, options)
        .On<ce::EditorEvents::DocumentLoaded>([=] {
#ifdef CODEEDITOR_PREVIEW_LSP
          if (sample->language_server) {
#ifdef CODEEDITOR_PREVIEW_TEST_DIR
            const File directory(CODEEDITOR_PREVIEW_TEST_DIR);
#else
            const File directory = app_handle.Directories().data_directory;
#endif
            auto server = std::make_shared<demo::LspDemo>(editor, tasks, directory, search.status, lsp_ui);
            language_server = server;
            server->Start();
          }
#endif
          editor.SetEditorIconProvider([type_icon, annotation_icon](std::string_view icon) -> std::optional<ImageAsset> {
            if (icon == demo::kTypeGutterIcon) return type_icon;
            if (icon == demo::kAnnotationGutterIcon) return annotation_icon;
            return std::nullopt;
          });
          cursor = editor.GetCursorPosition().value_or(ce::TextPosition{});
          selection = editor.GetSelection();
          text_changed();
        })
        .On<ce::EditorEvents::TextChanged>([=](const ce::TextChangedEvent& event) {
#ifdef CODEEDITOR_PREVIEW_LSP
          if (auto server = language_server.Get()) server->OnTextChanged(event);
#endif
          text_changed();
        })
        .On<ce::EditorEvents::LinkClicked>([status = search.status](const ce::LinkClickEvent& event) {
          status = event.target;
        })
        .On<ce::EditorEvents::CodeLensClicked>([status = search.status](const ce::CodeLensClickEvent& event) {
          status = event.command_id + " (Ln " + std::to_string(event.line + 1) + ")";
        })
        .On<ce::EditorEvents::GutterClicked>([status = search.status, breakpoints, breakpoint_backgrounds, editor](
                                                 const ce::GutterClickEvent& event) {
          std::vector<std::size_t> lines = breakpoints;
          const auto found = std::find(lines.begin(), lines.end(), event.line);
          if (found == lines.end()) {
            lines.push_back(event.line);
            status = "Breakpoint: Ln " + std::to_string(event.line + 1);
          } else {
            lines.erase(found);
            status = "Cleared breakpoint: Ln " + std::to_string(event.line + 1);
          }
          ce::DecorationResult backgrounds;
          const ce::LineBackground style{Color::Rgb(244, 63, 94, 0.14F), Color::Rgb(244, 63, 94, 0.24F)};
          for (std::size_t line : lines) {
            backgrounds.line_backgrounds.values[line] = style;
          }
          breakpoint_backgrounds->Publish(std::move(backgrounds));
          breakpoints = std::move(lines);
          editor.RequestDecorationRefresh(ce::DecorationType::GutterIcon);
        })
        .On<ce::EditorEvents::InlayHintClicked>([status = search.status](const ce::InlayHintClickEvent& event) {
          status = "Inlay: Ln " + std::to_string(event.line + 1) + ", Col " + std::to_string(event.column + 1);
        })
#ifdef CODEEDITOR_PREVIEW_LSP
        .On<ViewEvents::Hover>([language_server](const HoverEvent& event) {
          if (auto server = language_server.Get()) server->Hover(event);
        })
        .On<ViewEvents::FocusChanged>([language_server](bool focused) {
          if (auto server = language_server.Get(); server && !focused) server->HideTip();
        })
        .On<ce::EditorEvents::ScrollChanged>([language_server](const ce::ScrollChangedEvent&) {
          if (auto server = language_server.Get()) server->HideTip();
        })
#endif
        .On<ce::EditorEvents::CursorChanged>([=](const ce::CursorChangedEvent& event) {
#ifdef CODEEDITOR_PREVIEW_LSP
          if (auto server = language_server.Get()) server->OnCursorChanged(event.cursor_position);
#endif
          cursor = event.cursor_position;
        })
        .On<ce::EditorEvents::SelectionChanged>([selection](const ce::SelectionChangedEvent& event) {
          selection = event.selection;
        })
        .With(Grow())
        .Key("preview-editor-" + std::to_string(editor_mount_id.Get()));
  }

  View overlay_bar;
  if (search_open) {
    overlay_bar = Stack {
      SearchPanel(search, document_revision, dark).Key("floating-search"),
    }.With(Align(compact ? HorizontalAlignment::Stretch : HorizontalAlignment::End, VerticalAlignment::Start),
           Padding(EdgeInsets{.top = 8.0F, .right = 12.0F, .bottom = 8.0F, .left = 10.0F}));
  } else if (goto_visible) {
    overlay_bar = Stack {
      GotoLinePanel(goto_open, goto_input, goto_focus, editor, live_line_count.Get(), search.status, dark)
          .Key("floating-goto"),
    }.With(Align(HorizontalAlignment::End, VerticalAlignment::Start),
           Padding(EdgeInsets{.top = 8.0F, .right = 12.0F, .bottom = 8.0F, .left = 10.0F}));
  }

  View loading_overlay = loading_message->empty()
      ? View{}
      : Stack {
          Row {
            ProgressCircle().With(Frame{.width = 14.0F, .height = 14.0F}),
            Text(loading_message).Style({Font::System(12.0F), colors.on_surface}),
          }.With(Spacing(8.0F), Padding(EdgeInsets::Symmetric(12.0F, 8.0F)),
                 CrossAlign(CrossAxisAlignment::Center),
                 Background(colors.surface_container_high),
                 Border{.color = colors.outline, .width = 1.0F},
                 CornerRadius(6.0F)),
        }.With(Align(HorizontalAlignment::Center, VerticalAlignment::Center));

  View drop_overlay = file_drop_hover.Get()
      ? Stack {
          Text("Drop file to open")
              .Style({Font::System(13.0F).WithWeight(FontWeight::Medium), colors.on_surface})
              .With(Padding(EdgeInsets::Symmetric(16.0F, 10.0F)),
                    Background(colors.surface_container_high),
                    Border{.color = colors.primary, .width = 1.0F},
                    CornerRadius(6.0F)),
        }.With(Align(HorizontalAlignment::Center, VerticalAlignment::Center),
               Background(WithOpacity(colors.primary_container, 0.22F)),
               Border{.color = colors.primary, .width = 1.5F})
      : View{};

  View editor_stage = Stack {
    std::move(editor_surface),
    std::move(overlay_bar),
    std::move(loading_overlay),
    std::move(drop_overlay),
  }.With(Grow(), Align(HorizontalAlignment::Stretch, VerticalAlignment::Stretch),
         FileDropTarget::Accepts({.allows_multiple = false}))
      .On<FileDropEvents::Entered>([file_drop_hover](const ExternalDropOffer&, const ExternalDropEvent&) {
        file_drop_hover = true;
      })
      .On<FileDropEvents::Exited>([file_drop_hover](const ExternalDropOffer&, const ExternalDropEvent&) {
        file_drop_hover = false;
      })
      .On<FileDropEvents::Dropped>([file_drop_hover, open_file_reference](const std::vector<FileReference>& files,
                                                                          const ExternalDropEvent&) {
        file_drop_hover = false;
        if (!files.empty()) {
          open_file_reference(files.front());
        }
      })
      .On<FileDropEvents::Failed>([file_drop_hover, status = search.status](const IoError& err,
                                                                            const ExternalDropEvent&) {
        file_drop_hover = false;
        status = "Drop failed: " + err.message;
      });

#ifdef CODEEDITOR_PREVIEW_LSP
  editor_stage = std::move(editor_stage).With(lsp_ui.editor_anchor);
#endif

  View workspace_body = DrawerLayout(
      std::move(editor_stage),
      StartDrawer(ExplorerSidebar(sample->id, local_title.Get(), local_meta.Get(), local_id.Get(),
                                  select_builtin, open_local_picker,
                                  file_picker && file_picker->CanOpenFiles(), dark))
          .Open(sidebar_open)
          .OnOpenChanged([sidebar_open](bool next) { sidebar_open = next; })
  ).With(Grow());

  return Column {
    WorkbenchTitleBar(sidebar_open, sample->folder, sample->title, is_diff, search, goto_open,
                      settings, history, diff_view_mode, diff_alignment, diff_collapse, diff_controller,
                      toggle_syntax, open_local_picker),
    Divider(),
    std::move(workspace_body),
    Divider(),
    WorkbenchStatusBar(sample->language, live_line_count.Get(), live_byte_length.Get(), is_diff,
                       settings->wrap, settings->syntax_enabled, !sample->syntax_json.empty(), dark,
                       search.status, cursor, selection, diff_stats, syntax_truncation,
                       std::move(server_status),
                       [goto_open, search] {
                         if (search.Mode() != SearchMode::Closed) search.Close();
                         goto_open = true;
                       },
                       [settings] {
                         settings.Update([](DemoSettings& next) { next.wrap = !next.wrap; });
                       },
                       toggle_syntax),
  }.With(CrossAlign(CrossAxisAlignment::Stretch), Background(colors.surface))
      .On<ViewEvents::KeyIntercept>([=](const KeyEvent& event) {
        if (event.type != KeyEventType::Down) return false;
        const auto& keys = event.modifiers;
#ifdef CODEEDITOR_PREVIEW_LSP
        if (const auto server = language_server.Get(); server && !goto_visible && !search_open &&
            server->HandleKey(event)) return true;
#endif
        if ((keys.control || keys.meta) && !keys.shift && !keys.alt && event.key == Key::O) {
          open_local_picker();
          return true;
        }
        return false;
      });
}

View App() {
  const auto settings = UseState(DemoSettings{});
  const auto sidebar_open = UseState(true);
  const auto goto_open = UseState(false);
  const auto goto_input = UseState(TextEditingValue{});
  const auto goto_focus = UseViewHandle();
  const DemoSearch search{
      UseState(ce::EditorController{}), UseViewHandle(), UseViewHandle(), UseState(SearchMode::Closed),
      UseState(TextEditingValue{}), UseState(TextEditingValue{}), UseState(SearchFilters{}),
      UseState(std::optional<ce::SearchState>{}), UseState(std::string("Ready")),
  };
  return Stack {
    Theme(PreviewTheme(settings->dark),
          EditorWorkbench(settings, search, sidebar_open, goto_open, goto_input, goto_focus)),
  }.On<ViewEvents::KeyIntercept>([search, sidebar_open, goto_open](const KeyEvent& event) {
    if (event.type != KeyEventType::Down) return false;
    const auto& keys = event.modifiers;
    if ((keys.control || keys.meta) && !keys.shift && !keys.alt) {
      if (event.key == Key::B) {
        sidebar_open = !sidebar_open.Get();
        return true;
      }
      if (event.key == Key::F || event.key == Key::H) {
        goto_open = false;
        search.Open(event.key == Key::H ? SearchMode::Replace : SearchMode::Find);
        return true;
      }
      if (event.key == Key::G) {
        if (search.Mode() != SearchMode::Closed) search.Close();
        goto_open = !goto_open.Get();
        return true;
      }
    }
    if (event.key == Key::Escape) {
      if (goto_open.Get()) {
        goto_open = false;
        return true;
      }
      if (search.Mode() != SearchMode::Closed && !search.query->composition && !search.replacement->composition) {
        search.Close();
        return true;
      }
    }
    return false;
  });
}

const Application application{
    App,
    {
        .window =
            {
                .title = "CodeEditor",
                .initial_size = {1200.0F, 760.0F},
                .minimum_size = Size{700.0F, 440.0F},
                .center_on_open = true,
                .content_mode = WindowContentMode::EdgeToEdge,
                .chrome_mode = WindowChromeMode::Custom,
                .title_bar_height = 38.0F,
            },
        .show_debug_overlay = false,
    },
};

}  // namespace

const Application& CodeEditorPreview() {
  return application;
}
