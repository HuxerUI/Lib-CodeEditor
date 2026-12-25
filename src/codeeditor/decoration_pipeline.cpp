#include "decoration_pipeline.h"

#include <algorithm>
#include <atomic>
#include <thread>
#include <type_traits>

#include "core/text_edit_utils.hpp"

namespace huxerui::codeeditor {
namespace detail {

struct DecorationDelivery {
  std::atomic_bool cancelled{false};
  std::thread::id owner_thread = std::this_thread::get_id();
  TaskScope scope;
  std::function<void(DecorationResult)> accept;
  std::function<void(DecorationResult)> accept_sync;
};

DecorationReceiver DecorationReceiverAccess::Create(TaskScope scope, std::function<void(DecorationResult)> accept,
                                                    std::function<void(DecorationResult)> accept_sync) {
  auto delivery = std::make_shared<DecorationDelivery>();
  delivery->scope = std::move(scope);
  delivery->accept = std::move(accept);
  delivery->accept_sync = std::move(accept_sync);
  return DecorationReceiver(std::move(delivery));
}

void DecorationReceiverAccess::Cancel(const DecorationReceiver& receiver) {
  receiver.delivery_->cancelled.store(true, std::memory_order_relaxed);
}

bool DecorationReceiverAccess::DeliverFromPush(const DecorationReceiver& receiver, DecorationResult result) {
  if (receiver.IsCancelled()) return false;
  const auto& delivery = receiver.delivery_;
  // UI-thread pushes apply synchronously so immediate follow-up queries (e.g. FoldAt / GetLinkTargetAt)
  // observe the update without waiting for an extra frame; off-thread calls hop through TaskScope::Post.
  if (delivery->accept_sync && std::this_thread::get_id() == delivery->owner_thread) {
    delivery->accept_sync(std::move(result));
    return true;
  }
  return receiver.Accept(std::move(result));
}

void DecorationReceiverAccess::AttachPushProvider(PushDecorationProvider& provider, DecorationReceiver receiver) {
  std::optional<DecorationResult> replay;
  {
    std::scoped_lock lock(provider.mutex_);
    std::erase_if(provider.receivers_, [](const DecorationReceiver& existing) { return existing.IsCancelled(); });
    if (!receiver.IsCancelled()) {
      provider.receivers_.push_back(receiver);
      replay = provider.latest_;
    }
  }
  // Deliver outside mutex_ so re-entrant Publish()/Clear() inside event listeners cannot deadlock.
  if (replay) {
    DeliverFromPush(receiver, std::move(*replay));
  }
}

}  // namespace detail

DecorationReceiver::DecorationReceiver(std::shared_ptr<detail::DecorationDelivery> delivery)
    : delivery_(std::move(delivery)) {}

bool DecorationReceiver::Accept(DecorationResult result) const {
  if (IsCancelled()) return false;
  delivery_->scope.Post([delivery = delivery_, result = std::move(result)]() mutable {
    if (!delivery->cancelled.load(std::memory_order_relaxed)) delivery->accept(std::move(result));
  });
  return true;
}

bool DecorationReceiver::IsCancelled() const noexcept {
  return !delivery_ || delivery_->cancelled.load(std::memory_order_relaxed);
}

namespace {

void PromoteModesToReplaceAll(DecorationResult& result, const std::set<DecorationType>& capabilities) {
  const auto promote = [&](DecorationType type, auto member) {
    if (capabilities.contains(type) && (result.*member).mode == ApplyMode::Merge) {
      (result.*member).mode = ApplyMode::ReplaceAll;
    }
  };
  promote(DecorationType::SyntaxHighlight, &DecorationResult::syntax_spans);
  promote(DecorationType::SemanticHighlight, &DecorationResult::semantic_spans);
  promote(DecorationType::OverlayHighlight, &DecorationResult::overlay_spans);
  promote(DecorationType::InlayHint, &DecorationResult::inlay_hints);
  promote(DecorationType::Diagnostic, &DecorationResult::diagnostics);
  promote(DecorationType::DocumentHighlight, &DecorationResult::document_highlights);
  promote(DecorationType::GutterIcon, &DecorationResult::gutter_icons);
  promote(DecorationType::LineBackground, &DecorationResult::line_backgrounds);
  promote(DecorationType::PhantomText, &DecorationResult::phantom_texts);
  promote(DecorationType::CodeLens, &DecorationResult::code_lens_items);
  promote(DecorationType::Link, &DecorationResult::links);
  promote(DecorationType::IndentGuide, &DecorationResult::indent_guides);
  promote(DecorationType::BracketGuide, &DecorationResult::bracket_guides);
  promote(DecorationType::FlowGuide, &DecorationResult::flow_guides);
  promote(DecorationType::SeparatorGuide, &DecorationResult::separator_guides);
  promote(DecorationType::FoldRegion, &DecorationResult::fold_regions);
}

}  // namespace

PushDecorationProvider::PushDecorationProvider(std::set<DecorationType> capabilities)
    : capabilities_(std::move(capabilities)) {}

void PushDecorationProvider::Publish(DecorationResult result) {
  PromoteModesToReplaceAll(result, capabilities_);
  std::vector<DecorationReceiver> targets;
  {
    std::scoped_lock lock(mutex_);
    latest_ = result;
    std::erase_if(receivers_, [](const DecorationReceiver& receiver) { return receiver.IsCancelled(); });
    targets = receivers_;
  }
  // Release mutex_ before delivering so synchronous UI-thread callbacks may re-enter safely.
  for (const auto& receiver : targets) {
    detail::DecorationReceiverAccess::DeliverFromPush(receiver, result);
  }
}

void PushDecorationProvider::Clear() {
  DecorationResult clear;
  PromoteModesToReplaceAll(clear, capabilities_);
  std::vector<DecorationReceiver> targets;
  {
    std::scoped_lock lock(mutex_);
    latest_.reset();
    std::erase_if(receivers_, [](const DecorationReceiver& receiver) { return receiver.IsCancelled(); });
    targets = receivers_;
  }
  for (const auto& receiver : targets) {
    detail::DecorationReceiverAccess::DeliverFromPush(receiver, clear);
  }
}

std::set<DecorationType> PushDecorationProvider::GetCapabilities() const {
  return capabilities_;
}

DecorationTrigger PushDecorationProvider::GetTriggers() const {
  return DecorationTrigger::None;
}

Task<void> PushDecorationProvider::ProvideDecorations(DecorationContext, DecorationReceiver receiver) {
  detail::DecorationReceiverAccess::AttachPushProvider(*this, std::move(receiver));
  co_return;
}

namespace detail {

namespace {

constexpr std::size_t kMaxRetainedRangeLines = 1024;
constexpr std::size_t kRetainedRangeMargin = 512;

int32_t ToOptionalArgb(const Color& color) {
  if (color.alpha <= 0.0F) return 0;
  const auto channel = [](float value) -> uint32_t {
    const int scaled = static_cast<int>(value * 255.0F + 0.5F);
    return static_cast<uint32_t>(scaled < 0 ? 0 : (scaled > 255 ? 255 : scaled));
  };
  const uint32_t a = channel(color.alpha);
  if (a == 0) return 0;
  return static_cast<int32_t>((a << 24) | (channel(color.red) << 16) | (channel(color.green) << 8) | channel(color.blue));
}

CoreLineBackground MergeCoreLineBackground(CoreLineBackground base, CoreLineBackground overlay) {
  if (overlay.line_color != 0) base.line_color = overlay.line_color;
  if (overlay.gutter_color != 0) base.gutter_color = overlay.gutter_color;
  return base;
}

template <class T>
void Append(std::vector<T>& target, const std::vector<T>& values) {
  target.insert(target.end(), values.begin(), values.end());
}

bool InRange(IntRange range, std::size_t line) {
  return !range.isEmpty() && line >= static_cast<std::size_t>(range.start) &&
         line <= static_cast<std::size_t>(range.end);
}

Decorations& EnsureStore(std::unique_ptr<Decorations>& store) {
  if (!store) store = std::make_unique<Decorations>();
  return *store;
}

template <class T>
void SortLineItemsIfNeeded(std::vector<T>& items) {
  if constexpr (std::is_same_v<T, InlayHint> || std::is_same_v<T, PhantomText>) {
    const auto by_column = [](const T& a, const T& b) { return a.column < b.column; };
    if (!std::is_sorted(items.begin(), items.end(), by_column)) {
      std::stable_sort(items.begin(), items.end(), by_column);
    }
  }
}

// Bounds retained staging memory for shared ReplaceRange providers when scrolling large files.
void PruneDistantStoreLines(IntRange visible, auto for_each_line, auto erase_line) {
  if (visible.isEmpty()) return;
  std::vector<std::size_t> lines;
  for_each_line([&](std::size_t line) { lines.push_back(line); });
  if (lines.size() <= kMaxRetainedRangeLines) return;
  const std::size_t min_keep =
      static_cast<std::size_t>(visible.start) > kRetainedRangeMargin
          ? static_cast<std::size_t>(visible.start) - kRetainedRangeMargin
          : 0;
  const std::size_t max_keep = static_cast<std::size_t>(visible.end) + kRetainedRangeMargin;
  for (std::size_t line : lines) {
    if (line < min_keep || line > max_keep) erase_line(line);
  }
}

template <class T, class Dirty>
void AcceptLineStore(std::unique_ptr<Decorations>& store_ptr, ApplyMode& slot_mode,
                     DecorationUpdate<LineDecorations<T>> update, IntRange visible, Dirty& dirty,
                     auto for_each, auto read_line, auto write_line, auto clear_family) {
  if (update.values.empty() && update.mode == ApplyMode::Merge) return;
  Decorations& store = EnsureStore(store_ptr);
  if (update.mode == ApplyMode::ReplaceAll) {
    // Mark previously populated lines dirty before clearing so shared families re-merge and
    // drop vanished lines for this provider without issuing a global Core clear.
    for_each(store, [&](std::size_t line, const auto&) { dirty.lines.insert(line); });
    clear_family(store);
    for (auto& [line, items] : update.values) {
      dirty.lines.insert(line);
      write_line(store, line, std::move(items));
    }
    slot_mode = ApplyMode::ReplaceAll;
    dirty.replace_all = true;
  } else if (update.mode == ApplyMode::ReplaceRange) {
    if (!visible.isEmpty()) dirty.replaced_ranges.push_back(visible);
    std::vector<std::size_t> to_erase;
    for_each(store, [&](std::size_t line, const auto&) {
      if (InRange(visible, line)) to_erase.push_back(line);
    });
    for (std::size_t line : to_erase) {
      dirty.lines.insert(line);
      write_line(store, line, std::vector<T>{});
    }
    for (auto& [line, items] : update.values) {
      if (!InRange(visible, line)) continue;
      dirty.lines.insert(line);
      write_line(store, line, std::move(items));
    }
    slot_mode = std::max(slot_mode, ApplyMode::ReplaceRange);
    if (slot_mode == ApplyMode::ReplaceRange) {
      PruneDistantStoreLines(
          visible,
          [&](auto&& fn) { for_each(store, [&](std::size_t line, const auto&) { fn(line); }); },
          [&](std::size_t line) { write_line(store, line, std::vector<T>{}); });
    }
  } else {
    for (auto& [line, items] : update.values) {
      if (items.empty()) continue;
      dirty.lines.insert(line);
      std::vector<T> combined = read_line(store, line);
      Append(combined, items);
      write_line(store, line, std::move(combined));
    }
  }
  dirty.changed = true;
}

template <class Dirty>
void AcceptLineBackgroundStore(std::unique_ptr<Decorations>& store_ptr, ApplyMode& slot_mode,
                               DecorationUpdate<std::map<std::size_t, LineBackground>> update, IntRange visible,
                               Dirty& dirty) {
  if (update.values.empty() && update.mode == ApplyMode::Merge) return;
  Decorations& store = EnsureStore(store_ptr);
  if (update.mode == ApplyMode::ReplaceAll) {
    store.forEachLineBackground([&](std::size_t line, const auto&) { dirty.lines.insert(line); });
    store.clearLineBackgrounds();
    for (const auto& [line, bg] : update.values) {
      dirty.lines.insert(line);
      store.setLineBackground(line, ToCoreLineBackground(bg));
    }
    slot_mode = ApplyMode::ReplaceAll;
    dirty.replace_all = true;
  } else if (update.mode == ApplyMode::ReplaceRange) {
    if (!visible.isEmpty()) dirty.replaced_ranges.push_back(visible);
    std::vector<std::size_t> to_erase;
    store.forEachLineBackground([&](std::size_t line, const auto&) {
      if (InRange(visible, line)) to_erase.push_back(line);
    });
    for (std::size_t line : to_erase) {
      dirty.lines.insert(line);
      store.setLineBackground(line, {});
    }
    for (const auto& [line, bg] : update.values) {
      if (!InRange(visible, line)) continue;
      dirty.lines.insert(line);
      store.setLineBackground(line, ToCoreLineBackground(bg));
    }
    slot_mode = std::max(slot_mode, ApplyMode::ReplaceRange);
    if (slot_mode == ApplyMode::ReplaceRange) {
      PruneDistantStoreLines(
          visible,
          [&](auto&& fn) { store.forEachLineBackground([&](std::size_t line, const auto&) { fn(line); }); },
          [&](std::size_t line) { store.setLineBackground(line, {}); });
    }
  } else {
    for (const auto& [line, bg] : update.values) {
      const CoreLineBackground next = ToCoreLineBackground(bg);
      if (next.isEmpty()) continue;
      dirty.lines.insert(line);
      store.setLineBackground(line, MergeCoreLineBackground(store.getLineBackground(line), next));
    }
  }
  dirty.changed = true;
}

template <class T, class Anchor, class Dirty>
void AcceptArrayStore(std::unique_ptr<Decorations>& store_ptr, ApplyMode& slot_mode,
                      DecorationUpdate<std::vector<T>> update, IntRange visible, Anchor anchor, Dirty& dirty,
                      auto read_array, auto write_array) {
  if (update.values.empty() && update.mode == ApplyMode::Merge) return;
  Decorations& store = EnsureStore(store_ptr);
  if (update.mode == ApplyMode::ReplaceAll) {
    write_array(store, std::move(update.values));
  } else {
    std::vector<T> current = read_array(store);
    if (update.mode == ApplyMode::ReplaceRange) {
      std::erase_if(current, [&](const T& item) { return InRange(visible, anchor(item)); });
      std::erase_if(update.values, [&](const T& item) { return !InRange(visible, anchor(item)); });
    }
    Append(current, update.values);
    write_array(store, std::move(current));
  }
  slot_mode = std::max(slot_mode, update.mode);
  dirty.changed = true;
}

template <class SlotVec, class T, class Dirty, class Replace, class Write>
void ApplyLineFamily(SlotVec& slots, DecorationType type, const Dirty& dirty, std::size_t count, bool shared,
                     auto for_each, auto read_line, auto clear_family, Replace replace, Write write) {
  ApplyMode strongest = ApplyMode::Merge;
  for (const auto& slot : slots) {
    if (!slot.capabilities.contains(type)) continue;
    if (const auto it = slot.modes.find(type); it != slot.modes.end()) {
      strongest = std::max(strongest, it->second);
    }
  }

  // Height-changing families (CodeLens/PhantomText) replace the full snapshot atomically to avoid
  // intermediate scroll events. Single-provider ReplaceAll also clears Core first in case an earlier
  // ReplaceRange wrote off-screen lines that were evicted from the single-provider staging store.
  const bool need_full_replace =
      (strongest == ApplyMode::ReplaceAll && std::is_invocable_v<Replace, LineDecorations<T>&&>) ||
      (!shared && dirty.replace_all);

  if (need_full_replace) {
    LineDecorations<T> merged_all;
    for (const auto& slot : slots) {
      if (!slot.store || !slot.capabilities.contains(type)) continue;
      for_each(*slot.store, [&](std::size_t line, const std::vector<T>& items) {
        if (line < count) Append(merged_all[line], items);
      });
    }
    for (auto& [_, items] : merged_all) SortLineItemsIfNeeded(items);

    if constexpr (std::is_invocable_v<Replace, LineDecorations<T>&&>) {
      replace(std::move(merged_all));
      return;
    } else {
      replace();
      std::vector<std::pair<std::size_t, std::vector<T>>> entries;
      entries.reserve(merged_all.size());
      for (auto& [line, items] : merged_all) entries.emplace_back(line, std::move(items));
      if (!entries.empty()) write(std::move(entries));
      return;
    }
  }

  std::set<std::size_t> target_lines;
  for (std::size_t line : dirty.lines) {
    if (line < count) target_lines.insert(line);
  }
  for (IntRange range : dirty.replaced_ranges) {
    if (range.isEmpty()) continue;
    for (std::size_t line = static_cast<std::size_t>(range.start); line < count && InRange(range, line); ++line) {
      target_lines.insert(line);
    }
  }

  std::vector<std::pair<std::size_t, std::vector<T>>> entries;
  entries.reserve(target_lines.size());
  for (std::size_t line : target_lines) {
    std::vector<T> combined;
    for (const auto& slot : slots) {
      if (!slot.store || !slot.capabilities.contains(type)) continue;
      Append(combined, read_line(*slot.store, line));
    }
    SortLineItemsIfNeeded(combined);
    entries.emplace_back(line, std::move(combined));
  }

  if (!entries.empty()) write(std::move(entries));

  // Single-provider ReplaceRange families (e.g. SyntaxHighlight on huge files) release their
  // staging tree right after writing into Core so no duplicate payload is retained while scrolling.
  if (!shared && strongest == ApplyMode::ReplaceRange) {
    for (auto& slot : slots) {
      if (slot.capabilities.contains(type)) {
        if (slot.store) clear_family(*slot.store);
        slot.modes.erase(type);
      }
    }
  }
}

template <class SlotVec, class Dirty, class ClearFn, class Write>
void ApplyLineBackgroundFamily(SlotVec& slots, const Dirty& dirty, std::size_t count, bool shared,
                               ClearFn clear, Write write) {
  ApplyMode strongest = ApplyMode::Merge;
  for (const auto& slot : slots) {
    if (!slot.capabilities.contains(DecorationType::LineBackground)) continue;
    if (const auto it = slot.modes.find(DecorationType::LineBackground); it != slot.modes.end()) {
      strongest = std::max(strongest, it->second);
    }
  }

  // Single-provider ReplaceAll clears Core first in case an earlier ReplaceRange wrote
  // off-screen lines that were evicted from the single-provider staging store.
  if (!shared && dirty.replace_all) {
    std::map<std::size_t, CoreLineBackground> merged_all;
    for (const auto& slot : slots) {
      if (!slot.store || !slot.capabilities.contains(DecorationType::LineBackground)) continue;
      slot.store->forEachLineBackground([&](std::size_t line, CoreLineBackground bg) {
        if (line < count) merged_all[line] = MergeCoreLineBackground(merged_all[line], bg);
      });
    }
    clear();
    Vector<std::pair<size_t, CoreLineBackground>> entries;
    entries.reserve(merged_all.size());
    for (const auto& [line, bg] : merged_all) entries.emplace_back(line, bg);
    if (!entries.empty()) write(std::move(entries));
    return;
  }

  std::set<std::size_t> target_lines;
  for (std::size_t line : dirty.lines) {
    if (line < count) target_lines.insert(line);
  }
  for (IntRange range : dirty.replaced_ranges) {
    if (range.isEmpty()) continue;
    for (std::size_t line = static_cast<std::size_t>(range.start); line < count && InRange(range, line); ++line) {
      target_lines.insert(line);
    }
  }

  Vector<std::pair<size_t, CoreLineBackground>> entries;
  entries.reserve(target_lines.size());
  for (std::size_t line : target_lines) {
    CoreLineBackground combined;
    for (const auto& slot : slots) {
      if (!slot.store || !slot.capabilities.contains(DecorationType::LineBackground)) continue;
      combined = MergeCoreLineBackground(combined, slot.store->getLineBackground(line));
    }
    entries.emplace_back(line, combined);
  }

  if (!entries.empty()) write(std::move(entries));

  // Release unshared ReplaceRange staging immediately after flushing into Core.
  if (!shared && strongest == ApplyMode::ReplaceRange) {
    for (auto& slot : slots) {
      if (slot.capabilities.contains(DecorationType::LineBackground)) {
        if (slot.store) slot.store->clearLineBackgrounds();
        slot.modes.erase(DecorationType::LineBackground);
      }
    }
  }
}

template <class SlotVec, class T, class Write>
void ApplyArrayFamily(SlotVec& slots, DecorationType type, auto read_array, Write write) {
  std::vector<T> merged;
  for (const auto& slot : slots) {
    if (slot.store && slot.capabilities.contains(type)) {
      Append(merged, read_array(*slot.store));
    }
  }
  write(std::move(merged));
}

}  // namespace

CoreLineBackground ToCoreLineBackground(const LineBackground& background) {
  return {ToOptionalArgb(background.line_color), ToOptionalArgb(background.gutter_color)};
}

void DecorationPipeline::AddProvider(std::uint64_t id, std::set<DecorationType> capabilities) {
  slots_.push_back(Slot{id, std::move(capabilities), {}, nullptr});
}

void DecorationPipeline::RemoveProvider(std::uint64_t id, EditorCore& core, const CoreDocument& document,
                                        const Dispatch& dispatch) {
  const auto it = std::ranges::find_if(slots_, [id](const Slot& slot) { return slot.id == id; });
  if (it == slots_.end()) return;

  const auto removed_caps = it->capabilities;
  // Record every line contributed by the departing slot before erasing it so remaining
  // providers sharing the same DecorationType re-merge those lines cleanly.
  MarkSlotLinesDirty(*it);
  slots_.erase(it);

  bool any_remaining_dirty = false;
  for (DecorationType type : removed_caps) {
    if (ProviderCount(type) == 0) {
      dirty_.erase(type);
      Clear(type, core, dispatch);
    } else {
      any_remaining_dirty = true;
    }
  }
  if (any_remaining_dirty) {
    Apply(core, document, dispatch);
  }
}

std::size_t DecorationPipeline::ProviderCount(DecorationType type) const {
  return static_cast<std::size_t>(std::ranges::count_if(
      slots_, [type](const Slot& slot) { return slot.capabilities.contains(type); }));
}

void DecorationPipeline::ResetDocument() {
  for (auto& slot : slots_) {
    slot.modes.clear();
    slot.store.reset();
  }
  dirty_.clear();
}

void DecorationPipeline::AdjustForEdit(const std::vector<TextChange>& changes) {
  if (changes.empty()) return;
  const bool any_store = std::ranges::any_of(slots_, [](const Slot& slot) { return slot.store != nullptr; });
  if (!any_store) return;

  for (const auto& change : changes) {
    const TextPosition new_end = TextEditUtils::positionAfterText(change.range.start, change.new_text);
    for (auto& slot : slots_) {
      if (slot.store) {
        slot.store->adjustForEdit(change.range, new_end);
        // Match Core's invariant: any text change clears occurrence highlights across all lines.
        slot.store->clearDocumentHighlights();
      }
    }
  }
}

void DecorationPipeline::Accept(std::uint64_t id, IntRange visible, DecorationResult result) {
  Slot* slot = FindSlot(id);
  if (!slot) return;
  const auto& types = slot->capabilities;

  const auto mode_of = [&](DecorationType type) -> ApplyMode& {
    return slot->modes.try_emplace(type, ApplyMode::Merge).first->second;
  };
  const auto accept_span = [&](DecorationType type, SpanLayer layer, auto&& update) {
    if (!types.contains(type)) return;
    AcceptLineStore<StyleSpan>(
        slot->store, mode_of(type), std::move(update), visible, dirty_[type],
        [layer](const Decorations& s, auto&& fn) { s.forEachLayerSpan(layer, std::forward<decltype(fn)>(fn)); },
        [layer](const Decorations& s, std::size_t line) -> const auto& { return s.getLineSpans(line, layer); },
        [layer](Decorations& s, std::size_t line, std::vector<StyleSpan>&& items) {
          s.setLineSpans(line, layer, std::move(items));
        },
        [layer](Decorations& s) { s.clearHighlights(layer); });
  };

  accept_span(DecorationType::SyntaxHighlight, SpanLayer::SYNTAX, std::move(result.syntax_spans));
  accept_span(DecorationType::SemanticHighlight, SpanLayer::SEMANTIC, std::move(result.semantic_spans));
  accept_span(DecorationType::OverlayHighlight, SpanLayer::OVERLAY, std::move(result.overlay_spans));

  if (types.contains(DecorationType::InlayHint)) {
    AcceptLineStore<InlayHint>(
        slot->store, mode_of(DecorationType::InlayHint), std::move(result.inlay_hints), visible,
        dirty_[DecorationType::InlayHint],
        [](const Decorations& s, auto&& fn) { s.forEachInlayHint(std::forward<decltype(fn)>(fn)); },
        [](const Decorations& s, std::size_t line) -> const auto& { return s.getLineInlayHints(line); },
        [](Decorations& s, std::size_t line, std::vector<InlayHint>&& items) {
          s.setLineInlayHints(line, std::move(items));
        },
        [](Decorations& s) { s.clearInlayHints(); });
  }
  if (types.contains(DecorationType::Diagnostic)) {
    AcceptLineStore<Diagnostic>(
        slot->store, mode_of(DecorationType::Diagnostic), std::move(result.diagnostics), visible,
        dirty_[DecorationType::Diagnostic],
        [](const Decorations& s, auto&& fn) { s.forEachDiagnostic(std::forward<decltype(fn)>(fn)); },
        [](const Decorations& s, std::size_t line) -> const auto& { return s.getLineDiagnostics(line); },
        [](Decorations& s, std::size_t line, std::vector<Diagnostic>&& items) {
          s.setLineDiagnostics(line, std::move(items));
        },
        [](Decorations& s) { s.clearDiagnostics(); });
  }
  if (types.contains(DecorationType::DocumentHighlight)) {
    AcceptLineStore<DocumentHighlight>(
        slot->store, mode_of(DecorationType::DocumentHighlight), std::move(result.document_highlights), visible,
        dirty_[DecorationType::DocumentHighlight],
        [](const Decorations& s, auto&& fn) { s.forEachDocumentHighlight(std::forward<decltype(fn)>(fn)); },
        [](const Decorations& s, std::size_t line) -> const auto& { return s.getLineDocumentHighlights(line); },
        [](Decorations& s, std::size_t line, std::vector<DocumentHighlight>&& items) {
          s.setLineDocumentHighlights(line, std::move(items));
        },
        [](Decorations& s) { s.clearDocumentHighlights(); });
  }
  if (types.contains(DecorationType::GutterIcon)) {
    AcceptLineStore<GutterIcon>(
        slot->store, mode_of(DecorationType::GutterIcon), std::move(result.gutter_icons), visible,
        dirty_[DecorationType::GutterIcon],
        [](const Decorations& s, auto&& fn) { s.forEachGutterIcon(std::forward<decltype(fn)>(fn)); },
        [](const Decorations& s, std::size_t line) -> const auto& { return s.getLineGutterIcons(line); },
        [](Decorations& s, std::size_t line, std::vector<GutterIcon>&& items) {
          s.setLineGutterIcons(line, std::move(items));
        },
        [](Decorations& s) { s.clearGutterIcons(); });
  }
  if (types.contains(DecorationType::LineBackground)) {
    AcceptLineBackgroundStore(slot->store, mode_of(DecorationType::LineBackground), std::move(result.line_backgrounds),
                              visible, dirty_[DecorationType::LineBackground]);
  }
  if (types.contains(DecorationType::PhantomText)) {
    AcceptLineStore<PhantomText>(
        slot->store, mode_of(DecorationType::PhantomText), std::move(result.phantom_texts), visible,
        dirty_[DecorationType::PhantomText],
        [](const Decorations& s, auto&& fn) { s.forEachPhantomText(std::forward<decltype(fn)>(fn)); },
        [](const Decorations& s, std::size_t line) -> const auto& { return s.getLinePhantomTexts(line); },
        [](Decorations& s, std::size_t line, std::vector<PhantomText>&& items) {
          s.setLinePhantomTexts(line, std::move(items));
        },
        [](Decorations& s) { s.clearPhantomTexts(); });
  }
  if (types.contains(DecorationType::CodeLens)) {
    AcceptLineStore<CodeLensItem>(
        slot->store, mode_of(DecorationType::CodeLens), std::move(result.code_lens_items), visible,
        dirty_[DecorationType::CodeLens],
        [](const Decorations& s, auto&& fn) { s.forEachCodeLens(std::forward<decltype(fn)>(fn)); },
        [](const Decorations& s, std::size_t line) -> const auto& { return s.getLineCodeLens(line); },
        [](Decorations& s, std::size_t line, std::vector<CodeLensItem>&& items) {
          s.setLineCodeLens(line, std::move(items));
        },
        [](Decorations& s) { s.clearCodeLens(); });
  }
  if (types.contains(DecorationType::Link)) {
    AcceptLineStore<LinkSpan>(
        slot->store, mode_of(DecorationType::Link), std::move(result.links), visible, dirty_[DecorationType::Link],
        [](const Decorations& s, auto&& fn) { s.forEachLink(std::forward<decltype(fn)>(fn)); },
        [](const Decorations& s, std::size_t line) -> const auto& { return s.getLineLinks(line); },
        [](Decorations& s, std::size_t line, std::vector<LinkSpan>&& items) {
          s.setLineLinks(line, std::move(items));
        },
        [](Decorations& s) { s.clearLinks(); });
  }
  if (types.contains(DecorationType::IndentGuide)) {
    AcceptArrayStore<IndentGuide>(
        slot->store, mode_of(DecorationType::IndentGuide), std::move(result.indent_guides), visible,
        [](const IndentGuide& g) { return g.start.line; }, dirty_[DecorationType::IndentGuide],
        [](const Decorations& s) -> const auto& { return s.getIndentGuides(); },
        [](Decorations& s, std::vector<IndentGuide>&& v) { s.setIndentGuides(std::move(v)); });
  }
  if (types.contains(DecorationType::BracketGuide)) {
    AcceptArrayStore<BracketGuide>(
        slot->store, mode_of(DecorationType::BracketGuide), std::move(result.bracket_guides), visible,
        [](const BracketGuide& g) { return g.parent.line; }, dirty_[DecorationType::BracketGuide],
        [](const Decorations& s) -> const auto& { return s.getBracketGuides(); },
        [](Decorations& s, std::vector<BracketGuide>&& v) { s.setBracketGuides(std::move(v)); });
  }
  if (types.contains(DecorationType::FlowGuide)) {
    AcceptArrayStore<FlowGuide>(
        slot->store, mode_of(DecorationType::FlowGuide), std::move(result.flow_guides), visible,
        [](const FlowGuide& g) { return g.start.line; }, dirty_[DecorationType::FlowGuide],
        [](const Decorations& s) -> const auto& { return s.getFlowGuides(); },
        [](Decorations& s, std::vector<FlowGuide>&& v) { s.setFlowGuides(std::move(v)); });
  }
  if (types.contains(DecorationType::SeparatorGuide)) {
    AcceptArrayStore<SeparatorGuide>(
        slot->store, mode_of(DecorationType::SeparatorGuide), std::move(result.separator_guides), visible,
        [](const SeparatorGuide& g) { return static_cast<std::size_t>(std::max(0, g.line)); },
        dirty_[DecorationType::SeparatorGuide],
        [](const Decorations& s) -> const auto& { return s.getSeparatorGuides(); },
        [](Decorations& s, std::vector<SeparatorGuide>&& v) { s.setSeparatorGuides(std::move(v)); });
  }
  if (types.contains(DecorationType::FoldRegion)) {
    AcceptArrayStore<FoldRegion>(
        slot->store, mode_of(DecorationType::FoldRegion), std::move(result.fold_regions), visible,
        [](const FoldRegion& f) { return f.start_line; }, dirty_[DecorationType::FoldRegion],
        [](const Decorations& s) -> const auto& { return s.getFoldRegions(); },
        [](Decorations& s, std::vector<FoldRegion>&& v) { s.setFoldRegions(std::move(v)); });
  }
}

void DecorationPipeline::Apply(EditorCore& core, const CoreDocument& document, const Dispatch& dispatch) {
  auto pending = std::exchange(dirty_, {});
  const auto count = document.getLineCount();

  const auto apply_span = [&](DecorationType type, SpanLayer layer, const FamilyDirty& dirty, bool shared) {
    ApplyLineFamily<decltype(slots_), StyleSpan>(
        slots_, type, dirty, count, shared,
        [layer](const Decorations& s, auto&& fn) { s.forEachLayerSpan(layer, std::forward<decltype(fn)>(fn)); },
        [layer](const Decorations& s, std::size_t line) -> const auto& { return s.getLineSpans(line, layer); },
        [layer](Decorations& s) { s.clearHighlights(layer); },
        [&] { dispatch(core.clearHighlights(layer)); },
        [&](auto entries) { dispatch(core.setBatchLineSpans(layer, std::move(entries))); });
  };

  for (const auto& [type, dirty] : pending) {
    if (!dirty.changed) continue;
    const bool shared = ProviderCount(type) >= 2;
    switch (type) {
    case DecorationType::SyntaxHighlight:
      apply_span(type, SpanLayer::SYNTAX, dirty, shared);
      break;
    case DecorationType::SemanticHighlight:
      apply_span(type, SpanLayer::SEMANTIC, dirty, shared);
      break;
    case DecorationType::OverlayHighlight:
      apply_span(type, SpanLayer::OVERLAY, dirty, shared);
      break;
    case DecorationType::InlayHint:
      ApplyLineFamily<decltype(slots_), InlayHint>(
          slots_, type, dirty, count, shared,
          [](const Decorations& s, auto&& fn) { s.forEachInlayHint(std::forward<decltype(fn)>(fn)); },
          [](const Decorations& s, std::size_t line) -> const auto& { return s.getLineInlayHints(line); },
          [](Decorations& s) { s.clearInlayHints(); },
          [&] { dispatch(core.clearInlayHints()); },
          [&](auto entries) { dispatch(core.setBatchLineInlayHints(std::move(entries))); });
      break;
    case DecorationType::Diagnostic:
      ApplyLineFamily<decltype(slots_), Diagnostic>(
          slots_, type, dirty, count, shared,
          [](const Decorations& s, auto&& fn) { s.forEachDiagnostic(std::forward<decltype(fn)>(fn)); },
          [](const Decorations& s, std::size_t line) -> const auto& { return s.getLineDiagnostics(line); },
          [](Decorations& s) { s.clearDiagnostics(); },
          [&] { dispatch(core.clearDiagnostics()); },
          [&](auto entries) { dispatch(core.setBatchLineDiagnostics(std::move(entries))); });
      break;
    case DecorationType::DocumentHighlight:
      ApplyLineFamily<decltype(slots_), DocumentHighlight>(
          slots_, type, dirty, count, shared,
          [](const Decorations& s, auto&& fn) { s.forEachDocumentHighlight(std::forward<decltype(fn)>(fn)); },
          [](const Decorations& s, std::size_t line) -> const auto& { return s.getLineDocumentHighlights(line); },
          [](Decorations& s) { s.clearDocumentHighlights(); },
          [&] { dispatch(core.clearDocumentHighlights()); },
          [&](auto entries) { dispatch(core.setBatchLineDocumentHighlights(std::move(entries))); });
      break;
    case DecorationType::GutterIcon:
      ApplyLineFamily<decltype(slots_), GutterIcon>(
          slots_, type, dirty, count, shared,
          [](const Decorations& s, auto&& fn) { s.forEachGutterIcon(std::forward<decltype(fn)>(fn)); },
          [](const Decorations& s, std::size_t line) -> const auto& { return s.getLineGutterIcons(line); },
          [](Decorations& s) { s.clearGutterIcons(); },
          [&] { dispatch(core.clearGutterIcons()); },
          [&](auto entries) { dispatch(core.setBatchLineGutterIcons(std::move(entries))); });
      break;
    case DecorationType::LineBackground:
      ApplyLineBackgroundFamily(
          slots_, dirty, count, shared,
          [&] { dispatch(core.clearLineBackgrounds()); },
          [&](auto entries) { dispatch(core.setBatchLineBackgrounds(std::move(entries))); });
      break;
    case DecorationType::PhantomText:
      ApplyLineFamily<decltype(slots_), PhantomText>(
          slots_, type, dirty, count, shared,
          [](const Decorations& s, auto&& fn) { s.forEachPhantomText(std::forward<decltype(fn)>(fn)); },
          [](const Decorations& s, std::size_t line) -> const auto& { return s.getLinePhantomTexts(line); },
          [](Decorations& s) { s.clearPhantomTexts(); },
          [&](auto values) { dispatch(core.replaceAllPhantomTexts(std::move(values))); },
          [&](auto entries) { dispatch(core.setBatchLinePhantomTexts(std::move(entries))); });
      break;
    case DecorationType::CodeLens:
      ApplyLineFamily<decltype(slots_), CodeLensItem>(
          slots_, type, dirty, count, shared,
          [](const Decorations& s, auto&& fn) { s.forEachCodeLens(std::forward<decltype(fn)>(fn)); },
          [](const Decorations& s, std::size_t line) -> const auto& { return s.getLineCodeLens(line); },
          [](Decorations& s) { s.clearCodeLens(); },
          [&](auto values) { dispatch(core.replaceAllCodeLens(std::move(values))); },
          [&](auto entries) { dispatch(core.setBatchLineCodeLens(std::move(entries))); });
      break;
    case DecorationType::Link:
      ApplyLineFamily<decltype(slots_), LinkSpan>(
          slots_, type, dirty, count, shared,
          [](const Decorations& s, auto&& fn) { s.forEachLink(std::forward<decltype(fn)>(fn)); },
          [](const Decorations& s, std::size_t line) -> const auto& { return s.getLineLinks(line); },
          [](Decorations& s) { s.clearLinks(); },
          [&] { dispatch(core.clearLinks()); },
          [&](auto entries) { dispatch(core.setBatchLineLinks(std::move(entries))); });
      break;
    case DecorationType::IndentGuide:
      ApplyArrayFamily<decltype(slots_), IndentGuide>(
          slots_, type,
          [](const Decorations& s) -> const auto& { return s.getIndentGuides(); },
          [&](auto entries) { dispatch(core.setIndentGuides(std::move(entries))); });
      break;
    case DecorationType::BracketGuide:
      ApplyArrayFamily<decltype(slots_), BracketGuide>(
          slots_, type,
          [](const Decorations& s) -> const auto& { return s.getBracketGuides(); },
          [&](auto entries) { dispatch(core.setBracketGuides(std::move(entries))); });
      break;
    case DecorationType::FlowGuide:
      ApplyArrayFamily<decltype(slots_), FlowGuide>(
          slots_, type,
          [](const Decorations& s) -> const auto& { return s.getFlowGuides(); },
          [&](auto entries) { dispatch(core.setFlowGuides(std::move(entries))); });
      break;
    case DecorationType::SeparatorGuide:
      ApplyArrayFamily<decltype(slots_), SeparatorGuide>(
          slots_, type,
          [](const Decorations& s) -> const auto& { return s.getSeparatorGuides(); },
          [&](auto entries) { dispatch(core.setSeparatorGuides(std::move(entries))); });
      break;
    case DecorationType::FoldRegion:
      ApplyArrayFamily<decltype(slots_), FoldRegion>(
          slots_, type,
          [](const Decorations& s) -> const auto& { return s.getFoldRegions(); },
          [&](auto entries) { dispatch(core.setFoldRegions(std::move(entries))); });
      break;
    }
  }
}

void DecorationPipeline::Clear(DecorationType type, EditorCore& core, const Dispatch& dispatch) {
  switch (type) {
  case DecorationType::SyntaxHighlight: dispatch(core.clearHighlights(SpanLayer::SYNTAX)); break;
  case DecorationType::SemanticHighlight: dispatch(core.clearHighlights(SpanLayer::SEMANTIC)); break;
  case DecorationType::OverlayHighlight: dispatch(core.clearHighlights(SpanLayer::OVERLAY)); break;
  case DecorationType::InlayHint: dispatch(core.clearInlayHints()); break;
  case DecorationType::Diagnostic: dispatch(core.clearDiagnostics()); break;
  case DecorationType::DocumentHighlight: dispatch(core.clearDocumentHighlights()); break;
  case DecorationType::GutterIcon: dispatch(core.clearGutterIcons()); break;
  case DecorationType::LineBackground: dispatch(core.clearLineBackgrounds()); break;
  case DecorationType::PhantomText: dispatch(core.clearPhantomTexts()); break;
  case DecorationType::CodeLens: dispatch(core.clearCodeLens()); break;
  case DecorationType::Link: dispatch(core.clearLinks()); break;
  case DecorationType::IndentGuide: dispatch(core.setIndentGuides({})); break;
  case DecorationType::BracketGuide: dispatch(core.setBracketGuides({})); break;
  case DecorationType::FlowGuide: dispatch(core.setFlowGuides({})); break;
  case DecorationType::SeparatorGuide: dispatch(core.setSeparatorGuides({})); break;
  case DecorationType::FoldRegion: dispatch(core.setFoldRegions({})); break;
  }
}

DecorationPipeline::Slot* DecorationPipeline::FindSlot(std::uint64_t id) {
  const auto it = std::ranges::find_if(slots_, [id](const Slot& slot) { return slot.id == id; });
  return it != slots_.end() ? &(*it) : nullptr;
}

void DecorationPipeline::MarkSlotLinesDirty(const Slot& slot) {
  if (!slot.store) return;
  const Decorations& store = *slot.store;
  const auto mark_lines = [&](DecorationType type, auto for_each) {
    if (!slot.capabilities.contains(type)) return;
    auto& d = dirty_[type];
    for_each([&](std::size_t line, const auto&) { d.lines.insert(line); });
    d.changed = true;
  };
  const auto mark_array = [&](DecorationType type) {
    if (slot.capabilities.contains(type)) dirty_[type].changed = true;
  };

  mark_lines(DecorationType::SyntaxHighlight,
             [&](auto&& fn) { store.forEachLayerSpan(SpanLayer::SYNTAX, std::forward<decltype(fn)>(fn)); });
  mark_lines(DecorationType::SemanticHighlight,
             [&](auto&& fn) { store.forEachLayerSpan(SpanLayer::SEMANTIC, std::forward<decltype(fn)>(fn)); });
  mark_lines(DecorationType::OverlayHighlight,
             [&](auto&& fn) { store.forEachLayerSpan(SpanLayer::OVERLAY, std::forward<decltype(fn)>(fn)); });
  mark_lines(DecorationType::InlayHint, [&](auto&& fn) { store.forEachInlayHint(std::forward<decltype(fn)>(fn)); });
  mark_lines(DecorationType::Diagnostic, [&](auto&& fn) { store.forEachDiagnostic(std::forward<decltype(fn)>(fn)); });
  mark_lines(DecorationType::DocumentHighlight,
             [&](auto&& fn) { store.forEachDocumentHighlight(std::forward<decltype(fn)>(fn)); });
  mark_lines(DecorationType::GutterIcon, [&](auto&& fn) { store.forEachGutterIcon(std::forward<decltype(fn)>(fn)); });
  mark_lines(DecorationType::LineBackground,
             [&](auto&& fn) { store.forEachLineBackground(std::forward<decltype(fn)>(fn)); });
  mark_lines(DecorationType::PhantomText, [&](auto&& fn) { store.forEachPhantomText(std::forward<decltype(fn)>(fn)); });
  mark_lines(DecorationType::CodeLens, [&](auto&& fn) { store.forEachCodeLens(std::forward<decltype(fn)>(fn)); });
  mark_lines(DecorationType::Link, [&](auto&& fn) { store.forEachLink(std::forward<decltype(fn)>(fn)); });
  mark_array(DecorationType::IndentGuide);
  mark_array(DecorationType::BracketGuide);
  mark_array(DecorationType::FlowGuide);
  mark_array(DecorationType::SeparatorGuide);
  mark_array(DecorationType::FoldRegion);
}

}  // namespace detail
}  // namespace huxerui::codeeditor
