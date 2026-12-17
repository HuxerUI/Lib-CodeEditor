#include "core/line_height_tree.h"

#include <algorithm>
#include <cassert>

namespace huxerui::codeeditor {

LineHeightTree::Node::Node(bool leaf) : is_leaf(leaf) {
  if (leaf) {
    runs.reserve(kMaxLeafRuns + 2);
  } else {
    children.reserve(kMaxChildren + 2);
  }
}

void LineHeightTree::clear() {
  m_root_.reset();
  m_total_lines_ = 0;
}

void LineHeightTree::resetUniform(size_t line_count, uint32_t visual_rows) {
  m_total_lines_ = line_count;
  if (line_count == 0) {
    m_root_.reset();
    return;
  }
  m_root_ = std::make_unique<Node>(true);
  m_root_->runs.push_back({line_count, visual_rows});
  m_root_->total_lines = line_count;
  m_root_->total_visual_rows = static_cast<uint64_t>(line_count) * static_cast<uint64_t>(visual_rows);
}

uint32_t LineHeightTree::getLineRows(size_t line) const {
  if (!m_root_ || line >= m_total_lines_) {
    return 0;
  }
  const Node* node = m_root_.get();
  size_t local = line;
  while (!node->is_leaf) {
    for (const auto& child : node->children) {
      if (local < child->total_lines) {
        node = child.get();
        break;
      }
      local -= child->total_lines;
    }
  }
  for (const auto& run : node->runs) {
    if (local < run.line_count) {
      return run.visual_rows;
    }
    local -= run.line_count;
  }
  return 0;
}

uint64_t LineHeightTree::prefixVisualRows(size_t line) const {
  if (!m_root_ || line == 0) {
    return 0;
  }
  if (line >= m_total_lines_) {
    return m_root_->total_visual_rows;
  }
  const Node* node = m_root_.get();
  size_t local = line;
  uint64_t rows = 0;
  while (!node->is_leaf) {
    for (const auto& child : node->children) {
      if (local < child->total_lines) {
        node = child.get();
        break;
      }
      local -= child->total_lines;
      rows += child->total_visual_rows;
    }
  }
  for (const auto& run : node->runs) {
    if (local < run.line_count) {
      rows += static_cast<uint64_t>(local) * static_cast<uint64_t>(run.visual_rows);
      return rows;
    }
    local -= run.line_count;
    rows += static_cast<uint64_t>(run.line_count) * static_cast<uint64_t>(run.visual_rows);
  }
  return rows;
}

LineHeightTree::RowLookup LineHeightTree::findLineAtVisualRow(uint64_t target_row) const {
  if (!m_root_ || m_root_->total_visual_rows == 0) {
    return {};
  }
  // Clamp past-EOF queries to the last visible visual row so scrolling past EOF resolves cleanly.
  if (target_row >= m_root_->total_visual_rows) {
    target_row = m_root_->total_visual_rows - 1;
  }

  // Strict `>` on cumulative visual rows automatically skips subtrees and 0-row folded runs.
  const Node* node = m_root_.get();
  size_t line_base = 0;
  uint64_t row_base = 0;
  while (!node->is_leaf) {
    for (const auto& child : node->children) {
      if (row_base + child->total_visual_rows > target_row) {
        node = child.get();
        break;
      }
      line_base += child->total_lines;
      row_base += child->total_visual_rows;
    }
  }

  for (const auto& run : node->runs) {
    const uint64_t run_rows = static_cast<uint64_t>(run.line_count) * static_cast<uint64_t>(run.visual_rows);
    if (run.visual_rows > 0 && row_base + run_rows > target_row) {
      const uint64_t offset_in_run = (target_row - row_base) / static_cast<uint64_t>(run.visual_rows);
      return {
          line_base + static_cast<size_t>(offset_in_run),
          row_base + offset_in_run * static_cast<uint64_t>(run.visual_rows),
          run.visual_rows,
      };
    }
    line_base += run.line_count;
    row_base += run_rows;
  }
  return {};
}

bool LineHeightTree::setLineRows(size_t line, uint32_t visual_rows) {
  if (!m_root_ || line >= m_total_lines_) {
    return false;
  }
  std::unique_ptr<Node> split_right;
  const bool changed = setLineRowsRec(m_root_.get(), line, visual_rows, split_right);
  if (split_right) {
    auto new_root = std::make_unique<Node>(false);
    new_root->children.push_back(std::move(m_root_));
    new_root->children.push_back(std::move(split_right));
    recomputeNode(new_root.get());
    m_root_ = std::move(new_root);
  }
  while (m_root_ && !m_root_->is_leaf && m_root_->children.size() == 1) {
    m_root_ = std::move(m_root_->children[0]);
  }
  return changed;
}

void LineHeightTree::setRangeRows(size_t start_line, size_t count, uint32_t visual_rows) {
  if (!m_root_ || count == 0 || start_line >= m_total_lines_) {
    return;
  }
  count = std::min(count, m_total_lines_ - start_line);
  if (count == 1) {
    setLineRows(start_line, visual_rows);
    return;
  }
  if (start_line == 0 && count == m_total_lines_) {
    resetUniform(m_total_lines_, visual_rows);
    return;
  }
  // Replace [start_line, start_line + count) by erasing and re-inserting one coalesced run;
  // e.g. folding 50,000 lines collapses into a single {50000, 0} run in O(log K + removed_runs).
  eraseLines(start_line, count);
  insertLines(start_line, count, visual_rows);
}

void LineHeightTree::insertLines(size_t insert_pos, size_t count, uint32_t visual_rows) {
  if (count == 0) {
    return;
  }
  if (insert_pos > m_total_lines_) {
    insert_pos = m_total_lines_;
  }
  if (!m_root_) {
    resetUniform(count, visual_rows);
    return;
  }
  std::unique_ptr<Node> split_right;
  insertLinesRec(m_root_.get(), insert_pos, count, visual_rows, split_right);
  m_total_lines_ += count;
  if (split_right) {
    auto new_root = std::make_unique<Node>(false);
    new_root->children.push_back(std::move(m_root_));
    new_root->children.push_back(std::move(split_right));
    recomputeNode(new_root.get());
    m_root_ = std::move(new_root);
  }
}

void LineHeightTree::eraseLines(size_t start_line, size_t count) {
  if (!m_root_ || count == 0 || start_line >= m_total_lines_) {
    return;
  }
  count = std::min(count, m_total_lines_ - start_line);
  if (count == m_total_lines_) {
    clear();
    return;
  }
  eraseLinesRec(m_root_.get(), start_line, count);
  m_total_lines_ -= count;
  while (m_root_ && !m_root_->is_leaf && m_root_->children.size() == 1) {
    m_root_ = std::move(m_root_->children[0]);
  }
}

void LineHeightTree::adjustForEdit(size_t old_start_line, size_t old_end_line, size_t new_end_line) {
  if (!m_root_) {
    return;
  }
  if (old_end_line < old_start_line) {
    old_end_line = old_start_line;
  }
  if (new_end_line < old_start_line) {
    new_end_line = old_start_line;
  }
  // Preserve `old_start_line`'s existing row count (so single-line typing mutates nothing until
  // the next layoutLine refreshes it), while replacing all deleted trailing lines with fresh
  // 1-row entries so stale fold/wrap heights from deleted lines never leak onto newly inserted lines.
  const size_t old_extra = old_end_line - old_start_line;
  const size_t new_extra = new_end_line - old_start_line;
  if (old_extra > 0) {
    eraseLines(old_start_line + 1, old_extra);
  }
  if (new_extra > 0) {
    insertLines(old_start_line + 1, new_extra, 1);
  }
}

bool LineHeightTree::verifyInvariants() const {
  if (!m_root_) {
    return m_total_lines_ == 0;
  }
  size_t lines = 0;
  uint64_t rows = 0;
  if (!verifyRec(m_root_.get(), true, lines, rows)) {
    return false;
  }
  return lines == m_total_lines_ && rows == m_root_->total_visual_rows;
}

void LineHeightTree::coalesceLeaf(Node* leaf) {
  size_t write = 0;
  for (size_t i = 0; i < leaf->runs.size(); ++i) {
    if (leaf->runs[i].line_count == 0) {
      continue;
    }
    if (write > 0 && leaf->runs[write - 1].visual_rows == leaf->runs[i].visual_rows) {
      leaf->runs[write - 1].line_count += leaf->runs[i].line_count;
    } else {
      leaf->runs[write++] = leaf->runs[i];
    }
  }
  leaf->runs.resize(write);
}

void LineHeightTree::recomputeNode(Node* node) {
  size_t lines = 0;
  uint64_t rows = 0;
  if (node->is_leaf) {
    for (const auto& run : node->runs) {
      lines += run.line_count;
      rows += static_cast<uint64_t>(run.line_count) * static_cast<uint64_t>(run.visual_rows);
    }
  } else {
    for (const auto& child : node->children) {
      lines += child->total_lines;
      rows += child->total_visual_rows;
    }
  }
  node->total_lines = lines;
  node->total_visual_rows = rows;
}

std::unique_ptr<LineHeightTree::Node> LineHeightTree::splitLeaf(Node* leaf) {
  const size_t mid = leaf->runs.size() / 2;
  auto right = std::make_unique<Node>(true);
  right->runs.assign(leaf->runs.begin() + static_cast<std::ptrdiff_t>(mid), leaf->runs.end());
  leaf->runs.erase(leaf->runs.begin() + static_cast<std::ptrdiff_t>(mid), leaf->runs.end());
  recomputeNode(leaf);
  recomputeNode(right.get());
  return right;
}

std::unique_ptr<LineHeightTree::Node> LineHeightTree::splitInternal(Node* node) {
  const size_t mid = node->children.size() / 2;
  auto right = std::make_unique<Node>(false);
  for (size_t i = mid; i < node->children.size(); ++i) {
    right->children.push_back(std::move(node->children[i]));
  }
  node->children.erase(node->children.begin() + static_cast<std::ptrdiff_t>(mid), node->children.end());
  recomputeNode(node);
  recomputeNode(right.get());
  return right;
}

void LineHeightTree::rebalanceChild(Node* parent, size_t ci) {
  if (ci >= parent->children.size()) {
    return;
  }
  Node* child = parent->children[ci].get();
  if (child->is_leaf) {
    if (child->runs.size() >= kMinLeafRuns || parent->children.size() == 1) {
      return;
    }
    const bool use_left = (ci > 0);
    const size_t left_idx = use_left ? (ci - 1) : ci;
    const size_t right_idx = left_idx + 1;
    Node* left = parent->children[left_idx].get();
    Node* right = parent->children[right_idx].get();

    std::vector<HeightRun> combined;
    combined.reserve(left->runs.size() + right->runs.size());
    combined.insert(combined.end(), left->runs.begin(), left->runs.end());
    combined.insert(combined.end(), right->runs.begin(), right->runs.end());
    size_t write = 0;
    for (size_t i = 0; i < combined.size(); ++i) {
      if (combined[i].line_count == 0) {
        continue;
      }
      if (write > 0 && combined[write - 1].visual_rows == combined[i].visual_rows) {
        combined[write - 1].line_count += combined[i].line_count;
      } else {
        combined[write++] = combined[i];
      }
    }
    combined.resize(write);

    if (combined.size() <= kMaxLeafRuns) {
      left->runs = std::move(combined);
      recomputeNode(left);
      parent->children.erase(parent->children.begin() + static_cast<std::ptrdiff_t>(right_idx));
    } else {
      const size_t mid = combined.size() / 2;
      left->runs.assign(combined.begin(), combined.begin() + static_cast<std::ptrdiff_t>(mid));
      right->runs.assign(combined.begin() + static_cast<std::ptrdiff_t>(mid), combined.end());
      recomputeNode(left);
      recomputeNode(right);
    }
    return;
  }

  if (child->children.size() >= kMinChildren || parent->children.size() == 1) {
    return;
  }
  const bool use_left = (ci > 0);
  const size_t left_idx = use_left ? (ci - 1) : ci;
  const size_t right_idx = left_idx + 1;
  Node* left = parent->children[left_idx].get();
  Node* right = parent->children[right_idx].get();

  // Combine grandchildren into `left` first and rebalance them before deciding whether
  // to merge `right` away or split evenly; this guarantees neither half drops below kMinChildren
  // if grandchild merges shrink the combined count.
  for (auto& grand : right->children) {
    left->children.push_back(std::move(grand));
  }
  right->children.clear();

  for (size_t i = 0; i < left->children.size();) {
    const size_t before = left->children.size();
    rebalanceChild(left, i);
    if (left->children.size() < before) {
      if (i > 0) {
        --i;
      }
    } else {
      ++i;
    }
  }

  if (left->children.size() <= kMaxChildren) {
    recomputeNode(left);
    parent->children.erase(parent->children.begin() + static_cast<std::ptrdiff_t>(right_idx));
  } else {
    const size_t mid = left->children.size() / 2;
    for (size_t i = mid; i < left->children.size(); ++i) {
      right->children.push_back(std::move(left->children[i]));
    }
    left->children.erase(left->children.begin() + static_cast<std::ptrdiff_t>(mid), left->children.end());
    recomputeNode(left);
    recomputeNode(right);
  }
}

bool LineHeightTree::setLineRowsRec(Node* node, size_t local_line, uint32_t visual_rows,
                                    std::unique_ptr<Node>& split_right) {
  if (node->is_leaf) {
    size_t pos = 0;
    for (size_t i = 0; i < node->runs.size(); ++i) {
      const HeightRun run = node->runs[i];
      if (local_line < pos + run.line_count) {
        if (run.visual_rows == visual_rows) {
          return false;
        }
        const size_t before_count = local_line - pos;
        const size_t after_count = run.line_count - before_count - 1;
        node->runs.erase(node->runs.begin() + static_cast<std::ptrdiff_t>(i));
        size_t insert_at = i;
        if (before_count > 0) {
          node->runs.insert(node->runs.begin() + static_cast<std::ptrdiff_t>(insert_at++),
                            {before_count, run.visual_rows});
        }
        node->runs.insert(node->runs.begin() + static_cast<std::ptrdiff_t>(insert_at++), {1, visual_rows});
        if (after_count > 0) {
          node->runs.insert(node->runs.begin() + static_cast<std::ptrdiff_t>(insert_at++),
                            {after_count, run.visual_rows});
        }
        coalesceLeaf(node);
        recomputeNode(node);
        if (node->runs.size() > kMaxLeafRuns) {
          split_right = splitLeaf(node);
        }
        return true;
      }
      pos += run.line_count;
    }
    return false;
  }

  size_t pos = 0;
  for (size_t ci = 0; ci < node->children.size(); ++ci) {
    if (local_line < pos + node->children[ci]->total_lines) {
      std::unique_ptr<Node> child_split;
      const bool changed = setLineRowsRec(node->children[ci].get(), local_line - pos, visual_rows, child_split);
      if (!changed) {
        return false;
      }
      if (child_split) {
        node->children.insert(node->children.begin() + static_cast<std::ptrdiff_t>(ci + 1), std::move(child_split));
      } else {
        // Coalescing 3 runs into 1 in a leaf can drop runs below kMinLeafRuns; rebalance if needed.
        rebalanceChild(node, ci);
      }
      recomputeNode(node);
      if (node->children.size() > kMaxChildren) {
        split_right = splitInternal(node);
      }
      return true;
    }
    pos += node->children[ci]->total_lines;
  }
  return false;
}

void LineHeightTree::insertLinesRec(Node* node, size_t local_pos, size_t count, uint32_t visual_rows,
                                    std::unique_ptr<Node>& split_right) {
  if (node->is_leaf) {
    size_t pos = 0;
    bool inserted = false;
    for (size_t i = 0; i < node->runs.size(); ++i) {
      const HeightRun run = node->runs[i];
      if (local_pos <= pos + run.line_count) {
        if (run.visual_rows == visual_rows) {
          node->runs[i].line_count += count;
        } else if (local_pos == pos) {
          node->runs.insert(node->runs.begin() + static_cast<std::ptrdiff_t>(i), {count, visual_rows});
        } else if (local_pos == pos + run.line_count) {
          node->runs.insert(node->runs.begin() + static_cast<std::ptrdiff_t>(i + 1), {count, visual_rows});
        } else {
          const size_t left_count = local_pos - pos;
          const size_t right_count = run.line_count - left_count;
          node->runs[i].line_count = left_count;
          node->runs.insert(node->runs.begin() + static_cast<std::ptrdiff_t>(i + 1), {count, visual_rows});
          node->runs.insert(node->runs.begin() + static_cast<std::ptrdiff_t>(i + 2),
                            {right_count, run.visual_rows});
        }
        inserted = true;
        break;
      }
      pos += run.line_count;
    }
    if (!inserted) {
      node->runs.push_back({count, visual_rows});
    }
    coalesceLeaf(node);
    recomputeNode(node);
    if (node->runs.size() > kMaxLeafRuns) {
      split_right = splitLeaf(node);
    }
    return;
  }

  size_t pos = 0;
  size_t ci = 0;
  for (; ci + 1 < node->children.size(); ++ci) {
    if (local_pos <= pos + node->children[ci]->total_lines) {
      break;
    }
    pos += node->children[ci]->total_lines;
  }

  std::unique_ptr<Node> child_split;
  insertLinesRec(node->children[ci].get(), local_pos - pos, count, visual_rows, child_split);
  if (child_split) {
    node->children.insert(node->children.begin() + static_cast<std::ptrdiff_t>(ci + 1), std::move(child_split));
  }
  recomputeNode(node);
  if (node->children.size() > kMaxChildren) {
    split_right = splitInternal(node);
  }
}

void LineHeightTree::eraseLinesRec(Node* node, size_t local_start, size_t count) {
  if (node->is_leaf) {
    const size_t erase_end = local_start + count;
    size_t pos = 0;
    std::vector<HeightRun> kept;
    kept.reserve(node->runs.size());
    for (const auto& run : node->runs) {
      const size_t run_end = pos + run.line_count;
      if (run_end <= local_start || pos >= erase_end) {
        kept.push_back(run);
      } else {
        const size_t keep_left = (local_start > pos) ? (local_start - pos) : 0;
        const size_t keep_right = (erase_end < run_end) ? (run_end - erase_end) : 0;
        if (keep_left + keep_right > 0) {
          kept.push_back({keep_left + keep_right, run.visual_rows});
        }
      }
      pos = run_end;
    }
    node->runs = std::move(kept);
    coalesceLeaf(node);
    recomputeNode(node);
    return;
  }

  size_t pos = 0;
  size_t remaining_start = local_start;
  size_t remaining_count = count;
  size_t ci = 0;
  while (ci < node->children.size() && remaining_count > 0) {
    const size_t child_lines = node->children[ci]->total_lines;
    if (pos + child_lines <= remaining_start) {
      pos += child_lines;
      ++ci;
      continue;
    }
    const size_t child_local = remaining_start - pos;
    const size_t take = std::min(remaining_count, child_lines - child_local);
    if (child_local == 0 && take == child_lines) {
      node->children.erase(node->children.begin() + static_cast<std::ptrdiff_t>(ci));
      remaining_count -= take;
      continue;
    }
    eraseLinesRec(node->children[ci].get(), child_local, take);
    remaining_count -= take;
    if (node->children[ci]->total_lines == 0) {
      node->children.erase(node->children.begin() + static_cast<std::ptrdiff_t>(ci));
      continue;
    }
    pos += node->children[ci]->total_lines;
    ++ci;
  }

  // Rebalance any underflow children; stay at i == 0 (or step back when i > 0) after a merge
  // so a still-underfilled merged child keeps absorbing siblings until valid or single.
  for (size_t i = 0; i < node->children.size();) {
    const size_t before_count = node->children.size();
    rebalanceChild(node, i);
    if (node->children.size() < before_count) {
      if (i > 0) {
        --i;
      }
    } else {
      ++i;
    }
  }
  recomputeNode(node);
}

bool LineHeightTree::verifyRec(const Node* node, bool is_root, size_t& out_lines, uint64_t& out_rows) {
  if (node->is_leaf) {
    if (!is_root && (node->runs.size() < kMinLeafRuns || node->runs.size() > kMaxLeafRuns)) {
      return false;
    }
    if (is_root && (node->runs.empty() || node->runs.size() > kMaxLeafRuns)) {
      return false;
    }
    size_t lines = 0;
    uint64_t rows = 0;
    for (const auto& run : node->runs) {
      if (run.line_count == 0) {
        return false;
      }
      lines += run.line_count;
      rows += static_cast<uint64_t>(run.line_count) * static_cast<uint64_t>(run.visual_rows);
    }
    if (lines != node->total_lines || rows != node->total_visual_rows) {
      return false;
    }
    out_lines = lines;
    out_rows = rows;
    return true;
  }

  if (!is_root && (node->children.size() < kMinChildren || node->children.size() > kMaxChildren)) {
    return false;
  }
  if (is_root && (node->children.size() < 2 || node->children.size() > kMaxChildren)) {
    return false;
  }
  size_t lines = 0;
  uint64_t rows = 0;
  for (const auto& child : node->children) {
    size_t c_lines = 0;
    uint64_t c_rows = 0;
    if (!verifyRec(child.get(), false, c_lines, c_rows)) {
      return false;
    }
    lines += c_lines;
    rows += c_rows;
  }
  if (lines != node->total_lines || rows != node->total_visual_rows) {
    return false;
  }
  out_lines = lines;
  out_rows = rows;
  return true;
}

}  // namespace huxerui::codeeditor
