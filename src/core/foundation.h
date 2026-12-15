#pragma once

#include <cstdint>

#include <huxerui/codeeditor/types.h>
#include "core/macro.h"

namespace huxerui::codeeditor {

/// 2D coordinate wrapper for core layout and gesture math.
struct PointF {
  float x{0};
  float y{0};

  float distance(const PointF& other) const;
  U8String dump() const;
};

}  // namespace huxerui::codeeditor
