#include "core/document.h"

#include <algorithm>
#include <stdexcept>

#include "core/utility.h"

namespace huxerui::codeeditor {
namespace {

bool isCodePointBoundaryAtPosition(const CoreDocument& document, const TextPosition& position) {
  const uint32_t line_cols = document.getLineColumns(position.line);
  if (position.column == 0 || position.column == line_cols) {
    return true;
  }
  // Check only the 2 UTF-16 code units straddling the boundary so ultra-long lines stay O(log N).
  const U16String window = document.getLineSliceU16(position.line, position.column - 1, 2);
  if (window.size() < 2) {
    return true;
  }
  return !(UnicodeUtil::isLeadSurrogate(window[0]) && UnicodeUtil::isTrailSurrogate(window[1]));
}

// Validate the entire plan before live mutation and return descending indices.
Vector<size_t> prepareDocumentEdits(const CoreDocument& document, const Vector<TextEdit>& edits) {
  Vector<size_t> prepared;
  prepared.reserve(edits.size());
  const size_t line_count = document.getLineCount();
  for (size_t index = 0; index < edits.size(); ++index) {
    const TextEdit& edit = edits[index];
    if (edit.range.end < edit.range.start) {
      throw std::invalid_argument("Document replacement range must be normalized");
    }
    if (edit.range.start.line >= line_count || edit.range.end.line >= line_count) {
      throw std::out_of_range("Document replacement line is out of range");
    }
    if (edit.range.start.column > document.getLineColumns(edit.range.start.line)
        || edit.range.end.column > document.getLineColumns(edit.range.end.line)) {
      throw std::out_of_range("Document replacement column is out of range");
    }
    if (!isCodePointBoundaryAtPosition(document, edit.range.start)
        || !isCodePointBoundaryAtPosition(document, edit.range.end)) {
      throw std::invalid_argument("Document replacement splits a UTF-16 surrogate pair");
    }
    if (edit.range.isCollapsed() && edit.new_text.empty()) {
      continue;
    }
    prepared.push_back(index);
  }

  std::sort(prepared.begin(), prepared.end(), [&edits](size_t lhs_index, size_t rhs_index) {
    const TextEdit& lhs = edits[lhs_index];
    const TextEdit& rhs = edits[rhs_index];
    if (lhs.range.start != rhs.range.start) {
      return lhs.range.start < rhs.range.start;
    }
    return lhs.range.end < rhs.range.end;
  });
  for (size_t index = 1; index < prepared.size(); ++index) {
    if (edits[prepared[index - 1]].range.conflictsForBatchEdit(edits[prepared[index]].range)) {
      throw std::invalid_argument("Document replacement ranges overlap");
    }
  }

  std::reverse(prepared.begin(), prepared.end());
  return prepared;
}

}  // namespace

CoreDocument::CoreDocument(U8String&& original_string) : m_tree_(std::move(original_string)) {}

CoreDocument::CoreDocument(const U8String& original_string) : m_tree_(original_string) {}

CoreDocument::CoreDocument(const U16String& original_string) {
  U8String utf8_text;
  StrUtil::convertUTF16ToUTF8(original_string, utf8_text);
  m_tree_ = PieceTree(std::move(utf8_text));
}

CoreDocument::CoreDocument(UniquePtr<TextBuffer>&& original_buffer) : m_tree_(std::move(original_buffer)) {}

CoreDocument::~CoreDocument() = default;

size_t CoreDocument::getByteLength() const {
  return m_tree_.snapshot().getByteLength();
}

size_t CoreDocument::getLogicalUtf16Length() const {
  return m_tree_.snapshot().getLogicalUtf16Length();
}

size_t CoreDocument::getLineCount() const {
  return m_tree_.snapshot().getLineCount();
}

size_t CoreDocument::countChars(size_t start_byte, size_t byte_length) const {
  return m_tree_.snapshot().countChars(start_byte, byte_length);
}

LineEnding CoreDocument::getLineEnding(size_t line) const {
  return m_tree_.snapshot().getLineEnding(line);
}

size_t CoreDocument::getLineByteLength(size_t line) const {
  return m_tree_.snapshot().getLineByteLength(line);
}

uint32_t CoreDocument::getLineColumns(size_t line) const {
  return m_tree_.snapshot().getLineColumns(line);
}

U8String CoreDocument::getLineU8Text(size_t line) const {
  return m_tree_.snapshot().getLineU8Text(line);
}

U16String CoreDocument::getLineU16Text(size_t line) const {
  return m_tree_.snapshot().getLineU16Text(line);
}

U8String CoreDocument::getLineSliceU8(size_t line, size_t start_column, size_t max_columns) const {
  return m_tree_.snapshot().getLineSliceU8(line, start_column, max_columns);
}

U16String CoreDocument::getLineSliceU16(size_t line, size_t start_column, size_t max_columns) const {
  return m_tree_.snapshot().getLineSliceU16(line, start_column, max_columns);
}

const U16String& CoreDocument::getLineU16TextRef(size_t line) {
  if (line >= getLineCount()) {
    throw std::out_of_range("CoreDocument::getLineU16TextRef line index out of range");
  }
  auto it = m_u16_lru_index_.find(line);
  if (it != m_u16_lru_index_.end()) {
    m_u16_lru_entries_.splice(m_u16_lru_entries_.begin(), m_u16_lru_entries_, it->second);
    return it->second->second;
  }
  U16String text = getLineU16Text(line);
  m_u16_lru_entries_.emplace_front(line, std::move(text));
  m_u16_lru_index_.emplace(line, m_u16_lru_entries_.begin());
  if (m_u16_lru_entries_.size() > kU16LineCacheCapacity) {
    const size_t evicted_line = m_u16_lru_entries_.back().first;
    m_u16_lru_index_.erase(evicted_line);
    m_u16_lru_entries_.pop_back();
  }
  return m_u16_lru_entries_.front().second;
}

U8String CoreDocument::getU8Text() const {
  return m_tree_.snapshot().getU8Text();
}

U8String CoreDocument::getU8Text(const TextRange& range) const {
  return m_tree_.snapshot().getU8Text(range);
}

U16String CoreDocument::getU16Text() const {
  return m_tree_.snapshot().getU16Text();
}

TextPosition CoreDocument::getPositionFromCharIndex(size_t char_index) const {
  return m_tree_.snapshot().getPositionFromCharIndex(char_index);
}

size_t CoreDocument::getCharIndexFromPosition(const TextPosition& position) const {
  return m_tree_.snapshot().getCharIndexFromPosition(position);
}

void CoreDocument::insertU8Text(const TextPosition& position, const U8String& text) {
  if (text.empty()) {
    return;
  }
  clearLineU16Cache();
  m_tree_.insertU8Text(position, text);
}

void CoreDocument::deleteU8Text(const TextRange& range) {
  clearLineU16Cache();
  m_tree_.deleteU8Text(range);
}

void CoreDocument::replaceU8Text(const TextRange& range, const U8String& text) {
  clearLineU16Cache();
  m_tree_.replaceU8Text(range, text);
}

void CoreDocument::replaceU8TextBatch(const Vector<TextEdit>& edits) {
  // Apply validated edits in descending document order so earlier ranges stay unaffected by later shifts.
  const Vector<size_t> prepared = prepareDocumentEdits(*this, edits);
  if (prepared.empty()) {
    return;
  }
  clearLineU16Cache();
  for (size_t index : prepared) {
    const TextEdit& edit = edits[index];
    m_tree_.replaceU8Text(edit.range, edit.new_text);
  }
}

PieceTreeSnapshot CoreDocument::createSnapshot() const {
  return m_tree_.snapshot();
}

}  // namespace huxerui::codeeditor
