#include "config.h"

#ifndef _WIN32
#include <sys/stat.h>
#endif

#include <atomic>
#include <cerrno>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <set>
#include <sstream>
#include <string_view>
#include <utility>

#ifndef _WIN32
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

#include <toml++/toml.hpp>

#include "util.h"

namespace spark {
namespace {

std::optional<std::string> ReadUrl(const toml::table& table,
                                   std::string_view key) {
  if (const auto value = table[key].value<std::string>()) {
    return NormalizeUrl(*value);
  }
  return std::nullopt;
}

std::optional<std::string> ReadText(const toml::table& table,
                                    std::string_view key) {
  if (const auto value = table[key].value<std::string>()) {
    std::string text = Trim(*value);
    if (!text.empty()) return text;
  }
  return std::nullopt;
}

bool ReadBool(const toml::table& table, std::string_view key, bool fallback) {
  if (const auto value = table[key].value<bool>()) return *value;
  return fallback;
}

}  // namespace

std::string InstanceConfig::EffectiveMain() const {
  if (mainOverride) return *mainOverride;
  if (autoMain) return *autoMain;
  return kDefaultMainUrl;
}

std::string InstanceConfig::EffectiveStatus() const {
  if (statusOverride) return *statusOverride;
  if (autoStatus) return *autoStatus;
  return kDefaultStatusUrl;
}

std::string InstanceConfig::EffectiveForum() const {
  if (forumOverride) return *forumOverride;
  if (autoForum) return *autoForum;
  return kDefaultForumUrl;
}

Config Config::Load(const std::string& path) {
  Config cfg;
  cfg.configPath = path;

  std::error_code ec;
  if (!std::filesystem::exists(path, ec)) return cfg;

  toml::table root;
  try {
    root = toml::parse_file(path);
  } catch (const std::exception&) {
    return cfg;
  }

  // Keep the raw text: Save() merges fields another frontend may have changed
  // since this process loaded the file.
  {
    std::ifstream snapshot(path);
    if (snapshot) {
      std::ostringstream buffer;
      buffer << snapshot.rdbuf();
      cfg.savedSnapshot = buffer.str();
    }
  }

  if (const toml::table* instance = root["instance"].as_table()) {
    if (const auto sync = ReadUrl(*instance, "sync_url")) {
      cfg.instance.syncUrl = *sync;
    }
    cfg.instance.mainOverride = ReadUrl(*instance, "main");
    cfg.instance.statusOverride = ReadUrl(*instance, "status");
    cfg.instance.forumOverride = ReadUrl(*instance, "forum");
    cfg.instance.autoMain = ReadUrl(*instance, "auto_main");
    cfg.instance.autoStatus = ReadUrl(*instance, "auto_status");
    cfg.instance.autoForum = ReadUrl(*instance, "auto_forum");
    cfg.syncOnStart = ReadBool(*instance, "sync_on_start", cfg.syncOnStart);
  }

  if (const toml::table* ui = root["ui"].as_table()) {
    if (const auto language = ReadText(*ui, "language")) {
      cfg.language = *language;
    }
    cfg.insecure = ReadBool(*ui, "insecure", cfg.insecure);
    cfg.showRawDetails =
        ReadBool(*ui, "show_raw_details", cfg.showRawDetails);
  }

  if (const toml::table* auth = root["auth"].as_table()) {
    if (const auto token = ReadText(*auth, "token")) {
      cfg.token.plaintext = *token;
    }
    if (const auto id = ReadText(*auth, "token_id")) {
      cfg.token.id = *id;
    }
    if (const auto label = ReadText(*auth, "token_label")) {
      cfg.token.label = *label;
    }
    if (const auto username = ReadText(*auth, "username")) {
      cfg.token.username = *username;
      cfg.session.username = *username;
    }
    if (const auto expires = ReadText(*auth, "token_expires_at")) {
      cfg.token.expiresAt = *expires;
    }
    if (const auto session = ReadText(*auth, "session")) {
      cfg.session.cookie = *session;
    }
    if (const auto session_user = ReadText(*auth, "session_username")) {
      cfg.session.username = *session_user;
    }
    if (const toml::array* scopes = (*auth)["scopes"].as_array()) {
      for (const auto& item : *scopes) {
        if (const auto scope = item.value<std::string>()) {
          cfg.token.scopes.push_back(*scope);
        }
      }
    }
  }

  if (const toml::table* shortcuts = root["shortcuts"].as_table()) {
    if (const toml::array* bindings = (*shortcuts)["bindings"].as_array()) {
      for (const auto& node : *bindings) {
        const toml::table* item = node.as_table();
        if (item == nullptr) continue;
        ShortcutBinding binding;
        if (const auto id = (*item)["id"].value<std::string>()) {
          binding.id = *id;
        }
        if (const auto key = (*item)["key"].value<std::string>()) {
          binding.key = *key;
        }
        if (!binding.id.empty() && !binding.key.empty()) {
          cfg.shortcuts.push_back(std::move(binding));
        }
      }
    }
  }

  if (const toml::table* plugins = root["plugins"].as_table()) {
    if (const toml::array* disabled = (*plugins)["disabled"].as_array()) {
      for (const auto& node : *disabled) {
        if (const auto id = node.value<std::string>(); id && !id->empty()) {
          cfg.pluginsDisabled.push_back(*id);
        }
      }
    }
  }

  if (const toml::table* topbar = root["topbar"].as_table()) {
    if (const toml::array* items = (*topbar)["items"].as_array()) {
      for (const auto& node : *items) {
        const toml::table* item = node.as_table();
        if (item == nullptr) continue;
        TopBarPref pref;
        if (const auto id = (*item)["id"].value<std::string>()) {
          pref.id = *id;
        }
        if (const auto visible = (*item)["visible"].value<bool>()) {
          pref.visible = *visible;
        }
        if (const auto collapsed = (*item)["collapsed"].value<bool>()) {
          pref.collapsed = *collapsed;
        }
        if (!pref.id.empty()) cfg.topBar.push_back(std::move(pref));
      }
    }
  }

  if (const toml::table* forum = root["forum"].as_table()) {
    if (const auto token = ReadText(*forum, "token")) {
      cfg.forum.token = *token;
    }
    if (const auto id = ReadText(*forum, "user_id")) {
      cfg.forum.userId = *id;
    }
    if (const auto username = ReadText(*forum, "username")) {
      cfg.forum.username = *username;
    }
    if (const auto display_name = ReadText(*forum, "display_name")) {
      cfg.forum.displayName = *display_name;
    }
  }

  return cfg;
}

namespace {

constexpr char kConfigHeader[] =
    "# spark-client configuration\n"
    "#\n"
    "# [instance] sync_url is the services.json source. `main` / `status`\n"
    "# / `forum` are manual overrides; omit them to follow the sync source.\n"
    "# auto_main / auto_status / auto_forum are maintained automatically.\n"
    "\n";

toml::table BuildRoot(const Config& cfg) {
  toml::table instance;
  instance.insert_or_assign("sync_url", cfg.instance.syncUrl);
  instance.insert_or_assign("sync_on_start", cfg.syncOnStart);
  if (cfg.instance.mainOverride) {
    instance.insert_or_assign("main", *cfg.instance.mainOverride);
  }
  if (cfg.instance.statusOverride) {
    instance.insert_or_assign("status", *cfg.instance.statusOverride);
  }
  if (cfg.instance.forumOverride) {
    instance.insert_or_assign("forum", *cfg.instance.forumOverride);
  }
  if (cfg.instance.autoMain) {
    instance.insert_or_assign("auto_main", *cfg.instance.autoMain);
  }
  if (cfg.instance.autoStatus) {
    instance.insert_or_assign("auto_status", *cfg.instance.autoStatus);
  }
  if (cfg.instance.autoForum) {
    instance.insert_or_assign("auto_forum", *cfg.instance.autoForum);
  }

  toml::table ui;
  if (!cfg.language.empty()) ui.insert_or_assign("language", cfg.language);
  ui.insert_or_assign("insecure", cfg.insecure);
  ui.insert_or_assign("show_raw_details", cfg.showRawDetails);

  toml::table root;
  root.insert_or_assign("instance", std::move(instance));
  root.insert_or_assign("ui", std::move(ui));

  if (!cfg.token.Empty() || !cfg.session.Empty()) {
    toml::table auth;
    if (!cfg.token.plaintext.empty()) {
      auth.insert_or_assign("token", cfg.token.plaintext);
    }
    if (!cfg.token.id.empty()) auth.insert_or_assign("token_id", cfg.token.id);
    if (!cfg.token.label.empty()) {
      auth.insert_or_assign("token_label", cfg.token.label);
    }
    if (!cfg.token.expiresAt.empty()) {
      auth.insert_or_assign("token_expires_at", cfg.token.expiresAt);
    }
    if (!cfg.token.username.empty()) {
      auth.insert_or_assign("username", cfg.token.username);
    }
    if (!cfg.token.scopes.empty()) {
      toml::array scopes;
      for (const std::string& scope : cfg.token.scopes) scopes.push_back(scope);
      auth.insert_or_assign("scopes", std::move(scopes));
    }
    if (!cfg.session.cookie.empty()) {
      auth.insert_or_assign("session", cfg.session.cookie);
    }
    if (!cfg.session.username.empty()) {
      auth.insert_or_assign("session_username", cfg.session.username);
    }
    root.insert_or_assign("auth", std::move(auth));
  }

  if (!cfg.shortcuts.empty()) {
    toml::array bindings;
    for (const ShortcutBinding& binding : cfg.shortcuts) {
      toml::table item;
      item.insert_or_assign("id", binding.id);
      item.insert_or_assign("key", binding.key);
      bindings.push_back(std::move(item));
    }
    toml::table shortcuts_table;
    shortcuts_table.insert_or_assign("bindings", std::move(bindings));
    root.insert_or_assign("shortcuts", std::move(shortcuts_table));
  }

  if (!cfg.pluginsDisabled.empty()) {
    toml::array disabled;
    for (const std::string& id : cfg.pluginsDisabled) disabled.push_back(id);
    toml::table plugins;
    plugins.insert_or_assign("disabled", std::move(disabled));
    root.insert_or_assign("plugins", std::move(plugins));
  }

  if (!cfg.topBar.empty()) {
    toml::array items;
    for (const TopBarPref& pref : cfg.topBar) {
      toml::table item;
      item.insert_or_assign("id", pref.id);
      item.insert_or_assign("visible", pref.visible);
      item.insert_or_assign("collapsed", pref.collapsed);
      items.push_back(std::move(item));
    }
    toml::table topbar;
    topbar.insert_or_assign("items", std::move(items));
    root.insert_or_assign("topbar", std::move(topbar));
  }

  if (!cfg.forum.Empty()) {
    toml::table forum_table;
    forum_table.insert_or_assign("token", cfg.forum.token);
    if (!cfg.forum.userId.empty()) {
      forum_table.insert_or_assign("user_id", cfg.forum.userId);
    }
    if (!cfg.forum.username.empty()) {
      forum_table.insert_or_assign("username", cfg.forum.username);
    }
    if (!cfg.forum.displayName.empty()) {
      forum_table.insert_or_assign("display_name", cfg.forum.displayName);
    }
    root.insert_or_assign("forum", std::move(forum_table));
  }

  return root;
}

bool NodeEqual(const toml::node* lhs, const toml::node* rhs) {
  if (lhs == nullptr || rhs == nullptr) return lhs == rhs;
  return toml::node_view<const toml::node>(lhs) ==
         toml::node_view<const toml::node>(rhs);
}

std::set<std::string> KeysOf(const toml::table& table) {
  std::set<std::string> keys;
  for (const auto& entry : table) keys.emplace(entry.first.str());
  return keys;
}

// Three-way merge: keep fields another frontend changed since we loaded the
// file, take our value for everything else. Tables merge recursively so a
// concurrent token update does not drop our address change (and vice versa).
toml::table MergeTables(const toml::table& base, const toml::table& disk,
                        const toml::table& mine) {
  toml::table merged;
  std::set<std::string> keys = KeysOf(base);
  for (const std::string& key : KeysOf(disk)) keys.insert(key);
  for (const std::string& key : KeysOf(mine)) keys.insert(key);

  const toml::table empty;
  for (const std::string& key : keys) {
    const toml::node* b = base.get(key);
    const toml::node* d = disk.get(key);
    const toml::node* m = mine.get(key);
    const toml::table* dt = d == nullptr ? nullptr : d->as_table();
    const toml::table* mt = m == nullptr ? nullptr : m->as_table();
    if (dt != nullptr && mt != nullptr) {
      const toml::table* bt = b == nullptr ? nullptr : b->as_table();
      merged.insert_or_assign(
          key, MergeTables(bt == nullptr ? empty : *bt, *dt, *mt));
      continue;
    }
    if (d != nullptr && !NodeEqual(b, d)) {
      merged.insert_or_assign(key, *d);
    } else if (m != nullptr) {
      merged.insert_or_assign(key, *m);
    }
  }
  return merged;
}

// Serialises saves between processes (and frontends) sharing the config file.
class FileLock {
 public:
  explicit FileLock(const std::string& path) {
#ifndef _WIN32
    fd_ = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd_ >= 0) {
      while (::flock(fd_, LOCK_EX) != 0 && errno == EINTR) {
      }
    }
#endif
  }
  ~FileLock() {
#ifndef _WIN32
    if (fd_ >= 0) {
      ::flock(fd_, LOCK_UN);
      ::close(fd_);
    }
#endif
  }

  FileLock(const FileLock&) = delete;
  FileLock& operator=(const FileLock&) = delete;

 private:
#ifndef _WIN32
  int fd_ = -1;
#endif
};

std::string UniqueTempPath(const std::string& path) {
  static std::atomic<unsigned long> counter{0};
  std::string temp = path + ".tmp." + std::to_string(counter.fetch_add(1));
#ifndef _WIN32
  temp += "." + std::to_string(static_cast<long>(::getpid()));
#endif
  return temp;
}

}  // namespace

bool Config::Save() const {
  // Two threads of one frontend (UI + worker) may save at the same time; the
  // file lock below only covers other processes.
  static std::mutex save_mutex;
  std::lock_guard<std::mutex> guard(save_mutex);

  const toml::table mine = BuildRoot(*this);

  const std::filesystem::path target(configPath);
  const std::filesystem::path dir = target.parent_path();
  if (!dir.empty() && !EnsureDirectory(dir.string())) return false;

  // Hold the lock across read-merge-write so a concurrent frontend cannot
  // rename a new file in between.
  FileLock lock(configPath + ".lock");

  const std::string disk_text = ReadTextFile(configPath);
  toml::table merged = mine;
  if (!disk_text.empty() && disk_text != savedSnapshot) {
    toml::table disk;
    try {
      disk = toml::parse(disk_text);
    } catch (const std::exception&) {
      disk = toml::table{};
    }
    if (!disk.empty()) {
      toml::table base;
      if (!savedSnapshot.empty()) {
        try {
          base = toml::parse(savedSnapshot);
        } catch (const std::exception&) {
        }
      }
      merged = MergeTables(base, disk, mine);
    }
  }

  std::ostringstream text;
  text << kConfigHeader << merged << "\n";

  const std::string tmp = UniqueTempPath(configPath);
  {
    std::ofstream out(tmp, std::ios::trunc);
    if (!out) return false;
    out << text.str();
    if (!out) {
      out.close();
      std::error_code ignored;
      std::filesystem::remove(tmp, ignored);
      return false;
    }
  }
#ifdef _WIN32
  // Windows has no POSIX mode bits; keep the file writable by the owner.
  std::error_code permission_error;
  std::filesystem::permissions(
      tmp,
      std::filesystem::perms::owner_read | std::filesystem::perms::owner_write,
      std::filesystem::perm_options::replace, permission_error);
#else
  chmod(tmp.c_str(), S_IRUSR | S_IWUSR);  // 0600: holds a bearer token
#endif
  std::error_code ec;
  std::filesystem::rename(tmp, target, ec);
  if (ec) {
    std::filesystem::remove(tmp, ec);
    return false;
  }
  savedSnapshot = text.str();
  return true;
}

}  // namespace spark
