#include <huxerui/codeeditor.h>

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <utility>

#include "core/document.h"
#include "core/keymap.h"
#include "core/utility.h"

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

namespace huxerui::codeeditor {
namespace {

#if defined(__ANDROID__) || (defined(__APPLE__) && TARGET_OS_IOS)
constexpr bool kMobilePlatform = true;
#else
constexpr bool kMobilePlatform = false;
#endif

}  // namespace

bool EditorSettings::DefaultGutterSticky() {
  return !kMobilePlatform;
}

ScrollbarConfig EditorSettings::DefaultScrollbarConfig() {
  if constexpr (kMobilePlatform) {
    return {
        .thickness = 5.0F,
        .min_thumb = 40.0F,
        .thumb_hit_padding = 20.0F,
        .mode = ScrollbarMode::TRANSIENT,
        .thumb_draggable = true,
        .track_tap_mode = ScrollbarTrackTapMode::DISABLED,
        .fade_delay_ms = 700,
        .fade_duration_ms = 300,
    };
  }
  // Desktop default keeps a 12px track (+2px thumb hit padding) so the inner hit zone
  // stays clear of Windows custom-chrome resize borders (~6-8px) while DrawScrollbar
  // insets the painted thumb visually by 2px on each cross-axis side.
  return {
      .thickness = 12.0F,
      .min_thumb = 32.0F,
      .thumb_hit_padding = 2.0F,
      .mode = ScrollbarMode::ALWAYS,
      .thumb_draggable = true,
      .track_tap_mode = ScrollbarTrackTapMode::JUMP,
  };
}

CompletionPopupConfig EditorSettings::DefaultCompletionPopupConfig() {
  if constexpr (kMobilePlatform) {
    return {
        .panel_width = 300.0F,
        .max_visible_items = 4,
        .show_documentation = false,
        .documentation_width = 240.0F,
    };
  }
  return {
      .panel_width = 400.0F,
      .max_visible_items = 8,
      .show_documentation = true,
      .documentation_width = 320.0F,
  };
}

CoreOptions EditorOptions::DefaultCoreOptions() {
  return {.reveal_selection_end_on_select_all = kMobilePlatform};
}

namespace detail {

struct DocumentSnapshotData {
  PieceTreeSnapshot snapshot;
};

}  // namespace detail

Document::Document(std::string text)
    : Document(std::make_shared<CoreDocument>(std::move(text))) {}

Document::Document(std::shared_ptr<CoreDocument> core) : core_(std::move(core)) {}

Document Document::FromBuffer(BufferReference buffer) {
  const auto bytes = buffer.AsBytes();
  if (bytes.empty()) return Document{};
  // Each piece retains the same view, including its slice offset and backing owner.
  TextBufferPage page{reinterpret_cast<const char*>(bytes.data()), bytes.size(),
                      std::make_shared<BufferReference>(std::move(buffer))};
  return Document(std::make_shared<CoreDocument>(page));
}

DocumentSnapshot Document::CreateSnapshot() const {
  if (!core_) {
    return {};
  }
  return DocumentSnapshot(std::make_shared<detail::DocumentSnapshotData>(
      detail::DocumentSnapshotData{core_->createSnapshot()}));
}

std::size_t Document::GetLineCount() const {
  return core_ ? core_->getLineCount() : 0;
}

std::size_t Document::GetByteLength() const {
  return core_ ? core_->getByteLength() : 0;
}

std::size_t Document::GetLineColumns(std::size_t line) const {
  const std::size_t count = GetLineCount();
  if (count == 0) {
    return 0;
  }
  return core_->getLineColumns(std::min(line, count - 1));
}

std::string Document::GetLineText(std::size_t line) const {
  const std::size_t count = GetLineCount();
  if (count == 0) {
    return {};
  }
  return core_->getLineU8Text(std::min(line, count - 1));
}

std::string Document::GetLineSlice(std::size_t line, std::size_t start_column, std::size_t max_columns) const {
  const std::size_t count = GetLineCount();
  if (count == 0) {
    return {};
  }
  return core_->getLineSliceU8(std::min(line, count - 1), start_column, max_columns);
}

std::string Document::GetText() const {
  return core_ ? core_->getU8Text() : std::string{};
}

DocumentSnapshot::DocumentSnapshot(std::shared_ptr<const detail::DocumentSnapshotData> data)
    : data_(std::move(data)) {}

bool DocumentSnapshot::IsValid() const noexcept {
  return data_ != nullptr && data_->snapshot.isValid();
}

std::size_t DocumentSnapshot::GetLineCount() const {
  return IsValid() ? data_->snapshot.getLineCount() : 0;
}

std::size_t DocumentSnapshot::GetByteLength() const {
  return IsValid() ? data_->snapshot.getByteLength() : 0;
}

std::size_t DocumentSnapshot::GetLineColumns(std::size_t line) const {
  const std::size_t count = GetLineCount();
  if (count == 0) {
    return 0;
  }
  return data_->snapshot.getLineColumns(std::min(line, count - 1));
}

std::string DocumentSnapshot::GetLineText(std::size_t line) const {
  const std::size_t count = GetLineCount();
  if (count == 0) {
    return {};
  }
  return data_->snapshot.getLineU8Text(std::min(line, count - 1));
}

std::string DocumentSnapshot::GetLineSlice(std::size_t line, std::size_t start_column, std::size_t max_columns) const {
  const std::size_t count = GetLineCount();
  if (count == 0) {
    return {};
  }
  return data_->snapshot.getLineSliceU8(std::min(line, count - 1), start_column, max_columns);
}

std::string DocumentSnapshot::GetRangeText(const TextRange& range) const {
  return IsValid() ? data_->snapshot.getU8Text(range) : std::string{};
}

std::string DocumentSnapshot::GetText() const {
  return IsValid() ? data_->snapshot.getU8Text() : std::string{};
}

DiffResult ComputeDiff(const Document& original, const Document& modified, const DiffCompareOptions& options) {
  if (original.GetLineCount() == 0) {
    throw std::invalid_argument("CodeEditor ComputeDiff requires a nonempty original Document handle");
  }
  if (modified.GetLineCount() == 0) {
    throw std::invalid_argument("CodeEditor ComputeDiff requires a nonempty modified Document handle");
  }
  return ComputeDiff(original.GetText(), modified.GetText(), options);
}

void EditorKeyMap::AddBinding(KeyBinding binding) {
  if (binding.first.empty()) {
    throw std::invalid_argument("HuxerUI CodeEditor key bindings need a first chord");
  }
  std::erase_if(bindings_, [&](const KeyBinding& existing) {
    return existing.first == binding.first &&
           (existing.second.empty() || binding.second.empty() || existing.second == binding.second);
  });
  bindings_.push_back(binding);
}

EditorCommandId EditorKeyMap::RegisterCommand(KeyBinding binding, CommandHandler handler) {
  if (!handler) {
    throw std::invalid_argument("HuxerUI CodeEditor key bindings need a command handler");
  }
  if (binding.command == static_cast<EditorCommandId>(EditorBuiltinCommand::NONE)) {
    while (commands_.contains(next_custom_command_)) {
      if (next_custom_command_ == std::numeric_limits<EditorCommandId>::max()) {
        throw std::overflow_error("HuxerUI CodeEditor custom command IDs exhausted");
      }
      ++next_custom_command_;
    }
    binding.command = next_custom_command_;
  }
  if (binding.command <= EDITOR_BUILTIN_COMMAND_MAX) {
    throw std::invalid_argument("HuxerUI CodeEditor custom command IDs must follow the built-in range");
  }
  AddBinding(binding);
  commands_.insert_or_assign(binding.command, std::move(handler));
  return binding.command;
}

EditorKeyMap::CommandHandler EditorKeyMap::GetCommand(EditorCommandId command) const {
  const auto found = commands_.find(command);
  return found != commands_.end() ? found->second : CommandHandler{};
}

EditorKeyMap EditorKeyMap::DefaultKeyMap() {
  return VSCode();
}

EditorKeyMap EditorKeyMap::VSCode() {
  EditorKeyMap result;
  result.bindings_ = KeyMap::createDefault().getBindings();
  return result;
}

}  // namespace huxerui::codeeditor
