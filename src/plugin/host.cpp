#include "plugin/host.h"

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <regex>
#include <utility>

#include <httplib.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <dirent.h>
#include <dlfcn.h>
#include <glob.h>
#endif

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

// True when the module covers every ABI 2 field, i.e. it can contribute
// pages and handle form submissions.
bool PluginApiHasViews(const spark_plugin_api* api) {
  return api != nullptr && api->struct_size >= sizeof(spark_plugin_api) &&
         api->pages_json != nullptr && api->view_json != nullptr &&
         api->submit_json != nullptr;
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

struct PluginHost::Loaded {
  void* handle = nullptr;
  const spark_plugin_api* api = nullptr;
  spark_plugin* instance = nullptr;
  PluginInfo info;
  std::vector<PluginAction> actions;
  // Empty for ABI 1 modules, which cannot contribute pages.
  std::vector<PluginPage> pages;
  bool hasViews = false;
  std::mutex runMutex;
};

PluginHost::PluginHost(ApiClient* api, const Config* config)
    : api_(api), config_(config), dataRoot_(PluginDataRoot()) {
  hostApi_.struct_size = sizeof(spark_host_api);
  hostApi_.abi_version = SPARK_PLUGIN_ABI_VERSION;
  hostApi_.userdata = this;
  hostApi_.api_request = &PluginHost::ApiRequestThunk;
  hostApi_.forum_request = &PluginHost::ForumRequestThunk;
  hostApi_.request = &PluginHost::RequestThunk;
  hostApi_.settings_json = &PluginHost::SettingsThunk;
  hostApi_.log = &PluginHost::LogThunk;
  hostApi_.free_string = &PluginHost::FreeThunk;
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

  spark_plugin* instance = api->create(&hostApi_);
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
  if (plugin.id.empty()) {
    std::fprintf(stderr, "spark-plugin: %s has an empty id\n", path.c_str());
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

  // Only create the private data directory once a plugin actually loads, so
  // an install without plugins leaves the home directory untouched.
  std::error_code ec;
  std::filesystem::create_directories(dataRoot_, ec);

  plugins_.push_back(plugin);
  loaded_.push_back(std::move(loaded));
  return 1;
}

std::vector<PluginAction> PluginHost::Actions() const {
  std::vector<PluginAction> actions;
  for (const auto& plugin : loaded_) {
    actions.insert(actions.end(), plugin->actions.begin(),
                   plugin->actions.end());
  }
  return actions;
}

std::vector<PluginPage> PluginHost::Pages() const {
  std::vector<PluginPage> pages;
  for (const auto& plugin : loaded_) {
    pages.insert(pages.end(), plugin->pages.begin(), plugin->pages.end());
  }
  std::stable_sort(pages.begin(), pages.end(),
                   [](const PluginPage& a, const PluginPage& b) {
                     return a.order < b.order;
                   });
  return pages;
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
                                    const char* path, const char* body) const {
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
  if (service != nullptr && std::strcmp(service, "forum") == 0) {
    return ForumRequest(method, path, requestBody);
  }
  if (service != nullptr && std::strcmp(service, "api") != 0) {
    return ErrorPayload("no_service",
                        std::string("unknown service: ") + service);
  }
  if (api_ == nullptr) {
    return ErrorPayload("no_api", "API client is not available");
  }
  auto result = api_->RawRequest(method, path, requestBody);
  return result.ok ? result.value.dump()
                   : ErrorPayload(result.error.code, result.error.message);
}

char* PluginHost::ApiRequestThunk(void* userdata, const char* method,
                                  const char* path, const char* body) {
  auto* self = static_cast<PluginHost*>(userdata);
  if (self == nullptr) return nullptr;
  return Duplicate(self->RequestJson("api", method, path, body));
}

char* PluginHost::ForumRequestThunk(void* userdata, const char* method,
                                    const char* path, const char* body) {
  auto* self = static_cast<PluginHost*>(userdata);
  if (self == nullptr) return nullptr;
  return Duplicate(self->RequestJson("forum", method, path, body));
}

std::string PluginHost::ForumRequest(const char* method, const char* path,
                                     const nlohmann::json& body) const {
  if (config_ == nullptr) {
    return ErrorPayload("no_forum", "the forum is not configured");
  }
  const std::string baseUrl = config_->EffectiveForum();
  if (baseUrl.empty()) {
    return ErrorPayload("no_forum", "the forum address is empty");
  }

  // Same split as the API client: httplib wants an origin, the forum may be
  // mounted under a path prefix.
  std::string origin = baseUrl;
  std::string prefix;
  static const std::regex kUrl(
      R"(^(https?)://(\[[0-9A-Fa-f:.]+\]|[^/:]+)(?::([0-9]+))?(/.*)?$)",
      std::regex::icase);
  std::smatch match;
  if (std::regex_match(baseUrl, match, kUrl)) {
    origin = match[1].str() + "://" + match[2].str();
    if (match[3].matched) origin += ":" + match[3].str();
    if (match[4].matched) {
      prefix = match[4].str();
      while (!prefix.empty() && prefix.back() == '/') prefix.pop_back();
    }
  }

  std::string verb;
  for (const char* p = method; p != nullptr && *p != '\0'; ++p) {
    if (*p != ' ' && *p != '\t') {
      verb.push_back(static_cast<char>(*p >= 'A' && *p <= 'Z'
                                           ? *p - 'A' + 'a'
                                           : *p));
    }
  }

  httplib::Client cli(origin);
  cli.set_connection_timeout(5, 0);
  cli.set_read_timeout(20, 0);
  cli.set_write_timeout(20, 0);
  cli.set_follow_location(true);
  cli.enable_server_certificate_verification(!config_->insecure);

  httplib::Headers headers = {
      {"Accept", "application/vnd.api+json"},
      {"User-Agent", "spark-tui/" SPARK_TUI_VERSION},
  };
  if (!config_->forum.token.empty()) {
    headers.emplace("Authorization", "Token " + config_->forum.token);
  }

  const std::string full = prefix + path;
  httplib::Result res;
  if (verb == "post") {
    res = cli.Post(full.c_str(), headers, body.dump(), "application/json");
  } else if (verb == "patch") {
    res = cli.Patch(full.c_str(), headers, body.dump(), "application/json");
  } else if (verb == "delete") {
    res = cli.Delete(full.c_str(), headers);
  } else if (verb == "get") {
    res = cli.Get(full.c_str(), headers);
  } else {
    return ErrorPayload("invalid_method",
                        "only GET / POST / PATCH / DELETE are proxied");
  }

  if (!res) {
    return ErrorPayload("network_error",
                        "cannot reach the forum (error " +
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
    if (message.empty()) message = res->body.substr(0, 300);
    nlohmann::json error = {
        {"error",
         {{"status", res->status}, {"code", code}, {"message", message}}}};
    return error.dump();
  }
  if (parsed.is_discarded()) {
    return ErrorPayload("invalid_json", "the forum returned invalid JSON");
  }
  return parsed.dump();
}

char* PluginHost::RequestThunk(void* userdata, const char* service,
                               const char* method, const char* path,
                               const char* body) {
  auto* self = static_cast<PluginHost*>(userdata);
  if (self == nullptr) return nullptr;
  return Duplicate(self->RequestJson(service, method, path, body));
}

char* PluginHost::SettingsThunk(void* userdata) {
  auto* self = static_cast<PluginHost*>(userdata);
  if (self == nullptr || self->config_ == nullptr) return nullptr;
  nlohmann::json settings = SanitizedSettings(*self->config_);
  settings["data_root"] = self->dataRoot_;
  return Duplicate(settings.dump());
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
