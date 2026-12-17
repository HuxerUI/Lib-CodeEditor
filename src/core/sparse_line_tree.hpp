#pragma once

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace huxerui::codeeditor {

/// Sparse line-indexed B-Tree storing relative line gaps between populated entries.
/// Supports O(log M) lookup/insert/erase and O(log M) line-number shifting on document edits.
///
/// Relative-gap encoding invariant:
/// - The leftmost entry in the entire tree stores its absolute line index (`gap >= 0`).
/// - Every subsequent entry stores the strictly positive delta `line_i - line_{i-1} >= 1`.
/// - Each node stores `total_gap = sum(gaps in subtree)`, so a subtree starting after
///   `base` spans lines up to `base + node->total_gap`, and shifting all lines after a
///   position only requires adjusting a single gap along one root-to-leaf path.
template <typename T>
class SparseLineTree {
 public:
  static constexpr size_t kMaxLeafEntries = 32;
  static constexpr size_t kMinLeafEntries = 16;
  static constexpr size_t kMaxChildren = 32;
  static constexpr size_t kMinChildren = 16;

  SparseLineTree() = default;

  bool empty() const noexcept { return m_size_ == 0; }

  size_t size() const noexcept { return m_size_; }

  size_t maxLine() const noexcept { return m_root_ ? m_root_->total_gap : 0; }

  void clear() {
    m_root_.reset();
    m_size_ = 0;
  }

  const T* find(size_t line) const {
    if (!m_root_ || line > m_root_->total_gap) {
      return nullptr;
    }
    const Node* node = m_root_.get();
    size_t base = 0;
    while (!node->is_leaf) {
      bool descended = false;
      for (const auto& child : node->children) {
        if (line <= base + child->total_gap) {
          node = child.get();
          descended = true;
          break;
        }
        base += child->total_gap;
      }
      if (!descended) {
        return nullptr;
      }
    }
    size_t cur = base;
    for (const auto& entry : node->entries) {
      cur += entry.gap;
      if (cur == line) {
        return &entry.value;
      }
      if (cur > line) {
        return nullptr;
      }
    }
    return nullptr;
  }

  T* findMut(size_t line) {
    return const_cast<T*>(static_cast<const SparseLineTree*>(this)->find(line));
  }

  void set(size_t line, T value) {
    if (!m_root_) {
      m_root_ = std::make_unique<Node>(true);
      m_root_->entries.push_back({line, std::move(value)});
      m_root_->total_gap = line;
      m_root_->entry_count = 1;
      m_size_ = 1;
      return;
    }

    bool inserted = false;
    std::unique_ptr<Node> split_right;
    insertRec(m_root_.get(), line, 0, std::move(value), inserted, split_right);
    if (inserted) {
      ++m_size_;
    }
    if (split_right) {
      auto new_root = std::make_unique<Node>(false);
      new_root->total_gap = m_root_->total_gap + split_right->total_gap;
      new_root->entry_count = m_root_->entry_count + split_right->entry_count;
      new_root->children.reserve(kMaxChildren + 1);
      new_root->children.push_back(std::move(m_root_));
      new_root->children.push_back(std::move(split_right));
      m_root_ = std::move(new_root);
    }
  }

  bool erase(size_t line) {
    if (!m_root_ || line > m_root_->total_gap) {
      return false;
    }
    bool erased = false;
    size_t carry_gap = 0;
    eraseRec(m_root_.get(), line, 0, erased, carry_gap);
    if (!erased) {
      return false;
    }
    --m_size_;
    if (m_size_ == 0) {
      m_root_.reset();
      return true;
    }
    while (m_root_ && !m_root_->is_leaf && m_root_->children.size() == 1) {
      m_root_ = std::move(m_root_->children[0]);
    }
    return true;
  }

  /// Erases all entries with first_line <= line <= last_line (inclusive).
  void eraseRange(size_t first_line, size_t last_line) {
    if (!m_root_ || first_line > last_line || first_line > m_root_->total_gap) {
      return;
    }
    if (first_line == 0 && last_line >= m_root_->total_gap) {
      clear();
      return;
    }
    while (auto next = findFirstLineAtOrAfter(first_line)) {
      if (*next > last_line) {
        break;
      }
      erase(*next);
    }
  }

  /// Shifts all entries strictly after `after_line` by `line_delta`.
  /// Caller must ensure that if `line_delta < 0`, no entries remain in (after_line, after_line - line_delta].
  void shiftAfter(size_t after_line, int64_t line_delta) {
    if (!m_root_ || line_delta == 0 || after_line >= m_root_->total_gap) {
      return;
    }
    shiftAfterRec(m_root_.get(), after_line, 0, true, line_delta);
  }

  /// Convenience helper for line-level edits: erases (old_start_line, old_end_line] and shifts lines > old_start_line.
  void adjustLinesForEdit(size_t old_start_line, size_t old_end_line, int64_t line_delta) {
    if (!m_root_) {
      return;
    }
    if (old_end_line > old_start_line) {
      eraseRange(old_start_line + 1, old_end_line);
    }
    if (line_delta != 0) {
      shiftAfter(old_start_line, line_delta);
    }
  }

  std::optional<size_t> findFirstLineAtOrAfter(size_t min_line) const {
    if (!m_root_ || min_line > m_root_->total_gap) {
      return std::nullopt;
    }
    const Node* node = m_root_.get();
    size_t base = 0;
    while (!node->is_leaf) {
      bool found = false;
      for (const auto& child : node->children) {
        if (base + child->total_gap >= min_line) {
          node = child.get();
          found = true;
          break;
        }
        base += child->total_gap;
      }
      if (!found) {
        return std::nullopt;
      }
    }
    size_t cur = base;
    for (const auto& entry : node->entries) {
      cur += entry.gap;
      if (cur >= min_line) {
        return cur;
      }
    }
    return std::nullopt;
  }

  template <typename Fn>
  void forEach(Fn&& fn) const {
    if (!m_root_) {
      return;
    }
    size_t cur = 0;
    forEachRec(m_root_.get(), cur, fn);
  }

  template <typename Fn>
  void forEachInRange(size_t first_line, size_t last_line, Fn&& fn) const {
    if (!m_root_ || first_line > last_line || first_line > m_root_->total_gap) {
      return;
    }
    forEachInRangeRec(m_root_.get(), 0, first_line, last_line, fn);
  }

  /// Validates tree structural and aggregate invariants (intended for tests).
  bool verifyInvariants() const {
    if (!m_root_) {
      return m_size_ == 0;
    }
    size_t count = 0;
    size_t gap_sum = 0;
    bool seen_first = false;
    if (!verifyRec(m_root_.get(), true, count, gap_sum, seen_first)) {
      return false;
    }
    return count == m_size_ && gap_sum == m_root_->total_gap;
  }

 private:
  struct Entry {
    size_t gap{0};
    T value;
  };

  struct Node {
    bool is_leaf{true};
    size_t total_gap{0};
    size_t entry_count{0};
    std::vector<Entry> entries;
    std::vector<std::unique_ptr<Node>> children;

    explicit Node(bool leaf) : is_leaf(leaf) {
      if (leaf) {
        entries.reserve(kMaxLeafEntries + 1);
      } else {
        children.reserve(kMaxChildren + 1);
      }
    }
  };

  // Propagates a gap carry (from erasing the last entry of a left sibling) onto the first
  // entry of the immediately following subtree so all subsequent absolute line numbers stay unchanged.
  static void addGapToFirstEntry(Node* node, size_t delta) {
    while (!node->is_leaf) {
      node->total_gap += delta;
      node = node->children.front().get();
    }
    node->entries.front().gap += delta;
    node->total_gap += delta;
  }

  static void insertRec(Node* node, size_t line, size_t base, T&& value, bool& inserted,
                        std::unique_ptr<Node>& split_right) {
    if (node->is_leaf) {
      size_t cur = base;
      size_t idx = 0;
      for (; idx < node->entries.size(); ++idx) {
        const size_t next = cur + node->entries[idx].gap;
        if (next == line) {
          node->entries[idx].value = std::move(value);
          inserted = false;
          return;
        }
        if (next > line) {
          const size_t new_gap = line - cur;
          node->entries[idx].gap = next - line;
          node->entries.insert(node->entries.begin() + static_cast<std::ptrdiff_t>(idx),
                               Entry{new_gap, std::move(value)});
          node->entry_count += 1;
          inserted = true;
          break;
        }
        cur = next;
      }
      if (!inserted) {
        const size_t append_gap = line - cur;
        node->entries.push_back(Entry{append_gap, std::move(value)});
        node->total_gap += append_gap;
        node->entry_count += 1;
        inserted = true;
      }

      if (node->entries.size() > kMaxLeafEntries) {
        const size_t mid = node->entries.size() / 2;
        auto right = std::make_unique<Node>(true);
        size_t right_gap = 0;
        for (size_t i = mid; i < node->entries.size(); ++i) {
          right_gap += node->entries[i].gap;
          right->entries.push_back(std::move(node->entries[i]));
        }
        node->entries.erase(node->entries.begin() + static_cast<std::ptrdiff_t>(mid), node->entries.end());
        right->total_gap = right_gap;
        right->entry_count = right->entries.size();
        node->total_gap -= right_gap;
        node->entry_count = node->entries.size();
        split_right = std::move(right);
      }
      return;
    }

    size_t child_base = base;
    size_t ci = 0;
    for (; ci + 1 < node->children.size(); ++ci) {
      if (line <= child_base + node->children[ci]->total_gap) {
        break;
      }
      child_base += node->children[ci]->total_gap;
    }

    const size_t old_child_gap = node->children[ci]->total_gap;
    std::unique_ptr<Node> child_split;
    insertRec(node->children[ci].get(), line, child_base, std::move(value), inserted, child_split);
    if (inserted) {
      node->entry_count += 1;
    }
    const size_t new_combined_gap =
        node->children[ci]->total_gap + (child_split ? child_split->total_gap : 0);
    node->total_gap = node->total_gap - old_child_gap + new_combined_gap;

    if (child_split) {
      node->children.insert(node->children.begin() + static_cast<std::ptrdiff_t>(ci + 1), std::move(child_split));
      if (node->children.size() > kMaxChildren) {
        const size_t mid = node->children.size() / 2;
        auto right = std::make_unique<Node>(false);
        size_t right_gap = 0;
        size_t right_count = 0;
        for (size_t i = mid; i < node->children.size(); ++i) {
          right_gap += node->children[i]->total_gap;
          right_count += node->children[i]->entry_count;
          right->children.push_back(std::move(node->children[i]));
        }
        node->children.erase(node->children.begin() + static_cast<std::ptrdiff_t>(mid), node->children.end());
        right->total_gap = right_gap;
        right->entry_count = right_count;
        node->total_gap -= right_gap;
        node->entry_count -= right_count;
        split_right = std::move(right);
      }
    }
  }

  static void rebalanceChild(Node* parent, size_t ci) {
    Node* child = parent->children[ci].get();
    if (child->is_leaf) {
      if (child->entries.size() >= kMinLeafEntries) {
        return;
      }
      if (ci > 0 && parent->children[ci - 1]->entries.size() > kMinLeafEntries) {
        Node* left = parent->children[ci - 1].get();
        Entry moved = std::move(left->entries.back());
        left->entries.pop_back();
        left->total_gap -= moved.gap;
        left->entry_count -= 1;
        child->total_gap += moved.gap;
        child->entry_count += 1;
        child->entries.insert(child->entries.begin(), std::move(moved));
        return;
      }
      if (ci + 1 < parent->children.size() && parent->children[ci + 1]->entries.size() > kMinLeafEntries) {
        Node* right = parent->children[ci + 1].get();
        Entry moved = std::move(right->entries.front());
        right->entries.erase(right->entries.begin());
        right->total_gap -= moved.gap;
        right->entry_count -= 1;
        child->total_gap += moved.gap;
        child->entry_count += 1;
        child->entries.push_back(std::move(moved));
        return;
      }
      if (ci > 0) {
        Node* left = parent->children[ci - 1].get();
        for (auto& e : child->entries) {
          left->entries.push_back(std::move(e));
        }
        left->total_gap += child->total_gap;
        left->entry_count += child->entry_count;
        parent->children.erase(parent->children.begin() + static_cast<std::ptrdiff_t>(ci));
      } else if (ci + 1 < parent->children.size()) {
        Node* right = parent->children[ci + 1].get();
        for (auto& e : right->entries) {
          child->entries.push_back(std::move(e));
        }
        child->total_gap += right->total_gap;
        child->entry_count += right->entry_count;
        parent->children.erase(parent->children.begin() + static_cast<std::ptrdiff_t>(ci + 1));
      }
      return;
    }

    if (child->children.size() >= kMinChildren) {
      return;
    }
    if (ci > 0 && parent->children[ci - 1]->children.size() > kMinChildren) {
      Node* left = parent->children[ci - 1].get();
      auto moved = std::move(left->children.back());
      left->children.pop_back();
      left->total_gap -= moved->total_gap;
      left->entry_count -= moved->entry_count;
      child->total_gap += moved->total_gap;
      child->entry_count += moved->entry_count;
      child->children.insert(child->children.begin(), std::move(moved));
      return;
    }
    if (ci + 1 < parent->children.size() && parent->children[ci + 1]->children.size() > kMinChildren) {
      Node* right = parent->children[ci + 1].get();
      auto moved = std::move(right->children.front());
      right->children.erase(right->children.begin());
      right->total_gap -= moved->total_gap;
      right->entry_count -= moved->entry_count;
      child->total_gap += moved->total_gap;
      child->entry_count += moved->entry_count;
      child->children.push_back(std::move(moved));
      return;
    }
    if (ci > 0) {
      Node* left = parent->children[ci - 1].get();
      for (auto& grand : child->children) {
        left->children.push_back(std::move(grand));
      }
      left->total_gap += child->total_gap;
      left->entry_count += child->entry_count;
      parent->children.erase(parent->children.begin() + static_cast<std::ptrdiff_t>(ci));
    } else if (ci + 1 < parent->children.size()) {
      Node* right = parent->children[ci + 1].get();
      for (auto& grand : right->children) {
        child->children.push_back(std::move(grand));
      }
      child->total_gap += right->total_gap;
      child->entry_count += right->entry_count;
      parent->children.erase(parent->children.begin() + static_cast<std::ptrdiff_t>(ci + 1));
    }
  }

  // Erases `line` while preserving every surviving entry's absolute line number.
  // Removing an interior leaf entry simply adds its gap to the next entry in the same leaf;
  // removing a leaf's last entry returns `carry_gap_out` up the recursion until an ancestor
  // has a right sibling (`ci + 1 < children.size()`), where `addGapToFirstEntry` absorbs it.
  static void eraseRec(Node* node, size_t line, size_t base, bool& erased, size_t& carry_gap_out) {
    if (node->is_leaf) {
      size_t cur = base;
      for (size_t idx = 0; idx < node->entries.size(); ++idx) {
        cur += node->entries[idx].gap;
        if (cur == line) {
          const size_t removed_gap = node->entries[idx].gap;
          node->entries.erase(node->entries.begin() + static_cast<std::ptrdiff_t>(idx));
          node->entry_count -= 1;
          erased = true;
          if (idx < node->entries.size()) {
            node->entries[idx].gap += removed_gap;
            carry_gap_out = 0;
          } else {
            node->total_gap -= removed_gap;
            carry_gap_out = removed_gap;
          }
          return;
        }
        if (cur > line) {
          return;
        }
      }
      return;
    }

    size_t child_base = base;
    size_t ci = 0;
    bool found = false;
    for (; ci < node->children.size(); ++ci) {
      if (line <= child_base + node->children[ci]->total_gap) {
        found = true;
        break;
      }
      child_base += node->children[ci]->total_gap;
    }
    if (!found) {
      return;
    }

    size_t child_carry = 0;
    eraseRec(node->children[ci].get(), line, child_base, erased, child_carry);
    if (!erased) {
      return;
    }
    node->entry_count -= 1;

    if (child_carry > 0) {
      if (ci + 1 < node->children.size()) {
        addGapToFirstEntry(node->children[ci + 1].get(), child_carry);
        carry_gap_out = 0;
      } else {
        node->total_gap -= child_carry;
        carry_gap_out = child_carry;
      }
    } else {
      carry_gap_out = 0;
    }

    if (node->children[ci]->entry_count == 0) {
      node->children.erase(node->children.begin() + static_cast<std::ptrdiff_t>(ci));
    } else {
      rebalanceChild(node, ci);
    }
  }

  // Shifts every entry strictly after `after_line` by `line_delta` in O(log M).
  // Because entry gaps are relative, adjusting only the FIRST entry with `cur > after_line`
  // shifts that entry and all subsequent entries in the tree simultaneously.
  // `leftmost_branch` tracks whether `idx == 0` is the globally first entry (allowed to reach
  // line 0, i.e. `gap == 0`); all other entries must keep `gap >= 1` for strict ordering.
  static void shiftAfterRec(Node* node, size_t after_line, size_t base, bool leftmost_branch, int64_t line_delta) {
    if (node->is_leaf) {
      size_t cur = base;
      for (size_t idx = 0; idx < node->entries.size(); ++idx) {
        cur += node->entries[idx].gap;
        if (cur > after_line) {
          const int64_t min_allowed = (leftmost_branch && idx == 0) ? 0 : 1;
          const int64_t updated = static_cast<int64_t>(node->entries[idx].gap) + line_delta;
          assert(updated >= min_allowed);
          const int64_t applied = std::max(updated, min_allowed) - static_cast<int64_t>(node->entries[idx].gap);
          node->entries[idx].gap = static_cast<size_t>(static_cast<int64_t>(node->entries[idx].gap) + applied);
          node->total_gap = static_cast<size_t>(static_cast<int64_t>(node->total_gap) + applied);
          return;
        }
      }
      return;
    }

    size_t child_base = base;
    for (size_t ci = 0; ci < node->children.size(); ++ci) {
      if (child_base + node->children[ci]->total_gap > after_line) {
        const size_t before = node->children[ci]->total_gap;
        shiftAfterRec(node->children[ci].get(), after_line, child_base, leftmost_branch && ci == 0, line_delta);
        const size_t after = node->children[ci]->total_gap;
        node->total_gap = node->total_gap - before + after;
        return;
      }
      child_base += node->children[ci]->total_gap;
    }
  }

  template <typename Fn>
  static void forEachRec(const Node* node, size_t& cur_line, Fn&& fn) {
    if (node->is_leaf) {
      for (const auto& entry : node->entries) {
        cur_line += entry.gap;
        fn(cur_line, entry.value);
      }
      return;
    }
    for (const auto& child : node->children) {
      forEachRec(child.get(), cur_line, fn);
    }
  }

  template <typename Fn>
  static void forEachInRangeRec(const Node* node, size_t base, size_t first_line, size_t last_line, Fn&& fn) {
    if (node->is_leaf) {
      size_t cur = base;
      for (const auto& entry : node->entries) {
        cur += entry.gap;
        if (cur > last_line) {
          return;
        }
        if (cur >= first_line) {
          fn(cur, entry.value);
        }
      }
      return;
    }
    size_t child_base = base;
    for (const auto& child : node->children) {
      const size_t child_end = child_base + child->total_gap;
      if (child_end >= first_line) {
        forEachInRangeRec(child.get(), child_base, first_line, last_line, fn);
      }
      child_base = child_end;
      if (child_base > last_line) {
        return;
      }
    }
  }

  static bool verifyRec(const Node* node, bool is_root, size_t& out_count, size_t& out_gap, bool& seen_first) {
    if (node->is_leaf) {
      if (!is_root && (node->entries.size() < kMinLeafEntries || node->entries.size() > kMaxLeafEntries)) {
        return false;
      }
      if (is_root && (node->entries.empty() || node->entries.size() > kMaxLeafEntries)) {
        return false;
      }
      size_t gap_sum = 0;
      for (const auto& e : node->entries) {
        if (seen_first && e.gap == 0) {
          return false;
        }
        seen_first = true;
        gap_sum += e.gap;
      }
      if (gap_sum != node->total_gap || node->entries.size() != node->entry_count) {
        return false;
      }
      out_count = node->entry_count;
      out_gap = node->total_gap;
      return true;
    }

    if (!is_root && (node->children.size() < kMinChildren || node->children.size() > kMaxChildren)) {
      return false;
    }
    if (is_root && (node->children.size() < 2 || node->children.size() > kMaxChildren)) {
      return false;
    }
    size_t count_sum = 0;
    size_t gap_sum = 0;
    for (const auto& child : node->children) {
      size_t c_cnt = 0;
      size_t c_gap = 0;
      if (!verifyRec(child.get(), false, c_cnt, c_gap, seen_first)) {
        return false;
      }
      count_sum += c_cnt;
      gap_sum += c_gap;
    }
    if (count_sum != node->entry_count || gap_sum != node->total_gap) {
      return false;
    }
    out_count = count_sum;
    out_gap = gap_sum;
    return true;
  }

  std::unique_ptr<Node> m_root_;
  size_t m_size_{0};
};

}  // namespace huxerui::codeeditor
