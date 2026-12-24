#pragma once

#include <string>

#include "config.h"

namespace spark {

inline constexpr const char* kUnifiedPushServiceName =
    "org.sparkorg.Spark.Push";
inline constexpr const char* kUnifiedPushConnectorPath =
    "/org/unifiedpush/Connector";
inline constexpr const char* kUnifiedPushConnectorInterface =
    "org.unifiedpush.Connector2";
inline constexpr const char* kUnifiedPushDistributorPath =
    "/org/unifiedpush/Distributor";
inline constexpr const char* kUnifiedPushDistributorInterface =
    "org.unifiedpush.Distributor2";

struct PushRegisterResult {
  bool ok = false;
  bool retryable = false;
  bool actionRequired = false;
  // Machine-readable code: disabled / no_distributor / distributor_required /
  // dbus_unavailable / service_busy / network_error / action_required /
  // endpoint_pending / timeout / unregistered / ...
  std::string error;
  std::string reason;
  std::string endpoint;
  UnifiedPushConfig push;
};

// Registers the configured connection token with the selected distributor,
// temporarily owning org.sparkorg.Spark.Push so the Connector2 callbacks can
// arrive, waits for NewEndpoint, saves the config and reconciles the site hook.
// `base` is a snapshot; `base.configPath` receives the merged result.
PushRegisterResult RegisterUnifiedPush(const Config& base, int wait_ms = 15000);

struct PushUnregisterResult {
  bool ok = false;
  std::string error;
  UnifiedPushConfig push;
};

// Unregisters from the saved distributor, deletes this installation's hook and
// clears the local endpoint. Disabling is persisted even when the distributor
// is unreachable.
PushUnregisterResult UnregisterUnifiedPush(const Config& base);

// Localised text for the error codes above.
std::string PushRegistrationErrorText(const std::string& code,
                                      const std::string& language);

// D-Bus activatable Connector2 service: `spark-client --unifiedpush-bg`.
int RunUnifiedPushBackground(const std::string& configPath);

// Lightweight notification process waiting for click/close.
int RunUnifiedPushRelay(const std::string& descriptorJson);

// Click dispatcher started by the relay: opens a link, the approval prompt or
// the in-app notice centre.
int RunUnifiedPushClick(const std::string& descriptorJson);

}  // namespace spark
