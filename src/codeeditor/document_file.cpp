#include <huxerui/codeeditor/model.h>

#include <algorithm>
#include <span>
#include <utility>

#if defined(_WIN32)
#include <windows.h>
#include "core/utility.h"
#endif

namespace huxerui::codeeditor {
namespace {

constexpr std::size_t kAutoMemoryThreshold = 4 * 1024 * 1024;

IoResult<Document> FromBytes(IoResult<Bytes> bytes) {
  if (!bytes.Succeeded()) return IoResult<Document>::Failure(std::move(bytes).Error());
  // Share the SDK's byte storage with the piece tree to avoid a second full-file copy.
  auto owner = std::make_shared<Bytes>(std::move(bytes).Value());
  return IoResult<Document>::Success(Document::FromBuffer(BufferReference(*owner, owner)));
}

IoResult<Document> FromMapping(IoResult<BufferReference> mapping) {
  if (!mapping.Succeeded()) return IoResult<Document>::Failure(std::move(mapping).Error());
  return IoResult<Document>::Success(Document::FromBuffer(std::move(mapping).Value()));
}

// A provider's size can be missing or stale. Probe at most one byte past the
// limit so Auto never turns a large non-mappable stream into an unbounded read.
template <typename Source>
IoResult<Document> OpenAuto(const Source& source, std::optional<std::uint64_t> size) {
  if (size && *size > kAutoMemoryThreshold) return FromMapping(source.MapReadOnly());

  auto stream = source.OpenRead();
  if (!stream.Succeeded()) return IoResult<Document>::Failure(std::move(stream).Error());

  constexpr std::size_t chunk = 64 * 1024;
  std::string text;
  text.resize(size ? static_cast<std::size_t>(*size) + 1 : chunk);
  std::size_t used = 0;
  while (used <= kAutoMemoryThreshold) {
    if (used == text.size()) text.resize(std::min(used + chunk, kAutoMemoryThreshold + 1));
    auto read = stream->Read(std::as_writable_bytes(std::span(text)).subspan(used));
    if (!read.Succeeded()) return IoResult<Document>::Failure(std::move(read).Error());
    if (read.Value() == 0) {
      text.resize(used);
      return IoResult<Document>::Success(Document(std::move(text)));
    }
    used += read.Value();
  }
  return FromMapping(source.MapReadOnly());
}

#if defined(_WIN32)
// SDK read-only mappings allow other writers. Keep the original handle open
// without FILE_SHARE_WRITE for as long as any piece references this view.
struct WindowsMapping {
  HANDLE file = INVALID_HANDLE_VALUE;
  HANDLE mapping = nullptr;
  const void* view = nullptr;

  ~WindowsMapping() {
    if (view) UnmapViewOfFile(view);
    if (mapping) CloseHandle(mapping);
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
  }
};

IoResult<Document> OpenWindowsFile(const File& file, FileLoadMode mode) {
  U16String path;
  StrUtil::convertUTF8ToUTF16(file.Path(), path);
  auto owner = std::make_shared<WindowsMapping>();
  owner->file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
                            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (owner->file == INVALID_HANDLE_VALUE) {
    const auto info = file.Stat();
    if (!info.Succeeded()) return IoResult<Document>::Failure(info.Error());
    if (info->type == FileType::Directory) {
      return IoResult<Document>::Failure({IoErrorCode::IsDirectory, "Cannot open a directory as a document"});
    }
    return IoResult<Document>::Failure({IoErrorCode::Io, "Cannot open file: " + file.Path()});
  }

  // Size and read/map the same file even if the path is replaced concurrently.
  LARGE_INTEGER length{};
  if (!GetFileSizeEx(owner->file, &length)) {
    return IoResult<Document>::Failure({IoErrorCode::Io, "Cannot determine file size: " + file.Path()});
  }
  if (!std::in_range<std::size_t>(length.QuadPart)) {
    return IoResult<Document>::Failure({IoErrorCode::TooLarge, "File exceeds addressable memory"});
  }
  const auto size = static_cast<std::size_t>(length.QuadPart);
  if (size == 0) return IoResult<Document>::Success(Document{});
  if (mode == FileLoadMode::Auto && size <= kAutoMemoryThreshold) {
    std::string text(size, '\0');
    DWORD read = 0;
    if (!ReadFile(owner->file, text.data(), static_cast<DWORD>(size), &read, nullptr) || read != size) {
      return IoResult<Document>::Failure({IoErrorCode::Io, "Cannot read file: " + file.Path()});
    }
    return IoResult<Document>::Success(Document(std::move(text)));
  }

  owner->mapping = CreateFileMappingW(owner->file, nullptr, PAGE_READONLY, 0, 0, nullptr);
  if (owner->mapping) owner->view = MapViewOfFile(owner->mapping, FILE_MAP_READ, 0, 0, 0);
  if (!owner->view) {
    return IoResult<Document>::Failure({IoErrorCode::Io, "Cannot map file: " + file.Path()});
  }
  BufferReference buffer({static_cast<const std::byte*>(owner->view), size}, owner);
  return IoResult<Document>::Success(Document::FromBuffer(std::move(buffer)));
}
#endif

// Single-threaded Web builds have no worker executor. Provider reads still
// suspend there, but the piece tree must be built on the calling thread.
template <typename Function, typename Argument>
Task<IoResult<Document>> IndexAsync(Function function, Argument argument) {
#if defined(__EMSCRIPTEN__) && !defined(__EMSCRIPTEN_PTHREADS__)
  co_return function(std::move(argument));
#else
  return RunWorker(std::move(function), std::move(argument));
#endif
}

}  // namespace

IoResult<Document> Document::Open(const File& file, FileLoadMode mode) {
  if (mode == FileLoadMode::InMemory) return FromBytes(file.ReadBytes());
#if defined(_WIN32)
  return OpenWindowsFile(file, mode);
#else
  if (mode == FileLoadMode::MemoryMapped) return FromMapping(file.MapReadOnly());
  const auto info = file.Stat();
  if (!info.Succeeded()) return IoResult<Document>::Failure(info.Error());
  if (info->type != FileType::File) {
    const auto code = info->type == FileType::Directory ? IoErrorCode::IsDirectory : IoErrorCode::Unsupported;
    return IoResult<Document>::Failure({code, "CodeEditor requires an ordinary file"});
  }
  return OpenAuto(file, info->size);
#endif
}

IoResult<Document> Document::Open(const FileReference& reference, FileLoadMode mode) {
  if (reference.Type() != FileType::File) {
    const auto code = reference.Type() == FileType::Directory ? IoErrorCode::IsDirectory : IoErrorCode::Unsupported;
    return IoResult<Document>::Failure({code, "CodeEditor requires an ordinary file reference"});
  }
  if (mode == FileLoadMode::InMemory) return FromBytes(reference.ReadBytes());
#if defined(_WIN32)
  if (const auto local = reference.AsFile()) return OpenWindowsFile(*local, mode);
#endif
  if (mode == FileLoadMode::MemoryMapped) return FromMapping(reference.MapReadOnly());
  return OpenAuto(reference, reference.Size());
}

Task<IoResult<Document>> Document::OpenAsync(File file, FileLoadMode mode) {
  return IndexAsync([mode](const File& source) { return Open(source, mode); }, std::move(file));
}

Task<IoResult<Document>> Document::OpenAsync(FileReference reference, FileLoadMode mode) {
  if (reference.Type() != FileType::File) co_return Open(reference, mode);
  if (mode == FileLoadMode::InMemory) {
    auto bytes = co_await reference.ReadBytesAsync();
    co_return co_await IndexAsync(FromBytes, std::move(bytes));
  }
#if defined(_WIN32)
  if (const auto local = reference.AsFile()) co_return co_await OpenAsync(*local, mode);
#endif

  const auto size = reference.Size();
  if (mode == FileLoadMode::Auto && (!size || *size <= kAutoMemoryThreshold)) {
    // As in OpenAuto, one extra byte distinguishes an exact fit from a larger stream.
    auto stream = co_await reference.OpenReadAsync();
    if (!stream.Succeeded()) co_return IoResult<Document>::Failure(std::move(stream).Error());
    Bytes bytes;
    if (size) bytes.reserve(static_cast<std::size_t>(*size));
    while (bytes.size() <= kAutoMemoryThreshold) {
      const auto remaining = kAutoMemoryThreshold + 1 - bytes.size();
      auto part = co_await stream->ReadAsync(std::min<std::size_t>(64 * 1024, remaining));
      if (!part.Succeeded()) co_return IoResult<Document>::Failure(std::move(part).Error());
      if (part->empty()) {
        co_return co_await IndexAsync(FromBytes, IoResult<Bytes>::Success(std::move(bytes)));
      }
      bytes.insert(bytes.end(), part->begin(), part->end());
    }
  }
  co_return co_await IndexAsync([](const FileReference& source) {
    return FromMapping(source.MapReadOnly());
  }, std::move(reference));
}

}  // namespace huxerui::codeeditor
