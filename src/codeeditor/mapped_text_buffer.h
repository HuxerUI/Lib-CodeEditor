#pragma once

#include <huxerui/data.h>
#include <utility>

#include "core/buffer.h"

namespace huxerui::codeeditor::detail {

// PieceTree pages share this owner so snapshots retain the mapping and provider grant.
class MappedTextBuffer final : public TextBuffer {
 public:
  explicit MappedTextBuffer(BufferReference mapping) : mapping_(std::move(mapping)) {}

  const char* data() const override { return reinterpret_cast<const char*>(mapping_.AsBytes().data()); }

  size_t size() const override { return mapping_.AsBytes().size(); }

  char operator[](size_t index) const override { return data()[index]; }

 private:
  BufferReference mapping_;
};

}  // namespace huxerui::codeeditor::detail
