#pragma once

#include <algorithm>
#include <memory>
#include <mutex>
#include <string>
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

// Loads optional plugin shared objects and proxies their requests. The host
// never gives a plugin access to Config, ApiClient or any token; plugins only
// see the narrow C ABI in plugin/api.h.
class PluginHost {
 public:
  PluginHost(ApiClient* api, const Config* config);
  ~PluginHost();

  PluginHost(const PluginHost&) = delete;
  PluginHost& operator=(const PluginHost&) = delete;

  // Scans the standard directories and loads every valid plugin. Invalid or
  // incompatible modules are skipped; they never abort startup.
  void LoadAll();
  // Loads all *.so files from one directory. Returns the number loaded.
  int LoadDirectory(const std::string& directory);

  const std::vector<PluginInfo>& Plugins() const { return plugins_; }
  std::vector<PluginAction> Actions() const;
  // Pages from every ABI 2 module, sorted by `order`. Frontends render one
  // entry per page and call View() when the user opens it.
  std::vector<PluginPage> Pages() const;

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

  static char* ApiRequestThunk(void* userdata, const char* method,
                               const char* path, const char* body);
  static char* ForumRequestThunk(void* userdata, const char* method,
                                 const char* path, const char* body);
  static char* RequestThunk(void* userdata, const char* service,
                            const char* method, const char* path,
                            const char* body);
  static char* SettingsThunk(void* userdata);
  static void LogThunk(void* userdata, int level, const char* message);
  static void FreeThunk(char* value);

  int LoadFile(const std::string& path);
  // `service` is "api" or "forum"; anything else is rejected.
  std::string RequestJson(const char* service, const char* method,
                          const char* path, const char* body) const;
  // Proxied Flarum request. The token stays in the host: the extension only
  // ever sees JSON.
  std::string ForumRequest(const char* method, const char* path,
                           const nlohmann::json& body) const;

  ApiClient* api_ = nullptr;
  const Config* config_ = nullptr;
  std::string dataRoot_;
  spark_host_api hostApi_{};
  std::vector<std::unique_ptr<Loaded>> loaded_;
  std::vector<PluginInfo> plugins_;
  // Guards view_json / submit_json calls: a module instance is not required
  // to be re-entrant across frontends even though each call runs on a worker.
  mutable std::mutex viewMutex_;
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
