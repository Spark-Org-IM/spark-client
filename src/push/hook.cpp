#include "push/hook.h"

#include <algorithm>
#include <set>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace spark {
namespace {

struct HookRow {
  long long id = 0;
  std::string name;
  std::string targetUrl;
};

bool RetryableStatus(int status) {
  return status == 0 || status == 429 || (status >= 500 && status <= 599);
}

std::string ErrorText(const ApiError& error) {
  if (!error.message.empty()) return error.message;
  if (!error.code.empty()) return error.code;
  if (error.status == 0) return "network_error";
  return "http_" + std::to_string(error.status);
}

std::string UnauthorizedCode(ApiClient& api, const Config& cfg) {
  if (!cfg.HasCredentials()) return "not_signed_in";
  if (api.Me().ok) return "hooks_unauthorized";
  return "session_expired";
}

bool IsOwnedEndpoint(const UnifiedPushConfig& push, const std::string& url) {
  if (url.empty()) return false;
  if (url == push.hookEndpoint) return true;
  return std::find(push.oldEndpoints.begin(), push.oldEndpoints.end(), url) !=
         push.oldEndpoints.end();
}

bool IsOwnedHook(const UnifiedPushConfig& push, const HookRow& hook) {
  if (hook.name != kPushHookName) return false;
  if (push.hookId > 0 && hook.id == push.hookId) return true;
  return IsOwnedEndpoint(push, hook.targetUrl);
}

void AddOldEndpointImpl(UnifiedPushConfig& push, const std::string& endpoint) {
  if (endpoint.empty() || endpoint == push.endpoint) return;
  if (std::find(push.oldEndpoints.begin(), push.oldEndpoints.end(), endpoint) !=
      push.oldEndpoints.end()) {
    return;
  }
  push.oldEndpoints.push_back(endpoint);
  // A handful is enough to clean up after repeated endpoint changes; the
  // recorded hook id covers anything older.
  constexpr std::size_t kMaxOldEndpoints = 10;
  if (push.oldEndpoints.size() > kMaxOldEndpoints) {
    push.oldEndpoints.erase(
        push.oldEndpoints.begin(),
        push.oldEndpoints.begin() + static_cast<std::ptrdiff_t>(
                                      push.oldEndpoints.size() - kMaxOldEndpoints));
  }
}

bool DeleteHookById(ApiClient& api, long long id, std::string* error) {
  if (id <= 0) return true;
  const Result<nlohmann::json> result = api.RawRequest(
      "POST", "/api/v2/me/hooks/" + std::to_string(id) + "/delete",
      nlohmann::json::object());
  if (result.ok) return true;
  if (error != nullptr) *error = ErrorText(result.error);
  // 404 means it is already gone.
  return result.error.status == 404;
}

}  // namespace

void SetPushEndpoint(UnifiedPushConfig& push, const std::string& endpoint) {
  if (endpoint == push.endpoint) return;
  AddOldEndpointImpl(push, push.endpoint);
  push.endpoint = endpoint;
}

void ClearLocalPushHook(Config& cfg) {
  cfg.push.hookId = 0;
  cfg.push.hookEndpoint.clear();
  cfg.push.hookSecret.clear();
  cfg.push.oldEndpoints.clear();
}

PushHookSyncResult SyncPushHook(ApiClient& api, Config& cfg) {
  PushHookSyncResult out;
  if (!cfg.push.enabled) {
    out.error = "disabled";
    return out;
  }
  if (cfg.push.endpoint.empty()) {
    // Registration is still pending; not an error yet.
    out.ok = true;
    return out;
  }
  if (!cfg.HasCredentials()) {
    out.unauthorized = true;
    out.error = "not_signed_in";
    cfg.push.lastError = out.error;
    return out;
  }

  const Result<nlohmann::json> listed =
      api.RawRequest("GET", "/api/v2/me/hooks.json");
  if (!listed.ok) {
    out.error = ErrorText(listed.error);
    out.retryable = RetryableStatus(listed.error.status);
    if (listed.error.status == 401) {
      out.unauthorized = true;
      out.error = UnauthorizedCode(api, cfg);
    }
    cfg.push.lastError = out.error;
    return out;
  }

  std::vector<HookRow> hooks;
  const nlohmann::json& hooksJson = listed.value;
  if (hooksJson.is_object() && hooksJson.contains("hooks") &&
      hooksJson.at("hooks").is_array()) {
    for (const nlohmann::json& item : hooksJson.at("hooks")) {
      if (!item.is_object()) continue;
      HookRow row;
      if (item.contains("id")) {
        if (item.at("id").is_number_integer()) {
          row.id = item.at("id").get<long long>();
        } else if (item.at("id").is_string()) {
          try {
            row.id = std::stoll(item.at("id").get<std::string>());
          } catch (...) {
            row.id = 0;
          }
        }
      }
      row.name = item.value("name", std::string{});
      row.targetUrl = item.value("target_url", std::string{});
      if (row.id > 0) hooks.push_back(std::move(row));
    }
  }

  const HookRow* matching = nullptr;
  for (const HookRow& hook : hooks) {
    if (hook.name == kPushHookName && hook.targetUrl == cfg.push.endpoint) {
      matching = &hook;
      break;
    }
  }

  if (matching != nullptr) {
    cfg.push.hookId = matching->id;
    cfg.push.hookEndpoint = cfg.push.endpoint;
    cfg.push.lastError.clear();
    // Also remove hooks this installation owned for previous endpoints; never
    // touch a hook belonging to another device.
    for (const HookRow& hook : hooks) {
      if (hook.id == matching->id) continue;
      if (!IsOwnedHook(cfg.push, hook)) continue;
      std::string ignored;
      DeleteHookById(api, hook.id, &ignored);
    }
    cfg.push.oldEndpoints.clear();
    out.ok = true;
    return out;
  }

  // Remove stale hooks belonging to this installation before creating the new
  // one, so the account does not accumulate dead hooks (max 5).
  for (const HookRow& hook : hooks) {
    if (!IsOwnedHook(cfg.push, hook)) continue;
    std::string ignored;
    DeleteHookById(api, hook.id, &ignored);
  }
  cfg.push.oldEndpoints.clear();

  nlohmann::json body = {{"direction", "out"},
                        {"name", kPushHookName},
                        {"target_url", cfg.push.endpoint},
                        {"format", "json"}};
  const Result<nlohmann::json> created =
      api.RawRequest("POST", "/api/v2/me/hooks", body);
  if (!created.ok) {
    out.error = ErrorText(created.error);
    out.retryable = RetryableStatus(created.error.status);
    if (created.error.status == 401) {
      out.unauthorized = true;
      out.error = UnauthorizedCode(api, cfg);
    }
    cfg.push.lastError = out.error;
    return out;
  }

  long long id = 0;
  std::string secret;
  const nlohmann::json& response = created.value;
  if (response.is_object()) {
    if (response.contains("hook") && response.at("hook").is_object()) {
      const nlohmann::json& hook = response.at("hook");
      if (hook.contains("id") && hook.at("id").is_number_integer()) {
        id = hook.at("id").get<long long>();
      }
      secret = hook.value("secret", std::string{});
    }
    if (id <= 0 && response.contains("id") && response.at("id").is_number_integer()) {
      id = response.at("id").get<long long>();
    }
    if (secret.empty()) secret = response.value("secret", std::string{});
  }
  if (id <= 0) {
    out.error = "invalid_hook_response";
    cfg.push.lastError = out.error;
    return out;
  }
  cfg.push.hookId = id;
  cfg.push.hookEndpoint = cfg.push.endpoint;
  cfg.push.hookSecret = secret;
  cfg.push.lastError.clear();
  out.ok = true;
  return out;
}

bool DeletePushHook(ApiClient& api, Config& cfg) {
  bool ok = true;
  const UnifiedPushConfig snapshot = cfg.push;
  std::string error;

  if (snapshot.hookId > 0) {
    ok = DeleteHookById(api, snapshot.hookId, &error) && ok;
  }
  // Also clean hooks pointing at endpoints this installation used, in case
  // the recorded id was lost or replaced. Only list when we have credentials.
  if (cfg.HasCredentials() &&
      (!snapshot.oldEndpoints.empty() || !snapshot.hookEndpoint.empty())) {
    const Result<nlohmann::json> listed =
        api.RawRequest("GET", "/api/v2/me/hooks.json");
    if (listed.ok && listed.value.is_object() &&
        listed.value.contains("hooks") && listed.value.at("hooks").is_array()) {
      for (const nlohmann::json& item : listed.value.at("hooks")) {
        if (!item.is_object()) continue;
        HookRow row;
        if (item.contains("id") && item.at("id").is_number_integer()) {
          row.id = item.at("id").get<long long>();
        }
        row.name = item.value("name", std::string{});
        row.targetUrl = item.value("target_url", std::string{});
        if (row.id <= 0 || row.id == snapshot.hookId) continue;
        if (!IsOwnedHook(snapshot, row)) continue;
        ok = DeleteHookById(api, row.id, &error) && ok;
      }
    }
  }
  ClearLocalPushHook(cfg);
  return ok;
}

}  // namespace spark
