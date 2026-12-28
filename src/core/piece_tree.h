#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string_view>
#include <utility>
#include <vector>

#include "core/foundation.h"

namespace huxerui::codeeditor {

/// Line ending type for a logical line.
enum class LineEnding : uint8_t {
  NONE = 0,
  LF = 1,
  CR = 2,
  CRLF = 3,
};

inline size_t lineEndingBytes(LineEnding ending) {
  switch (ending) {
  case LineEnding::NONE:
    return 0;
  case LineEnding::LF:
  case LineEnding::CR:
    return 1;
  case LineEnding::CRLF:
    return 2;
  }
  return 0;
}

/// Immutable byte range view over an original buffer (mmap/string) or an append-only edit page.
///
/// Thread-safety invariant: bytes in `[0, used)` of any published page are strictly immutable
/// and never reallocated, so background threads holding an older `PieceTreeSnapshot` can read
/// their piece byte ranges without locking even while the UI thread appends later edits to the
/// tail of the same 64 KB edit page.
struct TextBufferPage {
  const char* data{nullptr};
  size_t size{0};
  /// Keeps the storage of a nonempty page alive even when a snapshot outlives its document.
  std::shared_ptr<const void> owner;
};

/// Contiguous byte span within a TextBufferPage with precomputed line and UTF-16 metrics.
///
/// Invariants:
/// - Never splits a multi-byte UTF-8 codepoint across pieces.
/// - Never splits a CRLF ("\r\n") pair across pieces.
/// Because CRLF pairs never straddle piece boundaries, logical UTF-16 length (where LF, CR,
/// and CRLF each count as 1 code unit) equals `raw_utf16 - crlf_count` and is strictly additive
/// across B-Tree nodes.
struct PieceTreeSpan {
  TextBufferPage page;
  size_t byte_offset{0};
  uint32_t byte_length{0};
  /// Logical UTF-16 length where each line ending (\n, \r, \r\n) counts as 1 code unit.
  uint32_t utf16_length{0};
  uint32_t line_breaks{0};
  bool is_ascii{true};
  bool has_crlf{false};
  /// Only validated spans can skip a UTF-8 character using its leading byte alone.
  bool valid_utf8{true};
  /// Relative byte offsets (from byte_offset) immediately following each line break in this piece.
  std::shared_ptr<const std::vector<uint32_t>> line_starts;

  const char* data() const noexcept { return page.data + byte_offset; }
};

struct PieceTreeNode {
  uint8_t height{0};  // 0 = leaf, >= 1 = internal
  uint64_t byte_len{0};
  uint64_t utf16_len{0};
  uint64_t line_breaks{0};
  std::vector<PieceTreeSpan> pieces;
  std::vector<std::shared_ptr<const PieceTreeNode>> children;
};

struct LineByteSpan {
  size_t start_byte{0};
  size_t content_end_byte{0};
  size_t next_line_start_byte{0};
  LineEnding ending{LineEnding::NONE};
};

/// Thread-safe, immutable view over a CoW PieceTree snapshot.
/// Creating and copying a PieceTreeSnapshot is O(1) and shares unchanged B-Tree nodes.
class PieceTreeSnapshot {
 public:
  PieceTreeSnapshot() = default;

  static PieceTreeSnapshot fromRoot(std::shared_ptr<const PieceTreeNode> root) {
    PieceTreeSnapshot snap(std::move(root));
    snap.m_has_document_ = true;
    return snap;
  }

  bool isValid() const noexcept { return m_has_document_; }

  size_t getByteLength() const noexcept { return m_root_ ? static_cast<size_t>(m_root_->byte_len) : 0; }

  /// Total logical UTF-16 code units (LF, CR, and CRLF each count as 1 unit).
  size_t getLogicalUtf16Length() const noexcept { return m_root_ ? static_cast<size_t>(m_root_->utf16_len) : 0; }

  size_t getLineCount() const noexcept { return m_root_ ? static_cast<size_t>(m_root_->line_breaks) + 1 : 1; }

  LineByteSpan getLineByteSpan(size_t line) const;

  LineEnding getLineEnding(size_t line) const;

  size_t getLineByteLength(size_t line) const;

  uint32_t getLineColumns(size_t line) const;

  U8String getLineU8Text(size_t line) const;

  U16String getLineU16Text(size_t line) const;

  U8String getLineSliceU8(size_t line, size_t start_column, size_t max_columns) const;

  U16String getLineSliceU16(size_t line, size_t start_column, size_t max_columns) const;

  U8String getU8Text() const;

  U8String getU8Text(size_t start_byte, size_t byte_length) const;

  U8String getU8Text(const TextRange& range) const;

  U16String getU16Text() const;

  size_t countChars(size_t start_byte, size_t byte_length) const;

  size_t getCharIndexFromPosition(const TextPosition& position) const;

  TextPosition getPositionFromCharIndex(size_t char_index) const;

  size_t getByteOffsetFromPosition(const TextPosition& position) const;

  uint8_t byteAt(size_t byte_offset) const;

  const std::shared_ptr<const PieceTreeNode>& root() const noexcept { return m_root_; }

  bool verifyInvariants() const;

 private:
  explicit PieceTreeSnapshot(std::shared_ptr<const PieceTreeNode> root) : m_root_(std::move(root)) {}

  size_t lineStartLogicalUtf16(size_t line) const;

  size_t byteOffsetFromLogicalUtf16(size_t target_utf16, bool round_up = false) const;

  size_t logicalUtf16FromByteOffset(size_t target_byte) const;

  std::shared_ptr<const PieceTreeNode> m_root_;
  bool m_has_document_{false};
};

/// Mutable Copy-on-Write B-Tree Piece Tree with paged append-only edit buffer.
class PieceTree {
 public:
  static constexpr size_t kMinLeafPieces = 16;
  static constexpr size_t kMaxLeafPieces = 32;
  static constexpr size_t kMinChildren = 16;
  static constexpr size_t kMaxChildren = 32;
  static constexpr size_t kChunkTargetBytes = 64 * 1024;
  static constexpr size_t kEditPageBytes = 64 * 1024;

  PieceTree() = default;
  explicit PieceTree(U8String&& text);
  explicit PieceTree(const U8String& text);
  explicit PieceTree(const TextBufferPage& page);

  PieceTreeSnapshot snapshot() const noexcept { return PieceTreeSnapshot::fromRoot(m_root_); }

  void replaceBytes(size_t start_byte, size_t delete_length, std::string_view new_text);

  void insertU8Text(const TextPosition& position, std::string_view text);

  void deleteU8Text(const TextRange& range);

  void replaceU8Text(const TextRange& range, std::string_view text);

  bool verifyInvariants() const { return snapshot().verifyInvariants(); }

 private:
  struct EditPage {
    std::shared_ptr<std::vector<char>> storage;
    size_t used{0};
  };

  void initFromPage(const TextBufferPage& page);

  static std::vector<PieceTreeSpan> indexPage(const TextBufferPage& page);

  static PieceTreeSpan makePiece(const TextBufferPage& page, size_t byte_offset, uint32_t byte_length);

  static PieceTreeSpan slicePiece(const PieceTreeSpan& piece, uint32_t sub_offset, uint32_t sub_length);

  static std::vector<PieceTreeSpan> chunkPage(const TextBufferPage& page, size_t start_offset, size_t byte_length);

  std::vector<PieceTreeSpan> appendToEditPages(std::string_view text);

  static std::shared_ptr<const PieceTreeNode> makeLeaf(std::vector<PieceTreeSpan> pieces);

  static std::shared_ptr<const PieceTreeNode> makeInternal(
      std::vector<std::shared_ptr<const PieceTreeNode>> children);

  static std::shared_ptr<const PieceTreeNode> buildTreeFromPieces(std::vector<PieceTreeSpan> pieces);

  static std::pair<std::shared_ptr<const PieceTreeNode>, std::shared_ptr<const PieceTreeNode>>
  concatWithSplit(const std::shared_ptr<const PieceTreeNode>& left,
                  const std::shared_ptr<const PieceTreeNode>& right);

  static std::shared_ptr<const PieceTreeNode> concatTrees(
      const std::shared_ptr<const PieceTreeNode>& left,
      const std::shared_ptr<const PieceTreeNode>& right);

  static std::pair<std::shared_ptr<const PieceTreeNode>, std::shared_ptr<const PieceTreeNode>>
  splitTree(const std::shared_ptr<const PieceTreeNode>& node, size_t byte_offset);

  std::shared_ptr<const PieceTreeNode> m_root_;
  EditPage m_active_edit_page_;
};

}  // namespace huxerui::codeeditor
