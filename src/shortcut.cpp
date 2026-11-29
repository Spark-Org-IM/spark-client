#include "shortcut.h"

#include <algorithm>
#include <cctype>

namespace spark {

std::optional<std::string> NormalizeShortcutKey(const std::string& key) {
  std::string value;
  for (const char c : key) {
    if (c == ' ' || c == '\t') continue;
    value.push_back(static_cast<char>(std::tolower(
        static_cast<unsigned char>(c))));
  }
  if (value.empty()) return std::nullopt;

  if (value.rfind("ctrl-", 0) == 0 || value.rfind("ctrl+", 0) == 0) {
    if (value.size() != 6) return std::nullopt;
    const char letter = value[5];
    if (letter < 'a' || letter > 'z') return std::nullopt;
    return "ctrl-" + std::string(1, letter);
  }
  if (value.rfind("alt-", 0) == 0 || value.rfind("alt+", 0) == 0) {
    if (value.size() != 5) return std::nullopt;
    const char letter = value[4];
    if (letter < 'a' || letter > 'z') return std::nullopt;
    return "alt-" + std::string(1, letter);
  }
  if (value.size() >= 2 && value.size() <= 3 && value[0] == 'f') {
    const std::string digits = value.substr(1);
    for (const char c : digits) {
      if (c < '0' || c > '9') return std::nullopt;
    }
    const int number = std::stoi(digits);
    if (number >= 1 && number <= 12) return "f" + std::to_string(number);
  }
  return std::nullopt;
}

bool ShortcutKeyTaken(const std::vector<ShortcutBinding>& bindings,
                      const std::string& key, const std::string& exceptId) {
  for (const ShortcutBinding& binding : bindings) {
    if (binding.id == exceptId) continue;
    if (binding.key == key) return true;
  }
  return false;
}

}  // namespace spark
