#pragma once

#include <algorithm>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include "api/client.h"
#include "config.h"
#include "plugin/api.h"

namespace spark {

struct PluginInfo {
  std::string id;
  std::string name;
  std::string version;
  std::string path;
};

struct PluginField {
  std::string key;
  std::string label;
  std::string type = "text";  // text / multiline
  bool required = false;
  std::string initial;
};

struct PluginAction {
  std::string id;
  std::string title;
  std::string description;
  std::vector<std::string> scopes;
  std::vector<PluginField> fields;
  std::string pluginId;
};

// A page an ABI 2 module contributes to the navigation. `title` keeps every
// translated label so each frontend can pick its language.
struct PluginPage {
  std::string id;
  std::string pluginId;
  nlohmann::json title;  // {"zh-cn":"论坛","en-us":"Forum"}
  std::string icon;
  int order = 100;
};

// One top bar / navigation shortcut declared by a module through
// topbar_json(). `kind` is "page" (open an extension page) or "action" (run a
// one-shot plugin action).
struct PluginTopbarEntry {
  std::string id;  // "extension:<plugin>:<entry>"
  std::string pluginId;
  nlohmann::json title;
  std::string icon;
  std::string kind = "page";
  std::string target;
  int order = 100;
  bool visible = true;
  bool collapsed = false;
};

// One item of a module's settings form (settings_schema_json()). The host
// renders these in its settings window and stores the values, so a module
// never touches the user's config file.
struct PluginSettingField {
  std::string key;
  std::string type = "text";  // text / url / number / bool / password / choice
  nlohmann::json label;
  nlohmann::json help;
  std::string default_value;
  std::vector<std::string> choices;
  bool required = false;
};

struct PluginSettingsSchema {
  std::string pluginId;
  std::vector<PluginSettingField> fields;
};

// A message a module asked the host to show. Frontends drain the queue on
// their next frame and render it (status line / toast).
struct PluginNotification {
  std::string pluginId;
  int level = 0;  // 0 info, 1 warning, 2 error
  std::string message;
};

// The frontend side of the service-source callbacks in plugin/api.h. Modules
// never touch Config: the host forwards each request to these callbacks, which
// run on the UI thread and reuse the frontend's own settings flow (probe the
// forum token, apply a new main address immediately, ...).
struct PluginInstanceBridge {
  // {"main":..,"status":..,"forum":..,"sync":..,"overrides":{..}}
  std::function<nlohmann::json()> info;
  // Applies {"sync":..,"main":..,"status":..,"forum":..}. Returns false with
  // `error` when the request is rejected immediately; accepted changes may
  // still complete asynchronously, in which case the frontend notifies the
  // user itself.
  std::function<bool(const nlohmann::json& overrides, std::string& error)>
      save;
  // Starts a sync from the configured service source. Returns false with
  // `error` when no sync could be started (already running, no worker, ...).
  std::function<bool(std::string& error)> sync;
};

// A global shortcut declared by a module. The module never picks the key;
// the user binds one in the settings, which lists "<plugin name> / <desc>".
struct PluginShortcut {
  std::string id;        // "shortcut:<plugin>:<entry>"
  std::string pluginId;
  std::string entryId;
  nlohmann::json title;
  nlohmann::json description;
};

// One installed module as seen by the extension manager: what it contributed,
// which server it uses and whether the user switched it off. The module stays
// loaded while disabled, so the manager can still show its settings and
// sign-in state.
struct PluginEntry {
  PluginInfo info;
  bool enabled = true;
  std::string serverKind = "none";  // none / host / custom
  std::string serverService;        // "forum" for {"kind":"host"}
  std::string serverUrl;            // default URL for {"kind":"custom"}
  bool hasPages = false;
  bool hasSettings = false;
  int pageCount = 0;
  int actionCount = 0;
  int settingCount = 0;
};

// Loads optional plugin shared objects and proxies their requests. The host
// never gives a plugin access to Config, ApiClient or any token; plugins only
// see the narrow C ABI in plugin/api.h.
class PluginHost {
 public:
  PluginHost(ApiClient* api, Config* config);
  ~PluginHost();

  PluginHost(const PluginHost&) = delete;
  PluginHost& operator=(const PluginHost&) = delete;

  // Registers the frontend bridge for the service-source callbacks. `post`
  // schedules a callable on the UI thread; the host uses it when a module
  // calls an instance callback from a worker thread. Leave it empty for a
  // single-threaded frontend, where the host runs the call inline. The UI
  // thread is the one that constructs the host.
  void SetInstanceBridge(PluginInstanceBridge bridge,
                         std::function<void(std::function<void()>)> post);

  // Scans the standard directories and loads every valid plugin. Invalid or
  // incompatible modules are skipped; they never abort startup.
  void LoadAll();
  // Loads all *.so files from one directory. Returns the number loaded.
  int LoadDirectory(const std::string& directory);

  const std::vector<PluginInfo>& Plugins() const { return plugins_; }

  // Extension manager. Entries() lists every loaded module, including the
  // ones the user switched off; SetEnabled() persists the choice in
  // [plugins] disabled and returns false only when the module is unknown or
  // the config could not be saved.
  std::vector<PluginEntry> Entries() const;
  bool SetEnabled(const std::string& pluginId, bool enabled,
                  std::string& error);

  std::vector<PluginAction> Actions() const;
  // Pages from every ABI 2 module, sorted by `order`. Frontends render one
  // entry per page and call View() when the user opens it.
  std::vector<PluginPage> Pages() const;

  // Optional top bar / navigation shortcuts declared by the modules, sorted
  // by `order`. Frontends merge them with their own entries; saved user
  // preferences still decide visibility and position.
  std::vector<PluginTopbarEntry> Topbar() const;

  // Global shortcuts from every enabled module.
  std::vector<PluginShortcut> Shortcuts() const;
  // Runs a shortcut id ("shortcut:<plugin>:<entry>"). `context` carries
  // {"page":..,"item":..} for page-scoped shortcuts and is empty for global
  // ones. Returns false on a module error; `result` still holds the payload.
  bool RunShortcut(const std::string& shortcutId,
                   const nlohmann::json& context, nlohmann::json& result,
                   std::string& error) const;

  // Settings forms a module asked the host to render. Frontends show one
  // section per schema and persist through SaveSettings().
  std::vector<PluginSettingsSchema> SettingSchemas() const;
  // Current values for one module as {"values":{...}}. Unknown modules and
  // modules without a settings file return an empty object.
  nlohmann::json Settings(const std::string& pluginId) const;
  // Merges `values` into the module's settings file. Must be called from a
  // worker thread (file I/O).
  bool SaveSettings(const std::string& pluginId,
                    const nlohmann::json& values, std::string& error);

  // Sign-in state / actions for the module's server, as documented in
  // plugin/api.h. Login and logout run on a worker thread and do not write the
  // configuration themselves: a host-forum login returns the credentials under
  // "forum" so the frontend can store them on the UI thread. Status only reads
  // the configuration.
  nlohmann::json AuthStatus(const std::string& pluginId) const;
  nlohmann::json AuthLogin(const std::string& pluginId,
                           const nlohmann::json& credentials);
  nlohmann::json AuthLogout(const std::string& pluginId);

  // Notification history (most recent last), for the notification list.
  std::vector<PluginNotification> Notifications() const;
  void ClearNotifications();

  // Takes every queued notification. Frontends call this once per frame and
  // render the messages with their own notification style.
  std::vector<PluginNotification> DrainNotifications();

  // Runs one action. Must be called from a worker thread; requests are
  // proxied through the host, which owns the credentials.
  bool Run(const std::string& pluginId, const std::string& action,
           const nlohmann::json& input, nlohmann::json& result,
           std::string& error);

  // Renders one extension page. `params` may hold {"page":..,"item":..,
  // "next":..} and is handed to the module unchanged. Must be called from a
  // worker thread. On failure `view` receives {"type":"error",...}.
  void View(const std::string& pluginId, const nlohmann::json& params,
            nlohmann::json& view) const;

  // Submits a form document produced by View() (with a "values" object). On
  // success the module returns {"ok":true,"view":{...}}; `view` then holds
  // the page to show next, and `message` an optional toast. Must be called
  // from a worker thread.
  bool Submit(const std::string& pluginId, const nlohmann::json& form,
              nlohmann::json& view, std::string& message,
              std::string& error) const;

 private:
  struct Loaded;
  struct Module;

  static char* ApiRequestThunk(void* userdata, const char* method,
                               const char* path, const char* body);
  static char* ForumRequestThunk(void* userdata, const char* method,
                                 const char* path, const char* body);
  static char* RequestThunk(void* userdata, const char* service,
                            const char* method, const char* path,
                            const char* body);
  static char* RequestWithHeadersThunk(void* userdata, const char* service,
                                       const char* method, const char* path,
                                       const char* headers_json,
                                       const char* body);
  static char* SettingsThunk(void* userdata);
  static void LogThunk(void* userdata, int level, const char* message);
  static void FreeThunk(char* value);
  static void NotifyThunk(void* userdata, int level, const char* message);
  static char* AuthStatusThunk(void* userdata);
  static char* AuthLoginThunk(void* userdata, const char* credentials_json);
  static char* AuthLogoutThunk(void* userdata);
  static char* PluginSettingsThunk(void* userdata);
  static char* PluginSettingsSaveThunk(void* userdata,
                                       const char* settings_json);
  static int OpenExternalThunk(void* userdata, const char* url);
  static int ImportPgpThunk(void* userdata, const char* armored_key);
  static char* InstanceInfoThunk(void* userdata);
  static char* InstanceSettingsSaveThunk(void* userdata,
                                         const char* overrides_json);
  static char* InstanceSyncThunk(void* userdata);

  int LoadFile(const std::string& path);
  // Internal lookup. Returns mutable state even from const methods: settings
  // files and the notify queue are read-only for the caller.
  Module* FindModule(const std::string& pluginId) const;
  // `service` is "api" or "forum"; anything else is rejected. "@self" is
  // resolved through the calling module's server descriptor.
  std::string RequestJson(const char* service, const char* method,
                          const char* path, const char* headers_json,
                          const char* body) const;
  std::string RequestForModule(const Module& module, const char* service,
                               const char* method, const char* path,
                               const char* headers_json,
                               const char* body) const;
  // Proxied Flarum request. The token stays in the host: the extension only
  // ever sees JSON. `extra` holds caller-supplied headers (If-Match, ...).
  std::string ForumRequest(const char* method, const char* path,
                           const nlohmann::json& body,
                           const std::map<std::string, std::string>& extra) const;
  // Proxied request to an extension-defined server ("custom" descriptor).
  std::string CustomRequest(const Module& module, const char* method,
                            const char* path, const nlohmann::json& body,
                            const std::map<std::string, std::string>& extra) const;

  // Runs `fn` with a copy of the frontend bridge on the UI thread. Returns
  // false when no bridge is registered or the UI did not answer in time.
  bool CallBridge(
      const std::function<void(const PluginInstanceBridge&)>& fn) const;
  // Runs `fn` on the UI thread, directly when already there. Returns false
  // when the wait timed out.
  bool RunOnUiThread(std::function<void()> fn) const;

  ApiClient* api_ = nullptr;
  Config* config_ = nullptr;
  std::string dataRoot_;
  std::vector<std::unique_ptr<Loaded>> loaded_;
  std::vector<PluginInfo> plugins_;
  // Guards view_json / submit_json calls: a module instance is not required
  // to be re-entrant across frontends even though each call runs on a worker.
  mutable std::mutex viewMutex_;
  // Notifications queued by modules from worker threads, drained by the UI.
  mutable std::mutex notifyMutex_;
  std::vector<PluginNotification> notifications_;
  std::vector<PluginNotification> notificationHistory_;
  // Service-source bridge registered by the frontend (see SetInstanceBridge).
  mutable std::mutex bridgeMutex_;
  PluginInstanceBridge bridge_;
  std::function<void(std::function<void()>)> post_ui_;
  std::thread::id ui_thread_;
};

// Whether an action's declared scopes are all present in the token scopes.
// An empty token scope list means the token predates scope storage, so the
// action stays visible and the server makes the final decision. "*" grants
// everything.
inline bool PluginScopesAllow(const PluginAction& action,
                              const std::vector<std::string>& tokenScopes) {
  if (action.scopes.empty() || tokenScopes.empty()) return true;
  if (std::find(tokenScopes.begin(), tokenScopes.end(), "*") !=
      tokenScopes.end()) {
    return true;
  }
  for (const std::string& scope : action.scopes) {
    if (std::find(tokenScopes.begin(), tokenScopes.end(), scope) ==
        tokenScopes.end()) {
      return false;
    }
  }
  return true;
}

// Directories scanned for plugins, in order: $SPARK_PLUGIN_PATH, the user
// data directory, the build-time install directory and the system paths.
std::vector<std::string> PluginSearchPaths();

// Non-secret subset of the configuration. Deliberately excludes every token,
// label and credential field.
nlohmann::json SanitizedSettings(const Config& config);

}  // namespace spark
