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
    U16String wide_path;
    StrUtil::convertUTF8ToUTF16(path, wide_path);
    m_file_handle_ = CreateFileW(wide_path.c_str(), GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                                 FILE_ATTRIBUTE_NORMAL, NULL);
    if (m_file_handle_ == INVALID_HANDLE_VALUE) {
      return;
    }
    LARGE_INTEGER file_size{};
    if (!GetFileSizeEx(m_file_handle_, &file_size) || file_size.QuadPart <= 0) {
      return;
    }
    m_size_ = static_cast<size_t>(file_size.QuadPart);
    m_map_ = CreateFileMappingA(m_file_handle_, NULL, PAGE_READONLY, 0, 0, NULL);
    if (m_map_) {
      m_data_ = (char*)MapViewOfFile(m_map_, FILE_MAP_READ, 0, 0, 0);
    }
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
