#pragma once

#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <map>
#include <new>
#include <string>
#include <utility>

#include "plugin/api.h"

namespace spark::plugin {

namespace detail {

// JSON string escaping shared by the plugin metadata and the request-header
// object. The SDK stays header-only and dependency-free: plugins already use
// their own JSON library, but an installed SDK header must not require one.
inline std::string Escape(const std::string& text) {
  static const char kHex[] = "0123456789abcdef";
  std::string out;
  out.reserve(text.size() + 8);
  for (const unsigned char c : text) {
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\b': out += "\\b"; break;
      case '\f': out += "\\f"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (c < 0x20) {
          out += "\\u00";
          out += kHex[c >> 4];
          out += kHex[c & 0x0f];
        } else {
          out += static_cast<char>(c);
        }
    }
  }
  return out;
}

inline std::string Quote(const std::string& text) {
  return "\"" + Escape(text) + "\"";
}

}  // namespace detail

// Convenience wrapper around the host callbacks. Plugins only see this and
// never the host's Config / ApiClient objects.
class Host {
 public:
  explicit Host(const spark_host_api* api) : api_(api) {}

  bool valid() const { return api_ != nullptr; }

  std::string ApiRequest(const std::string& method, const std::string& path,
                         const std::string& body = {}) const {
    return Call(api_ == nullptr ? nullptr : api_->api_request, method, path,
                body);
  }

  // Deprecated since ABI 2; prefer Request("forum", ...).
  std::string ForumRequest(const std::string& method, const std::string& path,
                           const std::string& body = {}) const {
    return Call(api_ == nullptr ? nullptr : api_->forum_request, method, path,
                body);
  }

  // ABI 2: proxied request to a named service ("api" or "forum"). On an ABI 1
  // host this falls back to the legacy callbacks for the two known services.
  std::string Request(const std::string& service, const std::string& method,
                      const std::string& path,
                      const std::string& body = {}) const {
    if (api_ == nullptr) return {};
    if (HasField(&spark_host_api::request) && api_->request != nullptr) {
      char* raw = api_->request(api_->userdata, service.c_str(),
                                method.c_str(), path.c_str(),
                                body.empty() ? nullptr : body.c_str());
      return Take(raw);
    }
    if (service == "forum") return ForumRequest(method, path, body);
    if (service == "api") return ApiRequest(method, path, body);
    return {};
  }

  // Appended ABI 2 callback: same as Request(), plus request headers such as
  // {"If-Match": "3"}. Falls back to Request() without headers on an older
  // host, so callers can treat the conditional write as best effort.
  std::string Request(const std::string& service, const std::string& method,
                      const std::string& path, const std::string& body,
                      const std::map<std::string, std::string>& headers) const {
    if (headers.empty()) return Request(service, method, path, body);
    if (api_ == nullptr ||
        !HasField(&spark_host_api::request_with_headers) ||
        api_->request_with_headers == nullptr) {
      return Request(service, method, path, body);
    }
    std::string object = "{";
    bool first = true;
    for (const auto& header : headers) {
      if (!first) object += ',';
      first = false;
      object += detail::Quote(header.first);
      object += ':';
      object += detail::Quote(header.second);
    }
    object += '}';
    char* raw = api_->request_with_headers(
        api_->userdata, service.c_str(), method.c_str(), path.c_str(),
        object.c_str(), body.empty() ? nullptr : body.c_str());
    return Take(raw);
  }

  std::string Settings() const {
    if (api_ == nullptr || api_->settings_json == nullptr) return {};
    return Take(api_->settings_json(api_->userdata));
  }

  // ---- ABI 2 extension surface ----
  //
  // Every call is a safe no-op on an older host: the SDK probes struct_size
  // before touching an appended callback.

  // Shows a message in the frontend. 0 = info, 1 = warning, 2 = error.
  void Notify(int level, const std::string& message) const {
    if (api_ == nullptr || !HasField(&spark_host_api::notify) ||
        api_->notify == nullptr) {
      return;
    }
    api_->notify(api_->userdata, level, message.c_str());
  }

  // Sign-in state for this module's server. Empty string on an old host.
  std::string AuthStatus() const {
    return CallString(&spark_host_api::auth_status);
  }

  // {"username":..,"password":..} for a username/password service. Returns
  // {"ok":true,"user":{...}} or {"ok":false,"error":{...}}.
  std::string AuthLogin(const std::string& credentials_json) const {
    if (api_ == nullptr || !HasField(&spark_host_api::auth_login) ||
        api_->auth_login == nullptr) {
      return {};
    }
    return Take(api_->auth_login(
        api_->userdata,
        credentials_json.empty() ? "{}" : credentials_json.c_str()));
  }

  std::string AuthLogout() const {
    return CallString(&spark_host_api::auth_logout);
  }

  // {"values":{...}} owned by the host.
  std::string PluginSettings() const {
    return CallString(&spark_host_api::plugin_settings);
  }

  // Opens a URL in the user's browser. False on an old host or when the
  // platform has no URL handler.
  bool OpenExternal(const std::string& url) const {
    if (api_ == nullptr || !HasField(&spark_host_api::open_external) ||
        api_->open_external == nullptr) {
      return false;
    }
    return api_->open_external(api_->userdata, url.c_str()) != 0;
  }

  // Imports an ASCII-armored OpenPGP public key. False on an old host or when
  // gpg rejects the key.
  bool ImportPgpKey(const std::string& armored_key) const {
    if (api_ == nullptr || !HasField(&spark_host_api::import_pgp) ||
        api_->import_pgp == nullptr) {
      return false;
    }
    return api_->import_pgp(api_->userdata, armored_key.c_str()) != 0;
  }

  // Merges {"values":{...}} (or a bare object) and returns the new values, or
  // {"ok":false,"error":{...}}.
  std::string SavePluginSettings(const std::string& settings_json) const {
    if (api_ == nullptr || !HasField(&spark_host_api::plugin_settings_save) ||
        api_->plugin_settings_save == nullptr) {
      return {};
    }
    return Take(api_->plugin_settings_save(
        api_->userdata,
        settings_json.empty() ? "{}" : settings_json.c_str()));
  }

  // ---- ABI 2 extension surface: service source (appended callbacks) ----

  // Effective service addresses plus the manual overrides, or "" on a host
  // that predates the callback. Shape in plugin/api.h (instance_info).
  std::string InstanceInfo() const {
    return CallString(&spark_host_api::instance_info);
  }

  // Object with any of "sync"/"main"/"status"/"forum"; a string sets the
  // value, "" or null clears it. Returns {"ok":true} or
  // {"ok":false,"error":{...}}; "" when the host predates the callback.
  std::string SaveInstanceSettings(const std::string& overrides_json) const {
    if (api_ == nullptr ||
        !HasField(&spark_host_api::instance_settings_save) ||
        api_->instance_settings_save == nullptr) {
      return {};
    }
    return Take(api_->instance_settings_save(
        api_->userdata,
        overrides_json.empty() ? "{}" : overrides_json.c_str()));
  }

  // Asks the frontend to sync from the configured service source. Same result
  // shape as SaveInstanceSettings; "" when the host predates the callback.
  std::string SyncInstance() const {
    return CallString(&spark_host_api::instance_sync);
  }

  void Log(int level, const std::string& message) const {
    if (api_ == nullptr || api_->log == nullptr) return;
    api_->log(api_->userdata, level, message.c_str());
  }

 private:
  using RequestFn = char* (*)(void*, const char*, const char*, const char*);

  // Calls a char* (*)(void*) getter declared with `field`, or returns an
  // empty string when the host predates it.
  template <typename Field>
  std::string CallString(Field spark_host_api::*field) const {
    if (api_ == nullptr || !HasField(field)) return {};
    auto fn = api_->*field;
    if (fn == nullptr) return {};
    return Take(fn(api_->userdata));
  }

  // True when the host table is large enough to contain `field`, i.e. when
  // the host actually implements that ABI revision. Modules compiled against
  // ABI 2 may still be loaded by an ABI 1 host, so every new callback is
  // probed instead of assumed.
  template <typename Field>
  bool HasField(Field spark_host_api::*field) const {
    if (api_ == nullptr) return false;
    [[maybe_unused]] static const spark_host_api kProbe{};
    const std::size_t offset = static_cast<std::size_t>(
        reinterpret_cast<const char*>(&(kProbe.*field)) -
        reinterpret_cast<const char*>(&kProbe));
    return api_->struct_size >= offset + sizeof(Field);
  }

  std::string Call(RequestFn fn, const std::string& method,
                   const std::string& path, const std::string& body) const {
    if (fn == nullptr) return {};
    return Take(fn(api_->userdata, method.c_str(), path.c_str(),
                   body.empty() ? nullptr : body.c_str()));
  }

  std::string Take(char* value) const {
    if (value == nullptr) return {};
    std::string out(value);
    if (api_->free_string != nullptr) api_->free_string(value);
    return out;
  }

  const spark_host_api* api_ = nullptr;
};

// Base class for plugin authors. The SDK adapter below turns it into the C
// ABI table, so implementations keep using idiomatic C++ inside the module.
class Plugin {
 public:
  explicit Plugin(const spark_host_api* host) : host_(host) {}
  virtual ~Plugin() = default;

  const Host& host() const { return host_; }

  virtual std::string Id() const = 0;
  virtual std::string Name() const { return Id(); }
  virtual std::string Version() const { return "0.0.0"; }
  virtual std::string ActionsJson() const = 0;
  virtual std::string RunJson(const std::string& action,
                              const std::string& input) = 0;

  // ABI 2. An extension that contributes pages returns descriptors from
  // PagesJson() and renders them in ViewJson(); `params` is the JSON the
  // frontend passed to the host. SubmitJson() receives a form document plus
  // its {"values":{...}} and answers with {"ok":bool,"message":..,"view":..}.
  // The defaults describe an action-only plugin, which is what ABI 1 plugins
  // already were.
  virtual std::string PagesJson() const { return "[]"; }
  virtual std::string ViewJson(const std::string& params) const {
    (void)params;
    return "{\"type\":\"error\",\"message\":\"this plugin has no pages\"}";
  }
  virtual std::string SubmitJson(const std::string& form) const {
    (void)form;
    return "{\"ok\":false,\"message\":\"this plugin accepts no forms\"}";
  }

  // ABI 2 declarations. All three are optional and default to "nothing".

  // Top bar / navigation shortcuts; see plugin/api.h for the descriptor.
  virtual std::string TopbarJson() const { return "[]"; }
  // Candidate settings form; the host stores the values.
  virtual std::string SettingsSchemaJson() const { return "{}"; }
  // Which backend the module talks to:
  //   {"kind":"none"}
  //   {"kind":"host","service":"forum"}
  //   {"kind":"custom","title":{...},"url":"https://...","auth":"bearer"}
  // request("@self", ...) is resolved through it.
  virtual std::string ServerJson() const { return "{\"kind\":\"none\"}"; }
  // Global shortcuts: descriptors without a key; the user binds them.
  virtual std::string ShortcutsJson() const { return "[]"; }
  // Runs a global or page shortcut. Default: not implemented.
  virtual std::string RunShortcutJson(const std::string& shortcut,
                                      const std::string& context) const {
    (void)shortcut;
    (void)context;
    return "{\"ok\":false,\"message\":\"this plugin has no shortcuts\"}";
  }

  // The host reads metadata through this instead of calling virtual methods
  // across the module boundary.
  std::string InfoJson() const {
    return "{\"id\":\"" + detail::Escape(Id()) + "\",\"name\":\"" +
           detail::Escape(Name()) + "\",\"version\":\"" +
           detail::Escape(Version()) + "\"}";
  }

 private:
  Host host_;
};

}  // namespace spark::plugin

// Place this once in a plugin translation unit after the class definition:
//
//   SPARK_PLUGIN_EXPORT(NewsAdminPlugin)
//
// The class must have an explicit constructor taking const spark_host_api*.
#define SPARK_PLUGIN_EXPORT(Class)                                           \
  namespace {                                                                \
  char* SparkPluginDup(const std::string& value) {                           \
    char* out = static_cast<char*>(std::malloc(value.size() + 1));           \
    if (out == nullptr) return nullptr;                                      \
    std::memcpy(out, value.c_str(), value.size() + 1);                       \
    return out;                                                              \
  }                                                                          \
  spark_plugin* SparkPluginCreate(const spark_host_api* host) {              \
    return reinterpret_cast<spark_plugin*>(new (std::nothrow) Class(host));  \
  }                                                                          \
  void SparkPluginDestroy(spark_plugin* plugin) {                            \
    delete reinterpret_cast<Class*>(plugin);                                 \
  }                                                                          \
  char* SparkPluginInfo(spark_plugin* plugin) {                              \
    return SparkPluginDup(reinterpret_cast<Class*>(plugin)->InfoJson());     \
  }                                                                          \
  char* SparkPluginActions(spark_plugin* plugin) {                           \
    return SparkPluginDup(reinterpret_cast<Class*>(plugin)->ActionsJson());  \
  }                                                                          \
  char* SparkPluginRun(spark_plugin* plugin, const char* action,             \
                       const char* input) {                                  \
    return SparkPluginDup(reinterpret_cast<Class*>(plugin)->RunJson(         \
        action == nullptr ? "" : action, input == nullptr ? "{}" : input));  \
  }                                                                          \
  char* SparkPluginPages(spark_plugin* plugin) {                             \
    return SparkPluginDup(reinterpret_cast<Class*>(plugin)->PagesJson());    \
  }                                                                          \
  char* SparkPluginView(spark_plugin* plugin, const char* params) {          \
    return SparkPluginDup(reinterpret_cast<Class*>(plugin)->ViewJson(        \
        params == nullptr ? "{}" : params));                                 \
  }                                                                          \
  char* SparkPluginSubmit(spark_plugin* plugin, const char* form) {          \
    return SparkPluginDup(reinterpret_cast<Class*>(plugin)->SubmitJson(      \
        form == nullptr ? "{}" : form));                                     \
  }                                                                          \
  char* SparkPluginTopbar(spark_plugin* plugin) {                            \
    return SparkPluginDup(reinterpret_cast<Class*>(plugin)->TopbarJson());   \
  }                                                                          \
  char* SparkPluginSettingsSchema(spark_plugin* plugin) {                    \
    return SparkPluginDup(                                                   \
        reinterpret_cast<Class*>(plugin)->SettingsSchemaJson());             \
  }                                                                          \
  char* SparkPluginServer(spark_plugin* plugin) {                            \
    return SparkPluginDup(reinterpret_cast<Class*>(plugin)->ServerJson());   \
  }                                                                          \
  char* SparkPluginShortcuts(spark_plugin* plugin) {                         \
    return SparkPluginDup(                                                   \
        reinterpret_cast<Class*>(plugin)->ShortcutsJson());                  \
  }                                                                          \
  char* SparkPluginRunShortcut(spark_plugin* plugin, const char* shortcut,   \
                               const char* context) {                        \
    return SparkPluginDup(reinterpret_cast<Class*>(plugin)->RunShortcutJson( \
        shortcut == nullptr ? "" : shortcut,                                 \
        context == nullptr ? "{}" : context));                               \
  }                                                                          \
  void SparkPluginFree(char* value) { std::free(value); }                    \
  const spark_plugin_api SparkPluginApi = {                                  \
      sizeof(spark_plugin_api), SPARK_PLUGIN_ABI_VERSION,                    \
      &SparkPluginCreate, &SparkPluginDestroy, &SparkPluginInfo,             \
      &SparkPluginActions, &SparkPluginRun, &SparkPluginFree,                \
      &SparkPluginPages, &SparkPluginView, &SparkPluginSubmit,               \
      &SparkPluginTopbar, &SparkPluginSettingsSchema, &SparkPluginServer,    \
      &SparkPluginShortcuts, &SparkPluginRunShortcut};                       \
  }                                                                          \
  extern "C" {                                                               \
  SPARK_PLUGIN_ENTRY const spark_plugin_api* spark_plugin_entry(             \
      uint32_t host_abi) {                                                   \
    if (host_abi < SPARK_PLUGIN_ABI_MIN_VERSION ||                           \
        host_abi > SPARK_PLUGIN_ABI_VERSION) {                               \
      return nullptr;                                                        \
    }                                                                        \
    return &SparkPluginApi;                                                  \
  }                                                                          \
  }
