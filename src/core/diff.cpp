#include "core/diff.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <numeric>
#include <string_view>

#include "core/utility.h"

namespace huxerui::codeeditor {
namespace {

constexpr uint64_t kFnvOffsetBasis = 14695981039346656037ULL;
constexpr uint64_t kFnvPrime = 1099511628211ULL;
constexpr uint32_t kMaxHistogramOccurrences = 64;
constexpr size_t kMaxHistogramDepth = 64;
constexpr size_t kMaxMyersD = 16384;
constexpr size_t kMaxInlineTokens = 2048;

enum class LineBreakKind : uint8_t {
  NONE = 0,
  LF = 1,
  CR = 2,
  CRLF = 3,
};

struct LineSlice {
  std::string_view content;
  LineBreakKind eol = LineBreakKind::NONE;
  uint64_t hash = 0;
  uint32_t indent = 0;
  bool blank = true;
};

bool isHorizontalSpace(char ch) noexcept {
  return ch == ' ' || ch == '\t';
}

uint32_t measureIndent(std::string_view line, bool& out_blank) noexcept {
  uint32_t indent = 0;
  for (char ch : line) {
    if (ch == ' ') {
      ++indent;
    } else if (ch == '\t') {
      indent += 4;
    } else {
      out_blank = false;
      return indent;
    }
  }
  out_blank = true;
  return indent;
}

uint64_t hashLine(std::string_view content, LineBreakKind eol, const DiffCompareOptions& options) noexcept {
  uint64_t h = kFnvOffsetBasis;
  auto feed = [&](unsigned char byte) noexcept {
    h ^= static_cast<uint64_t>(byte);
    h *= kFnvPrime;
  };

  size_t begin = 0;
  size_t end = content.size();
  if (options.whitespace == DiffWhitespaceMode::IgnoreLeadingTrailing) {
    while (begin < end && isHorizontalSpace(content[begin])) ++begin;
    while (end > begin && isHorizontalSpace(content[end - 1])) --end;
  }

  if (options.whitespace == DiffWhitespaceMode::IgnoreAll) {
    for (size_t i = begin; i < end; ++i) {
      if (!isHorizontalSpace(content[i])) {
        feed(static_cast<unsigned char>(content[i]));
      }
    }
  } else {
    for (size_t i = begin; i < end; ++i) {
      feed(static_cast<unsigned char>(content[i]));
    }
  }

  if (!options.ignore_eol) {
    feed(0xFFu);
    feed(static_cast<unsigned char>(eol));
  }
  return h;
}

bool linesEqual(const LineSlice& lhs, const LineSlice& rhs, const DiffCompareOptions& options) noexcept {
  if (lhs.hash != rhs.hash) return false;
  if (!options.ignore_eol && lhs.eol != rhs.eol) return false;

  if (options.whitespace == DiffWhitespaceMode::Exact) {
    return lhs.content == rhs.content;
  }

  if (options.whitespace == DiffWhitespaceMode::IgnoreLeadingTrailing) {
    std::string_view a = lhs.content;
    std::string_view b = rhs.content;
    while (!a.empty() && isHorizontalSpace(a.front())) a.remove_prefix(1);
    while (!a.empty() && isHorizontalSpace(a.back())) a.remove_suffix(1);
    while (!b.empty() && isHorizontalSpace(b.front())) b.remove_prefix(1);
    while (!b.empty() && isHorizontalSpace(b.back())) b.remove_suffix(1);
    return a == b;
  }

  // IgnoreAll horizontal spaces/tabs.
  size_t i = 0;
  size_t j = 0;
  const size_t n = lhs.content.size();
  const size_t m = rhs.content.size();
  while (true) {
    while (i < n && isHorizontalSpace(lhs.content[i])) ++i;
    while (j < m && isHorizontalSpace(rhs.content[j])) ++j;
    if (i == n || j == m) return i == n && j == m;
    if (lhs.content[i] != rhs.content[j]) return false;
    ++i;
    ++j;
  }
}

Vector<LineSlice> splitLineSlices(std::string_view text, const DiffCompareOptions& options) {
  Vector<LineSlice> slices;
  slices.reserve(std::max<size_t>(1, text.size() / 40 + 1));

  size_t start = 0;
  for (size_t i = 0; i < text.size(); ++i) {
    if (text[i] == '\r') {
      LineSlice slice;
      slice.content = text.substr(start, i - start);
      if (i + 1 < text.size() && text[i + 1] == '\n') {
        slice.eol = LineBreakKind::CRLF;
        ++i;
      } else {
        slice.eol = LineBreakKind::CR;
      }
      slice.indent = measureIndent(slice.content, slice.blank);
      slice.hash = hashLine(slice.content, slice.eol, options);
      slices.push_back(slice);
      start = i + 1;
    } else if (text[i] == '\n') {
      LineSlice slice;
      slice.content = text.substr(start, i - start);
      slice.eol = LineBreakKind::LF;
      slice.indent = measureIndent(slice.content, slice.blank);
      slice.hash = hashLine(slice.content, slice.eol, options);
      slices.push_back(slice);
      start = i + 1;
    }
  }

  // Always emit trailing line, matching LineArrayDocument::buildFromU8String().
  LineSlice last;
  last.content = text.substr(start);
  last.eol = LineBreakKind::NONE;
  last.indent = measureIndent(last.content, last.blank);
  last.hash = hashLine(last.content, last.eol, options);
  slices.push_back(last);
  return slices;
}

/// Generic linear-space Myers O((N+M)D) solver marking changed indices in `a_changed` and `b_changed`.
struct MyersWorkspace {
  Vector<int64_t> vf;
  Vector<int64_t> vb;
};

template <class EqualFn>
void myersDiffRange(size_t a0, size_t a1, size_t b0, size_t b1,
                    const EqualFn& equal,
                    Vector<uint8_t>& a_changed,
                    Vector<uint8_t>& b_changed,
                    MyersWorkspace& ws) {
  // Trim common prefix and suffix first.
  while (a0 < a1 && b0 < b1 && equal(a0, b0)) {
    ++a0;
    ++b0;
  }
  while (a1 > a0 && b1 > b0 && equal(a1 - 1, b1 - 1)) {
    --a1;
    --b1;
  }

  const size_t n = a1 - a0;
  const size_t m = b1 - b0;
  if (n == 0) {
    for (size_t j = b0; j < b1; ++j) b_changed[j] = 1;
    return;
  }
  if (m == 0) {
    for (size_t i = a0; i < a1; ++i) a_changed[i] = 1;
    return;
  }
  if (n == 1) {
    for (size_t j = b0; j < b1; ++j) {
      if (equal(a0, j)) {
        for (size_t k = b0; k < j; ++k) b_changed[k] = 1;
        for (size_t k = j + 1; k < b1; ++k) b_changed[k] = 1;
        return;
      }
    }
    a_changed[a0] = 1;
    for (size_t j = b0; j < b1; ++j) b_changed[j] = 1;
    return;
  }
  if (m == 1) {
    for (size_t i = a0; i < a1; ++i) {
      if (equal(i, b0)) {
        for (size_t k = a0; k < i; ++k) a_changed[k] = 1;
        for (size_t k = i + 1; k < a1; ++k) a_changed[k] = 1;
        return;
      }
    }
    b_changed[b0] = 1;
    for (size_t i = a0; i < a1; ++i) a_changed[i] = 1;
    return;
  }

  const int64_t N = static_cast<int64_t>(n);
  const int64_t M = static_cast<int64_t>(m);
  const int64_t delta = N - M;
  const bool odd = (delta & 1) != 0;
  const int64_t raw_max_d = (N + M + 1) / 2;
  const int64_t max_d = std::min<int64_t>(raw_max_d, static_cast<int64_t>(kMaxMyersD));

  const size_t v_size = static_cast<size_t>(2 * max_d + 3);
  const int64_t offset = max_d + 1;
  if (ws.vf.size() < v_size) {
    ws.vf.resize(v_size);
    ws.vb.resize(v_size);
  }
  std::fill(ws.vf.begin(), ws.vf.begin() + static_cast<std::ptrdiff_t>(v_size), -1);
  std::fill(ws.vb.begin(), ws.vb.begin() + static_cast<std::ptrdiff_t>(v_size), -1);
  ws.vf[static_cast<size_t>(offset + 1)] = 0;
  ws.vb[static_cast<size_t>(offset + 1)] = 0;

  bool found = false;
  size_t mid_x0 = 0;
  size_t mid_y0 = 0;
  size_t mid_x1 = 0;
  size_t mid_y1 = 0;

  for (int64_t d = 0; d <= max_d && !found; ++d) {
    // Forward search step.
    for (int64_t k = -d; k <= d; k += 2) {
      int64_t x = 0;
      if (k == -d || (k != d && ws.vf[static_cast<size_t>(offset + k - 1)] <
                                    ws.vf[static_cast<size_t>(offset + k + 1)])) {
        x = ws.vf[static_cast<size_t>(offset + k + 1)];
      } else {
        x = ws.vf[static_cast<size_t>(offset + k - 1)] + 1;
      }
      int64_t y = x - k;
      const int64_t x_start = x;
      const int64_t y_start = y;
      if (x >= 0 && y >= 0) {
        while (x < N && y < M && equal(a0 + static_cast<size_t>(x), b0 + static_cast<size_t>(y))) {
          ++x;
          ++y;
        }
      }
      ws.vf[static_cast<size_t>(offset + k)] = x;

      if (odd) {
        const int64_t c = delta - k;
        if (c >= -(d - 1) && c <= (d - 1)) {
          const int64_t u = ws.vb[static_cast<size_t>(offset + c)];
          if (u >= 0 && x >= 0 && y >= 0 && x_start <= N && y_start <= M && x <= N && y <= M && x + u >= N) {
            mid_x0 = static_cast<size_t>(std::clamp<int64_t>(x_start, 0, N));
            mid_y0 = static_cast<size_t>(std::clamp<int64_t>(y_start, 0, M));
            mid_x1 = static_cast<size_t>(std::clamp<int64_t>(x, 0, N));
            mid_y1 = static_cast<size_t>(std::clamp<int64_t>(y, 0, M));
            found = true;
            break;
          }
        }
      }
    }

    if (found) break;

    // Backward search step (symmetric coordinates u = N - x, v = M - y).
    for (int64_t c = -d; c <= d; c += 2) {
      int64_t u = 0;
      if (c == -d || (c != d && ws.vb[static_cast<size_t>(offset + c - 1)] <
                                    ws.vb[static_cast<size_t>(offset + c + 1)])) {
        u = ws.vb[static_cast<size_t>(offset + c + 1)];
      } else {
        u = ws.vb[static_cast<size_t>(offset + c - 1)] + 1;
      }
      int64_t v = u - c;
      const int64_t u_start = u;
      const int64_t v_start = v;
      if (u >= 0 && v >= 0) {
        while (u < N && v < M &&
               equal(a0 + static_cast<size_t>(N - 1 - u), b0 + static_cast<size_t>(M - 1 - v))) {
          ++u;
          ++v;
        }
      }
      ws.vb[static_cast<size_t>(offset + c)] = u;

      if (!odd) {
        const int64_t k = delta - c;
        if (k >= -d && k <= d) {
          const int64_t fx = ws.vf[static_cast<size_t>(offset + k)];
          if (fx >= 0 && u >= 0 && v >= 0 && u <= N && v <= M && u_start <= N && v_start <= M && fx + u >= N) {
            mid_x0 = static_cast<size_t>(std::clamp<int64_t>(N - u, 0, N));
            mid_y0 = static_cast<size_t>(std::clamp<int64_t>(M - v, 0, M));
            mid_x1 = static_cast<size_t>(std::clamp<int64_t>(N - u_start, 0, N));
            mid_y1 = static_cast<size_t>(std::clamp<int64_t>(M - v_start, 0, M));
            found = true;
            break;
          }
        }
      }
    }
  }

  // Defensive fallback if max_d cap hit or no progress made.
  const bool left_smaller = (mid_x0 + mid_y0) < (n + m);
  const bool right_smaller = ((n - mid_x1) + (m - mid_y1)) < (n + m);
  if (!found || !left_smaller || !right_smaller) {
    for (size_t i = a0; i < a1; ++i) a_changed[i] = 1;
    for (size_t j = b0; j < b1; ++j) b_changed[j] = 1;
    return;
  }

  myersDiffRange(a0, a0 + mid_x0, b0, b0 + mid_y0, equal, a_changed, b_changed, ws);
  myersDiffRange(a0 + mid_x1, a1, b0 + mid_y1, b1, equal, a_changed, b_changed, ws);
}

/// Histogram diff (Git-style low-frequency anchor LCS with Myers fallback).
void histogramDiffRange(size_t a0, size_t a1, size_t b0, size_t b1,
                        const Vector<LineSlice>& a_lines,
                        const Vector<LineSlice>& b_lines,
                        const DiffCompareOptions& options,
                        Vector<uint8_t>& a_changed,
                        Vector<uint8_t>& b_changed,
                        MyersWorkspace& ws,
                        size_t depth) {
  auto equal = [&](size_t i, size_t j) noexcept {
    return linesEqual(a_lines[i], b_lines[j], options);
  };

  while (a0 < a1 && b0 < b1 && equal(a0, b0)) {
    ++a0;
    ++b0;
  }
  while (a1 > a0 && b1 > b0 && equal(a1 - 1, b1 - 1)) {
    --a1;
    --b1;
  }

  const size_t n = a1 - a0;
  const size_t m = b1 - b0;
  if (n == 0) {
    for (size_t j = b0; j < b1; ++j) b_changed[j] = 1;
    return;
  }
  if (m == 0) {
    for (size_t i = a0; i < a1; ++i) a_changed[i] = 1;
    return;
  }
  if (depth >= kMaxHistogramDepth || n < 4 || m < 4) {
    myersDiffRange(a0, a1, b0, b1, equal, a_changed, b_changed, ws);
    return;
  }

  // Build hash bucket chains over a_lines[a0..a1).
  struct Bucket {
    uint32_t count = 0;
    Vector<size_t> positions;
  };
  HashMap<uint64_t, Bucket> buckets;
  buckets.reserve(n);
  for (size_t i = a0; i < a1; ++i) {
    auto& bucket = buckets[a_lines[i].hash];
    ++bucket.count;
    if (bucket.count <= kMaxHistogramOccurrences) {
      bucket.positions.push_back(i);
    } else {
      bucket.positions.clear();
    }
  }

  // Scan b_lines[b0..b1) for the best low-occurrence longest common region.
  bool has_anchor = false;
  uint32_t best_count = kMaxHistogramOccurrences + 1;
  size_t best_len = 0;
  size_t best_a_start = 0;
  size_t best_b_start = 0;

  for (size_t b = b0; b < b1;) {
    const auto it = buckets.find(b_lines[b].hash);
    if (it == buckets.end() || it->second.count > kMaxHistogramOccurrences) {
      ++b;
      continue;
    }

    size_t next_b = b + 1;
    for (size_t a_pos : it->second.positions) {
      if (!equal(a_pos, b)) continue;

      size_t as = a_pos;
      size_t bs = b;
      while (as > a0 && bs > b0 && equal(as - 1, bs - 1)) {
        --as;
        --bs;
      }

      size_t ae = a_pos + 1;
      size_t be = b + 1;
      while (ae < a1 && be < b1 && equal(ae, be)) {
        ++ae;
        ++be;
      }

      if (be > next_b) next_b = be;

      const size_t region_len = ae - as;
      // Track minimum occurrence count within the matched region.
      uint32_t region_min_count = it->second.count;
      for (size_t k = as; k < ae; ++k) {
        const auto kit = buckets.find(a_lines[k].hash);
        if (kit != buckets.end() && kit->second.count < region_min_count) {
          region_min_count = kit->second.count;
        }
      }

      if (!has_anchor || region_min_count < best_count ||
          (region_min_count == best_count && region_len > best_len)) {
        has_anchor = true;
        best_count = region_min_count;
        best_len = region_len;
        best_a_start = as;
        best_b_start = bs;
      }
    }
    b = next_b;
  }

  if (!has_anchor) {
    myersDiffRange(a0, a1, b0, b1, equal, a_changed, b_changed, ws);
    return;
  }

  histogramDiffRange(a0, best_a_start, b0, best_b_start, a_lines, b_lines, options, a_changed, b_changed, ws,
                     depth + 1);
  histogramDiffRange(best_a_start + best_len, a1, best_b_start + best_len, b1, a_lines, b_lines, options, a_changed,
                     b_changed, ws, depth + 1);
}

/// Scores a split boundary between line `idx - 1` and `idx` (higher = nicer visual break, inspired by Git).
int boundaryScore(const Vector<LineSlice>& lines, size_t idx) noexcept {
  const size_t total = lines.size();
  if (idx == 0 || idx >= total) return 200;

  const bool prev_blank = lines[idx - 1].blank;
  const bool next_blank = lines[idx].blank;
  int score = 0;
  if (prev_blank && !next_blank) {
    score += 120;  // Right after a blank line, before a new block.
  } else if (!prev_blank && next_blank) {
    score += 60;   // Right before a trailing blank line.
  } else if (prev_blank && next_blank) {
    score += 90;
  }

  const uint32_t effective_indent = next_blank ? lines[idx - 1].indent : lines[idx].indent;
  score -= static_cast<int>(std::min<uint32_t>(effective_indent, 64));
  return score;
}

/// Shifts contiguous changed runs within one side to align with cleaner blank/indent boundaries.
void shiftChangedBoundaries(const Vector<LineSlice>& lines,
                            const DiffCompareOptions& options,
                            Vector<uint8_t>& changed,
                            const Vector<uint8_t>& other_changed) {
  // Only shift pure insert/delete groups that have no adjacent counterpart on the other side.
  const size_t total = lines.size();
  size_t i = 0;
  size_t other_cursor = 0;
  const size_t other_total = other_changed.size();

  while (i < total) {
    if (!changed[i]) {
      // Advance matching unchanged line on other side.
      while (other_cursor < other_total && other_changed[other_cursor]) ++other_cursor;
      if (other_cursor < other_total) ++other_cursor;
      ++i;
      continue;
    }

    const size_t run_start = i;
    while (i < total && changed[i]) ++i;
    const size_t run_end = i;

    // Check if the other side also has a changed run right here (Modify hunk -> do not shift).
    const bool other_has_change = other_cursor < other_total && other_changed[other_cursor];
    if (other_has_change) {
      while (other_cursor < other_total && other_changed[other_cursor]) ++other_cursor;
      continue;
    }

    // Find earliest and latest equivalent positions for this pure run.
    size_t earliest = run_start;
    while (earliest > 0 && !changed[earliest - 1] &&
           linesEqual(lines[earliest - 1], lines[earliest + (run_end - run_start) - 1], options)) {
      --earliest;
    }
    const size_t run_len = run_end - run_start;
    size_t latest = run_start;
    while (latest + run_len < total && !changed[latest + run_len] &&
           linesEqual(lines[latest], lines[latest + run_len], options)) {
      ++latest;
    }

    if (earliest < latest) {
      // Prefer the cleanest split boundary (preferring later position on ties, like Git).
      size_t best_start = run_start;
      int best_score = boundaryScore(lines, run_start) + boundaryScore(lines, run_end);
      for (size_t cand = earliest; cand <= latest; ++cand) {
        const int cand_score = boundaryScore(lines, cand) + boundaryScore(lines, cand + run_len);
        if (cand_score >= best_score) {
          best_score = cand_score;
          best_start = cand;
        }
      }
      if (best_start != run_start) {
        for (size_t k = run_start; k < run_end; ++k) changed[k] = 0;
        for (size_t k = best_start; k < best_start + run_len; ++k) changed[k] = 1;
        i = std::max(i, best_start + run_len);
      }
    }
  }
}

struct InlineToken {
  size_t col = 0;
  size_t len = 0;
  uint64_t hash = 0;
};

enum class CharCategory : uint8_t {
  WORD = 0,
  SPACE = 1,
  PUNCT = 2,
};

CharCategory classifyUtf16(U16Char ch) noexcept {
  if (ch == CHAR16(' ') || ch == CHAR16('\t')) return CharCategory::SPACE;
  if ((ch >= CHAR16('a') && ch <= CHAR16('z')) || (ch >= CHAR16('A') && ch <= CHAR16('Z')) ||
      (ch >= CHAR16('0') && ch <= CHAR16('9')) || ch == CHAR16('_') || static_cast<uint16_t>(ch) >= 0x80u) {
    return CharCategory::WORD;
  }
  return CharCategory::PUNCT;
}

uint64_t hashU16Span(const U16String& text, size_t col, size_t len) noexcept {
  uint64_t h = kFnvOffsetBasis;
  for (size_t i = 0; i < len; ++i) {
    const uint16_t cu = static_cast<uint16_t>(text[col + i]);
    h ^= static_cast<uint64_t>(cu & 0xFFu);
    h *= kFnvPrime;
    h ^= static_cast<uint64_t>(cu >> 8);
    h *= kFnvPrime;
  }
  return h;
}

Vector<InlineToken> tokenizeLineU16(const U16String& text, DiffInlineGranularity granularity) {
  Vector<InlineToken> tokens;
  const size_t n = text.size();
  if (n == 0) return tokens;

  if (granularity == DiffInlineGranularity::Character) {
    tokens.reserve(n);
    for (size_t i = 0; i < n;) {
      size_t step = 1;
      if (i + 1 < n && text[i] >= 0xD800 && text[i] <= 0xDBFF && text[i + 1] >= 0xDC00 && text[i + 1] <= 0xDFFF) {
        step = 2;
      }
      tokens.push_back({i, step, hashU16Span(text, i, step)});
      i += step;
    }
    return tokens;
  }

  // Word granularity: group contiguous WORD chars or SPACE chars; keep each PUNCT char separate.
  tokens.reserve(std::min<size_t>(n, 128));
  size_t i = 0;
  while (i < n) {
    const size_t start = i;
    const CharCategory cat = classifyUtf16(text[i]);
    if (cat == CharCategory::PUNCT) {
      ++i;
    } else {
      ++i;
      while (i < n && classifyUtf16(text[i]) == cat) {
        ++i;
      }
    }
    const size_t len = i - start;
    tokens.push_back({start, len, hashU16Span(text, start, len)});
  }
  return tokens;
}

bool tokensEqual(const U16String& a_text, const InlineToken& a_tok,
                 const U16String& b_text, const InlineToken& b_tok) noexcept {
  if (a_tok.hash != b_tok.hash || a_tok.len != b_tok.len) return false;
  return std::char_traits<U16Char>::compare(a_text.data() + a_tok.col, b_text.data() + b_tok.col, a_tok.len) == 0;
}

void computePairInlineSpans(std::string_view old_utf8,
                            std::string_view new_utf8,
                            size_t old_line_offset,
                            size_t new_line_offset,
                            const DiffCompareOptions& options,
                            MyersWorkspace& ws,
                            std::vector<DiffInlineSpan>& out_old_spans,
                            std::vector<DiffInlineSpan>& out_new_spans) {
  if (old_utf8.empty() && new_utf8.empty()) return;

  U16String old_u16;
  U16String new_u16;
  StrUtil::convertUTF8ToUTF16(U8String(old_utf8), old_u16);
  StrUtil::convertUTF8ToUTF16(U8String(new_utf8), new_u16);

  if (old_u16.size() > options.max_inline_diff_line_length ||
      new_u16.size() > options.max_inline_diff_line_length) {
    return;
  }

  const Vector<InlineToken> old_tokens = tokenizeLineU16(old_u16, options.inline_granularity);
  const Vector<InlineToken> new_tokens = tokenizeLineU16(new_u16, options.inline_granularity);
  if (old_tokens.size() > kMaxInlineTokens || new_tokens.size() > kMaxInlineTokens) {
    return;
  }

  Vector<uint8_t> old_changed(old_tokens.size(), 0);
  Vector<uint8_t> new_changed(new_tokens.size(), 0);

  auto equal = [&](size_t i, size_t j) noexcept {
    return tokensEqual(old_u16, old_tokens[i], new_u16, new_tokens[j]);
  };
  myersDiffRange(0, old_tokens.size(), 0, new_tokens.size(), equal, old_changed, new_changed, ws);

  // Measure unchanged non-whitespace character ratio; skip noisy confetti if < 20% similar.
  size_t unchanged_chars = 0;
  size_t total_chars = 0;
  for (size_t i = 0; i < old_tokens.size(); ++i) {
    if (classifyUtf16(old_u16[old_tokens[i].col]) == CharCategory::SPACE) continue;
    total_chars += old_tokens[i].len;
    if (!old_changed[i]) unchanged_chars += old_tokens[i].len;
  }
  for (size_t j = 0; j < new_tokens.size(); ++j) {
    if (classifyUtf16(new_u16[new_tokens[j].col]) == CharCategory::SPACE) continue;
    total_chars += new_tokens[j].len;
    if (!new_changed[j]) unchanged_chars += new_tokens[j].len;
  }
  if (total_chars > 0 && unchanged_chars * 5 < total_chars) {
    return;
  }

  auto emit_spans = [](const Vector<InlineToken>& tokens, const Vector<uint8_t>& changed,
                       size_t line_offset, std::vector<DiffInlineSpan>& dest) {
    size_t i = 0;
    while (i < tokens.size()) {
      if (!changed[i]) {
        ++i;
        continue;
      }
      const size_t col_start = tokens[i].col;
      size_t col_end = tokens[i].col + tokens[i].len;
      ++i;
      while (i < tokens.size() && changed[i]) {
        col_end = tokens[i].col + tokens[i].len;
        ++i;
      }
      if (col_end > col_start) {
        dest.push_back({line_offset, col_start, col_end - col_start});
      }
    }
  };

  emit_spans(old_tokens, old_changed, old_line_offset, out_old_spans);
  emit_spans(new_tokens, new_changed, new_line_offset, out_new_spans);
}

void computeHunkInlineChanges(DiffHunk& hunk,
                              const Vector<LineSlice>& old_lines,
                              const Vector<LineSlice>& new_lines,
                              const DiffCompareOptions& options,
                              MyersWorkspace& ws) {
  if (!options.compute_inline_changes || hunk.type != DiffChangeType::Modify) return;
  const size_t pair_count = std::min(hunk.original_range.line_count, hunk.modified_range.line_count);
  // Bound inline diff work on giant modified hunks.
  constexpr size_t kMaxInlineLinesPerHunk = 256;
  if (pair_count == 0 || pair_count > kMaxInlineLinesPerHunk) return;

  for (size_t offset = 0; offset < pair_count; ++offset) {
    const std::string_view old_text = old_lines[hunk.original_range.start_line + offset].content;
    const std::string_view new_text = new_lines[hunk.modified_range.start_line + offset].content;
    computePairInlineSpans(old_text, new_text, offset, offset, options, ws,
                           hunk.original_inline_spans, hunk.modified_inline_spans);
  }
}

DiffResult computeDiffFromSlices(const Vector<LineSlice>& old_lines,
                                 const Vector<LineSlice>& new_lines,
                                 const DiffCompareOptions& options) {
  DiffResult result;
  result.original_line_count = old_lines.size();
  result.modified_line_count = new_lines.size();
  if (old_lines.empty() && new_lines.empty()) return result;

  Vector<uint8_t> old_changed(old_lines.size(), 0);
  Vector<uint8_t> new_changed(new_lines.size(), 0);
  MyersWorkspace ws;

  if (options.algorithm == DiffAlgorithm::Myers) {
    auto equal = [&](size_t i, size_t j) noexcept {
      return linesEqual(old_lines[i], new_lines[j], options);
    };
    myersDiffRange(0, old_lines.size(), 0, new_lines.size(), equal, old_changed, new_changed, ws);
  } else {
    histogramDiffRange(0, old_lines.size(), 0, new_lines.size(), old_lines, new_lines, options,
                       old_changed, new_changed, ws, 0);
  }

  // Smooth pure insert/delete boundaries using indent heuristic.
  shiftChangedBoundaries(old_lines, options, old_changed, new_changed);
  shiftChangedBoundaries(new_lines, options, new_changed, old_changed);

  // Coalesce changed flags into ordered DiffHunk entries.
  size_t i = 0;
  size_t j = 0;
  const size_t n = old_lines.size();
  const size_t m = new_lines.size();

  while (i < n || j < m) {
    if (i < n && j < m && !old_changed[i] && !new_changed[j]) {
      ++i;
      ++j;
      continue;
    }

    const size_t old_start = i;
    const size_t new_start = j;
    while (i < n && old_changed[i]) ++i;
    while (j < m && new_changed[j]) ++j;

    const size_t old_count = i - old_start;
    const size_t new_count = j - new_start;
    if (old_count == 0 && new_count == 0) {
      // Defensive guard against mismatched counts (cannot occur on valid LCS).
      if (i < n) ++i;
      if (j < m) ++j;
      continue;
    }

    DiffHunk hunk;
    hunk.index = result.hunks.size();
    hunk.original_range = {old_start, old_count};
    hunk.modified_range = {new_start, new_count};
    if (old_count == 0) {
      hunk.type = DiffChangeType::Insert;
      result.stats.added_lines += new_count;
    } else if (new_count == 0) {
      hunk.type = DiffChangeType::Delete;
      result.stats.deleted_lines += old_count;
    } else {
      hunk.type = DiffChangeType::Modify;
      const size_t paired = std::min(old_count, new_count);
      result.stats.modified_lines += paired;
      if (new_count > old_count) {
        result.stats.added_lines += (new_count - old_count);
      } else if (old_count > new_count) {
        result.stats.deleted_lines += (old_count - new_count);
      }
      computeHunkInlineChanges(hunk, old_lines, new_lines, options, ws);
    }

    result.hunks.push_back(std::move(hunk));
  }

  result.stats.hunk_count = result.hunks.size();
  return result;
}

U8String detectDominantLineEnding(DocumentStorage& doc) {
  const auto& lines = doc.getLogicalLines();
  for (const auto& line : lines) {
    if (line.line_ending == LineEnding::CRLF) return "\r\n";
    if (line.line_ending == LineEnding::LF) return "\n";
    if (line.line_ending == LineEnding::CR) return "\r";
  }
  return "\n";
}

U8String joinLines(const Vector<U8String>& lines, const U8String& eol) {
  U8String out;
  size_t total = 0;
  for (size_t i = 0; i < lines.size(); ++i) {
    total += lines[i].size();
    if (i + 1 < lines.size()) total += eol.size();
  }
  out.reserve(total);
  for (size_t i = 0; i < lines.size(); ++i) {
    if (i > 0) out.append(eol);
    out.append(lines[i]);
  }
  return out;
}

}  // namespace

std::optional<std::size_t> DiffResult::FindHunkAtOriginalLine(std::size_t line) const {
  for (const auto& hunk : hunks) {
    if (hunk.original_range.line_count > 0) {
      if (line >= hunk.original_range.start_line && line < hunk.original_range.EndLine()) {
        return hunk.index;
      }
    } else if (line == hunk.original_range.start_line) {
      return hunk.index;
    }
  }
  return std::nullopt;
}

std::optional<std::size_t> DiffResult::FindHunkAtModifiedLine(std::size_t line) const {
  for (const auto& hunk : hunks) {
    if (hunk.modified_range.line_count > 0) {
      if (line >= hunk.modified_range.start_line && line < hunk.modified_range.EndLine()) {
        return hunk.index;
      }
    } else if (line == hunk.modified_range.start_line) {
      return hunk.index;
    }
  }
  return std::nullopt;
}

std::optional<std::size_t> DiffResult::NextHunkIndex(std::size_t modified_line, bool wrap) const {
  if (hunks.empty()) return std::nullopt;
  for (const auto& hunk : hunks) {
    if (hunk.modified_range.start_line > modified_line) {
      return hunk.index;
    }
  }
  return wrap ? std::optional<std::size_t>(0) : std::nullopt;
}

std::optional<std::size_t> DiffResult::PreviousHunkIndex(std::size_t modified_line, bool wrap) const {
  if (hunks.empty()) return std::nullopt;
  for (size_t idx = hunks.size(); idx-- > 0;) {
    const auto& hunk = hunks[idx];
    const size_t end_line = hunk.modified_range.line_count > 0
        ? hunk.modified_range.EndLine() - 1
        : hunk.modified_range.start_line;
    if (end_line < modified_line) {
      return hunk.index;
    }
  }
  return wrap ? std::optional<std::size_t>(hunks.size() - 1) : std::nullopt;
}

std::vector<DiffCollapsedRegion> DiffResult::ComputeUnchangedRegions(
    std::size_t context_lines, std::size_t min_collapse_lines) const {
  std::vector<DiffCollapsedRegion> regions;
  if (min_collapse_lines == 0) return regions;

  if (hunks.empty()) {
    const size_t common = std::min(original_line_count, modified_line_count);
    if (common >= min_collapse_lines + context_lines) {
      const size_t start = context_lines;
      const size_t count = common - start;
      if (count >= min_collapse_lines) {
        regions.push_back({0, {start, count}, {start, count}});
      }
    }
    return regions;
  }

  size_t orig_cursor = 0;
  size_t mod_cursor = 0;
  for (size_t h = 0; h <= hunks.size(); ++h) {
    const bool is_first = (h == 0);
    const bool is_last = (h == hunks.size());
    const size_t orig_gap_end = is_last ? original_line_count : hunks[h].original_range.start_line;
    const size_t mod_gap_end = is_last ? modified_line_count : hunks[h].modified_range.start_line;

    const size_t orig_gap = orig_gap_end > orig_cursor ? orig_gap_end - orig_cursor : 0;
    const size_t mod_gap = mod_gap_end > mod_cursor ? mod_gap_end - mod_cursor : 0;
    const size_t gap = std::min(orig_gap, mod_gap);

    const size_t top_keep = is_first ? 0 : context_lines;
    const size_t bottom_keep = is_last ? 0 : context_lines;
    if (gap > top_keep + bottom_keep) {
      const size_t hide_count = gap - top_keep - bottom_keep;
      if (hide_count >= min_collapse_lines) {
        regions.push_back({
            regions.size(),
            {orig_cursor + top_keep, hide_count},
            {mod_cursor + top_keep, hide_count},
        });
      }
    }

    if (!is_last) {
      orig_cursor = hunks[h].original_range.EndLine();
      mod_cursor = hunks[h].modified_range.EndLine();
    }
  }
  return regions;
}

DiffResult ComputeDiff(std::string_view original_text, std::string_view modified_text,
                       const DiffCompareOptions& options) {
  const Vector<LineSlice> old_lines = splitLineSlices(original_text, options);
  const Vector<LineSlice> new_lines = splitLineSlices(modified_text, options);
  return computeDiffFromSlices(old_lines, new_lines, options);
}

Vector<U8String> splitDiffLinesUtf8(std::string_view text) {
  Vector<U8String> lines;
  lines.reserve(std::max<size_t>(1, text.size() / 40 + 1));
  size_t start = 0;
  for (size_t i = 0; i < text.size(); ++i) {
    if (text[i] == '\r') {
      lines.emplace_back(text.substr(start, i - start));
      if (i + 1 < text.size() && text[i + 1] == '\n') ++i;
      start = i + 1;
    } else if (text[i] == '\n') {
      lines.emplace_back(text.substr(start, i - start));
      start = i + 1;
    }
  }
  lines.emplace_back(text.substr(start));
  return lines;
}

Vector<U8String> extractDocumentLinesUtf8(DocumentStorage& document) {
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

DiffResult computeDocumentDiff(std::string_view original_text, DocumentStorage& document,
                               const DiffCompareOptions& options) {
  const U8String modified_text = document.getU8Text();
  return ComputeDiff(original_text, modified_text, options);
}

EditorDiffPresentation buildUnifiedDiffPresentation(
    const DiffResult& diff,
    const Vector<U8String>& original_lines,
    size_t modified_line_count,
    const InlineDiffOptions& options,
    const HashSet<size_t>& expanded_region_ids,
    const HashMap<size_t, Vector<StyleSpan>>& original_syntax_spans) {
  EditorDiffPresentation pres;
  pres.active = true;
  pres.unified_mode = true;
  pres.show_dual_line_numbers = options.show_dual_line_numbers;
  pres.show_gutter_markers = options.show_gutter_markers;
  pres.show_overview_markers = options.show_overview_markers;
  pres.diff_result = diff;
  pres.original_lines = original_lines;

  // Populate secondary (1-based original) line numbers for unchanged lines and hunk mappings.
  size_t orig_cursor = 0;
  size_t mod_cursor = 0;
  for (const auto& hunk : diff.hunks) {
    const size_t unchanged_len =
        std::min(hunk.original_range.start_line - orig_cursor, hunk.modified_range.start_line - mod_cursor);
    if (options.show_dual_line_numbers) {
      for (size_t k = 0; k < unchanged_len; ++k) {
        pres.secondary_line_numbers[mod_cursor + k] = static_cast<int32_t>(orig_cursor + k + 1);
      }
    }

    // Emit removed/original lines for Delete and Modify hunks.
    if (hunk.original_range.line_count > 0) {
      HashMap<size_t, Vector<DiffInlineSpan>> orig_inline_by_offset;
      if (options.show_inline_changes) {
        for (const auto& span : hunk.original_inline_spans) {
          orig_inline_by_offset[span.line_offset].push_back(span);
        }
      }

      const bool after_eof = (hunk.modified_range.start_line >= modified_line_count) ||
                             (modified_line_count == 0);
      Vector<DiffRemovedLineEntry>& target_bucket = after_eof
          ? pres.removed_after_last_line
          : pres.removed_before_line[hunk.modified_range.start_line];

      for (size_t offset = 0; offset < hunk.original_range.line_count; ++offset) {
        const size_t orig_line = hunk.original_range.start_line + offset;
        DiffRemovedLineEntry entry;
        entry.original_line = orig_line;
        entry.hunk_index = hunk.index;
        if (orig_line < original_lines.size()) {
          entry.text = original_lines[orig_line];
        }
        if (const auto it = orig_inline_by_offset.find(offset); it != orig_inline_by_offset.end()) {
          entry.inline_spans = it->second;
        }
        if (const auto sit = original_syntax_spans.find(orig_line); sit != original_syntax_spans.end()) {
          entry.syntax_spans = sit->second;
        }
        target_bucket.push_back(std::move(entry));
      }
    }

    // Mark added / modified lines on the modified document.
    if (hunk.modified_range.line_count > 0) {
      const DiffLineStatus status =
          (hunk.type == DiffChangeType::Modify) ? DiffLineStatus::MODIFIED : DiffLineStatus::ADDED;
      for (size_t offset = 0; offset < hunk.modified_range.line_count; ++offset) {
        const size_t mod_line = hunk.modified_range.start_line + offset;
        pres.line_status[mod_line] = status;
        pres.line_hunk_index[mod_line] = hunk.index;
        if (options.show_dual_line_numbers) {
          pres.secondary_line_numbers[mod_line] = -1;
        }
      }
      if (options.show_inline_changes) {
        for (const auto& span : hunk.modified_inline_spans) {
          const size_t mod_line = hunk.modified_range.start_line + span.line_offset;
          pres.inline_word_spans[mod_line].push_back({span.column, span.length, status});
        }
      }
    }

    // Overview marker entry.
    if (options.show_overview_markers) {
      const size_t anchor_line = modified_line_count > 0
          ? std::min(hunk.modified_range.start_line, modified_line_count - 1)
          : 0;
      pres.overview_entries.push_back({
          anchor_line,
          std::max<size_t>(1, hunk.modified_range.line_count),
          hunk.type,
      });
    }

    orig_cursor = hunk.original_range.EndLine();
    mod_cursor = hunk.modified_range.EndLine();
  }

  // Remaining trailing unchanged lines.
  if (options.show_dual_line_numbers) {
    const size_t tail_len =
        std::min(diff.original_line_count > orig_cursor ? diff.original_line_count - orig_cursor : 0,
                 modified_line_count > mod_cursor ? modified_line_count - mod_cursor : 0);
    for (size_t k = 0; k < tail_len; ++k) {
      pres.secondary_line_numbers[mod_cursor + k] = static_cast<int32_t>(orig_cursor + k + 1);
    }
  }

  // Optional collapsed unchanged regions.
  if (options.collapse_unchanged_regions) {
    const auto regions = diff.ComputeUnchangedRegions(options.unchanged_context_lines, options.min_collapse_lines);
    for (const auto& region : regions) {
      if (expanded_region_ids.contains(region.id)) continue;
      if (region.modified_range.line_count == 0) continue;
      const size_t start = region.modified_range.start_line;
      const size_t end = region.modified_range.EndLine() - 1;
      if (end >= modified_line_count) continue;
      DiffCollapsedBanner banner{region.id, start, end, region.modified_range.line_count};
      pres.collapsed_at_line[start] = banner;
      pres.collapsed_banners.push_back(banner);
    }
  }

  return pres;
}

EditorDiffPresentation buildSideBySidePanePresentation(
    const DiffResult& diff,
    bool is_original_side,
    bool show_inline_changes,
    bool show_gutter_markers,
    bool show_overview_markers,
    bool aligned_spacers,
    bool collapse_unchanged_regions,
    size_t unchanged_context_lines,
    size_t min_collapse_lines,
    const HashSet<size_t>& expanded_region_ids) {
  EditorDiffPresentation pres;
  pres.active = true;
  pres.unified_mode = false;
  pres.show_dual_line_numbers = false;
  pres.show_gutter_markers = show_gutter_markers;
  pres.show_overview_markers = show_overview_markers;
  pres.diff_result = diff;

  const size_t my_total = is_original_side ? diff.original_line_count : diff.modified_line_count;

  for (const auto& hunk : diff.hunks) {
    const DiffLineRange& my_range = is_original_side ? hunk.original_range : hunk.modified_range;
    const DiffLineRange& other_range = is_original_side ? hunk.modified_range : hunk.original_range;
    const auto& my_inline = is_original_side ? hunk.original_inline_spans : hunk.modified_inline_spans;

    DiffLineStatus status = DiffLineStatus::MODIFIED;
    if (hunk.type == DiffChangeType::Insert) {
      status = DiffLineStatus::ADDED;
    } else if (hunk.type == DiffChangeType::Delete) {
      status = DiffLineStatus::REMOVED;
    }

    for (size_t offset = 0; offset < my_range.line_count; ++offset) {
      const size_t line = my_range.start_line + offset;
      pres.line_status[line] = status;
      pres.line_hunk_index[line] = hunk.index;
    }

    if (show_inline_changes && !my_inline.empty()) {
      for (const auto& span : my_inline) {
        const size_t line = my_range.start_line + span.line_offset;
        pres.inline_word_spans[line].push_back({span.column, span.length, status});
      }
    }

    if (aligned_spacers && other_range.line_count > my_range.line_count) {
      const size_t extra = other_range.line_count - my_range.line_count;
      const size_t anchor = my_range.EndLine();
      if (anchor >= my_total || my_total == 0) {
        pres.spacers_after_last_line += extra;
      } else {
        pres.spacers_before_line[anchor] += extra;
      }
    }

    if (show_overview_markers) {
      const size_t anchor_line = my_total > 0 ? std::min(my_range.start_line, my_total - 1) : 0;
      pres.overview_entries.push_back({
          anchor_line,
          std::max<size_t>(1, my_range.line_count),
          hunk.type,
      });
    }
  }

  if (collapse_unchanged_regions) {
    const auto regions = diff.ComputeUnchangedRegions(unchanged_context_lines, min_collapse_lines);
    for (const auto& region : regions) {
      if (expanded_region_ids.contains(region.id)) continue;
      const DiffLineRange& my_range = is_original_side ? region.original_range : region.modified_range;
      if (my_range.line_count == 0) continue;
      const size_t start = my_range.start_line;
      const size_t end = my_range.EndLine() - 1;
      if (end >= my_total) continue;
      DiffCollapsedBanner banner{region.id, start, end, my_range.line_count};
      pres.collapsed_at_line[start] = banner;
      pres.collapsed_banners.push_back(banner);
    }
  }

  return pres;
}

TextEdit buildHunkReplacementEdit(DocumentStorage& target_doc,
                                  const DiffLineRange& target_range,
                                  const Vector<U8String>& replacement_lines) {
  const size_t total = target_doc.getLineCount();
  if (total == 0) {
    return {{{0, 0}, {0, 0}}, joinLines(replacement_lines, "\n")};
  }

  const U8String eol = detectDominantLineEnding(target_doc);
  const size_t start = std::min(target_range.start_line, total);
  const size_t count = std::min(target_range.line_count, total - start);
  const size_t end = start + count;

  auto line_len = [&](size_t line) -> size_t {
    return target_doc.getLineU16TextRef(line).size();
  };

  if (count > 0 && !replacement_lines.empty()) {
    // Case 1: Replace [start, end) line contents while keeping surrounding line breaks.
    return {{{start, 0}, {end - 1, line_len(end - 1)}}, joinLines(replacement_lines, eol)};
  }

  if (count > 0 && replacement_lines.empty()) {
    // Case 2: Delete [start, end).
    if (end < total) {
      return {{{start, 0}, {end, 0}}, {}};
    }
    if (start > 0) {
      return {{{start - 1, line_len(start - 1)}, {end - 1, line_len(end - 1)}}, {}};
    }
    return {{{0, 0}, {total - 1, line_len(total - 1)}}, {}};
  }

  if (count == 0 && !replacement_lines.empty()) {
    // Case 3: Insert replacement_lines at anchor `start`.
    if (start < total) {
      U8String text = joinLines(replacement_lines, eol);
      text.append(eol);
      return {{{start, 0}, {start, 0}}, std::move(text)};
    }
    U8String text = eol;
    text.append(joinLines(replacement_lines, eol));
    const size_t last = total - 1;
    return {{{last, line_len(last)}, {last, line_len(last)}}, std::move(text)};
  }

  const size_t clamped = std::min(start, total - 1);
  return {{{clamped, 0}, {clamped, 0}}, {}};
}

}  // namespace huxerui::codeeditor
