#include "i18n.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#elif defined(__linux__)
#include <climits>
#include <unistd.h>
#endif

#ifndef SPARK_LOCALE_DIR
#define SPARK_LOCALE_DIR ""
#endif

namespace spark {
namespace {

struct Catalog {
  std::unordered_map<std::string, std::string> entries;
};

struct I18nState {
  std::mutex mutex;
  std::string active_language = "zh-cn";
  // Normalized requested language -> loaded catalog (nullptr when absent).
  std::unordered_map<std::string, std::shared_ptr<Catalog>> catalogs;
  // Resolved file path -> parsed catalog, so aliases share one parse.
  std::unordered_map<std::string, std::shared_ptr<Catalog>> files;
  bool dirs_computed = false;
  std::vector<std::string> locale_dirs;
};

I18nState& State() {
  static I18nState state;
  return state;
}

std::string TrimAscii(const std::string& value) {
  std::size_t begin = 0;
  while (begin < value.size() &&
         (value[begin] == ' ' || value[begin] == '\t' ||
          value[begin] == '\r' || value[begin] == '\n')) {
    ++begin;
  }
  std::size_t end = value.size();
  while (end > begin && (value[end - 1] == ' ' || value[end - 1] == '\t' ||
                         value[end - 1] == '\r' || value[end - 1] == '\n')) {
    --end;
  }
  return value.substr(begin, end - begin);
}

std::string LowerAscii(std::string value) {
  for (char& c : value) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  }
  return value;
}

// Normalizes a locale/language tag to the lower-case BCP 47-ish form used by
// the client: "zh_CN.UTF-8" -> "zh-cn", "de_DE@euro" -> "de-de".
std::string NormalizeTag(const std::string& raw) {
  std::string value = TrimAscii(raw);
  const std::size_t dot = value.find('.');
  if (dot != std::string::npos) value.resize(dot);
  const std::size_t at = value.find('@');
  if (at != std::string::npos) value.resize(at);
  value = LowerAscii(value);
  for (char& c : value) {
    if (c == '_') c = '-';
  }
  // Strip stray leading/trailing dashes.
  while (!value.empty() && value.front() == '-') value.erase(value.begin());
  while (!value.empty() && value.back() == '-') value.pop_back();
  if (value == "c" || value == "posix" || value == "c.utf-8" ||
      value == "c-utf-8") {
    return {};
  }
  return value;
}

std::string EnvValue(const char* name) {
  const char* value = std::getenv(name);
  return value == nullptr ? std::string{} : std::string(value);
}

std::string NormalizeLocaleKey(const std::string& tag) {
  std::string key = LowerAscii(TrimAscii(tag));
  for (char& c : key) {
    if (c == '-') c = '_';
  }
  return key;
}

std::string ExecutableDir() {
#ifdef _WIN32
  wchar_t buffer[32768];
  const DWORD length = GetModuleFileNameW(nullptr, buffer, 32768);
  if (length > 0 && length < 32768) {
    const std::filesystem::path path(std::wstring(buffer, length));
    return path.parent_path().string();
  }
#elif defined(__linux__)
  char buffer[PATH_MAX];
  const ssize_t length = readlink("/proc/self/exe", buffer, sizeof(buffer) - 1);
  if (length > 0) {
    buffer[length] = '\0';
    const std::filesystem::path path(buffer);
    return path.parent_path().string();
  }
#endif
  return {};
}

std::vector<std::string> BuildLocaleDirs() {
  std::vector<std::string> dirs;
  auto add = [&dirs](const std::filesystem::path& path) {
    if (path.empty()) return;
    const std::string value = path.lexically_normal().string();
    if (value.empty()) return;
    if (std::find(dirs.begin(), dirs.end(), value) == dirs.end()) {
      dirs.push_back(value);
    }
  };

  const std::string override_dir = TrimAscii(EnvValue("SPARK_LOCALE_DIR"));
  if (!override_dir.empty()) add(override_dir);

  const std::string exe_dir = ExecutableDir();
  if (!exe_dir.empty()) {
    const std::filesystem::path base(exe_dir);
    // Build tree: po/ is copied next to the binary (or one level up for
    // multi-config generators such as Visual Studio).
    add(base / "po");
    add(base / "locale");
    add(base.parent_path() / "po");
    add(base.parent_path() / "locale");
    add(base.parent_path() / "share" / "spark-client" / "locale");
  }
  if (SPARK_LOCALE_DIR[0] != '\0') add(std::filesystem::path(SPARK_LOCALE_DIR));
  return dirs;
}

const std::vector<std::string>& LocaleDirsLocked() {
  I18nState& state = State();
  if (!state.dirs_computed) {
    state.locale_dirs = BuildLocaleDirs();
    state.dirs_computed = true;
  }
  return state.locale_dirs;
}

// Returns candidate catalog keys in priority order for a normalized tag.
// Chinese regions map onto the script-based filenames Weblate uses
// (zh_Hans.po / zh_Hant.po), while also accepting zh_CN.po / zh_TW.po.
std::vector<std::string> CandidateLocaleKeys(const std::string& tag) {
  std::vector<std::string> keys;
  auto add = [&keys](const std::string& key) {
    if (key.empty()) return;
    if (std::find(keys.begin(), keys.end(), key) == keys.end()) {
      keys.push_back(key);
    }
  };

  const std::string key = NormalizeLocaleKey(tag);
  add(key);

  const std::size_t dash = key.find('_');
  const std::string base = dash == std::string::npos ? key : key.substr(0, dash);
  if (base == "zh") {
    const bool traditional =
        key.find("hant") != std::string::npos ||
        key.find("tw") != std::string::npos ||
        key.find("hk") != std::string::npos ||
        key.find("mo") != std::string::npos;
    if (traditional) {
      add("zh_hant");
      add("zh_tw");
      add("zh_hk");
      add("zh_hans");
      add("zh_cn");
    } else {
      add("zh_hans");
      add("zh_cn");
      add("zh_sg");
    }
    add("zh");
    return keys;
  }

  add(base);
  return keys;
}

bool IsTraditionalChineseKey(const std::string& key) {
  return key.find("hant") != std::string::npos ||
         key.find("tw") != std::string::npos ||
         key.find("hk") != std::string::npos ||
         key.find("mo") != std::string::npos;
}

// Finds a .po catalog for `keys` by scanning the locale directories. File
// names are matched case-insensitively so zh_Hans.po and zh_hans.po both work.
std::string FindCatalogFileLocked(const std::vector<std::string>& keys) {
  namespace fs = std::filesystem;
  for (const std::string& dir : LocaleDirsLocked()) {
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) continue;
    std::unordered_map<std::string, std::string> index;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end;
         it.increment(ec)) {
      if (!it->is_regular_file(ec)) continue;
      const fs::path& path = it->path();
      if (LowerAscii(path.extension().string()) != ".po") continue;
      index.emplace(NormalizeLocaleKey(path.stem().string()), path.string());
    }
    for (const std::string& key : keys) {
      const auto found = index.find(key);
      if (found != index.end()) return found->second;
    }
  }
  return {};
}

// ---------------------------------------------------------------------------
// Minimal gettext .po reader
// ---------------------------------------------------------------------------

std::string DecodePoString(const std::string& input, bool& ok) {
  ok = true;
  if (input.size() < 2 || input.front() != '"' || input.back() != '"') {
    ok = false;
    return {};
  }
  std::string out;
  for (std::size_t i = 1; i + 1 < input.size(); ++i) {
    const char c = input[i];
    if (c != '\\') {
      out.push_back(c);
      continue;
    }
    if (i + 2 > input.size()) {
      ok = false;
      break;
    }
    const char escape = input[++i];
    switch (escape) {
      case 'n': out.push_back('\n'); break;
      case 't': out.push_back('\t'); break;
      case 'r': out.push_back('\r'); break;
      case 'a': out.push_back('\a'); break;
      case 'b': out.push_back('\b'); break;
      case 'f': out.push_back('\f'); break;
      case 'v': out.push_back('\v'); break;
      case '"': out.push_back('"'); break;
      case '\\': out.push_back('\\'); break;
      case 'x': {
        unsigned value = 0;
        int digits = 0;
        while (i + 1 < input.size() - 1 && digits < 2) {
          const char h = input[i + 1];
          unsigned digit = 0;
          if (h >= '0' && h <= '9') digit = static_cast<unsigned>(h - '0');
          else if (h >= 'a' && h <= 'f') digit = static_cast<unsigned>(h - 'a' + 10);
          else if (h >= 'A' && h <= 'F') digit = static_cast<unsigned>(h - 'A' + 10);
          else break;
          value = value * 16 + digit;
          ++i;
          ++digits;
        }
        if (digits > 0) out.push_back(static_cast<char>(value));
        break;
      }
      default:
        if (escape >= '0' && escape <= '7') {
          unsigned value = static_cast<unsigned>(escape - '0');
          for (int n = 0; n < 2 && i + 1 < input.size() - 1; ++n) {
            const char o = input[i + 1];
            if (o < '0' || o > '7') break;
            value = value * 8 + static_cast<unsigned>(o - '0');
            ++i;
          }
          out.push_back(static_cast<char>(value));
        } else {
          // Unknown escape: keep the escaped character, some tools emit
          // e.g. "\ ".
          out.push_back(escape);
        }
        break;
    }
  }
  return out;
}

std::shared_ptr<Catalog> ParsePoFile(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return nullptr;

  auto catalog = std::make_shared<Catalog>();

  std::string raw;
  bool first_line = true;
  std::string msgid;
  std::string msgstr;
  std::string current_field;
  bool fuzzy = false;
  bool obsolete = false;
  bool seen_msgid = false;
  bool seen_msgstr = false;

  auto reset = [&]() {
    msgid.clear();
    msgstr.clear();
    current_field.clear();
    fuzzy = false;
    obsolete = false;
    seen_msgid = false;
    seen_msgstr = false;
  };
  auto finish = [&]() {
    if (seen_msgid && seen_msgstr && !fuzzy && !obsolete && !msgid.empty() &&
        !msgstr.empty()) {
      catalog->entries[msgid] = msgstr;
    }
    reset();
  };

  while (std::getline(in, raw)) {
    if (first_line) {
      first_line = false;
      if (raw.size() >= 3 && static_cast<unsigned char>(raw[0]) == 0xEF &&
          static_cast<unsigned char>(raw[1]) == 0xBB &&
          static_cast<unsigned char>(raw[2]) == 0xBF) {
        raw.erase(0, 3);
      }
    }
    if (!raw.empty() && raw.back() == '\r') raw.pop_back();
    const std::string line = TrimAscii(raw);
    if (line.empty()) {
      finish();
      continue;
    }
    if (line.rfind("#~", 0) == 0) {
      // Obsolete entry: ignore its content, but if we were in an entry flush
      // it first so a flag cannot leak into the next one.
      if (seen_msgid || seen_msgstr) finish();
      continue;
    }
    if (line.rfind("#,", 0) == 0) {
      if (line.find("fuzzy") != std::string::npos) fuzzy = true;
      continue;
    }
    if (line[0] == '#') continue;  // translator/extracted/reference comment

    if (line.rfind("msgctxt", 0) == 0) {
      current_field = "msgctxt";
      continue;
    }
    if (line.rfind("msgid_plural", 0) == 0) {
      current_field = "msgid_plural";
      continue;
    }
    if (line.rfind("msgid", 0) == 0) {
      if (seen_msgid) finish();
      current_field = "msgid";
      seen_msgid = true;
      const std::size_t quote = line.find('"');
      if (quote != std::string::npos) {
        bool ok = false;
        msgid += DecodePoString(line.substr(quote), ok);
      }
      continue;
    }
    if (line.rfind("msgstr", 0) == 0) {
      const std::size_t bracket = line.find('[');
      const std::size_t quote = line.find('"');
      // Only the singular form (or msgstr[0]) is used by this project's
      // translation helper; other plural forms are intentionally ignored.
      const bool first_plural =
          bracket == std::string::npos || line.find("[0]", bracket) == bracket;
      current_field = first_plural ? "msgstr" : "ignored";
      if (first_plural) {
        seen_msgstr = true;
        if (quote != std::string::npos) {
          bool ok = false;
          msgstr += DecodePoString(line.substr(quote), ok);
        }
      }
      continue;
    }
    if (line[0] == '"') {
      bool ok = false;
      const std::string value = DecodePoString(line, ok);
      if (!ok) continue;
      if (current_field == "msgid" || current_field == "msgid_plural") {
        if (current_field == "msgid") msgid += value;
      } else if (current_field == "msgstr") {
        msgstr += value;
      }
      continue;
    }
    // Any other line (malformed or unsupported) starts a fresh state on the
    // next blank line; keep going instead of rejecting the whole catalog.
  }
  finish();
  return catalog;
}

std::shared_ptr<Catalog> CatalogForTagLocked(const std::string& tag) {
  I18nState& state = State();
  const auto cached = state.catalogs.find(tag);
  if (cached != state.catalogs.end()) return cached->second;

  const std::string file =
      FindCatalogFileLocked(CandidateLocaleKeys(tag));
  std::shared_ptr<Catalog> catalog;
  if (!file.empty()) {
    const auto existing = state.files.find(file);
    if (existing != state.files.end()) {
      catalog = existing->second;
    } else {
      catalog = ParsePoFile(file);
      state.files[file] = catalog;
    }
  }
  state.catalogs[tag] = catalog;
  return catalog;
}

// Resolves preference-like values ("system", "auto", "follow") and empty tags.
std::string EffectiveTag(const std::string& lang) {
  std::string tag = NormalizeTag(lang);
  if (tag.empty() || tag == "system" || tag == "auto" || tag == "follow") {
    tag = SystemLanguageTag();
  }
  if (tag.empty() || tag == "system" || tag == "auto" || tag == "follow") {
    tag = "zh-cn";
  }
  return tag;
}

}  // namespace

bool IsEnglish(const std::string& lang) {
  const std::string tag = NormalizeTag(lang);
  return tag == "en" || tag.rfind("en-", 0) == 0;
}

std::string Tr(const std::string& zh, const std::string& en,
               const std::string& lang) {
  const std::string tag = EffectiveTag(lang);
  if (IsEnglish(tag)) return en;

  std::shared_ptr<Catalog> catalog;
  {
    I18nState& state = State();
    std::lock_guard<std::mutex> lock(state.mutex);
    catalog = CatalogForTagLocked(tag);
  }
  if (catalog != nullptr) {
    const auto found = catalog->entries.find(en);
    if (found != catalog->entries.end() && !found->second.empty()) {
      return found->second;
    }
  }
  // Chinese projects historically fell back to the Chinese source when no
  // catalog was available; keep that so a missing/old install stays usable.
  if (tag == "zh" || tag.rfind("zh-", 0) == 0) return zh;
  return en;
}

std::string Tr(const std::string& zh, const std::string& en) {
  return Tr(zh, en, TranslationLanguage());
}

void SetTranslationLanguage(const std::string& lang) {
  const std::string tag = EffectiveTag(lang);
  I18nState& state = State();
  std::lock_guard<std::mutex> lock(state.mutex);
  state.active_language = tag;
}

std::string TranslationLanguage() {
  I18nState& state = State();
  std::lock_guard<std::mutex> lock(state.mutex);
  return state.active_language;
}

std::string SystemLanguageTag() {
  const char* names[] = {"LC_ALL", "LC_MESSAGES", "LANGUAGE", "LANG"};
  for (const char* name : names) {
    std::string value = TrimAscii(EnvValue(name));
    if (value.empty()) continue;
    // LANGUAGE may be a colon-separated priority list.
    std::size_t start = 0;
    while (start <= value.size()) {
      const std::size_t colon = value.find(':', start);
      const std::string item =
          TrimAscii(value.substr(start, colon == std::string::npos
                                          ? std::string::npos
                                          : colon - start));
      const std::string tag = NormalizeTag(item);
      if (!tag.empty()) return tag;
      if (colon == std::string::npos) break;
      start = colon + 1;
    }
  }
  // C / POSIX locale: let the caller fall back to the site default.
  return {};
}

std::string ResolveLanguageTag(const std::string& preference,
                               const std::vector<std::string>& available,
                               const std::string& fallback) {
  std::string candidate = NormalizeTag(preference);
  if (candidate.empty() || candidate == "system" || candidate == "auto" ||
      candidate == "follow") {
    candidate = SystemLanguageTag();
  }
  if (candidate.empty()) candidate = NormalizeTag(fallback);

  if (available.empty()) return candidate.empty() ? "zh-cn" : candidate;

  auto find_exact = [&available](const std::string& tag,
                                 std::string& out) -> bool {
    for (const auto& entry : available) {
      if (NormalizeTag(entry) == tag) {
        out = entry;
        return true;
      }
    }
    return false;
  };

  std::string match;
  if (find_exact(candidate, match)) return match;

  // Match the base language (e.g. de-ch -> de, or zh-hans -> zh-cn when the
  // server uses region tags).
  const auto base_of = [](const std::string& tag) {
    const std::string normalized = NormalizeTag(tag);
    const std::size_t dash = normalized.find('-');
    return dash == std::string::npos ? normalized : normalized.substr(0, dash);
  };
  if (!candidate.empty()) {
    const std::string wanted_base = base_of(candidate);
    for (const auto& entry : available) {
      if (base_of(entry) == wanted_base) {
        // Prefer the plain base tag, then the first regional variant.
        if (NormalizeTag(entry) == wanted_base) return entry;
        if (match.empty()) match = entry;
      }
    }
    if (!match.empty()) return match;
    if (wanted_base == "zh") {
      for (const auto& entry : available) {
        if (base_of(entry) == "zh") return entry;
      }
    }
    if (wanted_base == "en") {
      for (const auto& entry : available) {
        if (base_of(entry) == "en") return entry;
      }
    }
  }

  const std::string normalized_fallback = NormalizeTag(fallback);
  if (find_exact(normalized_fallback, match)) return match;

  return available.front();
}

std::string LanguageDisplayName(const std::string& tag,
                                const std::string& uiLang) {
  const std::string normalized = NormalizeTag(tag);
  if (normalized.empty() || normalized == "system" ||
      normalized == "auto" || normalized == "follow") {
    return Tr("跟随系统", "System", uiLang);
  }

  const std::size_t dash = normalized.find('-');
  const std::string base =
      dash == std::string::npos ? normalized : normalized.substr(0, dash);
  if (base == "zh") {
    if (IsTraditionalChineseKey(normalized)) return "繁體中文";
    return "中文";
  }
  if (base == "en") return "English";

  static const std::unordered_map<std::string, const char*> kNames = {
      {"ar", "العربية"},      {"bg", "Български"},    {"ca", "Català"},
      {"cs", "Čeština"},      {"da", "Dansk"},        {"de", "Deutsch"},
      {"el", "Ελληνικά"},    {"es", "Español"},      {"et", "Eesti"},
      {"eu", "Euskara"},      {"fa", "فارسی"},        {"fi", "Suomi"},
      {"fr", "Français"},     {"ga", "Gaeilge"},      {"gl", "Galego"},
      {"he", "עברית"},        {"hi", "हिन्दी"},         {"hr", "Hrvatski"},
      {"hu", "Magyar"},       {"id", "Bahasa Indonesia"},
      {"is", "Íslenska"},     {"it", "Italiano"},     {"ja", "日本語"},
      {"ko", "한국어"},        {"lt", "Lietuvių"},     {"lv", "Latviešu"},
      {"mk", "Македонски"},   {"ms", "Bahasa Melayu"}, {"nb", "Norsk bokmål"},
      {"nl", "Nederlands"},   {"nn", "Norsk nynorsk"}, {"pl", "Polski"},
      {"pt", "Português"},    {"ro", "Română"},       {"ru", "Русский"},
      {"sk", "Slovenčina"},   {"sl", "Slovenščina"},  {"sq", "Shqip"},
      {"sr", "Српски"},       {"sv", "Svenska"},      {"th", "ไทย"},
      {"tr", "Türkçe"},       {"uk", "Українська"},   {"ur", "اردو"},
      {"vi", "Tiếng Việt"},   {"zh", "中文"},
  };
  const auto found = kNames.find(base);
  if (found != kNames.end()) return found->second;
  return tag;
}

std::vector<std::string> AvailableLanguageTags() {
  namespace fs = std::filesystem;
  std::unordered_set<std::string> keys;
  std::vector<std::string> dirs;
  {
    I18nState& state = State();
    std::lock_guard<std::mutex> lock(state.mutex);
    dirs = LocaleDirsLocked();
  }
  for (const std::string& dir : dirs) {
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) continue;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end;
         it.increment(ec)) {
      if (!it->is_regular_file(ec)) continue;
      const fs::path& path = it->path();
      if (LowerAscii(path.extension().string()) != ".po") continue;
      keys.insert(NormalizeLocaleKey(path.stem().string()));
    }
  }

  std::vector<std::string> tags;
  auto add = [&tags](const std::string& tag) {
    if (!tag.empty() && std::find(tags.begin(), tags.end(), tag) ==
                             tags.end()) {
      tags.push_back(tag);
    }
  };
  add("en-us");
  for (const std::string& key : keys) {
    if (key == "zh_hans" || key == "zh_cn") {
      add("zh-cn");
    } else if (key == "zh_hant" || key == "zh_tw" || key == "zh_hk") {
      add("zh-tw");
    } else {
      std::string tag = key;
      for (char& c : tag) {
        if (c == '_') c = '-';
      }
      add(tag);
    }
  }
  std::sort(tags.begin(), tags.end());
  return tags;
}

void ClearTranslationCache() {
  I18nState& state = State();
  std::lock_guard<std::mutex> lock(state.mutex);
  state.catalogs.clear();
  state.files.clear();
  state.dirs_computed = false;
  state.locale_dirs.clear();
}

}  // namespace spark
