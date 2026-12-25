#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <set>
#include <vector>

#include "core/editor_core.h"
#include <huxerui/codeeditor/providers.h>

namespace huxerui::codeeditor::detail {

CoreLineBackground ToCoreLineBackground(const LineBackground& background);

struct DecorationReceiverAccess {
  static DecorationReceiver Create(TaskScope scope, std::function<void(DecorationResult)> accept,
                                   std::function<void(DecorationResult)> accept_sync = {});
  static void Cancel(const DecorationReceiver& receiver);
  static bool DeliverFromPush(const DecorationReceiver& receiver, DecorationResult result);
  static void AttachPushProvider(PushDecorationProvider& provider, DecorationReceiver receiver);
};

/// Coordinates per-provider decoration slots and merges dirty families into Core.
/// Each slot lazily owns a Core `Decorations` staging tree so edit shifting reuses Core's
/// `Decorations::adjustForEdit`, while single-provider `ReplaceRange` families release
/// their staging copy immediately after `Apply` to avoid duplicating large-file spans.
class DecorationPipeline {
 public:
  using Dispatch = std::function<void(const EditorActionResult&)>;

  void AddProvider(std::uint64_t id, std::set<DecorationType> capabilities);

  void RemoveProvider(std::uint64_t id, EditorCore& core, const CoreDocument& document, const Dispatch& dispatch);

  std::size_t ProviderCount(DecorationType type) const;

  void ResetDocument();

  void AdjustForEdit(const std::vector<TextChange>& changes);

  void Accept(std::uint64_t id, IntRange visible, DecorationResult result);

  void Apply(EditorCore& core, const CoreDocument& document, const Dispatch& dispatch);

  static void Clear(DecorationType type, EditorCore& core, const Dispatch& dispatch);

 private:
  struct Slot {
    std::uint64_t id = 0;
    std::set<DecorationType> capabilities;
    std::map<DecorationType, ApplyMode> modes;
    std::unique_ptr<Decorations> store;
  };

  struct FamilyDirty {
    /// Specific logical lines whose merged output changed since the last Apply().
    std::set<std::size_t> lines;
    /// Visible line windows cleared/replaced by ReplaceRange updates.
    std::vector<IntRange> replaced_ranges;
    /// True if any slot performed a ReplaceAll since the last Apply().
    bool replace_all = false;
    bool changed = false;
  };

  Slot* FindSlot(std::uint64_t id);

  void MarkSlotLinesDirty(const Slot& slot);

  std::vector<Slot> slots_;
  std::map<DecorationType, FamilyDirty> dirty_;
};

}  // namespace huxerui::codeeditor::detail
