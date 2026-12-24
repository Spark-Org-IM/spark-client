#include "plugin/host.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <optional>
#include <regex>
#include <thread>
#include <utility>

#include <httplib.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <dirent.h>
#include <dlfcn.h>
#include <glob.h>
#endif

#include "forum/auth.h"
#include "plugin/store.h"
#include "util.h"

namespace spark {
namespace {

constexpr const char* kPluginEntry = "spark_plugin_entry";

#ifdef _WIN32
constexpr const char* kPluginExtension = ".dll";
#else
constexpr const char* kPluginExtension = ".so";
#endif

std::string DataHome() {
  const char* xdg = std::getenv("XDG_DATA_HOME");
  if (xdg != nullptr && *xdg != '\0') return xdg;
#ifdef _WIN32
  const char* local = std::getenv("LOCALAPPDATA");
  if (local != nullptr && *local != '\0') return local;
#endif
  return HomeDir() + "/.local/share";
}

char* Duplicate(const std::string& value) {
  char* out = static_cast<char*>(std::malloc(value.size() + 1));
  if (out == nullptr) return nullptr;
  std::memcpy(out, value.c_str(), value.size() + 1);
  return out;
}

std::string ErrorPayload(const std::string& code, const std::string& message) {
  nlohmann::json error = {
      {"error", {{"status", 0}, {"code", code}, {"message", message}}}};
  return error.dump();
}

std::string TakePluginString(const spark_plugin_api* api, char* value) {
  if (value == nullptr) return {};
  std::string out(value);
  if (api->free_string != nullptr) api->free_string(value);
  return out;
}

std::string PluginDataRoot() {
  return DataHome() + "/spark-client/plugin-data";
}

// Smallest usable plugin table: everything up to and including the ABI 1
// free_string callback. Anything shorter cannot be called safely.
constexpr std::size_t kPluginApiMinSize =
    offsetof(spark_plugin_api, free_string) + sizeof(char*);

// A module may be newer than the host, but never older than the oldest
// supported revision.
bool PluginApiUsable(const spark_plugin_api* api) {
  if (api == nullptr) return false;
  if (api->abi_version < SPARK_PLUGIN_ABI_MIN_VERSION ||
      api->abi_version > SPARK_PLUGIN_ABI_VERSION) {
    return false;
  }
  if (api->struct_size < kPluginApiMinSize) return false;
  if (api->create == nullptr || api->destroy == nullptr) return false;
  return api->info_json != nullptr && api->actions_json != nullptr &&
         api->run_json != nullptr;
}

// True when the module table is large enough to contain `field`, i.e. when
// the module was compiled with a header that has it. New ABI 2 callbacks are
// therefore optional in both directions.
template <typename Field>
bool PluginHas(const spark_plugin_api* api, Field spark_plugin_api::*field) {
  if (api == nullptr) return false;
  [[maybe_unused]] static const spark_plugin_api kProbe{};
  const std::size_t offset = static_cast<std::size_t>(
      reinterpret_cast<const char*>(&(kProbe.*field)) -
      reinterpret_cast<const char*>(&kProbe));
  return api->struct_size >= offset + sizeof(Field);
}

// True when the module covers every ABI 2 page field, i.e. it can contribute
// pages and handle form submissions. Probed field by field: later ABI 2
// revisions append more callbacks, and an older module must keep its pages.
bool PluginApiHasViews(const spark_plugin_api* api) {
  return api != nullptr && PluginHas(api, &spark_plugin_api::pages_json) &&
         PluginHas(api, &spark_plugin_api::view_json) &&
         PluginHas(api, &spark_plugin_api::submit_json) &&
         api->pages_json != nullptr && api->view_json != nullptr &&
         api->submit_json != nullptr;
}

// Plugin ids become directory names under the plugin data root, so they must
// not be able to escape it.
bool SafePluginId(const std::string& id) {
  if (id.empty() || id == "." || id == "..") return false;
  return id.find('/') == std::string::npos &&
         id.find('\\') == std::string::npos && id.find('\0') == std::string::npos;
}

struct UrlParts {
  std::string origin;  // scheme://host[:port]
  std::string prefix;  // optional path the app is mounted under
};

// httplib wants an origin; a server may be mounted under a path prefix.
UrlParts SplitUrl(const std::string& url) {
  static const std::regex kUrl(
      R"(^(https?)://(\[[0-9A-Fa-f:.]+\]|[^/:]+)(?::([0-9]+))?(/.*)?$)",
      std::regex::icase);
  UrlParts parts;
  parts.origin = url;
  std::smatch match;
  if (std::regex_match(url, match, kUrl)) {
    parts.origin = match[1].str() + "://" + match[2].str();
    if (match[3].matched) parts.origin += ":" + match[3].str();
    if (match[4].matched) {
      parts.prefix = match[4].str();
      while (!parts.prefix.empty() && parts.prefix.back() == '/') {
        parts.prefix.pop_back();
      }
    }
  }
  return parts;
}

// Lower-cases the HTTP verb and rejects anything the proxy does not support.
std::optional<std::string> NormalizeVerb(const char* method) {
  if (method == nullptr) return std::nullopt;
  std::string verb;
  for (const char* p = method; *p != '\0'; ++p) {
    if (*p != ' ' && *p != '\t') {
      verb.push_back(static_cast<char>(*p >= 'A' && *p <= 'Z'
                                           ? *p - 'A' + 'a'
                                           : *p));
    }
  }
  if (verb != "get" && verb != "post" && verb != "patch" && verb != "delete") {
    return std::nullopt;
  }
  return verb;
}

// Request headers an extension may add. Connection-level and credential
// headers stay owned by the host: a module may set `If-Match` or an
// `Accept-Language`, but never replace the user's token or the destination.
bool IsReservedHeader(const std::string& lower_name) {
  static const char* const kReserved[] = {
      "authorization", "cookie",       "set-cookie", "host",
      "content-length", "content-type", "connection", "transfer-encoding",
      "upgrade",       "proxy-authorization",
  };
  for (const char* reserved : kReserved) {
    if (lower_name == reserved) return true;
  }
  return false;
}

bool ParseRequestHeaders(const char* headers_json,
                         std::map<std::string, std::string>& out,
                         std::string& error) {
  if (headers_json == nullptr || *headers_json == '\0') return true;
  const nlohmann::json parsed =
      nlohmann::json::parse(headers_json, nullptr, false);
  if (parsed.is_discarded() || !parsed.is_object()) {
    error = "request headers must be a JSON object";
    return false;
  }
  for (auto it = parsed.begin(); it != parsed.end(); ++it) {
    const std::string name = it.key();
    if (name.empty()) {
      error = "request header name is empty";
      return false;
    }
    for (const char c : name) {
      if (!std::isalnum(static_cast<unsigned char>(c)) && c != '-') {
        error = "invalid request header name: " + name;
        return false;
      }
    }
    std::string lower = name;
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) {
      return static_cast<char>(std::tolower(c));
    });
    if (IsReservedHeader(lower)) {
      error = "header is managed by the host: " + name;
      return false;
    }
    if (!it.value().is_string()) {
      error = "request header values must be strings";
      return false;
    }
    out[name] = it.value().get<std::string>();
  }
  return true;
}

httplib::Headers WithExtraHeaders(
    httplib::Headers headers,
    const std::map<std::string, std::string>& extra) {
  for (const auto& [name, value] : extra) {
    headers.erase(name);
    headers.emplace(name, value);
  }
  return headers;
}

// Sends one JSON request and turns the response into the same
// {"error":{"status":..,"code":..,"message":..}} payload every host callback
// uses. `what` names the backend in human-readable messages.
std::string HttpJson(const std::string& baseUrl, bool insecure,
                     const httplib::Headers& headers, const std::string& verb,
                     const std::string& path, const nlohmann::json& body,
                     const char* what) {
  const UrlParts parts = SplitUrl(baseUrl);
  httplib::Client cli(parts.origin);
  cli.set_connection_timeout(5, 0);
  cli.set_read_timeout(20, 0);
  cli.set_write_timeout(20, 0);
  cli.set_follow_location(true);
  cli.enable_server_certificate_verification(!insecure);

  const std::string full = parts.prefix + path;
  httplib::Result res;
  if (verb == "post") {
    res = cli.Post(full.c_str(), headers, body.dump(), "application/json");
  } else if (verb == "patch") {
    res = cli.Patch(full.c_str(), headers, body.dump(), "application/json");
  } else if (verb == "delete") {
    res = cli.Delete(full.c_str(), headers);
  } else {
    res = cli.Get(full.c_str(), headers);
  }

  if (!res) {
    return ErrorPayload("network_error",
                        std::string("cannot reach ") + what + " (error " +
                            std::to_string(static_cast<int>(res.error())) +
                            ")");
  }

  const nlohmann::json parsed =
      nlohmann::json::parse(res->body, nullptr, false);
  if (res->status >= 400) {
    std::string code = "http_" + std::to_string(res->status);
    std::string message;
    if (parsed.is_object() && parsed.contains("errors") &&
        parsed.at("errors").is_array() && !parsed.at("errors").empty() &&
        parsed.at("errors").front().is_object()) {
      const auto& first = parsed.at("errors").front();
      code = first.value("code", code);
      message = first.value("detail", first.value("title", std::string{}));
    }
    if (message.empty() && parsed.is_object() && parsed.contains("error") &&
        parsed.at("error").is_object()) {
      const auto& error = parsed.at("error");
      code = error.value("code", code);
      message = error.value("message", std::string{});
    }
    if (message.empty()) message = res->body.substr(0, 300);
    nlohmann::json error = {
        {"error",
         {{"status", res->status}, {"code", code}, {"message", message}}}};
    return error.dump();
  }
  // DELETE and similar actions answer 204 with no body; an empty 2xx body is
  // success, not a parse failure. Extensions get an empty object.
  if (res->body.empty()) return "{}";
  if (parsed.is_discarded()) {
    return ErrorPayload("invalid_json",
                        std::string(what) + " returned invalid JSON");
  }
  return parsed.dump();
}

bool HasPluginExtension(const std::string& name) {
  const std::string suffix = kPluginExtension;
  return name.size() > suffix.size() &&
         name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0;
}

void* OpenLibrary(const std::string& path) {
#ifdef _WIN32
  return reinterpret_cast<void*>(LoadLibraryA(path.c_str()));
#else
  return dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
#endif
}

void CloseLibrary(void* handle) {
  if (handle == nullptr) return;
#ifdef _WIN32
  FreeLibrary(reinterpret_cast<HMODULE>(handle));
#else
  dlclose(handle);
#endif
}

spark_plugin_entry_fn FindEntry(void* handle) {
  if (handle == nullptr) return nullptr;
#ifdef _WIN32
  return reinterpret_cast<spark_plugin_entry_fn>(
      GetProcAddress(reinterpret_cast<HMODULE>(handle), kPluginEntry));
#else
  return reinterpret_cast<spark_plugin_entry_fn>(dlsym(handle, kPluginEntry));
#endif
}

std::string LastLibraryError() {
#ifdef _WIN32
  return "error " + std::to_string(static_cast<unsigned long>(GetLastError()));
#else
  const char* message = dlerror();
  return message == nullptr ? "unknown error" : message;
#endif
}

std::vector<std::string> SplitPathList(const char* value) {
  std::vector<std::string> items;
  if (value == nullptr) return items;
  const std::string list = value;
#ifdef _WIN32
  constexpr char kSeparator = ';';
#else
  constexpr char kSeparator = ':';
#endif
  std::size_t start = 0;
  while (start <= list.size()) {
    const std::size_t end = list.find(kSeparator, start);
    const std::string item = list.substr(
        start, end == std::string::npos ? std::string::npos : end - start);
    if (!item.empty()) items.push_back(item);
    if (end == std::string::npos) break;
    start = end + 1;
  }
  return items;
}

}  // namespace

struct PluginHost::Module {
  PluginHost* host = nullptr;
  std::string id;
  // False when the user switched the module off in the extension manager.
  bool enabled = true;
  // Server descriptor from server_json(), defaulting to "no server".
  nlohmann::json server = {{"kind", "none"}};
  // Per-module host table; `userdata` points back at this module so every
  // callback knows which plugin is calling.
  spark_host_api api{};
};

struct PluginHost::Loaded {
  // Owns the host table handed to the module. Declared first so it is
  // destroyed last, after the plugin instance and its cached pointer.
  std::unique_ptr<Module> module;
  void* handle = nullptr;
  const spark_plugin_api* api = nullptr;
  spark_plugin* instance = nullptr;
  PluginInfo info;
  std::vector<PluginAction> actions;
  // Empty for ABI 1 modules, which cannot contribute pages.
  std::vector<PluginPage> pages;
  // Optional top bar entries, settings form and global shortcuts.
  std::vector<PluginTopbarEntry> topbar;
  std::vector<PluginShortcut> shortcuts;
  PluginSettingsSchema settings;
  bool hasViews = false;
  bool hasSettings = false;
  bool hasShortcuts = false;
  std::mutex runMutex;
};

PluginHost::PluginHost(ApiClient* api, Config* config)
    : api_(api), config_(config), dataRoot_(PluginDataRoot()) {
  ui_thread_ = std::this_thread::get_id();
}

void PluginHost::SetInstanceBridge(
    PluginInstanceBridge bridge,
    std::function<void(std::function<void()>)> post) {
  std::lock_guard<std::mutex> lock(bridgeMutex_);
  bridge_ = std::move(bridge);
  post_ui_ = std::move(post);
  ui_thread_ = std::this_thread::get_id();
}

bool PluginHost::RunOnUiThread(std::function<void()> fn) const {
  std::function<void(std::function<void()>)> post;
  std::thread::id ui;
  {
    std::lock_guard<std::mutex> lock(bridgeMutex_);
    post = post_ui_;
    ui = ui_thread_;
  }
  // Single-threaded frontends (the TUI) register no poster, and a call that
  // already runs on the UI thread must not wait for itself.
  if (!post || std::this_thread::get_id() == ui) {
    fn();
    return true;
  }
  struct State {
    std::mutex mutex;
    std::condition_variable cv;
    bool done = false;
  };
  auto state = std::make_shared<State>();
  post([state, fn = std::move(fn)]() mutable {
    fn();
    {
      std::lock_guard<std::mutex> lock(state->mutex);
      state->done = true;
    }
    state->cv.notify_all();
  });
  std::unique_lock<std::mutex> lock(state->mutex);
  return state->cv.wait_for(lock, std::chrono::seconds(10),
                            [&state] { return state->done; });
}

bool PluginHost::CallBridge(
    const std::function<void(const PluginInstanceBridge&)>& fn) const {
  PluginInstanceBridge bridge;
  {
    std::lock_guard<std::mutex> lock(bridgeMutex_);
    bridge = bridge_;
  }
  if (!bridge.info && !bridge.save && !bridge.sync) return false;
  return RunOnUiThread([bridge, fn] { fn(bridge); });
}

PluginHost::~PluginHost() {
  for (auto it = loaded_.rbegin(); it != loaded_.rend(); ++it) {
    Loaded& plugin = **it;
    if (plugin.api != nullptr && plugin.instance != nullptr) {
      plugin.api->destroy(plugin.instance);
      plugin.instance = nullptr;
    }
    CloseLibrary(plugin.handle);
    plugin.handle = nullptr;
  }
}

void PluginHost::LoadAll() {
  for (const std::string& directory : PluginSearchPaths()) {
    LoadDirectory(directory);
  }
}

int PluginHost::LoadDirectory(const std::string& directory) {
  if (directory.empty()) return 0;
  std::error_code ec;
  std::filesystem::directory_iterator it(directory, ec);
  if (ec) return 0;

  std::vector<std::string> files;
  for (const auto& entry : it) {
    const std::string name = entry.path().filename().string();
    if (!HasPluginExtension(name)) continue;
    if (!entry.is_regular_file(ec)) continue;
    files.push_back(entry.path().string());
  }
  std::sort(files.begin(), files.end());

  int loaded = 0;
  for (const std::string& file : files) loaded += LoadFile(file);
  return loaded;
}

int PluginHost::LoadFile(const std::string& path) {
  void* handle = OpenLibrary(path);
  if (handle == nullptr) {
    std::fprintf(stderr, "spark-plugin: cannot load %s: %s\n", path.c_str(),
                 LastLibraryError().c_str());
    return 0;
  }

  spark_plugin_entry_fn entry = FindEntry(handle);
  if (entry == nullptr) {
    std::fprintf(stderr, "spark-plugin: %s has no %s\n", path.c_str(),
                 kPluginEntry);
    CloseLibrary(handle);
    return 0;
  }

  // ABI 2 added fields, ABI 1 modules never saw them. Ask for the newest
  // revision first, then fall back so already-published ABI 1 plugins keep
  // loading.
  const spark_plugin_api* api = entry(SPARK_PLUGIN_ABI_VERSION);
  if (api == nullptr &&
      SPARK_PLUGIN_ABI_MIN_VERSION < SPARK_PLUGIN_ABI_VERSION) {
    api = entry(SPARK_PLUGIN_ABI_MIN_VERSION);
  }
  if (api == nullptr || !PluginApiUsable(api)) {
    std::fprintf(stderr, "spark-plugin: %s uses an incompatible ABI\n",
                 path.c_str());
    CloseLibrary(handle);
    return 0;
  }

  // Each module gets its own host table: `userdata` points at a per-module
  // context so settings, notifications and sign-in are scoped to the caller.
  // The module structure outlives the plugin instance (it is owned by the
  // Loaded entry), so the pointer the module caches stays valid.
  auto module = std::make_unique<Module>();
  module->host = this;
  module->api.struct_size = sizeof(spark_host_api);
  module->api.abi_version = SPARK_PLUGIN_ABI_VERSION;
  module->api.userdata = module.get();
  module->api.api_request = &PluginHost::ApiRequestThunk;
  module->api.forum_request = &PluginHost::ForumRequestThunk;
  module->api.request = &PluginHost::RequestThunk;
  module->api.settings_json = &PluginHost::SettingsThunk;
  module->api.log = &PluginHost::LogThunk;
  module->api.free_string = &PluginHost::FreeThunk;
  module->api.notify = &PluginHost::NotifyThunk;
  module->api.auth_status = &PluginHost::AuthStatusThunk;
  module->api.auth_login = &PluginHost::AuthLoginThunk;
  module->api.auth_logout = &PluginHost::AuthLogoutThunk;
  module->api.plugin_settings = &PluginHost::PluginSettingsThunk;
  module->api.plugin_settings_save = &PluginHost::PluginSettingsSaveThunk;
  module->api.open_external = &PluginHost::OpenExternalThunk;
  module->api.import_pgp = &PluginHost::ImportPgpThunk;
  module->api.request_with_headers = &PluginHost::RequestWithHeadersThunk;
  module->api.instance_info = &PluginHost::InstanceInfoThunk;
  module->api.instance_settings_save = &PluginHost::InstanceSettingsSaveThunk;
  module->api.instance_sync = &PluginHost::InstanceSyncThunk;

  spark_plugin* instance = api->create(&module->api);
  if (instance == nullptr) {
    std::fprintf(stderr, "spark-plugin: %s failed to initialise\n",
                 path.c_str());
    CloseLibrary(handle);
    return 0;
  }

  const nlohmann::json info = nlohmann::json::parse(
      TakePluginString(api, api->info_json(instance)), nullptr, false);
  if (info.is_discarded() || !info.is_object()) {
    std::fprintf(stderr, "spark-plugin: %s returned invalid info\n",
                 path.c_str());
    api->destroy(instance);
    CloseLibrary(handle);
    return 0;
  }

  PluginInfo plugin;
  plugin.id = info.value("id", std::string{});
  plugin.name = info.value("name", plugin.id);
  plugin.version = info.value("version", std::string{});
  plugin.path = path;
  if (!SafePluginId(plugin.id)) {
    std::fprintf(stderr, "spark-plugin: %s has an unusable id\n",
                 path.c_str());
    api->destroy(instance);
    CloseLibrary(handle);
    return 0;
  }
  for (const PluginInfo& existing : plugins_) {
    if (existing.id == plugin.id) {
      std::fprintf(stderr, "spark-plugin: duplicate id %s in %s\n",
                   plugin.id.c_str(), path.c_str());
      api->destroy(instance);
      CloseLibrary(handle);
      return 0;
    }
  }
  // From here on every host callback can attribute itself to this module.
  module->id = plugin.id;
  module->enabled =
      config_ == nullptr ||
      std::find(config_->pluginsDisabled.begin(),
                config_->pluginsDisabled.end(),
                plugin.id) == config_->pluginsDisabled.end();

  auto loaded = std::make_unique<Loaded>();
  loaded->handle = handle;
  loaded->api = api;
  loaded->instance = instance;
  loaded->info = plugin;

  const nlohmann::json actions = nlohmann::json::parse(
      TakePluginString(api, api->actions_json(instance)), nullptr, false);
  if (actions.is_array()) {
    for (const auto& entry_json : actions) {
      if (!entry_json.is_object()) continue;
      PluginAction action;
      action.id = entry_json.value("id", std::string{});
      action.title = entry_json.value("title", action.id);
      action.description = entry_json.value("description", std::string{});
      action.pluginId = plugin.id;
      if (entry_json.contains("scopes") &&
          entry_json.at("scopes").is_array()) {
        for (const auto& scope : entry_json.at("scopes")) {
          if (scope.is_string()) {
            action.scopes.push_back(scope.get<std::string>());
          }
        }
      }
      if (entry_json.contains("fields") &&
          entry_json.at("fields").is_array()) {
        for (const auto& field_json : entry_json.at("fields")) {
          if (!field_json.is_object()) continue;
          PluginField field;
          field.key = field_json.value("key", std::string{});
          field.label = field_json.value("label", field.key);
          field.type = field_json.value("type", std::string("text"));
          field.required = field_json.value("required", false);
          field.initial = field_json.value("initial", std::string{});
          if (!field.key.empty()) action.fields.push_back(std::move(field));
        }
      }
      if (!action.id.empty()) loaded->actions.push_back(std::move(action));
    }
  }

  // ABI 2 modules may contribute pages. A module that advertises the fields
  // but returns garbage simply contributes nothing.
  loaded->hasViews = PluginApiHasViews(api);
  if (loaded->hasViews) {
    const nlohmann::json pages = nlohmann::json::parse(
        TakePluginString(api, api->pages_json(instance)), nullptr, false);
    if (pages.is_array()) {
      for (const auto& page_json : pages) {
        if (!page_json.is_object()) continue;
        PluginPage page;
        page.id = page_json.value("id", std::string{});
        page.pluginId = plugin.id;
        page.icon = page_json.value("icon", std::string{});
        page.order = page_json.value("order", 100);
        if (page_json.contains("title") && page_json.at("title").is_object()) {
          page.title = page_json.at("title");
        } else {
          page.title = plugin.name;
        }
        if (!page.id.empty()) loaded->pages.push_back(std::move(page));
      }
    }
  }

  // Top bar shortcuts: optional, additive, and only meaningful for modules
  // that can open a page or run an action.
  if (PluginHas(api, &spark_plugin_api::topbar_json) &&
      api->topbar_json != nullptr) {
    const nlohmann::json entries = nlohmann::json::parse(
        TakePluginString(api, api->topbar_json(instance)), nullptr, false);
    if (entries.is_array()) {
      for (const auto& entry_json : entries) {
        if (!entry_json.is_object()) continue;
        PluginTopbarEntry entry;
        const std::string entry_id = entry_json.value("id", std::string{});
        entry.kind = entry_json.value("kind", std::string("page"));
        entry.target = entry_json.value("target", entry_id);
        if (entry_id.empty() || entry.target.empty()) continue;
        if (entry.kind != "page" && entry.kind != "action") continue;
        entry.id = "extension:" + plugin.id + ":" + entry_id;
        entry.pluginId = plugin.id;
        entry.icon = entry_json.value("icon", std::string{});
        entry.order = entry_json.value("order", 100);
        entry.visible = entry_json.value("visible", true);
        entry.collapsed = entry_json.value("collapsed", false);
        if (entry_json.contains("title") && entry_json.at("title").is_object()) {
          entry.title = entry_json.at("title");
        } else if (entry_json.contains("title") &&
                   entry_json.at("title").is_string()) {
          entry.title = entry_json.at("title");
        } else {
          entry.title = plugin.name;
        }
        loaded->topbar.push_back(std::move(entry));
      }
    }
  }

  // Global shortcuts: descriptors only; the user assigns keys.
  if (PluginHas(api, &spark_plugin_api::shortcuts_json) &&
      api->shortcuts_json != nullptr) {
    const nlohmann::json entries = nlohmann::json::parse(
        TakePluginString(api, api->shortcuts_json(instance)), nullptr, false);
    if (entries.is_array()) {
      for (const auto& entry_json : entries) {
        if (!entry_json.is_object()) continue;
        PluginShortcut shortcut;
        shortcut.entryId = entry_json.value("id", std::string{});
        if (shortcut.entryId.empty()) continue;
        shortcut.id = "shortcut:" + plugin.id + ":" + shortcut.entryId;
        shortcut.pluginId = plugin.id;
        if (entry_json.contains("title")) {
          shortcut.title = entry_json.at("title");
        }
        if (entry_json.contains("description")) {
          shortcut.description = entry_json.at("description");
        }
        loaded->shortcuts.push_back(std::move(shortcut));
      }
    }
    loaded->hasShortcuts = !loaded->shortcuts.empty();
  }

  // Settings form the host can render. The values themselves live in the
  // plugin data directory and are reached through plugin_settings().
  if (PluginHas(api, &spark_plugin_api::settings_schema_json) &&
      api->settings_schema_json != nullptr) {
    const nlohmann::json schema = nlohmann::json::parse(
        TakePluginString(api, api->settings_schema_json(instance)), nullptr,
        false);
    loaded->settings.pluginId = plugin.id;
    if (schema.is_object() && schema.contains("fields") &&
        schema.at("fields").is_array()) {
      for (const auto& field_json : schema.at("fields")) {
        if (!field_json.is_object()) continue;
        PluginSettingField field;
        field.key = field_json.value("key", std::string{});
        if (field.key.empty()) continue;
        field.type = field_json.value("type", std::string("text"));
        field.default_value = field_json.value("default", std::string{});
        field.required = field_json.value("required", false);
        if (field_json.contains("label")) field.label = field_json.at("label");
        if (field_json.contains("help")) field.help = field_json.at("help");
        if (field_json.contains("choices") &&
            field_json.at("choices").is_array()) {
          for (const auto& choice : field_json.at("choices")) {
            if (choice.is_string()) {
              field.choices.push_back(choice.get<std::string>());
            }
          }
        }
        loaded->settings.fields.push_back(std::move(field));
      }
    }
    loaded->hasSettings = !loaded->settings.fields.empty();
  }

  // Server descriptor: tells the host how to resolve request("@self", ...).
  if (PluginHas(api, &spark_plugin_api::server_json) &&
      api->server_json != nullptr) {
    const nlohmann::json server = nlohmann::json::parse(
        TakePluginString(api, api->server_json(instance)), nullptr, false);
    if (server.is_object()) {
      const std::string kind = server.value("kind", std::string("none"));
      if (kind == "none" || kind == "host" || kind == "custom") {
        module->server = server;
      }
    }
  }

  // Only create the private data directory once a plugin actually loads, so
  // an install without plugins leaves the home directory untouched.
  std::error_code ec;
  std::filesystem::create_directories(dataRoot_, ec);

  loaded->module = std::move(module);
  plugins_.push_back(plugin);
  loaded_.push_back(std::move(loaded));
  return 1;
}

std::vector<PluginEntry> PluginHost::Entries() const {
  std::vector<PluginEntry> entries;
  entries.reserve(loaded_.size());
  for (const auto& plugin : loaded_) {
    PluginEntry entry;
    entry.info = plugin->info;
    entry.enabled = plugin->module == nullptr || plugin->module->enabled;
    entry.hasPages = plugin->hasViews;
    entry.hasSettings = plugin->hasSettings;
    entry.pageCount = static_cast<int>(plugin->pages.size());
    entry.actionCount = static_cast<int>(plugin->actions.size());
    entry.settingCount = static_cast<int>(plugin->settings.fields.size());
    if (plugin->module != nullptr) {
      const nlohmann::json& server = plugin->module->server;
      entry.serverKind = server.value("kind", std::string("none"));
      entry.serverService = server.value("service", std::string{});
      entry.serverUrl = server.value("url", std::string{});
    }
    entries.push_back(std::move(entry));
  }
  return entries;
}

bool PluginHost::SetEnabled(const std::string& pluginId, bool enabled,
                            std::string& error) {
  Loaded* target = nullptr;
  for (const auto& plugin : loaded_) {
    if (plugin->info.id == pluginId) {
      target = plugin.get();
      break;
    }
  }
  if (target == nullptr || target->module == nullptr) {
    error = "unknown plugin: " + pluginId;
    return false;
  }
  const bool previous_enabled = target->module->enabled;
  target->module->enabled = enabled;
  if (config_ == nullptr) return true;

  const std::vector<std::string> previous_disabled = config_->pluginsDisabled;
  auto& disabled = config_->pluginsDisabled;
  const auto it = std::find(disabled.begin(), disabled.end(), pluginId);
  if (enabled) {
    if (it != disabled.end()) disabled.erase(it);
  } else if (it == disabled.end()) {
    disabled.push_back(pluginId);
  }
  if (!config_->Save()) {
    // Keep memory and the extension manager in sync with the file: a failed
    // save must not pretend the module was toggled.
    target->module->enabled = previous_enabled;
    config_->pluginsDisabled = previous_disabled;
    error = config_->loadError.empty() ? "cannot save the plugin state"
                                       : config_->loadError;
    return false;
  }
  return true;
}

std::vector<PluginAction> PluginHost::Actions() const {
  std::vector<PluginAction> actions;
  for (const auto& plugin : loaded_) {
    if (plugin->module == nullptr || !plugin->module->enabled) continue;
    actions.insert(actions.end(), plugin->actions.begin(),
                   plugin->actions.end());
  }
  return actions;
}

std::vector<PluginPage> PluginHost::Pages() const {
  std::vector<PluginPage> pages;
  for (const auto& plugin : loaded_) {
    if (plugin->module == nullptr || !plugin->module->enabled) continue;
    pages.insert(pages.end(), plugin->pages.begin(), plugin->pages.end());
  }
  std::stable_sort(pages.begin(), pages.end(),
                   [](const PluginPage& a, const PluginPage& b) {
                     return a.order < b.order;
                   });
  return pages;
}

std::vector<PluginTopbarEntry> PluginHost::Topbar() const {
  std::vector<PluginTopbarEntry> entries;
  for (const auto& plugin : loaded_) {
    if (plugin->module == nullptr || !plugin->module->enabled) continue;
    entries.insert(entries.end(), plugin->topbar.begin(),
                   plugin->topbar.end());
  }
  std::stable_sort(entries.begin(), entries.end(),
                   [](const PluginTopbarEntry& a,
                      const PluginTopbarEntry& b) {
                     return a.order < b.order;
                   });
  return entries;
}

std::vector<PluginShortcut> PluginHost::Shortcuts() const {
  std::vector<PluginShortcut> shortcuts;
  for (const auto& plugin : loaded_) {
    if (plugin->module == nullptr || !plugin->module->enabled) continue;
    shortcuts.insert(shortcuts.end(), plugin->shortcuts.begin(),
                     plugin->shortcuts.end());
  }
  return shortcuts;
}

bool PluginHost::RunShortcut(const std::string& shortcutId,
                             const nlohmann::json& context,
                             nlohmann::json& result,
                             std::string& error) const {
  // "shortcut:<plugin>:<entry>"; plugin ids cannot contain ':' (checked when
  // the module is loaded), so the first two separators are unambiguous.
  constexpr const char* kPrefix = "shortcut:";
  if (shortcutId.rfind(kPrefix, 0) != 0) {
    error = "unknown shortcut: " + shortcutId;
    return false;
  }
  const std::string rest = shortcutId.substr(std::string(kPrefix).size());
  const std::size_t colon = rest.find(':');
  if (colon == std::string::npos) {
    error = "unknown shortcut: " + shortcutId;
    return false;
  }
  const std::string pluginId = rest.substr(0, colon);
  const std::string entryId = rest.substr(colon + 1);

  const Loaded* target = nullptr;
  for (const auto& plugin : loaded_) {
    if (plugin->info.id == pluginId) {
      target = plugin.get();
      break;
    }
  }
  if (target == nullptr) {
    error = "unknown plugin: " + pluginId;
    return false;
  }
  if (target->module == nullptr || !target->module->enabled) {
    error = pluginId + " is switched off in the settings";
    return false;
  }
  if (!PluginHas(target->api, &spark_plugin_api::run_shortcut_json) ||
      target->api->run_shortcut_json == nullptr) {
    error = pluginId + " does not implement shortcuts";
    return false;
  }

  const std::string contextText =
      context.is_null() ? "{}" : context.dump();
  std::lock_guard<std::mutex> lock(viewMutex_);
  char* raw = target->api->run_shortcut_json(
      target->instance, entryId.c_str(), contextText.c_str());
  if (raw == nullptr) {
    error = "extension returned no shortcut result";
    return false;
  }
  const nlohmann::json parsed =
      nlohmann::json::parse(TakePluginString(target->api, raw), nullptr,
                            false);
  if (parsed.is_discarded() || !parsed.is_object()) {
    error = "extension returned invalid shortcut JSON";
    return false;
  }
  result = parsed;
  if (!parsed.value("ok", false)) {
    error = parsed.value("message", std::string("shortcut failed"));
    return false;
  }
  return true;
}

std::vector<PluginSettingsSchema> PluginHost::SettingSchemas() const {
  std::vector<PluginSettingsSchema> schemas;
  for (const auto& plugin : loaded_) {
    if (plugin->hasSettings) schemas.push_back(plugin->settings);
  }
  return schemas;
}

PluginHost::Module* PluginHost::FindModule(const std::string& pluginId) const {
  for (const auto& plugin : loaded_) {
    if (plugin->info.id == pluginId) return plugin->module.get();
  }
  return nullptr;
}

nlohmann::json PluginHost::Settings(const std::string& pluginId) const {
  return {{"values", plugin_store::Load(pluginId)}};
}

bool PluginHost::SaveSettings(const std::string& pluginId,
                              const nlohmann::json& values,
                              std::string& error) {
  if (FindModule(pluginId) == nullptr) {
    error = "unknown plugin: " + pluginId;
    return false;
  }
  return plugin_store::Save(pluginId, values, error);
}

std::vector<PluginNotification> PluginHost::Notifications() const {
  std::lock_guard<std::mutex> lock(notifyMutex_);
  return notificationHistory_;
}

void PluginHost::ClearNotifications() {
  std::lock_guard<std::mutex> lock(notifyMutex_);
  notificationHistory_.clear();
}

std::vector<PluginNotification> PluginHost::DrainNotifications() {
  std::vector<PluginNotification> drained;
  std::lock_guard<std::mutex> lock(notifyMutex_);
  drained.swap(notifications_);
  return drained;
}

nlohmann::json PluginHost::AuthStatus(const std::string& pluginId) const {
  const Module* module = FindModule(pluginId);
  if (module == nullptr || config_ == nullptr) {
    return {{"authenticated", false}, {"service", "none"}};
  }
  const std::string kind = module->server.value("kind", std::string("none"));
  const std::string service =
      module->server.value("service", std::string{});
  if (kind == "host" && service == "forum") {
    const ForumAccount& forum = config_->forum;
    nlohmann::json user = {{"id", forum.userId},
                           {"username", forum.username},
                           {"display_name", forum.displayName}};
    return {{"authenticated", !forum.Empty()},
            {"service", "forum"},
            {"user", std::move(user)}};
  }
  if (kind == "host" && service == "api") {
    const StoredToken& token = config_->token;
    nlohmann::json user = {
        {"id", token.id},
        {"username", token.username.empty() ? config_->session.username
                                            : token.username},
        {"label", token.label}};
    return {{"authenticated", config_->HasCredentials()},
            {"service", "api"},
            {"user", std::move(user)}};
  }
  if (kind == "custom") {
    const nlohmann::json values = plugin_store::Load(pluginId);
    return {{"authenticated", values.value("token", std::string{}) != ""},
            {"service", "custom"}};
  }
  return {{"authenticated", false}, {"service", service}};
}

nlohmann::json PluginHost::AuthLogin(const std::string& pluginId,
                                     const nlohmann::json& credentials) {
  Module* module = FindModule(pluginId);
  if (module == nullptr) {
    return {{"ok", false},
            {"error", {{"code", "unknown_plugin"}, {"message", pluginId}}}};
  }
  if (config_ == nullptr) {
    return {{"ok", false},
            {"error", {{"code", "no_config"}, {"message", "no config"}}}};
  }
  const std::string kind = module->server.value("kind", std::string("none"));
  const std::string service =
      module->server.value("service", std::string{});
  if (kind != "host" || service != "forum") {
    // The Spark ORG sign-in is a device-code flow owned by the frontend; a
    // custom server defines its own credentials and the host cannot know the
    // endpoint.
    const char* code =
        (kind == "host" && service == "api") ? "interactive_login_required"
                                             : "unsupported";
    return {{"ok", false},
            {"error",
             {{"code", code},
              {"message", (kind == "host" && service == "api")
                              ? "use the client's own Spark ORG login"
                              : "this module does not use a host-authenticated "
                                "server"}}}};
  }
  const std::string username =
      credentials.is_object()
          ? credentials.value("username", std::string{})
          : std::string{};
  const std::string password =
      credentials.is_object()
          ? credentials.value("password", std::string{})
          : std::string{};
  if (username.empty() || password.empty()) {
    return {{"ok", false},
            {"error",
             {{"code", "invalid_credentials"},
              {"message", "username and password are required"}}}};
  }
  auto session = ForumSignIn(config_->EffectiveForum(), config_->insecure,
                             username, password);
  if (!session.ok) {
    return {{"ok", false},
            {"error",
             {{"code", session.error.code},
              {"message", session.error.message}}}};
  }
  // The configuration is written by the frontend on the UI thread. The plugin
  // ABI still receives the same user object, while the frontend additionally
  // reads the "forum" credentials from the unmodified result.
  nlohmann::json user = {{"id", session.value.userId},
                         {"username", session.value.username},
                         {"display_name", session.value.displayName}};
  nlohmann::json forum = {{"token", session.value.token},
                          {"userId", session.value.userId},
                          {"username", session.value.username},
                          {"displayName", session.value.displayName}};
  return {{"ok", true},
          {"user", std::move(user)},
          {"forum", std::move(forum)}};
}

nlohmann::json PluginHost::AuthLogout(const std::string& pluginId) {
  Module* module = FindModule(pluginId);
  if (module == nullptr) {
    return {{"ok", false},
            {"error", {{"code", "unknown_plugin"}, {"message", pluginId}}}};
  }
  const std::string kind = module->server.value("kind", std::string("none"));
  const std::string service =
      module->server.value("service", std::string{});
  if (kind == "host" && service == "forum" && config_ != nullptr) {
    // Frontends clear config_->forum when this result reaches the UI thread.
    return {{"ok", true}, {"service", "forum"}};
  }
  if (kind == "custom") {
    std::string error;
    nlohmann::json values = {{"token", ""}};
    if (!SaveSettings(pluginId, values, error)) {
      return {{"ok", false},
              {"error", {{"code", "settings_failed"}, {"message", error}}}};
    }
    return {{"ok", true}};
  }
  return {{"ok", false},
          {"error",
           {{"code", "unsupported"},
            {"message", "this module does not use a host-authenticated "
                        "server"}}}};
}

void PluginHost::View(const std::string& pluginId,
                      const nlohmann::json& params,
                      nlohmann::json& view) const {
  view = nlohmann::json::object();
  const Loaded* target = nullptr;
  for (const auto& plugin : loaded_) {
    if (plugin->info.id == pluginId) {
      target = plugin.get();
      break;
    }
  }
  if (target == nullptr) {
    view = {{"type", "error"}, {"message", "unknown plugin: " + pluginId}};
    return;
  }
  if (target->module != nullptr && !target->module->enabled) {
    view = {{"type", "error"},
            {"message", pluginId + " is switched off in the settings"}};
    return;
  }
  if (!target->hasViews) {
    view = {{"type", "error"},
            {"message", pluginId + " does not provide pages"}};
    return;
  }

  const std::string paramsText = params.is_null() ? "{}" : params.dump();
  const spark_plugin_api* api = target->api;
  std::lock_guard<std::mutex> lock(viewMutex_);
  char* raw = api->view_json(target->instance, paramsText.c_str());
  if (raw == nullptr) {
    view = {{"type", "error"}, {"message", "extension returned no view"}};
    return;
  }
  const nlohmann::json parsed =
      nlohmann::json::parse(TakePluginString(api, raw), nullptr, false);
  if (parsed.is_discarded() || !parsed.is_object()) {
    view = {{"type", "error"}, {"message", "extension returned invalid JSON"}};
    return;
  }
  view = parsed;
}

bool PluginHost::Submit(const std::string& pluginId,
                        const nlohmann::json& form, nlohmann::json& view,
                        std::string& message, std::string& error) const {
  view = nlohmann::json::object();
  message.clear();
  const Loaded* target = nullptr;
  for (const auto& plugin : loaded_) {
    if (plugin->info.id == pluginId) {
      target = plugin.get();
      break;
    }
  }
  if (target == nullptr) {
    error = "unknown plugin: " + pluginId;
    return false;
  }
  if (target->module != nullptr && !target->module->enabled) {
    error = pluginId + " is switched off in the settings";
    return false;
  }
  if (!target->hasViews) {
    error = pluginId + " does not accept form submissions";
    return false;
  }

  const std::string formText = form.is_null() ? "{}" : form.dump();
  const spark_plugin_api* api = target->api;
  std::lock_guard<std::mutex> lock(viewMutex_);
  char* raw = api->submit_json(target->instance, formText.c_str());
  if (raw == nullptr) {
    error = "extension returned no result";
    return false;
  }
  const nlohmann::json parsed =
      nlohmann::json::parse(TakePluginString(api, raw), nullptr, false);
  if (parsed.is_discarded() || !parsed.is_object()) {
    error = "extension returned invalid JSON";
    return false;
  }
  message = parsed.value("message", std::string{});
  if (parsed.contains("view") && parsed.at("view").is_object()) {
    view = parsed.at("view");
  }
  if (!parsed.value("ok", false)) {
    error = message.empty() ? std::string("extension rejected the form")
                            : message;
    return false;
  }
  return true;
}

bool PluginHost::Run(const std::string& pluginId, const std::string& action,
                     const nlohmann::json& input, nlohmann::json& result,
                     std::string& error) {
  Loaded* target = nullptr;
  for (const auto& plugin : loaded_) {
    if (plugin->info.id == pluginId) {
      target = plugin.get();
      break;
    }
  }
  if (target == nullptr) {
    error = "unknown plugin: " + pluginId;
    return false;
  }
  if (target->module != nullptr && !target->module->enabled) {
    error = pluginId + " is switched off in the settings";
    return false;
  }

  const std::string inputText = input.is_null() ? "{}" : input.dump();
  std::lock_guard<std::mutex> lock(target->runMutex);
  char* raw = target->api->run_json(target->instance, action.c_str(),
                                    inputText.c_str());
  if (raw == nullptr) {
    error = "plugin returned no result";
    return false;
  }
  const nlohmann::json parsed =
      nlohmann::json::parse(TakePluginString(target->api, raw), nullptr,
                            false);
  if (parsed.is_discarded() || !parsed.is_object()) {
    error = "plugin returned invalid JSON";
    return false;
  }
  result = parsed;
  if (!parsed.value("ok", false)) {
    error = parsed.value("message", std::string("plugin action failed"));
    return false;
  }
  return true;
}

std::string PluginHost::RequestJson(const char* service, const char* method,
                                    const char* path, const char* headers_json,
                                    const char* body) const {
  if (method == nullptr || path == nullptr) {
    return ErrorPayload("invalid_argument", "missing method or path");
  }
  nlohmann::json requestBody = nlohmann::json::object();
  if (body != nullptr && *body != '\0') {
    requestBody = nlohmann::json::parse(body, nullptr, false);
    if (requestBody.is_discarded()) {
      return ErrorPayload("invalid_json", "request body is not valid JSON");
    }
  }
  std::map<std::string, std::string> extra;
  std::string headerError;
  if (!ParseRequestHeaders(headers_json, extra, headerError)) {
    return ErrorPayload("invalid_header", headerError);
  }
  if (service != nullptr && std::strcmp(service, "forum") == 0) {
    return ForumRequest(method, path, requestBody, extra);
  }
  if (service != nullptr && std::strcmp(service, "api") != 0) {
    return ErrorPayload("no_service",
                        std::string("unknown service: ") + service);
  }
  if (api_ == nullptr) {
    return ErrorPayload("no_api", "API client is not available");
  }
  auto result = api_->RawRequest(method, path, requestBody, extra);
  return result.ok ? result.value.dump()
                   : ErrorPayload(result.error.code, result.error.message);
}

std::string PluginHost::RequestForModule(const Module& module,
                                         const char* service,
                                         const char* method, const char* path,
                                         const char* headers_json,
                                         const char* body) const {
  // "@self" is resolved through server_json(): the module says which backend
  // it belongs to instead of hard-coding a service name.
  if (service != nullptr && std::strcmp(service, "@self") == 0) {
    const std::string kind = module.server.value("kind", std::string("none"));
    if (kind == "host") {
      const std::string target = module.server.value("service", std::string{});
      if (target.empty()) {
        return ErrorPayload("no_service",
                            module.id + " declares a host server without a "
                                        "service name");
      }
      return RequestJson(target.c_str(), method, path, headers_json, body);
    }
    if (kind == "custom") {
      if (method == nullptr || path == nullptr) {
        return ErrorPayload("invalid_argument", "missing method or path");
      }
      nlohmann::json requestBody = nlohmann::json::object();
      if (body != nullptr && *body != '\0') {
        requestBody = nlohmann::json::parse(body, nullptr, false);
        if (requestBody.is_discarded()) {
          return ErrorPayload("invalid_json",
                              "request body is not valid JSON");
        }
      }
      std::map<std::string, std::string> extra;
      std::string headerError;
      if (!ParseRequestHeaders(headers_json, extra, headerError)) {
        return ErrorPayload("invalid_header", headerError);
      }
      return CustomRequest(module, method, path, requestBody, extra);
    }
    return ErrorPayload("no_service",
                        module.id + " does not use a server");
  }
  return RequestJson(service, method, path, headers_json, body);
}

char* PluginHost::ApiRequestThunk(void* userdata, const char* method,
                                  const char* path, const char* body) {
  auto* module = static_cast<Module*>(userdata);
  if (module == nullptr || module->host == nullptr) return nullptr;
  return Duplicate(
      module->host->RequestJson("api", method, path, nullptr, body));
}

char* PluginHost::ForumRequestThunk(void* userdata, const char* method,
                                    const char* path, const char* body) {
  auto* module = static_cast<Module*>(userdata);
  if (module == nullptr || module->host == nullptr) return nullptr;
  return Duplicate(
      module->host->RequestJson("forum", method, path, nullptr, body));
}

std::string PluginHost::ForumRequest(
    const char* method, const char* path, const nlohmann::json& body,
    const std::map<std::string, std::string>& extra) const {
  if (config_ == nullptr) {
    return ErrorPayload("no_forum", "the forum is not configured");
  }
  const std::string rawBaseUrl = config_->EffectiveForum();
  const auto normalizedForum = NormalizeForumUrl(rawBaseUrl);
  const std::string baseUrl = normalizedForum.value_or(rawBaseUrl);
  if (baseUrl.empty()) {
    return ErrorPayload("no_forum", "the forum address is empty");
  }
  const std::optional<std::string> verb = NormalizeVerb(method);
  if (!verb) {
    return ErrorPayload("invalid_method",
                        "only GET / POST / PATCH / DELETE are proxied");
  }

  httplib::Headers headers = {
      {"Accept", "application/vnd.api+json"},
      {"User-Agent", "spark-tui/" SPARK_TUI_VERSION},
  };
  if (!config_->forum.token.empty()) {
    headers.emplace("Authorization", "Token " + config_->forum.token);
  }
  return HttpJson(baseUrl, config_->insecure, WithExtraHeaders(headers, extra),
                  *verb, path, body, "the forum");
}

std::string PluginHost::CustomRequest(
    const Module& module, const char* method, const char* path,
    const nlohmann::json& body,
    const std::map<std::string, std::string>& extra) const {
  const nlohmann::json values = plugin_store::Load(module.id);
  std::string baseUrl =
      values.value("server_url", module.server.value("url", std::string{}));
  if (baseUrl.empty()) {
    return ErrorPayload("no_server",
                        module.id + " has no custom server address yet");
  }
  const std::optional<std::string> verb = NormalizeVerb(method);
  if (!verb) {
    return ErrorPayload("invalid_method",
                        "only GET / POST / PATCH / DELETE are proxied");
  }

  httplib::Headers headers = {
      {"Accept", "application/json"},
      {"User-Agent", "spark-tui/" SPARK_TUI_VERSION},
  };
  const std::string token = values.value("token", std::string{});
  if (!token.empty()) headers.emplace("Authorization", "Bearer " + token);
  return HttpJson(baseUrl, config_ != nullptr && config_->insecure,
                  WithExtraHeaders(headers, extra), *verb, path, body,
                  module.id.c_str());
}

char* PluginHost::RequestThunk(void* userdata, const char* service,
                               const char* method, const char* path,
                               const char* body) {
  auto* module = static_cast<Module*>(userdata);
  if (module == nullptr || module->host == nullptr) return nullptr;
  return Duplicate(module->host->RequestForModule(*module, service, method,
                                                  path, nullptr, body));
}

char* PluginHost::RequestWithHeadersThunk(void* userdata, const char* service,
                                          const char* method, const char* path,
                                          const char* headers_json,
                                          const char* body) {
  auto* module = static_cast<Module*>(userdata);
  if (module == nullptr || module->host == nullptr) return nullptr;
  return Duplicate(module->host->RequestForModule(
      *module, service, method, path, headers_json, body));
}

char* PluginHost::SettingsThunk(void* userdata) {
  auto* module = static_cast<Module*>(userdata);
  if (module == nullptr || module->host == nullptr ||
      module->host->config_ == nullptr) {
    return nullptr;
  }
  PluginHost* self = module->host;
  nlohmann::json settings = SanitizedSettings(*self->config_);
  settings["data_root"] = self->dataRoot_;
  settings["config_dir"] = ConfigDir();
  settings["plugin"] = module->id;
  settings["settings_db"] = plugin_store::DatabasePath();
  if (!module->id.empty()) {
    settings["plugin_data"] = plugin_store::DataDir(module->id);
  }
  return Duplicate(settings.dump());
}

char* PluginHost::InstanceInfoThunk(void* userdata) {
  auto* module = static_cast<Module*>(userdata);
  if (module == nullptr || module->host == nullptr) return nullptr;
  PluginHost* self = module->host;

  auto out = std::make_shared<nlohmann::json>(
      nlohmann::json{{"can_manage", false},
                     {"overrides", nlohmann::json::object()}});
  const bool bridged =
      self->CallBridge([out](const PluginInstanceBridge& bridge) {
        if (!bridge.info) return;
        nlohmann::json info = bridge.info();
        if (info.is_object()) *out = std::move(info);
        (*out)["can_manage"] = true;
      });
  // Read-only fallback for a frontend that registered no bridge. The same
  // addresses are already exposed through settings_json(); nothing here is a
  // credential.
  if (!bridged && self->config_ != nullptr) {
    const Config& config = *self->config_;
    (*out)["main"] = config.EffectiveMain();
    (*out)["status"] = config.EffectiveStatus();
    (*out)["forum"] = config.EffectiveForum();
    (*out)["sync"] = config.instance.syncUrl;
    nlohmann::json overrides = nlohmann::json::object();
    overrides["main"] = config.instance.mainOverride.value_or("");
    overrides["status"] = config.instance.statusOverride.value_or("");
    overrides["forum"] = config.instance.forumOverride.value_or("");
    (*out)["overrides"] = std::move(overrides);
  }
  return Duplicate(out->dump());
}

char* PluginHost::InstanceSettingsSaveThunk(void* userdata,
                                            const char* overrides_json) {
  auto* module = static_cast<Module*>(userdata);
  if (module == nullptr || module->host == nullptr) return nullptr;
  PluginHost* self = module->host;

  nlohmann::json input = nlohmann::json::parse(
      overrides_json == nullptr ? "{}" : overrides_json, nullptr, false);
  if (input.is_discarded() || !input.is_object()) {
    return Duplicate(
        ErrorPayload("invalid_request", "overrides must be a JSON object"));
  }
  nlohmann::json overrides = nlohmann::json::object();
  for (const auto& [key, value] : input.items()) {
    if (key != "sync" && key != "main" && key != "status" && key != "forum") {
      return Duplicate(
          ErrorPayload("invalid_request", "unknown override: " + key));
    }
    if (value.is_null()) {
      overrides[key] = "";
      continue;
    }
    if (!value.is_string()) {
      return Duplicate(ErrorPayload("invalid_request",
                                    key + " must be a string or null"));
    }
    const std::string text = Trim(value.get<std::string>());
    if (text.empty()) {
      overrides[key] = "";
      continue;
    }
    const std::optional<std::string> url = NormalizeUrl(text);
    if (!url) {
      return Duplicate(ErrorPayload("invalid_request",
                                    "invalid URL for " + key));
    }
    overrides[key] = *url;
  }

  auto accepted = std::make_shared<bool>(false);
  auto code = std::make_shared<std::string>("invalid_request");
  auto message = std::make_shared<std::string>();
  const bool bridged = self->CallBridge(
      [overrides, accepted, code, message](const PluginInstanceBridge& bridge) {
        if (!bridge.save) {
          *code = "unsupported";
          *message = "this frontend cannot change the service source";
          return;
        }
        *accepted = bridge.save(overrides, *message);
      });
  if (!bridged) {
    return Duplicate(ErrorPayload(
        "unsupported", "this frontend cannot change the service source"));
  }
  nlohmann::json reply = {{"ok", *accepted}};
  if (!*accepted) {
    reply["error"] = {{"status", 0}, {"code", *code}, {"message", *message}};
  }
  return Duplicate(reply.dump());
}

char* PluginHost::InstanceSyncThunk(void* userdata) {
  auto* module = static_cast<Module*>(userdata);
  if (module == nullptr || module->host == nullptr) return nullptr;
  PluginHost* self = module->host;

  auto started = std::make_shared<bool>(false);
  auto message = std::make_shared<std::string>();
  const bool bridged = self->CallBridge(
      [started, message](const PluginInstanceBridge& bridge) {
        if (!bridge.sync) {
          *message = "this frontend cannot start a sync";
          return;
        }
        *started = bridge.sync(*message);
      });
  if (!bridged) {
    return Duplicate(
        ErrorPayload("unsupported", "this frontend cannot start a sync"));
  }
  nlohmann::json reply = {{"ok", *started}};
  if (!*started) {
    reply["error"] = {{"status", 0},
                      {"code", "busy"},
                      {"message", *message}};
  }
  return Duplicate(reply.dump());
}

void PluginHost::NotifyThunk(void* userdata, int level, const char* message) {
  auto* module = static_cast<Module*>(userdata);
  if (module == nullptr || module->host == nullptr || message == nullptr) {
    return;
  }
  PluginHost* self = module->host;
  PluginNotification notification;
  notification.pluginId = module->id;
  notification.level = level;
  notification.message = message;
  std::lock_guard<std::mutex> lock(self->notifyMutex_);
  // The frontend drains once per frame; a runaway module must not grow the
  // queue without bound.
  if (self->notifications_.size() >= 64) {
    self->notifications_.erase(self->notifications_.begin());
  }
  self->notificationHistory_.push_back(notification);
  if (self->notificationHistory_.size() > 100) {
    self->notificationHistory_.erase(self->notificationHistory_.begin());
  }
  self->notifications_.push_back(std::move(notification));
}

char* PluginHost::AuthStatusThunk(void* userdata) {
  auto* module = static_cast<Module*>(userdata);
  if (module == nullptr || module->host == nullptr) return nullptr;
  return Duplicate(
      module->host->AuthStatus(module->id).dump());
}

char* PluginHost::AuthLoginThunk(void* userdata,
                                 const char* credentials_json) {
  auto* module = static_cast<Module*>(userdata);
  if (module == nullptr || module->host == nullptr) return nullptr;
  const nlohmann::json credentials =
      nlohmann::json::parse(credentials_json == nullptr ? "{}"
                                                       : credentials_json,
                            nullptr, false);
  if (credentials.is_discarded() || !credentials.is_object()) {
    return Duplicate(nlohmann::json(
                         {{"ok", false},
                          {"error",
                           {{"code", "invalid_json"},
                            {"message", "credentials must be a JSON object"}}}})
                         .dump());
  }
  nlohmann::json result =
      module->host->AuthLogin(module->id, credentials);
  // The forum credentials are for the frontend's UI thread, not the plugin.
  result.erase("forum");
  return Duplicate(result.dump());
}

char* PluginHost::AuthLogoutThunk(void* userdata) {
  auto* module = static_cast<Module*>(userdata);
  if (module == nullptr || module->host == nullptr) return nullptr;
  nlohmann::json result = module->host->AuthLogout(module->id);
  // Keep the pre-existing plugin-visible shape ({"ok":true}).
  result.erase("service");
  return Duplicate(result.dump());
}

char* PluginHost::PluginSettingsThunk(void* userdata) {
  auto* module = static_cast<Module*>(userdata);
  if (module == nullptr || module->host == nullptr) return nullptr;
  return Duplicate(module->host->Settings(module->id).dump());
}

char* PluginHost::PluginSettingsSaveThunk(void* userdata,
                                          const char* settings_json) {
  auto* module = static_cast<Module*>(userdata);
  if (module == nullptr || module->host == nullptr) return nullptr;
  const nlohmann::json values =
      nlohmann::json::parse(settings_json == nullptr ? "{}" : settings_json,
                            nullptr, false);
  // Accept both {"values":{...}} and a bare object.
  nlohmann::json patch = values;
  if (values.is_object() && values.contains("values") &&
      values.at("values").is_object()) {
    patch = values.at("values");
  }
  if (patch.is_discarded() || !patch.is_object()) {
    return Duplicate(nlohmann::json(
                         {{"ok", false},
                          {"error",
                           {{"code", "invalid_json"},
                            {"message", "settings must be a JSON object"}}}})
                         .dump());
  }
  std::string error;
  if (!module->host->SaveSettings(module->id, patch, error)) {
    return Duplicate(nlohmann::json(
                         {{"ok", false},
                          {"error",
                           {{"code", "settings_failed"}, {"message", error}}}})
                         .dump());
  }
  return Duplicate(module->host->Settings(module->id).dump());
}

int PluginHost::OpenExternalThunk(void* userdata, const char* url) {
  (void)userdata;
  if (url == nullptr || *url == '\0') return 0;
  // Only URLs, never a shell command: OpenUrl hands the string to the
  // platform opener without a shell.
  return OpenUrl(url) ? 1 : 0;
}

int PluginHost::ImportPgpThunk(void* userdata, const char* armored_key) {
  (void)userdata;
  if (armored_key == nullptr || *armored_key == '\0') return 0;
  return ImportPgpKey(armored_key) ? 1 : 0;
}

void PluginHost::LogThunk(void* userdata, int level, const char* message) {
  (void)userdata;
  if (message == nullptr) return;
  std::fprintf(stderr, "spark-plugin[%d]: %s\n", level, message);
}

void PluginHost::FreeThunk(char* value) { std::free(value); }

std::vector<std::string> PluginSearchPaths() {
  std::vector<std::string> paths =
      SplitPathList(std::getenv("SPARK_PLUGIN_PATH"));

  paths.push_back(DataHome() + "/spark-client/plugins");
#ifdef SPARK_PLUGIN_DIR
  paths.push_back(SPARK_PLUGIN_DIR);
#endif
#ifndef _WIN32
  paths.push_back("/usr/lib/spark-client/plugins");
  paths.push_back("/usr/local/lib/spark-client/plugins");
  for (const char* pattern : {"/usr/lib/*/spark-client/plugins",
                              "/usr/local/lib/*/spark-client/plugins"}) {
    glob_t matches{};
    if (glob(pattern, GLOB_ONLYDIR, nullptr, &matches) == 0) {
      for (std::size_t i = 0; i < matches.gl_pathc; ++i) {
        paths.emplace_back(matches.gl_pathv[i]);
      }
      globfree(&matches);
    }
  }
#endif

  std::vector<std::string> unique;
  for (const std::string& path : paths) {
    if (path.empty()) continue;
    if (std::find(unique.begin(), unique.end(), path) == unique.end()) {
      unique.push_back(path);
    }
  }
  return unique;
}

nlohmann::json SanitizedSettings(const Config& config) {
  nlohmann::json settings = nlohmann::json::object();
  settings["main"] = config.EffectiveMain();
  settings["status"] = config.EffectiveStatus();
  settings["forum"] = config.EffectiveForum();
  settings["language"] = config.language.empty() ? "system" : config.language;
  return settings;
}

}  // namespace spark
