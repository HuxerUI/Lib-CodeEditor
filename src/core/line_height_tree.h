#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace huxerui::codeeditor {

/// Run-length encoded B-Tree mapping logical line indices to exact integer visual row counts.
///
/// Storing exact integer visual-row counts (0 = hidden, 1 = normal, k = wrapped/CodeLens/Diff)
/// eliminates floating-point accumulation drift across 1M+ lines and makes non-wrap zoom O(1).
class LineHeightTree {
 public:
  struct RowLookup {
    size_t line{0};
    uint64_t line_start_row{0};
    uint32_t line_rows{0};
  };

  static constexpr size_t kMaxLeafRuns = 32;
  static constexpr size_t kMinLeafRuns = 16;
  static constexpr size_t kMaxChildren = 32;
  static constexpr size_t kMinChildren = 16;

  LineHeightTree() = default;

  void clear();

  void resetUniform(size_t line_count, uint32_t visual_rows = 1);

  bool empty() const noexcept { return m_total_lines_ == 0; }

  size_t totalLines() const noexcept { return m_total_lines_; }

  uint64_t totalVisualRows() const noexcept { return m_root_ ? m_root_->total_visual_rows : 0; }

  uint32_t getLineRows(size_t line) const;

  /// Exact sum of visual rows for logical lines [0, line).
  uint64_t prefixVisualRows(size_t line) const;

  /// Finds the first visible logical line (visual_rows > 0) covering target_row.
  /// If target_row >= totalVisualRows(), returns the last visible line (or {0, 0, 0} if none).
  RowLookup findLineAtVisualRow(uint64_t target_row) const;

  /// Updates the visual row count of a single logical line. Returns true if changed.
  bool setLineRows(size_t line, uint32_t visual_rows);

  /// Sets [start_line, start_line + count) to the given uniform visual_rows.
  void setRangeRows(size_t start_line, size_t count, uint32_t visual_rows);

  /// Inserts `count` new logical lines at `insert_pos` with uniform `visual_rows`.
  void insertLines(size_t insert_pos, size_t count, uint32_t visual_rows = 1);

  /// Erases `count` logical lines starting at `start_line`.
  void eraseLines(size_t start_line, size_t count);

  /// Adjusts line counts for a document edit replacing [old_start_line..old_end_line] with [old_start_line..new_end_line].
  void adjustForEdit(size_t old_start_line, size_t old_end_line, size_t new_end_line);

  bool verifyInvariants() const;

 private:
  struct HeightRun {
    size_t line_count{0};
    uint32_t visual_rows{1};
  };

  struct Node {
    bool is_leaf{true};
    size_t total_lines{0};
    uint64_t total_visual_rows{0};
    std::vector<HeightRun> runs;
    std::vector<std::unique_ptr<Node>> children;

    explicit Node(bool leaf);
  };

  static void coalesceLeaf(Node* leaf);

  static void recomputeNode(Node* node);

  static std::unique_ptr<Node> splitLeaf(Node* leaf);

  static std::unique_ptr<Node> splitInternal(Node* node);

  static void rebalanceChild(Node* parent, size_t ci);

  static bool setLineRowsRec(Node* node, size_t local_line, uint32_t visual_rows,
                             std::unique_ptr<Node>& split_right);

  static void insertLinesRec(Node* node, size_t local_pos, size_t count, uint32_t visual_rows,
                             std::unique_ptr<Node>& split_right);

  static void eraseLinesRec(Node* node, size_t local_start, size_t count);

  static bool verifyRec(const Node* node, bool is_root, size_t& out_lines, uint64_t& out_rows);

  std::unique_ptr<Node> m_root_;
  size_t m_total_lines_{0};
};

}  // namespace huxerui::codeeditor
