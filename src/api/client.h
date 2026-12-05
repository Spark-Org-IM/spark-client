#pragma once

#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "api/models.h"

namespace spark {

// Thread-safe client: every request builds its own httplib connection, and the
// bearer token is read under a mutex. One instance may be shared by the worker
// pool.
class ApiClient {
 public:
  ApiClient(std::string baseUrl, bool insecure, std::string token = {});

  void SetToken(std::string token);
  std::string Token() const;

  // The base URL may change at runtime when a service-source sync selects a
  // different main server. Safe to call while worker threads are requesting.
  void SetBaseUrl(std::string baseUrl);
  std::string BaseUrl() const;
  std::string Origin() const;
  bool Insecure() const { return insecure_; }

  Result<SiteInfo> Site();
  Result<nlohmann::json> Me();

  // RFC 8628 device authorisation.
  Result<DeviceCode> StartDeviceCode(const std::vector<std::string>& scopes = {});
  Result<DeviceToken> PollDeviceToken(const std::string& deviceCode);

  // Username + password sign-in. `cookie` receives the fresh `spark_admin`
  // session cookie; a second-factor account needs it for LoginTwoFactor().
  Result<nlohmann::json> LoginWithPassword(const std::string& username,
                                           const std::string& password,
                                           std::string* cookie);
  // Second step of a password sign-in: authenticator or recovery code. The
  // server rotates the session id on success, so `cookie` is replaced.
  Result<nlohmann::json> LoginWithTwoFactor(const std::string& cookie,
                                            const std::string& code,
                                            std::string* cookie_out);
  // Exchanges a freshly authenticated session for a long-lived personal
  // token. A session cookie is never stored by the client.
  Result<DeviceToken> CreateTokenFromSession(const std::string& cookie,
                                             const std::string& label);
  // Best-effort session invalidation after the token has been minted.
  Result<nlohmann::json> LogoutSession(const std::string& cookie);

  Result<nlohmann::json> RevokeToken(const std::string& id);

  // Generic authenticated JSON request used by plugins and the extension
  // console. `path` is an absolute API path such as "/api/v2/news/save".
  // `headers` are extra request headers supplied by a plugin (for example
  // If-Match); the host validates them before they reach this layer.
  Result<nlohmann::json> RawRequest(const std::string& method,
                                    const std::string& path,
                                    const nlohmann::json& body =
                                        nlohmann::json::object(),
                                    const std::map<std::string, std::string>&
                                        headers = {});

 private:
  using Query = std::vector<std::pair<std::string, std::string>>;

  Result<nlohmann::json> GetJson(
      const std::string& path, const Query& query = {},
      const std::map<std::string, std::string>& headers = {});
  Result<nlohmann::json> PostJson(
      const std::string& path, const nlohmann::json& body,
      const std::map<std::string, std::string>& headers = {});
  // Post with an optional session cookie on the way in and the freshly issued
  // Set-Cookie on the way out. Only the `spark_admin` pair is extracted.
  Result<nlohmann::json> PostJsonWithCookie(
      const std::string& path, const nlohmann::json& body,
      const std::string& cookie, std::string* cookie_out,
      const std::map<std::string, std::string>& headers = {});
  Result<nlohmann::json> HandleResponse(int status, const std::string& body);
  void ApplyBaseUrlLocked();

  std::string baseUrl_;
  std::string schemeHostPort_;  // e.g. https://127.0.0.1:8096
  std::string prefix_;          // optional path prefix, no trailing slash
  bool insecure_ = false;

  // Protects baseUrl_ / schemeHostPort_ / prefix_ / token_.
  mutable std::mutex mutex_;
  std::string token_;};

}  // namespace spark
