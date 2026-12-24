#pragma once

#include <string>

#include "api/client.h"
#include "config.h"

namespace spark {

inline constexpr const char kPushHookName[] = "Spark Linux Push";
inline constexpr int kPushHookMax = 5;

struct PushHookSyncResult {
  bool ok = false;
  bool unauthorized = false;
  bool retryable = false;
  std::string error;
};

// Reconciles the account's outbound hook with `cfg.push.endpoint`.
// Only hooks created by this installation (recorded id, recorded endpoint or
// one of its own old endpoints) are deleted; hooks named like ours but
// belonging to another device are left untouched.
// Updates cfg.push fields (hookId, hookEndpoint, hookSecret, oldEndpoints,
// lastError) in memory; the caller saves the config.
PushHookSyncResult SyncPushHook(ApiClient& api, Config& cfg);

// Deletes the hook created by this installation, if any. Best effort; the
// local registration fields are cleared whether or not the request succeeds.
// Returns true when no hook remains (or none was recorded).
bool DeletePushHook(ApiClient& api, Config& cfg);

// Forgets the local hook registration without contacting the server.
void ClearLocalPushHook(Config& cfg);

// Updates cfg.push.endpoint from a distributor callback, remembering the
// previous endpoint so its hook can be cleaned up later.
void SetPushEndpoint(UnifiedPushConfig& push, const std::string& endpoint);

}  // namespace spark
