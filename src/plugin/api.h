#pragma once

#include <stdint.h>

// Stable C ABI between the host and a plugin shared object.
//
// Plugins are loaded with dlopen() and expose exactly one symbol:
//
//   const spark_plugin_api* spark_plugin_entry(uint32_t host_abi_version);
//
// The returned table is owned by the plugin and must stay valid for the
// lifetime of the process. The host never calls new/delete or any C++ symbol
// across the boundary; all strings and JSON are plain UTF-8 char buffers.
//
// Security contract: the host API deliberately exposes no configuration or
// token access. Requests are proxied by the host, so a plugin never receives
// account credentials or encrypted data. Plugins are trusted native code and
// must be installed by the user.
//
// ABI history:
//   1: actions only (info_json / actions_json / run_json).
//   2: adds generic `request`, extension pages (`pages_json`, `view_json`)
//      and `submit_json` for form submissions, plus the extension surface:
//      top bar entries, settings schema, notifications, sign-in and the
//      server descriptor. Every ABI 2 field is appended to the end of its
//      struct, so an ABI 1 module keeps working as long as the host only
//      reads fields covered by the module's `struct_size`.
//
// Appended within ABI 2 (no version bump, because every side probes
// `struct_size`):
//   * `request_with_headers`: `request` plus a JSON object of extra request
//     headers, for conditional writes such as `If-Match`. A module built
//     against a newer SDK simply gets no headers on a host that predates the
//     field, so the conditional write degrades to an unconditional one.
//   * `instance_info`, `instance_settings_save`, `instance_sync`: read the
//     effective service addresses and let an extension change them through the
//     frontend's own settings flow. Tokens and the config file never cross the
//     boundary, and the frontend keeps the final say (a new forum address is
//     still probed with the current token).

#define SPARK_PLUGIN_ABI_VERSION 2u

// Oldest ABI revision the host still loads. Do not raise it without dropping
// the matching `spark-plugin-abi-<N>` virtual package from debian/control.
#define SPARK_PLUGIN_ABI_MIN_VERSION 1u

#if defined(_WIN32)
#define SPARK_PLUGIN_ENTRY __declspec(dllexport)
#else
#define SPARK_PLUGIN_ENTRY __attribute__((visibility("default")))
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef struct spark_plugin spark_plugin;

// Capabilities granted to a plugin. Every callback may be called from a
// worker thread, never from the UI thread.
typedef struct spark_host_api {
  uint32_t struct_size;
  uint32_t abi_version;
  void* userdata;

  // Authenticated Spark ORG API request. `path` is an absolute API path such
  // as "/api/v2/news/save"; `body_json` is NULL or a JSON object string.
  // Returns a newly allocated JSON string (host memory), or NULL. On failure
  // the payload is {"error":{"status":..,"code":"..","message":".."}}.
  char* (*api_request)(void* userdata, const char* method, const char* path,
                       const char* body_json);

  // Same for the Flarum API, e.g. "/api/discussions/12".
  //
  // Deprecated since ABI 2: prefer `request(host, "forum", ...)`, which uses
  // the same transport but leaves the service name explicit. Kept so ABI 1
  // modules keep building and running.
  char* (*forum_request)(void* userdata, const char* method, const char* path,
                         const char* body_json);

  // Non-secret settings: instance URLs, UI language and a private data root.
  // Never contains tokens, passwords or encrypted data.
  char* (*settings_json)(void* userdata);

  void (*log)(void* userdata, int level, const char* message);
  void (*free_string)(char* value);

  // ---- ABI 2 (append only) ----
  //
  // Generic proxied request. `service` is one of:
  //   "api"   -> the authenticated Spark ORG API
  //   "forum" -> the forum backend configured in the user's settings
  // Unknown services return {"error":{"code":"no_service",...}}. `path` is a
  // path relative to the service origin, `body_json` NULL or a JSON object.
  char* (*request)(void* userdata, const char* service, const char* method,
                   const char* path, const char* body_json);

  // ---- ABI 2: extension surface (append only) ----
  //
  // Everything below belongs to the extension API. Fields are appended, so a
  // module compiled against a newer header still runs on an older host: the
  // SDK probes `struct_size` and skips callbacks the host does not have.

  // Frontend notification. `level` is 0 = info, 1 = warning, 2 = error. The
  // host queues the message and each frontend shows it on its next frame
  // (status line in the TUI, toast in GTK). Safe to call from a worker
  // thread; never blocks on the UI.
  void (*notify)(void* userdata, int level, const char* message);

  // Sign-in for the module's own service. The identity never crosses the
  // ABI; only the outcome does:
  //   auth_status(userdata) ->
  //     {"authenticated":bool,"service":"forum",
  //      "user":{"id":"1","username":"...","display_name":"..."}}
  //   auth_login(userdata, "{\"username\":\"..\",\"password\":\"..\"}") ->
  //     {"ok":true,"user":{...}} or
  //     {"ok":false,"error":{"code":"..","message":".."}}
  //   auth_logout(userdata) -> {"ok":true} or the same error shape
  // Services whose sign-in is an interactive flow owned by the frontend (the
  // Spark ORG device code) answer
  // {"ok":false,"error":{"code":"interactive_login_required"}} so the module
  // can ask the user to use the client's own login menu.
  char* (*auth_status)(void* userdata);
  char* (*auth_login)(void* userdata, const char* credentials_json);
  char* (*auth_logout)(void* userdata);

  // Per-module settings. The host owns the file
  // (<plugin data root>/<plugin id>/settings.json), so a module never writes
  // the user's config or sees another module's values. Both calls return
  // {"values":{...}}; plugin_settings_save() merges the given object.
  char* (*plugin_settings)(void* userdata);
  char* (*plugin_settings_save)(void* userdata, const char* settings_json);

  // Opens `url` with the user's browser (xdg-open on Linux, ShellExecute on
  // Windows). Returns 1 when a handler was started, 0 otherwise. Extensions
  // use it for view links; the host never accepts a command, only a URL.
  int (*open_external)(void* userdata, const char* url);

  // Imports an ASCII-armored OpenPGP public key into the user's keyring,
  // exactly like the built-in contact page did. Returns 1 on success. Only
  // key material, never a file path or command.
  int (*import_pgp)(void* userdata, const char* armored_key);

  // ---- ABI 2, appended after the initial release (append only) ----
  //
  // Same transport as `request`, with extra headers for the one request.
  // `headers_json` is a JSON object of string values, e.g.
  // {"If-Match":"3"} or {"If-None-Match":"*"}; NULL or "{}" means none.
  // Header names are validated by the host: hop-by-hop and credential
  // headers (Authorization, Host, Cookie, Content-Length, ...) are rejected
  // with {"error":{"code":"invalid_header",...}}, so a module can add
  // conditional headers but cannot replace the host's credentials.
  char* (*request_with_headers)(void* userdata, const char* service,
                                const char* method, const char* path,
                                const char* headers_json,
                                const char* body_json);

  // ---- ABI 2, appended after the initial release (service source) ----
  //
  // An extension may show and edit the user's service addresses, but it never
  // sees tokens, credentials or the configuration file. The frontend keeps
  // the final say: a new forum address is still probed with the current token
  // and a new main address takes effect immediately.
  //
  // instance_info() ->
  //   {"can_manage":true,
  //    "main":"https://...","status":"https://...","forum":"https://...",
  //    "sync":"https://.../services.json",
  //    "overrides":{"main":"https://...","status":"","forum":""}}
  // `main`/`status`/`forum` are the effective addresses the client uses now;
  // `sync` is the service-source document. `overrides` holds the manual values
  // only ("" = automatic). `can_manage` is false when the running frontend has
  // no settings bridge, in which case a module should render the addresses
  // read-only.
  char* (*instance_info)(void* userdata);

  // Replaces manual service addresses. `overrides_json` is an object with any
  // of "sync", "main", "status", "forum":
  //   * a string sets the value; "" (or null) clears the override and falls
  //     back to the sync source / built-in default;
  //   * a missing key is left unchanged.
  // Only http(s) URLs are accepted; unknown keys, other value types and
  // invalid URLs return
  //   {"ok":false,"error":{"code":"invalid_request","message":".."}}.
  // The change goes through the frontend's own settings flow, so a forum
  // address is probed with the current token first and the user may still have
  // to confirm. Returns {"ok":true} once accepted; a later failure (for
  // example a rejected forum token) is reported through notify().
  char* (*instance_settings_save)(void* userdata, const char* overrides_json);

  // Asks the frontend to sync from the configured service source. Returns
  // {"ok":true} when a sync was started and {"ok":false,"error":{...}} when
  // the frontend is busy or has no bridge. The outcome is announced through
  // notify() and is visible in instance_info() afterwards.
  char* (*instance_sync)(void* userdata);
} spark_host_api;

// Table exported by the plugin. Modules must keep this layout stable: fields
// may be appended in a later ABI revision, never reordered or removed.
typedef struct spark_plugin_api {
  uint32_t struct_size;
  uint32_t abi_version;

  spark_plugin* (*create)(const spark_host_api* host);
  void (*destroy)(spark_plugin* plugin);

  // {"id":"manage-news","name":"...","version":"0.1.0"}
  char* (*info_json)(spark_plugin* plugin);
  // JSON array of action descriptors:
  // [{"id":"save-news","title":"...","description":"...",
  //   "scopes":["news.edit"],
  //   "fields":[{"key":"slug","label":"Slug","type":"text",
  //              "required":true,"initial":"..."}]}]
  char* (*actions_json)(spark_plugin* plugin);
  // {"ok":true,"message":"...","refresh":"news"} on success,
  // {"ok":false,"message":"..."} on failure.
  char* (*run_json)(spark_plugin* plugin, const char* action,
                    const char* input_json);

  void (*free_string)(char* value);

  // ---- ABI 2 (append only) ----
  //
  // Pages contributed to every frontend. JSON array of descriptors:
  // [{"id":"forum","title":{"zh-cn":"论坛","en-us":"Forum"},
  //   "icon":"forum","order":20}]
  // The frontend renders the list returned by `view_json` for each page.
  char* (*pages_json)(spark_plugin* plugin);
  // Renders one page. `params_json` carries the page id, query parameters and
  // the id of the item the user opened; NULL means "first page". Returns a
  // view document, see dev-docs/PLUGINS.md:
  //   {"type":"list",...} {"type":"detail",...} {"type":"form",...}
  //   {"type":"text",...} {"type":"error",...}
  char* (*view_json)(spark_plugin* plugin, const char* params_json);
  // Submits a form produced by `view_json`. `form_json` is the form document
  // plus {"values":{...}}. Returns {"ok":bool,"message":"...","view":{...}}.
  char* (*submit_json)(spark_plugin* plugin, const char* form_json);

  // ---- ABI 2: extension declarations (append only) ----
  //
  // Optional top bar / navigation entries:
  // [{"id":"forum","title":{"zh-cn":"论坛","en-us":"Forum"},
  //   "icon":"forum","kind":"page","target":"forum","order":20,
  //   "visible":true,"collapsed":false}]
  // `kind` is "page" (open the page with that id from `pages_json`) or
  // "action" (run the action with that id from `actions_json`). Entries are
  // additive: the host keeps its own pages and saved user preferences win.
  char* (*topbar_json)(spark_plugin* plugin);

  // Settings the module wants the user to edit:
  // {"fields":[{"key":"server_url",
  //   "label":{"zh-cn":"服务器","en-us":"Server"},
  //   "help":{"zh-cn":"...","en-us":"..."},
  //   "type":"text","default":"https://...","required":false,
  //   "choices":["a","b"]}]}
  // `type` is one of text / url / number / bool / password / choice; the host
  // renders it in its settings window and stores the values through
  // plugin_settings(). Unknown types degrade to text.
  char* (*settings_schema_json)(spark_plugin* plugin);

  // Which backend the module talks to. Exactly one of these descriptors:
  //   {"kind":"none"}                        no server at all
  //   {"kind":"host","service":"forum"}      reuse a configured server type
  //                                          ("api" or "forum")
  //   {"kind":"custom","title":{...},
  //    "url":"https://...","auth":"bearer"}  an extension-defined server
  // The host resolves `request("@self", ...)` through this descriptor. A
  // "custom" URL can be overridden by the user through the extension setting
  // "server_url"; a stored "token" value is sent as a Bearer token.
  char* (*server_json)(spark_plugin* plugin);

  // Global shortcuts the user can bind in the settings. The module does NOT
  // choose the key; the settings list shows "<plugin name> / <description>"
  // and the user assigns one (Ctrl+letter or F1-F12):
  // [{"id":"new-topic","title":{"zh-cn":"发新帖","en-us":"New topic"},
  //   "description":{"zh-cn":"在论坛发新帖","en-us":"Post a new topic"}}]
  // Page-scoped shortcuts belong to the view document instead (`shortcuts`),
  // where the module may specify the key because it only applies while that
  // page is open.
  char* (*shortcuts_json)(spark_plugin* plugin);
  // Runs either kind. `shortcut` is the descriptor id, `context_json` is
  // {"page":"forum","item":"12"} (empty for a global shortcut). Returns
  // {"ok":bool,"message":"...","view":{...}} and may add
  // {"page":"forum","item":"12"} to navigate.
  char* (*run_shortcut_json)(spark_plugin* plugin, const char* shortcut,
                             const char* context_json);
} spark_plugin_api;

typedef const spark_plugin_api* (*spark_plugin_entry_fn)(uint32_t host_abi);

#ifdef __cplusplus
}
#endif
