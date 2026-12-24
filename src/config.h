#pragma once

#include <optional>
#include <string>
#include <vector>

#include "topbar.h"

namespace spark {

// Built-in defaults, mirroring the Android client.
inline constexpr const char kDefaultMainUrl[] = "https://sparkorg.dpdns.org";
inline constexpr const char kDefaultStatusUrl[] =
    "https://status.sparkorg.dpdns.org";
inline constexpr const char kDefaultForumUrl[] =
    "https://forum.sparkorg.dpdns.org";
inline constexpr const char kDefaultSyncUrl[] =
    "https://spark-org-im.github.io/api/services.json";

struct StoredToken {
  std::string plaintext;
  std::string id;
  std::string label;
  std::string username;
  // Scopes of the current token, as reported when it was issued. Empty means
  // unknown (for example a token saved before scopes were stored); frontends
  // then keep every action visible.
  std::vector<std::string> scopes;
  // ISO-8601 expiry as reported by the server; empty means "no expiry known"
  // (either an old token or one minted without expiresAt/expiresDays).
  std::string expiresAt;
  bool expired = false;

  bool Empty() const { return plaintext.empty(); }
};

// A browser session cookie ("spark_admin=…"). It is the default credential:
// it keeps sudo mode and the session-only endpoints working, at the cost of
// expiring after roughly two weeks. When a token is stored as well, requests
// fall back to the token after the session expires.
struct StoredSession {
  std::string cookie;
  std::string username;

  bool Empty() const { return cookie.empty(); }
};

// Flarum credentials are independent from the Spark ORG account. Only the
// token is stored; the password is used once for POST /api/token and dropped.
struct ForumAccount {
  std::string token;
  std::string userId;
  std::string username;
  std::string displayName;

  bool Empty() const { return token.empty(); }
};

// The three configurable instance addresses plus their auto-sync fallbacks.
//
//  - syncUrl: static services.json source (required, never blank);
//  - mainOverride / statusOverride / forumOverride: manual values; empty =
//    automatic;
//  - autoMain / autoStatus / autoForum: last successfully synced values, kept
//    even while the corresponding override is set, so a broken sync source
//    never leaves the client without a usable address.
//
// Effective value precedence: manual override -> synced value -> built-in.
struct InstanceConfig {
  std::string syncUrl = kDefaultSyncUrl;
  std::optional<std::string> mainOverride;
  std::optional<std::string> statusOverride;
  std::optional<std::string> forumOverride;
  std::optional<std::string> autoMain;
  std::optional<std::string> autoStatus;
  std::optional<std::string> autoForum;

  std::string EffectiveMain() const;
  std::string EffectiveStatus() const;
  std::string EffectiveForum() const;

  bool MainIsManual() const { return mainOverride.has_value(); }
  bool StatusIsManual() const { return statusOverride.has_value(); }
  bool ForumIsManual() const { return forumOverride.has_value(); }
};

// A user-chosen key for a global extension shortcut. `id` is the
// "shortcut:<plugin>:<entry>" id the module declared; `key` is normalised by
// spark::NormalizeShortcutKey ("ctrl-n", "f5").
struct ShortcutBinding {
  std::string id;
  std::string key;
};

// Linux UnifiedPush registration. The endpoint is a capability URL, so the
// whole file stays 0600; the connection token is only shared with the local
// distributor over the session bus.
struct UnifiedPushConfig {
  bool enabled = false;
  // True after the user answered the post-login prompt (or changed the switch
  // in Settings), so the prompt is never shown again on every sign-in.
  bool prompted = false;
  std::string distributor;  // org.unifiedpush.Distributor.<id>
  std::string token;        // connection token (UUIDv4) shared with it
  std::string endpoint;     // current endpoint URL
  long long hookId = 0;     // site hook recorded by this installation
  std::string hookEndpoint; // endpoint that hookId was created for
  std::vector<std::string> oldEndpoints; // endpoints this install used before
  std::string hookSecret;   // returned once on hook creation (unused)
  std::string lastError;
  long long lastMessageAt = 0;
  std::vector<std::string> seenIds; // de-duplication ring, newest last
};

struct Config {
  InstanceConfig instance;
  std::string language;
  bool insecure = false;
  bool syncOnStart = true;
  bool showRawDetails = false;
  // Desktop integration switches. System notifications use the platform's
  // notification service (GNotification on GTK, libnotify on Linux Qt,
  // WinRT Toast on Windows); the tray switches apply where a tray exists
  // (Qt on Linux and Windows).
  bool desktopNotifications = true;
  bool trayIcon = false;
  bool trayNotifications = true;
  StoredToken token;
  StoredSession session;
  UnifiedPushConfig push;
  ForumAccount forum;
  // Order and flags of the configurable top bar / navigation entries.
  std::vector<TopBarPref> topBar;
  // Global extension shortcuts the user bound in the settings.
  std::vector<ShortcutBinding> shortcuts;
  // Plugin ids the user switched off in the extension manager. The modules
  // are still loaded (their settings and sign-in stay reachable), but they
  // contribute no pages, actions or top bar entries.
  std::vector<std::string> pluginsDisabled;

  // Not serialised; where this config was loaded from / is saved to.
  std::string configPath;

  // Set when an existing file could not be parsed. Save() refuses to
  // overwrite such a file so credentials are never wiped by a default config.
  bool loadFailed = false;
  std::string loadError;

  // Internal: text of the file as this process last saw it, used to merge
  // concurrent writes from another frontend. Do not edit by hand.
  mutable std::string savedSnapshot;

  // Loads TOML. A missing file yields a default Config; nothing is migrated
  // from older config.json / config.toml files.
  static Config Load(const std::string& path);
  // Writes the file. If another process changed it since it was loaded, the
  // fields it changed are kept (three-way merge) instead of being overwritten.
  // The merged result is also written back to this object.
  bool Save();

  std::string EffectiveMain() const { return instance.EffectiveMain(); }
  std::string EffectiveStatus() const { return instance.EffectiveStatus(); }
  std::string EffectiveForum() const { return instance.EffectiveForum(); }

  bool HasCredentials() const { return !token.Empty() || !session.Empty(); }
};

}  // namespace spark
