#include <huxerui/codeeditor.h>

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <utility>

#include "core/buffer.h"
#include "core/document.h"
#include "core/keymap.h"
#include "core/utility.h"

#if defined(__ANDROID__)
#include <cerrno>
#include <cstring>
#include <huxerui/android/jni.h>
#include <sys/mman.h>
#include <sys/stat.h>
#endif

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

#if !defined(_WIN32)
// Retains the FileReference grant (e.g. Apple security-scoped access) until after the mapping closes.
class RetainedMappedFileTextBuffer final : public TextBuffer {
 public:
  RetainedMappedFileTextBuffer(FileReference reference, const U8String& path)
      : reference_(std::move(reference)), mapped_(path) {}

  const char* data() const override { return mapped_.data(); }

  size_t size() const override { return mapped_.size(); }

  char operator[](size_t index) const override { return mapped_[index]; }

  bool isValid() const { return mapped_.isValid(); }

 private:
  FileReference reference_;
  MappedFileTextBuffer mapped_;
};
#endif

#if defined(__ANDROID__)
// Maps an Android seekable document descriptor read-only and retains the provider grant until unmap.
class AndroidMappedFdTextBuffer final : public TextBuffer {
 public:
  AndroidMappedFdTextBuffer(huxerui::android::FileDescriptor fd, char* data, size_t size) noexcept
      : fd_(std::move(fd)), data_(data), size_(size) {}

  ~AndroidMappedFdTextBuffer() override {
    // Unmap before releasing the owning descriptor and its SAF provider grant.
    if (data_ != nullptr && size_ > 0) {
      munmap(data_, size_);
    }
  }

  const char* data() const override { return data_; }

  size_t size() const override { return size_; }

  char operator[](size_t index) const override { return data_ ? data_[index] : 0; }

 private:
  huxerui::android::FileDescriptor fd_;
  char* data_ = nullptr;
  size_t size_ = 0;
};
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

Document Document::FromFile(const File& file) {
#if defined(_WIN32)
  auto buffer = MappedFileTextBuffer::openForDocument(file.Path());
#else
  auto buffer = std::make_unique<MappedFileTextBuffer>(file.Path());
#endif
  return Document(std::make_shared<CoreDocument>(std::move(buffer)));
}

IoResult<Document> Document::FromFileReference(const FileReference& reference) {
  if (reference.Type() == FileType::Directory) {
    return IoResult<Document>::Failure({IoErrorCode::IsDirectory, "CodeEditor cannot open a directory as a document"});
  }
  if (reference.Type() != FileType::File) {
    return IoResult<Document>::Failure({IoErrorCode::Unsupported, "CodeEditor requires an ordinary file reference"});
  }

  if (const auto local = reference.AsFile(); local.has_value()) {
    const auto info = local->Stat();
    if (!info.Succeeded()) {
      return IoResult<Document>::Failure(info.Error());
    }
    if (info->type == FileType::Directory) {
      return IoResult<Document>::Failure({IoErrorCode::IsDirectory, "CodeEditor cannot open a directory as a document"});
    }
    if (info->type != FileType::File) {
      return IoResult<Document>::Failure({IoErrorCode::Unsupported, "CodeEditor requires an ordinary file"});
    }
#if defined(_WIN32)
    // The buffer owns its bytes or its own mapping. Retaining the picker reference
    // as well could keep SDK file handles open for the lifetime of a snapshot.
    auto buffer = MappedFileTextBuffer::openForDocument(local->Path());
    if (!buffer) {
      return IoResult<Document>::Failure({IoErrorCode::Io, "Failed to load local file: " + local->Path()});
    }
#else
    if (info->size == 0) {
      return IoResult<Document>::Success(Document{});
    }
    auto buffer = std::make_unique<RetainedMappedFileTextBuffer>(reference, local->Path());
    if (!buffer->isValid()) {
      return IoResult<Document>::Failure({IoErrorCode::Io, "Failed to memory-map local file: " + local->Path()});
    }
#endif
    return IoResult<Document>::Success(Document(std::make_shared<CoreDocument>(std::move(buffer))));
  }

#if defined(__ANDROID__)
  auto opened = huxerui::android::OpenFileDescriptor(
      reference, FileAccessMode::ReadOnly, FileOpenMode::OpenExisting);
  if (!opened.Succeeded()) {
    return IoResult<Document>::Failure(std::move(opened).Error());
  }
  const int fd = opened->Get();
  if (fd < 0) {
    return IoResult<Document>::Failure({IoErrorCode::Io, "Android file descriptor is invalid"});
  }
  struct stat sb {};
  if (fstat(fd, &sb) != 0) {
    const int err = errno;
    return IoResult<Document>::Failure({IoErrorCode::Io, std::string("fstat failed: ") + std::strerror(err)});
  }
  if (S_ISDIR(sb.st_mode)) {
    return IoResult<Document>::Failure({IoErrorCode::IsDirectory, "Android file descriptor refers to a directory"});
  }
  if (!S_ISREG(sb.st_mode)) {
    return IoResult<Document>::Failure({IoErrorCode::Unsupported, "Android file descriptor is not a regular file"});
  }
  if (sb.st_size < 0) {
    return IoResult<Document>::Failure({IoErrorCode::Io, "Android file size is negative"});
  }
  if (sb.st_size == 0) {
    return IoResult<Document>::Success(Document{});
  }
  const auto file_size = static_cast<std::uint64_t>(sb.st_size);
  if (file_size > static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max())) {
    return IoResult<Document>::Failure({IoErrorCode::TooLarge, "File exceeds addressable memory space"});
  }
  const auto map_size = static_cast<std::size_t>(file_size);
  void* mapped = mmap(nullptr, map_size, PROT_READ, MAP_PRIVATE, fd, 0);
  if (mapped == MAP_FAILED) {
    const int err = errno;
    IoErrorCode code = IoErrorCode::Io;
    if (err == EINVAL || err == ENODEV || err == EACCES || err == ENOTSUP) {
      code = IoErrorCode::Unsupported;
    } else if (err == ENOMEM) {
      code = IoErrorCode::TooLarge;
    }
    return IoResult<Document>::Failure({code, std::string("mmap failed: ") + std::strerror(err)});
  }
  auto buffer = std::make_unique<AndroidMappedFdTextBuffer>(
      std::move(opened).Value(), static_cast<char*>(mapped), map_size);
  return IoResult<Document>::Success(Document(std::make_shared<CoreDocument>(std::move(buffer))));
#else
  return IoResult<Document>::Failure(
      {IoErrorCode::Unsupported, "FileReference has no local path for memory mapping on this platform"});
#endif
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
