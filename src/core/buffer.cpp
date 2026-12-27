//
// Created by Scave on 2025/12/4.
//
#ifndef _WIN32
#include <sys/mman.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#endif

#include "core/buffer.h"
#include "core/utility.h"

#include <utility>

namespace huxerui::codeeditor {
#pragma region[Class: StringTextBuffer]
  StringTextBuffer::StringTextBuffer()
      : m_string_buf_({}) {
  }

  StringTextBuffer::StringTextBuffer(U8String&& str)
      : m_string_buf_(std::move(str)) {
  }

  StringTextBuffer::StringTextBuffer(const U8String& str)
      : m_string_buf_(str) {
  }

  const char* StringTextBuffer::data() const {
    return m_string_buf_.c_str();
  }

  size_t StringTextBuffer::size() const {
    return m_string_buf_.size();
  }

  char StringTextBuffer::operator[](size_t index) const {
    return m_string_buf_[index];
  }

  void StringTextBuffer::append(const U8String& text) {
    m_string_buf_.append(text);
  }

  size_t StringTextBuffer::currentEnd() const {
    return m_string_buf_.size();
  }
#pragma endregion

#pragma region[Class: MappedFileTextBuffer]
  MappedFileTextBuffer::MappedFileTextBuffer(const U8String& path) {
#ifdef _WIN32
    if (openFile(path) && m_size_ > 0) mapFile();
#else
    m_fd_ = open(path.c_str(), O_RDONLY);
    if (m_fd_ == -1) {
      return;
    }
    struct stat sb;
    if (fstat(m_fd_, &sb) != -1) {
      m_size_ = sb.st_size;
      if (m_size_ > 0) {
        m_data_ = (char*)mmap(nullptr, m_size_, PROT_READ, MAP_PRIVATE, m_fd_, 0);
        if (m_data_ == MAP_FAILED) {
          m_data_ = nullptr;
        }
      }
    }
#endif
  }

#ifdef _WIN32
  UniquePtr<TextBuffer> MappedFileTextBuffer::openForDocument(const U8String& path) {
    // Decide from the open handle so a rename cannot change the file between sizing and reading.
    UniquePtr<MappedFileTextBuffer> buffer(new MappedFileTextBuffer());
    if (!buffer->openFile(path)) return nullptr;
    constexpr size_t kCopyLimit = 4 * 1024 * 1024;
    if (buffer->m_size_ == 0) return std::make_unique<StringTextBuffer>();
    if (buffer->m_size_ <= kCopyLimit) {
      U8String bytes(buffer->m_size_, '\0');
      DWORD read = 0;
      if (!ReadFile(buffer->m_file_handle_, bytes.data(), static_cast<DWORD>(bytes.size()), &read, nullptr) ||
          read != bytes.size()) {
        return nullptr;
      }
      return std::make_unique<StringTextBuffer>(std::move(bytes));
    }
    buffer->mapFile();
    if (!buffer->isValid()) return nullptr;
    return buffer;
  }

  bool MappedFileTextBuffer::openFile(const U8String& path) {
    U16String wide_path;
    StrUtil::convertUTF8ToUTF16(path, wide_path);
    // Allow renaming the file, but never let a writer change bytes indexed by the piece tree.
    m_file_handle_ = CreateFileW(wide_path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
                                 nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    LARGE_INTEGER size{};
    if (m_file_handle_ == INVALID_HANDLE_VALUE || !GetFileSizeEx(m_file_handle_, &size) ||
        !std::in_range<size_t>(size.QuadPart)) {
      return false;
    }
    m_size_ = static_cast<size_t>(size.QuadPart);
    return true;
  }

  void MappedFileTextBuffer::mapFile() {
    m_map_ = CreateFileMappingW(m_file_handle_, nullptr, PAGE_READONLY, 0, 0, nullptr);
    if (m_map_) {
      m_data_ = static_cast<char*>(MapViewOfFile(m_map_, FILE_MAP_READ, 0, 0, 0));
    }
  }
#endif

  MappedFileTextBuffer::~MappedFileTextBuffer() {
#ifdef _WIN32
    if (m_data_) {
      UnmapViewOfFile(m_data_);
    }
    if (m_map_) {
      CloseHandle(m_map_);
    }
    if (m_file_handle_ != INVALID_HANDLE_VALUE) {
      CloseHandle(m_file_handle_);
    }
#else
    if (m_data_) {
      munmap(m_data_, m_size_);
    }
    if (m_fd_ != -1) {
      close(m_fd_);
    }
#endif
  }

  const char* MappedFileTextBuffer::data() const {
    return m_data_;
  }

  size_t MappedFileTextBuffer::size() const {
    return m_size_;
  }

  char MappedFileTextBuffer::operator[](size_t index) const {
    return m_data_ ? m_data_[index] : 0;
  }

  bool MappedFileTextBuffer::isValid() const {
    return m_data_ != nullptr;
  }
#pragma endregion
}  // namespace huxerui::codeeditor
