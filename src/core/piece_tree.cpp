#include "core/piece_tree.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cstring>
#include <stdexcept>

#if !defined(__EMSCRIPTEN__) || defined(__EMSCRIPTEN_PTHREADS__)
#include <future>
#include <thread>
#endif

#include "core/utility.h"

namespace huxerui::codeeditor {
namespace {

constexpr uint64_t kSwarOnes = 0x0101010101010101ULL;
constexpr uint64_t kSwarHigh = 0x8080808080808080ULL;
constexpr uint64_t kSwarLf = 0x0A0A0A0A0A0A0A0AULL;
constexpr uint64_t kSwarCr = 0x0D0D0D0D0D0D0D0DULL;

// Alan Mycroft's SWAR zero-byte test: detects whether any of the 8 lanes in `word` is 0x00.
// XORing a loaded 8-byte word with kSwarLf / kSwarCr turns '\n' or '\r' bytes into 0x00,
// letting `makePiece` skip 8 bytes per iteration on typical source lines.
inline bool swarHasZeroByte(uint64_t word) noexcept {
  return ((word - kSwarOnes) & ~word & kSwarHigh) != 0;
}

inline bool isUtf8Continuation(uint8_t byte) noexcept {
  return (byte & 0xC0u) == 0x80u;
}

// Both piece and parallel partition targets are interior offsets at least 64 KiB
// into the page. Prefer keeping a whole line when a break is close to the target.
size_t findChunkEnd(const char* data, size_t target) {
  for (size_t back = target; back > target - 4096; --back) {
    const char ch = data[back - 1];
    if (ch == '\n' || (ch == '\r' && data[back] != '\n')) {
      return back;
    }
  }
  if (data[target - 1] == '\r' && data[target] == '\n') {
    return target + 1;
  }
  size_t end = target;
  while (isUtf8Continuation(static_cast<uint8_t>(data[end]))) {
    // A fourth continuation byte is malformed. It cannot belong to a code point
    // crossing the target, so keep the split even on a long run of invalid bytes.
    if (target - end == 3) {
      return target;
    }
    --end;
  }
  return end;
}

size_t countCrlfInLineStartsRange(const PieceTreeSpan& piece, uint32_t rel_start, uint32_t rel_end) {
  if (!piece.has_crlf || !piece.line_starts || piece.line_starts->empty() || rel_end <= rel_start + 1) {
    return 0;
  }
  const auto& starts = *piece.line_starts;
  const char* data = piece.data();
  auto it = std::upper_bound(starts.begin(), starts.end(), rel_start + 1);
  size_t count = 0;
  while (it != starts.end() && *it <= rel_end) {
    const uint32_t end_off = *it;
    if (end_off >= 2 && data[end_off - 2] == '\r' && data[end_off - 1] == '\n') {
      ++count;
    }
    ++it;
  }
  return count;
}

uint32_t logicalUtf16InPieceRange(const PieceTreeSpan& piece, uint32_t rel_start, uint32_t rel_len) {
  if (rel_len == 0) {
    return 0;
  }
  if (rel_start == 0 && rel_len == piece.byte_length) {
    return piece.utf16_length;
  }
  if (piece.is_ascii && !piece.has_crlf) {
    return rel_len;
  }
  const uint32_t crlf_count =
      static_cast<uint32_t>(countCrlfInLineStartsRange(piece, rel_start, rel_start + rel_len));
  if (piece.is_ascii) {
    return rel_len - crlf_count;
  }
  const size_t raw_u16 = StrUtil::utf16Length(piece.data() + rel_start, rel_len);
  return static_cast<uint32_t>(raw_u16 - crlf_count);
}

struct Utf16Offset {
  size_t byte{0};
  size_t column{0};
};

// Keep the actual column when rounding a surrogate boundary so the next slice endpoint
// can continue from the same code point without rescanning the prefix.
Utf16Offset resolveUtf16Offset(std::string_view text, bool valid_utf8, size_t target, bool round_up,
                              Utf16Offset pos = {}) {
  const char* it = text.data() + pos.byte;
  const char* end = text.data() + text.size();
  while (pos.column < target && it < end) {
    const char* start = it;
    const auto ch = static_cast<uint8_t>(*it);
    bool surrogate_pair = false;
    if (ch < 0x80u) {
      // ASCII bytes map one-to-one to logical columns unless a CR starts a CRLF pair.
      if (target - pos.column >= 8 && end - it >= 8) {
        uint64_t word;
        std::memcpy(&word, it, sizeof(word));
        if (!(word & kSwarHigh) && !swarHasZeroByte(word ^ kSwarCr)) {
          it += 8;
          pos.column += 8;
          continue;
        }
      }
      ++it;
      if (ch == '\r' && it < end && *it == '\n') ++it;
    } else if (!valid_utf8) {
      surrogate_pair = StrUtil::utf8Next(it, end) > 0xFFFFu;
    } else if (ch < 0xE0u) {
      it += 2;
    } else if (ch < 0xF0u) {
      it += 3;
    } else {
      it += 4;
      surrogate_pair = true;
    }
    if (surrogate_pair) {
      if (!round_up && pos.column + 1 == target) {
        it = start;
        break;
      }
      ++pos.column;
    }
    ++pos.column;
  }
  return {static_cast<size_t>(it - text.data()), pos.column};
}

uint32_t byteOffsetInPieceForLogicalUtf16(const PieceTreeSpan& piece, uint32_t target_utf16, bool round_up = false) {
  if (target_utf16 == 0) {
    return 0;
  }
  if (target_utf16 >= piece.utf16_length) {
    return piece.byte_length;
  }
  if (piece.is_ascii && !piece.has_crlf) {
    return target_utf16;
  }

  const auto pos = resolveUtf16Offset({piece.data(), piece.byte_length}, piece.valid_utf8, target_utf16, round_up);
  return static_cast<uint32_t>(pos.byte);
}

void readBytesRec(const PieceTreeNode* node, size_t node_start_byte, size_t req_start, size_t req_end, U8String& out) {
  if (node == nullptr || req_start >= req_end) {
    return;
  }
  const size_t node_end = node_start_byte + static_cast<size_t>(node->byte_len);
  if (node_end <= req_start || node_start_byte >= req_end) {
    return;
  }
  if (node->height == 0) {
    size_t pos = node_start_byte;
    for (const PieceTreeSpan& piece : node->pieces) {
      const size_t piece_end = pos + piece.byte_length;
      if (piece_end > req_start && pos < req_end) {
        const size_t copy_start = std::max(pos, req_start);
        const size_t copy_end = std::min(piece_end, req_end);
        out.append(piece.data() + (copy_start - pos), copy_end - copy_start);
      }
      pos = piece_end;
      if (pos >= req_end) {
        break;
      }
    }
    return;
  }

  size_t pos = node_start_byte;
  for (const auto& child : node->children) {
    const size_t child_end = pos + static_cast<size_t>(child->byte_len);
    if (child_end > req_start) {
      readBytesRec(child.get(), pos, req_start, req_end, out);
    }
    pos = child_end;
    if (pos >= req_end) {
      break;
    }
  }
}

struct LineBreakLocation {
  const PieceTreeSpan* piece{nullptr};
  size_t piece_start_byte{0};
  size_t piece_start_utf16{0};
  uint32_t rel_after_break{0};
  uint32_t index_in_piece{0};
};

LineBreakLocation findLineBreak(const PieceTreeNode* root, size_t break_index) {
  const PieceTreeNode* node = root;
  size_t byte_acc = 0;
  size_t utf16_acc = 0;
  size_t rem_breaks = break_index;
  while (node != nullptr && node->height > 0) {
    for (const auto& child : node->children) {
      if (rem_breaks < static_cast<size_t>(child->line_breaks)) {
        node = child.get();
        break;
      }
      rem_breaks -= static_cast<size_t>(child->line_breaks);
      byte_acc += static_cast<size_t>(child->byte_len);
      utf16_acc += static_cast<size_t>(child->utf16_len);
    }
  }
  if (node == nullptr) {
    return {};
  }
  for (const PieceTreeSpan& piece : node->pieces) {
    if (rem_breaks < piece.line_breaks) {
      return {&piece, byte_acc, utf16_acc, (*piece.line_starts)[rem_breaks], static_cast<uint32_t>(rem_breaks)};
    }
    rem_breaks -= piece.line_breaks;
    byte_acc += piece.byte_length;
    utf16_acc += piece.utf16_length;
  }
  return {};
}

size_t logicalOffsetAfterBreak(const LineBreakLocation& loc) {
  return loc.piece_start_utf16 + logicalUtf16InPieceRange(*loc.piece, 0, loc.rel_after_break);
}

struct LineLookup {
  size_t start_byte{0};
  size_t start_utf16{0};  // Global offset for the tree-based path.
  uint32_t columns{0};
  bool valid_utf8{true};
  std::string_view local{};

  Utf16Offset localOffset(size_t column, bool round_up = false, Utf16Offset from = {}) const {
    if (local.size() == columns) return {column, column};
    if (column == columns) return {local.size(), column};
    return resolveUtf16Offset(local, valid_utf8, column, round_up, from);
  }
};

LineLookup lookupLine(const PieceTreeNode* root, size_t line) {
  const size_t breaks = root ? root->line_breaks : 0;
  if (line > breaks) {
    throw std::out_of_range("PieceTreeSnapshot::getLineColumns line index out of range");
  }
  if (!root) return {};
  if (breaks == 0) return {0, 0, static_cast<uint32_t>(root->utf16_len)};

  const auto next = line < breaks ? findLineBreak(root, line) : LineBreakLocation{};
  LineBreakLocation prev;
  if (next.index_in_piece != 0) {
    // Consecutive breaks in this piece share the same path through the tree.
    prev = next;
    --prev.index_in_piece;
    prev.rel_after_break = (*prev.piece->line_starts)[prev.index_in_piece];
  } else if (line != 0) {
    prev = findLineBreak(root, line - 1);
  }
  const size_t start = prev.piece_start_byte + prev.rel_after_break;

  // Both ends must belong to this piece. A piece boundary can fall in the middle of a line.
  const auto& anchor = next.piece ? next : prev;
  const auto& piece = *anchor.piece;
  const size_t piece_start = anchor.piece_start_byte;
  if (start >= piece_start && (next.piece || piece_start + piece.byte_length == root->byte_len)) {
    const char* data = piece.data();
    const size_t limit = next.piece ? next.rel_after_break : piece.byte_length;
    size_t end = limit - (next.piece ? 1 : 0);
    if (next.piece && piece.has_crlf && end && data[end] == '\n' && data[end - 1] == '\r') --end;
    const size_t begin = start - piece_start;
    // Bound local scans independently of the length of the document or the piece.
    constexpr size_t kMaxLocalBytes = 4096;
    if (begin <= end && end - begin <= kMaxLocalBytes) {
      const std::string_view text(data + begin, end - begin);
      size_t columns = text.size();
      if (!piece.is_ascii) {
        // At a piece boundary the total is known. Count the shorter side of the line start.
        if (limit == piece.byte_length && begin < text.size()) {
          columns = piece.utf16_length - logicalUtf16InPieceRange(piece, 0, begin) - (next.piece ? 1 : 0);
        } else {
          columns = StrUtil::utf16Length(text.data(), text.size());
        }
      }
      return {start, 0, static_cast<uint32_t>(columns), piece.valid_utf8, text};
    }
  }

  const size_t first = prev.piece ? logicalOffsetAfterBreak(prev) : 0;
  const size_t limit = next.piece ? logicalOffsetAfterBreak(next) - 1 : root->utf16_len;
  return {start, first, static_cast<uint32_t>(limit > first ? limit - first : 0)};
}

bool verifyNodeRec(const PieceTreeNode* node, bool is_root, uint8_t expected_height, uint64_t& out_bytes,
                   uint64_t& out_utf16, uint64_t& out_breaks) {
  if (node == nullptr || node->height != expected_height) {
    return false;
  }
  if (node->height == 0) {
    if (!is_root && (node->pieces.size() < PieceTree::kMinLeafPieces || node->pieces.size() > PieceTree::kMaxLeafPieces)) {
      return false;
    }
    if (is_root && (node->pieces.empty() || node->pieces.size() > PieceTree::kMaxLeafPieces)) {
      return false;
    }
    uint64_t bytes = 0;
    uint64_t utf16 = 0;
    uint64_t breaks = 0;
    for (const PieceTreeSpan& p : node->pieces) {
      if (p.byte_length == 0 || p.page.data == nullptr) {
        return false;
      }
      if ((p.line_breaks == 0) != (!p.line_starts || p.line_starts->empty())) {
        return false;
      }
      if (p.line_starts && p.line_starts->size() != p.line_breaks) {
        return false;
      }
      bytes += p.byte_length;
      utf16 += p.utf16_length;
      breaks += p.line_breaks;
    }
    if (bytes != node->byte_len || utf16 != node->utf16_len || breaks != node->line_breaks) {
      return false;
    }
    out_bytes = bytes;
    out_utf16 = utf16;
    out_breaks = breaks;
    return true;
  }

  if (!is_root && (node->children.size() < PieceTree::kMinChildren || node->children.size() > PieceTree::kMaxChildren)) {
    return false;
  }
  if (is_root && (node->children.size() < 2 || node->children.size() > PieceTree::kMaxChildren)) {
    return false;
  }
  uint64_t bytes = 0;
  uint64_t utf16 = 0;
  uint64_t breaks = 0;
  for (const auto& child : node->children) {
    uint64_t cb = 0;
    uint64_t cu = 0;
    uint64_t cl = 0;
    if (!verifyNodeRec(child.get(), false, static_cast<uint8_t>(expected_height - 1), cb, cu, cl)) {
      return false;
    }
    bytes += cb;
    utf16 += cu;
    breaks += cl;
  }
  if (bytes != node->byte_len || utf16 != node->utf16_len || breaks != node->line_breaks) {
    return false;
  }
  out_bytes = bytes;
  out_utf16 = utf16;
  out_breaks = breaks;
  return true;
}

}  // namespace

#pragma region[Class: PieceTreeSnapshot]

LineByteSpan PieceTreeSnapshot::getLineByteSpan(size_t line) const {
  const size_t total_lines = getLineCount();
  if (line >= total_lines) {
    throw std::out_of_range("PieceTreeSnapshot::getLineByteSpan line index out of range");
  }
  LineByteSpan span;
  if (!m_root_) {
    return span;
  }

  if (line > 0) {
    const LineBreakLocation prev_break = findLineBreak(m_root_.get(), line - 1);
    span.start_byte = prev_break.piece_start_byte + prev_break.rel_after_break;
  }

  if (line + 1 == total_lines) {
    span.content_end_byte = getByteLength();
    span.next_line_start_byte = span.content_end_byte;
    span.ending = LineEnding::NONE;
    return span;
  }

  const LineBreakLocation end_break = findLineBreak(m_root_.get(), line);
  span.next_line_start_byte = end_break.piece_start_byte + end_break.rel_after_break;
  const char* data = end_break.piece->data();
  const uint32_t rel = end_break.rel_after_break;
  if (rel >= 2 && data[rel - 1] == '\n' && data[rel - 2] == '\r') {
    span.ending = LineEnding::CRLF;
    span.content_end_byte = span.next_line_start_byte - 2;
  } else if (rel >= 1 && data[rel - 1] == '\n') {
    span.ending = LineEnding::LF;
    span.content_end_byte = span.next_line_start_byte - 1;
  } else {
    span.ending = LineEnding::CR;
    span.content_end_byte = span.next_line_start_byte - 1;
  }
  return span;
}

LineEnding PieceTreeSnapshot::getLineEnding(size_t line) const {
  const size_t total_lines = getLineCount();
  if (line >= total_lines) {
    throw std::out_of_range("PieceTreeSnapshot::getLineEnding line index out of range");
  }
  if (!m_root_ || line + 1 == total_lines) {
    return LineEnding::NONE;
  }
  const LineBreakLocation end_break = findLineBreak(m_root_.get(), line);
  const char* data = end_break.piece->data();
  const uint32_t rel = end_break.rel_after_break;
  if (rel >= 2 && data[rel - 1] == '\n' && data[rel - 2] == '\r') {
    return LineEnding::CRLF;
  }
  if (rel >= 1 && data[rel - 1] == '\n') {
    return LineEnding::LF;
  }
  return LineEnding::CR;
}

size_t PieceTreeSnapshot::getLineByteLength(size_t line) const {
  const LineByteSpan span = getLineByteSpan(line);
  return span.content_end_byte - span.start_byte;
}

uint32_t PieceTreeSnapshot::getLineColumns(size_t line) const {
  return lookupLine(m_root_.get(), line).columns;
}

U8String PieceTreeSnapshot::getLineU8Text(size_t line) const {
  const LineByteSpan span = getLineByteSpan(line);
  return getU8Text(span.start_byte, span.content_end_byte - span.start_byte);
}

U16String PieceTreeSnapshot::getLineU16Text(size_t line) const {
  const U8String u8 = getLineU8Text(line);
  U16String out;
  StrUtil::convertUTF8ToUTF16(u8, out);
  return out;
}

U8String PieceTreeSnapshot::getLineSliceU8(size_t line, size_t start_column, size_t max_columns) const {
  if (max_columns == 0 || !m_root_) {
    return {};
  }
  const auto loc = lookupLine(m_root_.get(), line);
  if (start_column >= loc.columns) return {};
  const size_t end_col = start_column + std::min(max_columns, loc.columns - start_column);
  if (!loc.local.empty()) {
    const auto from = loc.localOffset(start_column);
    const auto to = loc.localOffset(end_col, false, from);
    return U8String(loc.local.substr(from.byte, to.byte - from.byte));
  }
  const size_t byte_from = byteOffsetFromLogicalUtf16(loc.start_utf16 + start_column);
  const size_t byte_to = byteOffsetFromLogicalUtf16(loc.start_utf16 + end_col);
  return getU8Text(byte_from, byte_to - byte_from);
}

U16String PieceTreeSnapshot::getLineSliceU16(size_t line, size_t start_column, size_t max_columns) const {
  if (max_columns == 0 || !m_root_) {
    return {};
  }
  const auto loc = lookupLine(m_root_.get(), line);
  if (start_column >= loc.columns) return {};
  const size_t end_col = start_column + std::min(max_columns, loc.columns - start_column);
  // Bracket the requested UTF-16 range with whole UTF-8 codepoints (`round_up=false` at start,
  // `round_up=true` at end), decode to UTF-16, then trim `lead_skip` / trailing units if either
  // boundary landed on the trailing half of a surrogate pair (e.g. IME boundary checks).
  U16String out;
  size_t lead_skip = 0;
  if (!loc.local.empty()) {
    const auto from = loc.localOffset(start_column);
    const auto to = loc.localOffset(end_col, true, from);
    lead_skip = start_column - from.column;
    StrUtil::convertUTF8ToUTF16(loc.local.substr(from.byte, to.byte - from.byte), out);
  } else {
    const size_t byte_from = byteOffsetFromLogicalUtf16(loc.start_utf16 + start_column);
    const size_t byte_to = byteOffsetFromLogicalUtf16(loc.start_utf16 + end_col, true);
    const size_t actual_start = logicalUtf16FromByteOffset(byte_from);
    if (actual_start < loc.start_utf16 + start_column) lead_skip = loc.start_utf16 + start_column - actual_start;
    StrUtil::convertUTF8ToUTF16(getU8Text(byte_from, byte_to > byte_from ? byte_to - byte_from : 0), out);
  }
  const size_t want = end_col - start_column;
  if (lead_skip > 0 || out.size() > want) {
    if (lead_skip >= out.size()) {
      return {};
    }
    return out.substr(lead_skip, want);
  }
  return out;
}

U8String PieceTreeSnapshot::getU8Text() const {
  return getU8Text(0, getByteLength());
}

U8String PieceTreeSnapshot::getU8Text(size_t start_byte, size_t byte_length) const {
  const size_t total = getByteLength();
  if (!m_root_ || byte_length == 0 || start_byte >= total) {
    return {};
  }
  const size_t end_byte = start_byte + std::min(byte_length, total - start_byte);
  U8String result;
  result.reserve(end_byte - start_byte);
  readBytesRec(m_root_.get(), 0, start_byte, end_byte, result);
  return result;
}

U8String PieceTreeSnapshot::getU8Text(const TextRange& range) const {
  TextPosition r_start = range.start;
  TextPosition r_end = range.end;
  if (r_end < r_start) {
    std::swap(r_start, r_end);
  }
  if (!m_root_) {
    return {};
  }
  const size_t start_byte = getByteOffsetFromPosition(r_start);
  const size_t end_byte = getByteOffsetFromPosition(r_end);
  if (end_byte <= start_byte) {
    return {};
  }
  return getU8Text(start_byte, end_byte - start_byte);
}

U16String PieceTreeSnapshot::getU16Text() const {
  const U8String u8 = getU8Text();
  U16String out;
  StrUtil::convertUTF8ToUTF16(u8, out);
  return out;
}

size_t PieceTreeSnapshot::countChars(size_t start_byte, size_t byte_length) const {
  const size_t total = getByteLength();
  if (!m_root_ || byte_length == 0 || start_byte >= total) {
    return 0;
  }
  const size_t end_byte = start_byte + std::min(byte_length, total - start_byte);
  const size_t start_u16 = logicalUtf16FromByteOffset(start_byte);
  const size_t end_u16 = logicalUtf16FromByteOffset(end_byte);
  return (end_u16 >= start_u16) ? (end_u16 - start_u16) : 0;
}

size_t PieceTreeSnapshot::getCharIndexFromPosition(const TextPosition& position) const {
  const size_t total_lines = getLineCount();
  const size_t line = std::min(position.line, total_lines - 1);
  const size_t col = std::min(position.column, static_cast<size_t>(getLineColumns(line)));
  return lineStartLogicalUtf16(line) + col;
}

TextPosition PieceTreeSnapshot::getPositionFromCharIndex(size_t char_index) const {
  if (!m_root_ || char_index == 0) {
    return {0, 0};
  }
  const size_t total_u16 = getLogicalUtf16Length();
  if (char_index >= total_u16) {
    const size_t last_line = getLineCount() - 1;
    return {last_line, getLineColumns(last_line)};
  }

  const PieceTreeNode* node = m_root_.get();
  size_t line_acc = 0;
  size_t utf16_acc = 0;
  while (node->height > 0) {
    for (const auto& child : node->children) {
      if (utf16_acc + static_cast<size_t>(child->utf16_len) > char_index) {
        node = child.get();
        break;
      }
      line_acc += static_cast<size_t>(child->line_breaks);
      utf16_acc += static_cast<size_t>(child->utf16_len);
    }
  }

  for (const PieceTreeSpan& piece : node->pieces) {
    if (utf16_acc + piece.utf16_length > char_index) {
      const uint32_t local_u16 = static_cast<uint32_t>(char_index - utf16_acc);
      const uint32_t local_byte = byteOffsetInPieceForLogicalUtf16(piece, local_u16);
      size_t breaks_before = 0;
      if (piece.line_starts && !piece.line_starts->empty()) {
        auto it = std::upper_bound(piece.line_starts->begin(), piece.line_starts->end(), local_byte);
        breaks_before = static_cast<size_t>(std::distance(piece.line_starts->begin(), it));
      }
      const size_t target_line = line_acc + breaks_before;
      const size_t line_start_u16 = lineStartLogicalUtf16(target_line);
      const size_t col = std::min(char_index - line_start_u16, static_cast<size_t>(getLineColumns(target_line)));
      return {target_line, col};
    }
    line_acc += piece.line_breaks;
    utf16_acc += piece.utf16_length;
  }

  const size_t last_line = getLineCount() - 1;
  return {last_line, getLineColumns(last_line)};
}

size_t PieceTreeSnapshot::getByteOffsetFromPosition(const TextPosition& position) const {
  if (!m_root_) {
    return 0;
  }
  const auto loc = lookupLine(m_root_.get(), std::min(position.line, getLineCount() - 1));
  const size_t col = std::min<size_t>(position.column, loc.columns);
  if (col == 0) return loc.start_byte;
  if (!loc.local.empty()) return loc.start_byte + loc.localOffset(col).byte;
  return byteOffsetFromLogicalUtf16(loc.start_utf16 + col);
}

uint8_t PieceTreeSnapshot::byteAt(size_t byte_offset) const {
  if (!m_root_ || byte_offset >= getByteLength()) {
    return 0;
  }
  const PieceTreeNode* node = m_root_.get();
  size_t rem = byte_offset;
  while (node->height > 0) {
    for (const auto& child : node->children) {
      if (rem < static_cast<size_t>(child->byte_len)) {
        node = child.get();
        break;
      }
      rem -= static_cast<size_t>(child->byte_len);
    }
  }
  for (const PieceTreeSpan& piece : node->pieces) {
    if (rem < piece.byte_length) {
      return static_cast<uint8_t>(piece.data()[rem]);
    }
    rem -= piece.byte_length;
  }
  return 0;
}

bool PieceTreeSnapshot::verifyInvariants() const {
  if (!m_root_) {
    return true;
  }
  uint64_t bytes = 0;
  uint64_t utf16 = 0;
  uint64_t breaks = 0;
  return verifyNodeRec(m_root_.get(), true, m_root_->height, bytes, utf16, breaks);
}

size_t PieceTreeSnapshot::lineStartLogicalUtf16(size_t line) const {
  if (!m_root_ || line == 0) {
    return 0;
  }
  if (line >= getLineCount()) {
    return getLogicalUtf16Length();
  }
  return logicalOffsetAfterBreak(findLineBreak(m_root_.get(), line - 1));
}

size_t PieceTreeSnapshot::byteOffsetFromLogicalUtf16(size_t target_utf16, bool round_up) const {
  if (!m_root_ || target_utf16 == 0) {
    return 0;
  }
  if (target_utf16 >= getLogicalUtf16Length()) {
    return getByteLength();
  }
  const PieceTreeNode* node = m_root_.get();
  size_t byte_acc = 0;
  size_t utf16_acc = 0;
  while (node->height > 0) {
    for (const auto& child : node->children) {
      if (utf16_acc + static_cast<size_t>(child->utf16_len) > target_utf16) {
        node = child.get();
        break;
      }
      byte_acc += static_cast<size_t>(child->byte_len);
      utf16_acc += static_cast<size_t>(child->utf16_len);
    }
  }
  for (const PieceTreeSpan& piece : node->pieces) {
    if (utf16_acc + piece.utf16_length > target_utf16) {
      return byte_acc
             + byteOffsetInPieceForLogicalUtf16(piece, static_cast<uint32_t>(target_utf16 - utf16_acc), round_up);
    }
    byte_acc += piece.byte_length;
    utf16_acc += piece.utf16_length;
  }
  return byte_acc;
}

size_t PieceTreeSnapshot::logicalUtf16FromByteOffset(size_t target_byte) const {
  if (!m_root_ || target_byte == 0) {
    return 0;
  }
  if (target_byte >= getByteLength()) {
    return getLogicalUtf16Length();
  }
  const PieceTreeNode* node = m_root_.get();
  size_t byte_acc = 0;
  size_t utf16_acc = 0;
  while (node->height > 0) {
    for (const auto& child : node->children) {
      if (byte_acc + static_cast<size_t>(child->byte_len) > target_byte) {
        node = child.get();
        break;
      }
      byte_acc += static_cast<size_t>(child->byte_len);
      utf16_acc += static_cast<size_t>(child->utf16_len);
    }
  }
  for (const PieceTreeSpan& piece : node->pieces) {
    if (byte_acc + piece.byte_length > target_byte) {
      return utf16_acc + logicalUtf16InPieceRange(piece, 0, static_cast<uint32_t>(target_byte - byte_acc));
    }
    byte_acc += piece.byte_length;
    utf16_acc += piece.utf16_length;
  }
  return utf16_acc;
}

#pragma endregion

#pragma region[Class: PieceTree]

PieceTree::PieceTree(U8String&& text) {
  if (text.empty()) {
    return;
  }
  auto owned = std::make_shared<U8String>(std::move(text));
  TextBufferPage page{owned->data(), owned->size(), owned};
  initFromPage(page);
}

PieceTree::PieceTree(const U8String& text) {
  if (text.empty()) {
    return;
  }
  auto owned = std::make_shared<U8String>(text);
  TextBufferPage page{owned->data(), owned->size(), owned};
  initFromPage(page);
}

PieceTree::PieceTree(const TextBufferPage& page) {
  initFromPage(page);
}

void PieceTree::initFromPage(const TextBufferPage& page) {
  assert(page.size == 0 || (page.data && page.owner));
  if (page.data == nullptr || page.size == 0) {
    m_root_.reset();
    return;
  }
  m_root_ = buildTreeFromPieces(indexPage(page));
}

std::vector<PieceTreeSpan> PieceTree::indexPage(const TextBufferPage& page) {
#if !defined(__EMSCRIPTEN__) || defined(__EMSCRIPTEN_PTHREADS__)
  constexpr size_t kParallelThreshold = 128 * 1024 * 1024;
  constexpr unsigned kMaxParts = 4;
  const unsigned count = page.size >= kParallelThreshold ? std::min(kMaxParts, std::thread::hardware_concurrency()) : 1;
  if (count > 1) {
    // OpenAsync may already run on an SDK worker. Keep the scans independent of
    // that executor and let the caller index the last range while the others run.
    std::array<std::future<std::vector<PieceTreeSpan>>, kMaxParts - 1> workers;
    size_t start = 0;
    for (unsigned i = 0; i < count - 1; ++i) {
      const size_t end = findChunkEnd(page.data, (page.size / count) * (i + 1));
      // Keep the default launch policy so the library can defer a scan when resources are limited.
      workers[i] = std::async(chunkPage, page, start, end - start);
      start = end;
    }

    std::array<std::vector<PieceTreeSpan>, kMaxParts> parts;
    parts[count - 1] = chunkPage(page, start, page.size - start);
    size_t total = parts[count - 1].size();
    for (unsigned i = 0; i < count - 1; ++i) {
      parts[i] = workers[i].get();
      total += parts[i].size();
    }
    // All offsets are relative to the original page. Only move the descriptors.
    auto& pieces = parts[0];
    pieces.reserve(total);
    for (unsigned i = 1; i < count; ++i) {
      for (auto& piece : parts[i]) {
        pieces.push_back(std::move(piece));
      }
    }
    return std::move(pieces);
  }
#endif
  return chunkPage(page, 0, page.size);
}

PieceTreeSpan PieceTree::makePiece(const TextBufferPage& page, size_t byte_offset, uint32_t byte_length) {
  PieceTreeSpan piece;
  piece.page = page;
  piece.byte_offset = byte_offset;
  piece.byte_length = byte_length;

  const char* data = page.data + byte_offset;
  std::vector<uint32_t> breaks;
  uint64_t ascii_or = 0;
  uint32_t crlf_count = 0;

  // Single-pass SWAR scan: OR all bytes into `ascii_or` (bit 7 reveals any non-ASCII UTF-8)
  // while testing 8 bytes at a time for '\n' or '\r' before dropping to the byte loop.
  uint32_t i = 0;
  while (i + 8 <= byte_length) {
    uint64_t word = 0;
    std::memcpy(&word, data + i, 8);
    ascii_or |= word;
    if (!swarHasZeroByte(word ^ kSwarLf) && !swarHasZeroByte(word ^ kSwarCr)) {
      i += 8;
      continue;
    }
    const uint32_t limit = i + 8;
    uint32_t p = i;
    while (p < limit) {
      const char ch = data[p];
      if (ch == '\n') {
        breaks.push_back(p + 1);
        ++p;
      } else if (ch == '\r') {
        if (p + 1 < byte_length && data[p + 1] == '\n') {
          ++crlf_count;
          breaks.push_back(p + 2);
          p += 2;
        } else {
          breaks.push_back(p + 1);
          ++p;
        }
      } else {
        ++p;
      }
    }
    i = p;
  }

  while (i < byte_length) {
    const uint8_t ch = static_cast<uint8_t>(data[i]);
    ascii_or |= static_cast<uint64_t>(ch);
    if (ch == '\n') {
      breaks.push_back(i + 1);
      ++i;
    } else if (ch == '\r') {
      if (i + 1 < byte_length && data[i + 1] == '\n') {
        ++crlf_count;
        breaks.push_back(i + 2);
        i += 2;
      } else {
        breaks.push_back(i + 1);
        ++i;
      }
    } else {
      ++i;
    }
  }

  piece.is_ascii = (ascii_or & kSwarHigh) == 0;
  piece.has_crlf = crlf_count > 0;
  piece.line_breaks = static_cast<uint32_t>(breaks.size());
  if (!breaks.empty()) {
    piece.line_starts = std::make_shared<std::vector<uint32_t>>(std::move(breaks));
  }
  if (piece.is_ascii) {
    piece.utf16_length = byte_length - crlf_count;
  } else {
    piece.utf16_length = static_cast<uint32_t>(StrUtil::utf16Length(data, byte_length, &piece.valid_utf8) - crlf_count);
  }
  return piece;
}

PieceTreeSpan PieceTree::slicePiece(const PieceTreeSpan& piece, uint32_t sub_offset, uint32_t sub_length) {
  if (sub_offset == 0 && sub_length == piece.byte_length) {
    return piece;
  }
  if (piece.is_ascii && !piece.has_crlf) {
    PieceTreeSpan out;
    out.page = piece.page;
    out.byte_offset = piece.byte_offset + sub_offset;
    out.byte_length = sub_length;
    out.utf16_length = sub_length;
    out.is_ascii = true;
    out.has_crlf = false;
    if (piece.line_starts && !piece.line_starts->empty()) {
      const auto& src = *piece.line_starts;
      auto first = std::upper_bound(src.begin(), src.end(), sub_offset);
      auto last = std::upper_bound(first, src.end(), sub_offset + sub_length);
      const size_t count = static_cast<size_t>(std::distance(first, last));
      if (count > 0) {
        auto sliced = std::make_shared<std::vector<uint32_t>>();
        sliced->reserve(count);
        for (auto it = first; it != last; ++it) {
          sliced->push_back(*it - sub_offset);
        }
        out.line_breaks = static_cast<uint32_t>(count);
        out.line_starts = std::move(sliced);
      }
    }
    return out;
  }
  return makePiece(piece.page, piece.byte_offset + sub_offset, sub_length);
}

std::vector<PieceTreeSpan> PieceTree::chunkPage(const TextBufferPage& page, size_t start_offset, size_t byte_length) {
  std::vector<PieceTreeSpan> result;
  if (byte_length == 0) {
    return result;
  }
  result.reserve((byte_length + kChunkTargetBytes - 1) / kChunkTargetBytes);

  const char* data = page.data;
  const size_t end = start_offset + byte_length;
  size_t pos = start_offset;
  while (pos < end) {
    const size_t chunk_end = end - pos <= kChunkTargetBytes ? end : findChunkEnd(data, pos + kChunkTargetBytes);
    result.push_back(makePiece(page, pos, static_cast<uint32_t>(chunk_end - pos)));
    pos = chunk_end;
  }
  return result;
}

std::vector<PieceTreeSpan> PieceTree::appendToEditPages(std::string_view text) {
  if (text.empty()) {
    return {};
  }
  if (text.size() > kEditPageBytes) {
    auto dedicated = std::make_shared<std::vector<char>>(text.begin(), text.end());
    TextBufferPage page{dedicated->data(), dedicated->size(), dedicated};
    return chunkPage(page, 0, dedicated->size());
  }

  // Allocate a fixed-capacity 64 KB page that is never resized/reallocated; once written,
  // earlier byte slices remain immutable forever so concurrent snapshots never race with appends.
  if (!m_active_edit_page_.storage || m_active_edit_page_.used + text.size() > m_active_edit_page_.storage->size()) {
    auto fresh = std::make_shared<std::vector<char>>(kEditPageBytes);
    m_active_edit_page_.storage = std::move(fresh);
    m_active_edit_page_.used = 0;
  }

  const size_t offset = m_active_edit_page_.used;
  std::memcpy(m_active_edit_page_.storage->data() + offset, text.data(), text.size());
  m_active_edit_page_.used += text.size();

  TextBufferPage page{m_active_edit_page_.storage->data(), m_active_edit_page_.storage->size(),
                      m_active_edit_page_.storage};
  return chunkPage(page, offset, text.size());
}

std::shared_ptr<const PieceTreeNode> PieceTree::makeLeaf(std::vector<PieceTreeSpan> pieces) {
  if (pieces.empty()) {
    return nullptr;
  }
  auto node = std::make_shared<PieceTreeNode>();
  node->height = 0;
  uint64_t bytes = 0;
  uint64_t utf16 = 0;
  uint64_t breaks = 0;
  for (const PieceTreeSpan& p : pieces) {
    bytes += p.byte_length;
    utf16 += p.utf16_length;
    breaks += p.line_breaks;
  }
  node->byte_len = bytes;
  node->utf16_len = utf16;
  node->line_breaks = breaks;
  node->pieces = std::move(pieces);
  return node;
}

std::shared_ptr<const PieceTreeNode> PieceTree::makeInternal(
    std::vector<std::shared_ptr<const PieceTreeNode>> children) {
  if (children.empty()) {
    return nullptr;
  }
  if (children.size() == 1) {
    return children[0];
  }
  auto node = std::make_shared<PieceTreeNode>();
  node->height = static_cast<uint8_t>(children[0]->height + 1);
  uint64_t bytes = 0;
  uint64_t utf16 = 0;
  uint64_t breaks = 0;
  for (const auto& child : children) {
    bytes += child->byte_len;
    utf16 += child->utf16_len;
    breaks += child->line_breaks;
  }
  node->byte_len = bytes;
  node->utf16_len = utf16;
  node->line_breaks = breaks;
  node->children = std::move(children);
  return node;
}

std::shared_ptr<const PieceTreeNode> PieceTree::buildTreeFromPieces(std::vector<PieceTreeSpan> pieces) {
  if (pieces.empty()) {
    return nullptr;
  }

  // Group pieces into balanced leaves in [kMinLeafPieces, kMaxLeafPieces] (or 1 root leaf if small).
  std::vector<std::shared_ptr<const PieceTreeNode>> level;
  const size_t total = pieces.size();
  if (total <= kMaxLeafPieces) {
    return makeLeaf(std::move(pieces));
  }
  const size_t leaf_count = (total + kMaxLeafPieces - 1) / kMaxLeafPieces;
  const size_t base_size = total / leaf_count;
  const size_t extra = total % leaf_count;
  level.reserve(leaf_count);
  size_t cursor = 0;
  for (size_t i = 0; i < leaf_count; ++i) {
    const size_t sz = base_size + (i < extra ? 1 : 0);
    std::vector<PieceTreeSpan> chunk;
    chunk.reserve(sz);
    for (size_t j = 0; j < sz; ++j) {
      chunk.push_back(std::move(pieces[cursor++]));
    }
    level.push_back(makeLeaf(std::move(chunk)));
  }

  while (level.size() > 1) {
    if (level.size() <= kMaxChildren) {
      return makeInternal(std::move(level));
    }
    const size_t group_count = (level.size() + kMaxChildren - 1) / kMaxChildren;
    const size_t g_base = level.size() / group_count;
    const size_t g_extra = level.size() % group_count;
    std::vector<std::shared_ptr<const PieceTreeNode>> next_level;
    next_level.reserve(group_count);
    size_t idx = 0;
    for (size_t g = 0; g < group_count; ++g) {
      const size_t sz = g_base + (g < g_extra ? 1 : 0);
      std::vector<std::shared_ptr<const PieceTreeNode>> group;
      group.reserve(sz);
      for (size_t j = 0; j < sz; ++j) {
        group.push_back(std::move(level[idx++]));
      }
      next_level.push_back(makeInternal(std::move(group)));
    }
    level = std::move(next_level);
  }
  return level[0];
}

std::pair<std::shared_ptr<const PieceTreeNode>, std::shared_ptr<const PieceTreeNode>> PieceTree::concatWithSplit(
    const std::shared_ptr<const PieceTreeNode>& left, const std::shared_ptr<const PieceTreeNode>& right) {
  // CoW height-balanced join: descends along the rightmost spine of the taller left tree
  // (or leftmost spine of the taller right tree) until heights match, copying only the O(log N)
  // seam nodes and splitting upward if a node exceeds kMaxLeafPieces / kMaxChildren.
  if (left->height == right->height) {
    if (left->height == 0) {
      std::vector<PieceTreeSpan> combined;
      combined.reserve(left->pieces.size() + right->pieces.size());
      combined.insert(combined.end(), left->pieces.begin(), left->pieces.end());
      // Coalesce contiguous small pieces on the same buffer page (e.g. consecutive keystrokes).
      constexpr uint32_t kCoalesceMaxBytes = 4096;
      size_t r_start = 0;
      if (!combined.empty() && !right->pieces.empty()) {
        const PieceTreeSpan& a = combined.back();
        const PieceTreeSpan& b = right->pieces.front();
        if (a.page.data == b.page.data && a.page.owner == b.page.owner && a.byte_offset + a.byte_length == b.byte_offset
            && a.byte_length + b.byte_length <= kCoalesceMaxBytes) {
          combined.back() = makePiece(a.page, a.byte_offset, a.byte_length + b.byte_length);
          r_start = 1;
        }
      }
      for (size_t i = r_start; i < right->pieces.size(); ++i) {
        combined.push_back(right->pieces[i]);
      }

      if (combined.size() <= kMaxLeafPieces) {
        return {makeLeaf(std::move(combined)), nullptr};
      }
      const size_t mid = combined.size() / 2;
      std::vector<PieceTreeSpan> l_vec(combined.begin(), combined.begin() + static_cast<std::ptrdiff_t>(mid));
      std::vector<PieceTreeSpan> r_vec(combined.begin() + static_cast<std::ptrdiff_t>(mid), combined.end());
      return {makeLeaf(std::move(l_vec)), makeLeaf(std::move(r_vec))};
    }

    const size_t total = left->children.size() + right->children.size();
    std::vector<std::shared_ptr<const PieceTreeNode>> combined;
    combined.reserve(total);
    combined.insert(combined.end(), left->children.begin(), left->children.end());
    combined.insert(combined.end(), right->children.begin(), right->children.end());
    if (combined.size() <= kMaxChildren) {
      return {makeInternal(std::move(combined)), nullptr};
    }
    const size_t mid = combined.size() / 2;
    std::vector<std::shared_ptr<const PieceTreeNode>> l_vec(combined.begin(),
                                                            combined.begin() + static_cast<std::ptrdiff_t>(mid));
    std::vector<std::shared_ptr<const PieceTreeNode>> r_vec(combined.begin() + static_cast<std::ptrdiff_t>(mid),
                                                            combined.end());
    return {makeInternal(std::move(l_vec)), makeInternal(std::move(r_vec))};
  }

  if (left->height > right->height) {
    auto [c1, c2] = concatWithSplit(left->children.back(), right);
    std::vector<std::shared_ptr<const PieceTreeNode>> children;
    children.reserve(left->children.size() + 1);
    children.insert(children.end(), left->children.begin(), left->children.end() - 1);
    children.push_back(std::move(c1));
    if (c2) {
      children.push_back(std::move(c2));
    }
    if (children.size() <= kMaxChildren) {
      return {makeInternal(std::move(children)), nullptr};
    }
    const size_t mid = children.size() / 2;
    std::vector<std::shared_ptr<const PieceTreeNode>> l_vec(children.begin(),
                                                            children.begin() + static_cast<std::ptrdiff_t>(mid));
    std::vector<std::shared_ptr<const PieceTreeNode>> r_vec(children.begin() + static_cast<std::ptrdiff_t>(mid),
                                                            children.end());
    return {makeInternal(std::move(l_vec)), makeInternal(std::move(r_vec))};
  }

  auto [c1, c2] = concatWithSplit(left, right->children.front());
  std::vector<std::shared_ptr<const PieceTreeNode>> children;
  children.reserve(right->children.size() + 1);
  children.push_back(std::move(c1));
  if (c2) {
    children.push_back(std::move(c2));
  }
  children.insert(children.end(), right->children.begin() + 1, right->children.end());
  if (children.size() <= kMaxChildren) {
    return {makeInternal(std::move(children)), nullptr};
  }
  const size_t mid = children.size() / 2;
  std::vector<std::shared_ptr<const PieceTreeNode>> l_vec(children.begin(),
                                                          children.begin() + static_cast<std::ptrdiff_t>(mid));
  std::vector<std::shared_ptr<const PieceTreeNode>> r_vec(children.begin() + static_cast<std::ptrdiff_t>(mid),
                                                          children.end());
  return {makeInternal(std::move(l_vec)), makeInternal(std::move(r_vec))};
}

std::shared_ptr<const PieceTreeNode> PieceTree::concatTrees(const std::shared_ptr<const PieceTreeNode>& left,
                                                            const std::shared_ptr<const PieceTreeNode>& right) {
  if (!left) {
    return right;
  }
  if (!right) {
    return left;
  }
  auto [a, b] = concatWithSplit(left, right);
  if (b) {
    return makeInternal({std::move(a), std::move(b)});
  }
  return a;
}

std::pair<std::shared_ptr<const PieceTreeNode>, std::shared_ptr<const PieceTreeNode>> PieceTree::splitTree(
    const std::shared_ptr<const PieceTreeNode>& node, size_t byte_offset) {
  if (!node || byte_offset == 0) {
    return {nullptr, node};
  }
  if (byte_offset >= static_cast<size_t>(node->byte_len)) {
    return {node, nullptr};
  }

  if (node->height == 0) {
    std::vector<PieceTreeSpan> left_pieces;
    std::vector<PieceTreeSpan> right_pieces;
    size_t acc = 0;
    for (size_t i = 0; i < node->pieces.size(); ++i) {
      const PieceTreeSpan& piece = node->pieces[i];
      const size_t next = acc + piece.byte_length;
      if (next <= byte_offset) {
        left_pieces.push_back(piece);
      } else if (acc >= byte_offset) {
        right_pieces.push_back(piece);
      } else {
        const uint32_t split_at = static_cast<uint32_t>(byte_offset - acc);
        left_pieces.push_back(slicePiece(piece, 0, split_at));
        right_pieces.push_back(slicePiece(piece, split_at, piece.byte_length - split_at));
      }
      acc = next;
    }
    return {makeLeaf(std::move(left_pieces)), makeLeaf(std::move(right_pieces))};
  }

  size_t acc = 0;
  size_t ci = 0;
  for (; ci < node->children.size(); ++ci) {
    if (acc + static_cast<size_t>(node->children[ci]->byte_len) > byte_offset) {
      break;
    }
    acc += static_cast<size_t>(node->children[ci]->byte_len);
  }

  auto [mid_left, mid_right] = splitTree(node->children[ci], byte_offset - acc);

  // Underfilled sibling slices (< kMinChildren) cannot form a valid standalone internal node,
  // so fold them via `concatTrees` to preserve B-Tree height and fanout invariants.
  auto assembleRange = [](const std::vector<std::shared_ptr<const PieceTreeNode>>& src, size_t from, size_t to)
      -> std::shared_ptr<const PieceTreeNode> {
    if (from >= to) {
      return nullptr;
    }
    const size_t count = to - from;
    if (count == 1) {
      return src[from];
    }
    if (count >= kMinChildren) {
      std::vector<std::shared_ptr<const PieceTreeNode>> slice(src.begin() + static_cast<std::ptrdiff_t>(from),
                                                              src.begin() + static_cast<std::ptrdiff_t>(to));
      return makeInternal(std::move(slice));
    }
    std::shared_ptr<const PieceTreeNode> folded = src[from];
    for (size_t i = from + 1; i < to; ++i) {
      folded = concatTrees(folded, src[i]);
    }
    return folded;
  };

  auto left_tree = concatTrees(assembleRange(node->children, 0, ci), mid_left);
  auto right_tree = concatTrees(mid_right, assembleRange(node->children, ci + 1, node->children.size()));
  return {std::move(left_tree), std::move(right_tree)};
}

void PieceTree::replaceBytes(size_t start_byte, size_t delete_length, std::string_view new_text) {
  const PieceTreeSnapshot snap = snapshot();
  const size_t total = snap.getByteLength();
  if (start_byte > total) {
    start_byte = total;
  }
  if (start_byte + delete_length > total) {
    delete_length = total - start_byte;
  }
  if (delete_length == 0 && new_text.empty()) {
    return;
  }

  size_t end_byte = start_byte + delete_length;
  U8String adjusted_text;
  std::string_view effective_text = new_text;

  // Enforce the CRLF piece invariant: never allow '\r' and '\n' of a CRLF pair to land in
  // separate pieces. Expand the replaced range by 1 byte on either boundary whenever:
  //   1) `start_byte` cuts an existing "\r\n", or a preceding '\r' would meet an inserted/surviving '\n'
  //   2) `end_byte` cuts an existing "\r\n", or a following '\n' would meet an inserted/preceding '\r'
  // Re-absorbing the adjacent '\r' / '\n' into `effective_text` forces the resulting pair into one piece.
  bool expand_left = false;
  bool expand_right = false;

  if (start_byte > 0 && snap.byteAt(start_byte - 1) == '\r') {
    if ((!effective_text.empty() && effective_text.front() == '\n')
        || (effective_text.empty() && end_byte < total && snap.byteAt(end_byte) == '\n')) {
      expand_left = true;
    } else if (start_byte < total && snap.byteAt(start_byte) == '\n') {
      expand_left = true;
    }
  }
  if (end_byte < total && snap.byteAt(end_byte) == '\n') {
    if (!effective_text.empty() && effective_text.back() == '\r') {
      expand_right = true;
    } else if (expand_left && effective_text.empty()) {
      expand_right = true;
    } else if (end_byte > 0 && snap.byteAt(end_byte - 1) == '\r') {
      expand_right = true;
    }
  }

  if (expand_left || expand_right) {
    adjusted_text.reserve(effective_text.size() + (expand_left ? 1 : 0) + (expand_right ? 1 : 0));
    if (expand_left) {
      adjusted_text.push_back('\r');
      --start_byte;
    }
    adjusted_text.append(effective_text.data(), effective_text.size());
    if (expand_right) {
      adjusted_text.push_back('\n');
      ++end_byte;
    }
    effective_text = adjusted_text;
  }

  const size_t final_delete_len = end_byte - start_byte;
  auto [prefix, rest] = splitTree(m_root_, start_byte);
  auto [removed, suffix] = splitTree(rest, final_delete_len);
  (void)removed;

  std::shared_ptr<const PieceTreeNode> inserted;
  if (!effective_text.empty()) {
    std::vector<PieceTreeSpan> new_pieces = appendToEditPages(effective_text);
    inserted = buildTreeFromPieces(std::move(new_pieces));
  }
  m_root_ = concatTrees(concatTrees(prefix, inserted), suffix);
}

void PieceTree::insertU8Text(const TextPosition& position, std::string_view text) {
  if (text.empty()) {
    return;
  }
  const size_t start_byte = snapshot().getByteOffsetFromPosition(position);
  replaceBytes(start_byte, 0, text);
}

void PieceTree::deleteU8Text(const TextRange& range) {
  TextPosition r_start = range.start;
  TextPosition r_end = range.end;
  if (r_end < r_start) {
    std::swap(r_start, r_end);
  }
  const PieceTreeSnapshot snap = snapshot();
  const size_t start_byte = snap.getByteOffsetFromPosition(r_start);
  const size_t end_byte = snap.getByteOffsetFromPosition(r_end);
  if (end_byte > start_byte) {
    replaceBytes(start_byte, end_byte - start_byte, {});
  }
}

void PieceTree::replaceU8Text(const TextRange& range, std::string_view text) {
  TextPosition r_start = range.start;
  TextPosition r_end = range.end;
  if (r_end < r_start) {
    std::swap(r_start, r_end);
  }
  const PieceTreeSnapshot snap = snapshot();
  const size_t start_byte = snap.getByteOffsetFromPosition(r_start);
  const size_t end_byte = snap.getByteOffsetFromPosition(r_end);
  replaceBytes(start_byte, end_byte > start_byte ? (end_byte - start_byte) : 0, text);
}

#pragma endregion

}  // namespace huxerui::codeeditor
