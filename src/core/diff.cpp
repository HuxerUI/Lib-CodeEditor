#include "core/diff.h"

#include <algorithm>
#include <string_view>

#include "core/utility.h"

namespace huxerui::codeeditor {
namespace {

Vector<U8String> splitLinesUtf8(const U8String& text) {
  Vector<U8String> lines;
  if (text.empty()) {
    lines.emplace_back();
    return lines;
  }
  size_t start = 0;
  while (start <= text.size()) {
    size_t end = start;
    while (end < text.size() && text[end] != '\n' && text[end] != '\r') {
      ++end;
    }
    lines.emplace_back(text.substr(start, end - start));
    if (end >= text.size()) break;
    if (text[end] == '\r' && end + 1 < text.size() && text[end + 1] == '\n') {
      start = end + 2;
    } else {
      start = end + 1;
    }
    if (start == text.size()) {
      lines.emplace_back();
      break;
    }
  }
  return lines;
}

Vector<U8String> extractDocumentLines(DocumentStorage& document) {
  const size_t count = document.getLineCount();
  Vector<U8String> lines;
  lines.reserve(count);
  for (size_t i = 0; i < count; ++i) {
    U8String utf8;
    StrUtil::convertUTF16ToUTF8(document.getLineU16TextRef(i), utf8);
    lines.push_back(std::move(utf8));
  }
  return lines;
}

}  // namespace

InlineDiffState computeInlineDiff(const U8String& original_text, DocumentStorage& document) {
  InlineDiffState state;
  const size_t current_count = document.getLineCount();
  if (current_count == 0) return state;

  const Vector<U8String> old_lines = splitLinesUtf8(original_text);
  const Vector<U8String> new_lines = extractDocumentLines(document);

  // Trim identical prefix and suffix.
  size_t prefix = 0;
  const size_t min_len = std::min(old_lines.size(), new_lines.size());
  while (prefix < min_len && old_lines[prefix] == new_lines[prefix]) {
    ++prefix;
  }
  size_t old_end = old_lines.size();
  size_t new_end = new_lines.size();
  while (old_end > prefix && new_end > prefix && old_lines[old_end - 1] == new_lines[new_end - 1]) {
    --old_end;
    --new_end;
  }

  const size_t n = old_end - prefix;
  const size_t m = new_end - prefix;
  if (n == 0 && m == 0) return state;

  // For bounded middle slices use O(NM) LCS DP; for huge slices fall back to direct hunk.
  constexpr size_t kMaxDpCells = 4'000'000;
  if (n > 0 && m > 0 && n * m <= kMaxDpCells) {
    const size_t stride = m + 1;
    Vector<uint32_t> dp((n + 1) * stride, 0);
    for (size_t i = n; i-- > 0;) {
      for (size_t j = m; j-- > 0;) {
        if (old_lines[prefix + i] == new_lines[prefix + j]) {
          dp[i * stride + j] = dp[(i + 1) * stride + (j + 1)] + 1;
        } else {
          dp[i * stride + j] = std::max(dp[(i + 1) * stride + j], dp[i * stride + (j + 1)]);
        }
      }
    }

    size_t i = 0;
    size_t j = 0;
    while (i < n || j < m) {
      if (i < n && j < m && old_lines[prefix + i] == new_lines[prefix + j]) {
        ++i;
        ++j;
      } else if (i < n && (j == m || dp[(i + 1) * stride + j] >= dp[i * stride + (j + 1)])) {
        const size_t anchor = std::min(prefix + j, current_count - 1);
        state.removed_before_line[anchor].push_back(old_lines[prefix + i]);
        ++i;
      } else {
        state.added_lines.insert(prefix + j);
        ++j;
      }
    }
    return state;
  }

  // Fallback for very large diffs: mark the changed middle hunk.
  const size_t anchor = std::min(prefix, current_count - 1);
  for (size_t i = prefix; i < old_end; ++i) {
    state.removed_before_line[anchor].push_back(old_lines[i]);
  }
  for (size_t j = prefix; j < new_end; ++j) {
    state.added_lines.insert(j);
  }
  return state;
}

}  // namespace huxerui::codeeditor
