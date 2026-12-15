#pragma once

#include <cstdint>
#include <functional>
#include <variant>

#include <huxerui/codeeditor/types.h>
#include "core/macro.h"

namespace huxerui::codeeditor {


using KeyMapEntry = std::variant<EditorCommandId, HashMap<KeyChord, EditorCommandId, KeyChordHash>>;

class KeyMap {
 public:
  void addBinding(const KeyBinding& binding);
  const KeyMapEntry* lookup(const KeyChord& chord) const;
  Vector<KeyBinding> getBindings() const;
  static KeyMap createDefault();

 private:
  HashMap<KeyChord, KeyMapEntry, KeyChordHash> m_entries_;
};

enum class ResolveStatus : uint8_t {
  MATCHED,
  PENDING,
  NO_MATCH,
};

struct ResolveResult {
  ResolveStatus status{ResolveStatus::NO_MATCH};
  EditorCommandId command{0};
};

class KeyResolver {
 public:
  explicit KeyResolver(int64_t pending_timeout_ms = 2000);

  void setKeyMap(KeyMap key_map);
  ResolveResult resolve(const KeyChord& chord);
  bool isPending() const { return m_pending_; }

 private:
  void cancelPending();
  int64_t m_pending_timeout_ms_;
  KeyMap m_key_map_;
  bool m_pending_{false};
  int64_t m_pending_time_{0};
  const HashMap<KeyChord, EditorCommandId, KeyChordHash>* m_pending_sub_map_{nullptr};
};

}  // namespace huxerui::codeeditor
