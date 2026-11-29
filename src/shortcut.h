#pragma once

#include <optional>
#include <string>
#include <vector>

#include "config.h"

namespace spark {

// Global extension shortcuts use a small, unambiguous key space: Ctrl+letter
// or F1-F12. Returns the canonical lower-case form ("ctrl-n", "f5") or
// nullopt when the key is not allowed.
std::optional<std::string> NormalizeShortcutKey(const std::string& key);

// True when another shortcut already uses `key`.
bool ShortcutKeyTaken(const std::vector<ShortcutBinding>& bindings,
                      const std::string& key, const std::string& exceptId);

}  // namespace spark
