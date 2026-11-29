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
//      and `submit_json` for form submissions. Every ABI 2 field is appended
//      to the end of its struct, so an ABI 1 module keeps working as long as
//      the host only reads fields covered by the module's `struct_size`.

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
} spark_plugin_api;

typedef const spark_plugin_api* (*spark_plugin_entry_fn)(uint32_t host_abi);

#ifdef __cplusplus
}
#endif
