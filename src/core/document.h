#ifndef HUXERUI_CODEEDITOR_CORE_DOCUMENT_H
#define HUXERUI_CODEEDITOR_CORE_DOCUMENT_H

#include <cstddef>
#include <cstdint>
#include <list>
#include <utility>

#include "core/buffer.h"
#include "core/decoration.h"
#include "core/foundation.h"
#include "core/piece_tree.h"

namespace huxerui::codeeditor {

/// Unified Core document owning Copy-on-Write B-Tree text storage (`PieceTree`),
/// sparse document decorations (`Decorations`), and a bounded UTF-16 line cache.
/// Layout and viewport state are owned exclusively by `TextLayout`.
class CoreDocument {
 public:
  explicit CoreDocument(U8String&& original_string);
  explicit CoreDocument(const U8String& original_string);
  explicit CoreDocument(const U16String& original_string);
  explicit CoreDocument(UniquePtr<TextBuffer>&& original_buffer);
  ~CoreDocument();

  // --- Document metrics ---

  /// Get total byte length of document.
  size_t getByteLength() const;

  /// Get total logical UTF-16 code units (LF, CR, and CRLF each count as 1 unit).
  size_t getLogicalUtf16Length() const;

  /// Get total line count of current document (at least 1).
  size_t getLineCount() const;

  /// Count logical UTF-16 characters in given byte range.
  size_t countChars(size_t start_byte, size_t byte_length) const;

  // --- Line metadata & reads ---

  /// Get line ending type of specified line.
  LineEnding getLineEnding(size_t line) const;

  /// Get UTF-8 byte length of specified line (without line ending).
  size_t getLineByteLength(size_t line) const;

  /// Get column count of specified line (UTF-16 code units, without line ending).
  uint32_t getLineColumns(size_t line) const;

  /// Get UTF-8 text of specified line (without line ending).
  U8String getLineU8Text(size_t line) const;

  /// Get UTF-16 text of specified line (without line ending).
  U16String getLineU16Text(size_t line) const;

  /// Extract a UTF-16 column slice of a logical line as UTF-8 in O(log N + slice).
  U8String getLineSliceU8(size_t line, size_t start_column, size_t max_columns) const;

  /// Extract a UTF-16 column slice of a logical line as UTF-16 in O(log N + slice).
  U16String getLineSliceU16(size_t line, size_t start_column, size_t max_columns) const;

  /// Get cached UTF-16 text reference of specified line (bounded reference-stable LRU cache).
  const U16String& getLineU16TextRef(size_t line);

  // --- Whole-document & range reads ---

  /// Get full document text (UTF-8).
  U8String getU8Text() const;

  /// Get text in specified range (UTF-8, including line endings).
  U8String getU8Text(const TextRange& range) const;

  /// Get full document text (UTF-16).
  U16String getU16Text() const;

  // --- Offset / position conversions ---

  /// Convert whole-document logical UTF-16 offset to line/column position.
  TextPosition getPositionFromCharIndex(size_t char_index) const;

  /// Convert line/column position to whole-document logical UTF-16 offset.
  size_t getCharIndexFromPosition(const TextPosition& position) const;

  // --- Mutations ---

  /// Insert UTF-8 text at specified position.
  void insertU8Text(const TextPosition& position, const U8String& text);

  /// Delete text in specified range (inclusive start, exclusive end).
  void deleteU8Text(const TextRange& range);

  /// Replace text in specified range atomically.
  void replaceU8Text(const TextRange& range, const U8String& text);

  /// Apply non-overlapping edits against one shared pre-edit document snapshot.
  void replaceU8TextBatch(const Vector<TextEdit>& edits);

  // --- Snapshot, decorations & invariants ---

  /// Create an immutable, thread-safe O(1) snapshot of the current text state.
  PieceTreeSnapshot createSnapshot() const;

  /// Get mutable document decorations.
  Decorations& getDecorations() { return m_decorations_; }

  /// Get read-only document decorations.
  const Decorations& getDecorations() const { return m_decorations_; }

  /// Verify underlying PieceTree structural invariants (intended for tests).
  bool verifyInvariants() const { return m_tree_.verifyInvariants(); }

 private:
  void clearLineU16Cache() {
    m_u16_lru_index_.clear();
    m_u16_lru_entries_.clear();
  }

  static constexpr size_t kU16LineCacheCapacity = 256;

  PieceTree m_tree_;
  Decorations m_decorations_;
  std::list<std::pair<size_t, U16String>> m_u16_lru_entries_;
  HashMap<size_t, std::list<std::pair<size_t, U16String>>::iterator> m_u16_lru_index_;
};

}  // namespace huxerui::codeeditor

#endif  // HUXERUI_CODEEDITOR_CORE_DOCUMENT_H
