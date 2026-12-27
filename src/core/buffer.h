//
// Created by Scave on 2025/12/4.
//

#ifndef HUXERUI_CODEEDITOR_CORE_BUFFER_H
#define HUXERUI_CODEEDITOR_CORE_BUFFER_H

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif
#include "core/macro.h"

namespace huxerui::codeeditor {
  /// Base read-only byte source (in-memory string, memory-mapped file, etc.).
  class TextBuffer {
  public:
    virtual ~TextBuffer() = default;

    virtual const char* data() const = 0;

    virtual size_t size() const = 0;

    virtual char operator[](size_t index) const = 0;

    template<typename Func, typename = std::enable_if_t<kIsLambdaWithSignature<Func, void, const char&>>>
    void forEachByte(Func&& consumer) {
      const size_t byte_size = size();
      const char* byte_data = this->data();
      for (size_t i = 0; i < byte_size; ++i) {
        std::forward<Func>(consumer)(byte_data[i]);
      }
    }
  };

  /// UTF-8 string-backed text buffer.
  class StringTextBuffer : public TextBuffer {
  public:
    StringTextBuffer();
    explicit StringTextBuffer(U8String&& str);
    explicit StringTextBuffer(const U8String& str);

    const char* data() const override;

    size_t size() const override;

    char operator[](size_t index) const override;

    void append(const U8String& text);

    size_t currentEnd() const;

  private:
    U8String m_string_buf_;
  };

  /// Read-only memory-mapped file text buffer.
  class MappedFileTextBuffer : public TextBuffer {
  public:
    explicit MappedFileTextBuffer(const U8String& path);
    ~MappedFileTextBuffer() override;

#ifdef _WIN32
    /// Copies small files so a document or snapshot does not block external saves.
    /// Returns nullptr on failure and a valid empty buffer for an empty file.
    static UniquePtr<TextBuffer> openForDocument(const U8String& path);
#endif

    const char* data() const override;

    size_t size() const override;

    char operator[](size_t index) const override;

    bool isValid() const;

  private:
#ifdef _WIN32
    MappedFileTextBuffer() = default;
    bool openFile(const U8String& path);
    void mapFile();
#endif

    char* m_data_ = nullptr;
    size_t m_size_ = 0;
#ifdef _WIN32
    HANDLE m_file_handle_ = INVALID_HANDLE_VALUE;
    HANDLE m_map_ = NULL;
#else
    int m_fd_ = -1;
#endif
  };
}

#endif //HUXERUI_CODEEDITOR_CORE_BUFFER_H
