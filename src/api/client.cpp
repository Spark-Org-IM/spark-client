#include "api/client.h"

#include <algorithm>
#include <regex>

#include <httplib.h>

#include "config.h"
#include "i18n.h"
#include "util.h"

namespace spark {
namespace {

ApiError NetworkError(httplib::Error error) {
  ApiError e;
  e.status = 0;
  e.code = "network_error";
  e.message = Tr("无法连接服务器（",
                 "Cannot connect to the server (") +
              std::to_string(static_cast<int>(error)) + "）";
  return e;
}

}  // namespace

ApiClient::ApiClient(std::string baseUrl, bool insecure, std::string token)
    : baseUrl_(std::move(baseUrl)),
      insecure_(insecure),
      token_(std::move(token)) {
  ApplyBaseUrlLocked();
}

void ApiClient::ApplyBaseUrlLocked() {
  if (baseUrl_.empty()) baseUrl_ = kDefaultMainUrl;
  if (baseUrl_.find("://") == std::string::npos) {
    baseUrl_ = "https://" + baseUrl_;
  }

  schemeHostPort_.clear();
  prefix_.clear();

  static const std::regex kUrl(
      R"(^(https?)://(\[[0-9A-Fa-f:.]+\]|[^/:]+)(?::([0-9]+))?(/.*)?$)",
      std::regex::icase);
  std::smatch match;
  if (std::regex_match(baseUrl_, match, kUrl)) {
    schemeHostPort_ = match[1].str() + "://" + match[2].str();
    if (match[3].matched) schemeHostPort_ += ":" + match[3].str();
    if (match[4].matched) {
      prefix_ = match[4].str();
      while (!prefix_.empty() && prefix_.back() == '/') prefix_.pop_back();
    }
  } else {
    schemeHostPort_ = baseUrl_;
  }
}

void ApiClient::SetBaseUrl(std::string baseUrl) {
  std::lock_guard<std::mutex> lock(mutex_);
  baseUrl_ = std::move(baseUrl);
  ApplyBaseUrlLocked();
}

std::string ApiClient::BaseUrl() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return baseUrl_;
}

std::string ApiClient::Origin() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return schemeHostPort_;
}

void ApiClient::SetToken(std::string token) {
  std::lock_guard<std::mutex> lock(mutex_);
  token_ = std::move(token);
}

std::string ApiClient::Token() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return token_;
}

void ApiClient::SetSession(std::string cookie) {
  std::lock_guard<std::mutex> lock(mutex_);
  session_ = std::move(cookie);
  if (!session_.empty()) sessionExpired_.store(false);
}

std::string ApiClient::Session() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return session_;
}

bool ApiClient::ConsumeSessionExpired() {
  return sessionExpired_.exchange(false);
}

bool ApiClient::ConsumeTokenRejected() {
  return tokenRejected_.exchange(false);
}

namespace {

httplib::Headers AddExtraHeaders(
    httplib::Headers headers,
    const std::map<std::string, std::string>& extra) {
  for (const auto& [name, value] : extra) {
    headers.erase(name);
    headers.emplace(name, value);
  }
  return headers;
}

}  // namespace

Result<nlohmann::json> ApiClient::HandleResponse(int status,
                                                 const std::string& body) {
  nlohmann::json j = nlohmann::json::parse(body, nullptr, false);
  if (status >= 400) {
    ApiError e;
    e.status = status;
    if (!j.is_discarded() && j.is_object() && j.contains("error") &&
        j.at("error").is_object()) {
      e.code = j.at("error").value("code", "");
      e.message = j.at("error").value("message", "");
    } else {
      e.code = "http_" + std::to_string(status);
      e.message = body.substr(0, 300);
    }
    return Result<nlohmann::json>::Err(std::move(e));
  }
  if (body.empty()) return Result<nlohmann::json>::Ok(nlohmann::json::object());
  if (j.is_discarded()) {
    ApiError e;
    e.status = status;
    e.code = "invalid_json";
    e.message = Tr("服务器返回了无法解析的 JSON",
                   "The server returned invalid JSON");
    return Result<nlohmann::json>::Err(std::move(e));
  }
  return Result<nlohmann::json>::Ok(std::move(j));
}

Result<nlohmann::json> ApiClient::GetJson(
    const std::string& path, const Query& query,
    const std::map<std::string, std::string>& extra) {
  std::string origin;
  std::string prefix;
  std::string token;
  std::string session;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    origin = schemeHostPort_;
    prefix = prefix_;
    token = token_;
    session = session_;
  }

  httplib::Client cli(origin);
  cli.set_connection_timeout(5, 0);
  cli.set_read_timeout(20, 0);
  cli.set_write_timeout(20, 0);
  cli.set_follow_location(true);
  cli.enable_server_certificate_verification(!insecure_);

  httplib::Params params;
  for (const auto& [key, value] : query) params.emplace(key, value);
  const std::string full = prefix + path;

  auto send = [&](bool use_session) {
    httplib::Headers headers = {
        {"Accept", "application/json"},
        {"User-Agent", "spark-tui/" SPARK_TUI_VERSION},
    };
    if (use_session) {
      headers.emplace("Cookie", session);
    } else if (!token.empty()) {
      headers.emplace("Authorization", "Bearer " + token);
    }
    headers = AddExtraHeaders(std::move(headers), extra);
    return cli.Get(full.c_str(), params, headers);
  };

  auto res = send(!session.empty());
  // A session cookie lasts about two weeks. When a token was saved as a
  // fallback, keep the client usable after that: retry once with the bearer
  // and drop the dead cookie.
  if (res && res->status == 401 && !session.empty()) {
    sessionExpired_.store(true);
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (session_ == session) session_.clear();
    }
    if (!token.empty()) {
      res = send(false);
      if (res && res->status == 401) tokenRejected_.store(true);
    } else {
      tokenRejected_.store(false);
    }
  } else if (res && res->status == 401 && !token.empty()) {
    tokenRejected_.store(true);
  }
  if (!res) {
    return Result<nlohmann::json>::Err(NetworkError(res.error()));
  }
  return HandleResponse(res->status, res->body);
}

Result<nlohmann::json> ApiClient::PostJson(
    const std::string& path, const nlohmann::json& body,
    const std::map<std::string, std::string>& extra) {
  return PostJsonWithCookie(path, body, "", nullptr, extra);
}

Result<nlohmann::json> ApiClient::PostJsonWithCookie(
    const std::string& path, const nlohmann::json& body,
    const std::string& cookie, std::string* cookie_out,
    const std::map<std::string, std::string>& extra, bool use_stored) {
  std::string origin;
  std::string prefix;
  std::string token;
  std::string stored;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    origin = schemeHostPort_;
    prefix = prefix_;
    token = token_;
    stored = session_;
  }

  // An explicitly supplied cookie is a one-off (sign-in exchange); otherwise
  // the stored session is the default credential.
  const bool explicit_cookie = !cookie.empty();
  const std::string credential_cookie =
      explicit_cookie ? cookie : (use_stored ? stored : std::string{});
  // Anonymous sign-in endpoints must not carry the old bearer either: a fresh
  // login should never be attributed to a stored token.
  const bool allow_token = use_stored;

  httplib::Client cli(origin);
  cli.set_connection_timeout(5, 0);
  cli.set_read_timeout(20, 0);
  cli.set_write_timeout(20, 0);
  cli.set_follow_location(true);
  cli.enable_server_certificate_verification(!insecure_);

  const std::string full = prefix + path;

  auto send = [&](bool use_cookie) {
    httplib::Headers headers = {
        {"Accept", "application/json"},
        {"User-Agent", "spark-tui/" SPARK_TUI_VERSION},
    };
    if (use_cookie) {
      headers.emplace("Cookie", credential_cookie);
    } else if (allow_token && !token.empty()) {
      headers.emplace("Authorization", "Bearer " + token);
    }
    headers = AddExtraHeaders(std::move(headers), extra);
    return cli.Post(full.c_str(), headers, body.dump(), "application/json");
  };

  auto res = send(!credential_cookie.empty());
  if (!explicit_cookie && use_stored && res && res->status == 401 &&
      !credential_cookie.empty()) {
    sessionExpired_.store(true);
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (session_ == credential_cookie) session_.clear();
    }
    if (!token.empty()) {
      res = send(false);
      if (res && res->status == 401) tokenRejected_.store(true);
    }
  } else if (!explicit_cookie && use_stored && res && res->status == 401 &&
             credential_cookie.empty() && !token.empty()) {
    tokenRejected_.store(true);
  }
  if (!res) {
    return Result<nlohmann::json>::Err(NetworkError(res.error()));
  }

  // Keep only the session pair ("spark_admin=…"), never attributes such as
  // Path or Expires. The server may rotate the id, so read it from every
  // response of the sign-in exchange.
  if (cookie_out != nullptr) {
    cookie_out->clear();
    for (const auto& [name, value] : res->headers) {
      if (ToLower(name) != "set-cookie") continue;
      const std::string pair = Trim(value.substr(0, value.find(';')));
      if (pair.rfind("spark_admin=", 0) != 0) continue;
      const std::string cookie_value = pair.substr(12);
      // Skip deletion cookies and intermediate rotation entries; the last
      // usable spark_admin pair is the fresh session id.
      if (cookie_value.empty() ||
          ToLower(Trim(cookie_value)) == "deleted") {
        continue;
      }
      *cookie_out = pair;
    }
  }
  return HandleResponse(res->status, res->body);
}

Result<SiteInfo> ApiClient::Site() {
  auto r = GetJson("/api/v2/site.json");
  if (!r.ok) return Result<SiteInfo>::Err(r.error);
  try {
    return Result<SiteInfo>::Ok(ParseSite(r.value));
  } catch (const std::exception& e) {
    return Result<SiteInfo>::Err({0, "parse_error", e.what()});
  }
}

Result<nlohmann::json> ApiClient::Me() { return GetJson("/api/v2/me.json"); }

Result<nlohmann::json> ApiClient::RawRequest(
    const std::string& method, const std::string& path,
    const nlohmann::json& body,
    const std::map<std::string, std::string>& headers) {
  const std::string normalized = ToLower(Trim(method));
  const std::string target = Trim(path);
  if (target.empty()) {
    return Result<nlohmann::json>::Err(
        {0, "invalid_path", Tr("路径不能为空", "Path cannot be empty")});
  }
  if (normalized == "get") return GetJson(target, {}, headers);
  if (normalized == "post") {
    return PostJson(target, body.is_null() ? nlohmann::json::object() : body,
                    headers);
  }
  return Result<nlohmann::json>::Err(
      {0, "invalid_method",
       Tr("仅支持 GET / POST", "Only GET and POST are supported")});
}

Result<DeviceCode> ApiClient::StartDeviceCode(
    const std::vector<std::string>& scopes) {
  nlohmann::json body = nlohmann::json::object();
  if (!scopes.empty()) body["scopes"] = scopes;

  auto r = PostJsonWithCookie("/api/v2/auth/device/code", body, "", nullptr,
                              {}, false);
  if (!r.ok) return Result<DeviceCode>::Err(r.error);
  try {
    return Result<DeviceCode>::Ok(ParseDeviceCode(r.value));
  } catch (const std::exception& e) {
    return Result<DeviceCode>::Err({0, "parse_error", e.what()});
  }
}

Result<DeviceToken> ApiClient::PollDeviceToken(const std::string& deviceCode) {
  auto r = PostJsonWithCookie("/api/v2/auth/device/token",
                              nlohmann::json{{"device_code", deviceCode}}, "",
                              nullptr, {}, false);
  if (!r.ok) return Result<DeviceToken>::Err(r.error);
  try {
    return Result<DeviceToken>::Ok(ParseDeviceToken(r.value));
  } catch (const std::exception& e) {
    return Result<DeviceToken>::Err({0, "parse_error", e.what()});
  }
}

Result<nlohmann::json> ApiClient::LoginWithPassword(
    const std::string& username, const std::string& password,
    std::string* cookie) {
  if (cookie != nullptr) cookie->clear();
  nlohmann::json body{{"username", username}, {"password", password}};
  return PostJsonWithCookie("/api/v2/auth/login", body, "", cookie, {}, false);
}

Result<nlohmann::json> ApiClient::LoginWithTwoFactor(
    const std::string& cookie, const std::string& code,
    std::string* cookie_out) {
  if (cookie_out != nullptr) *cookie_out = cookie;
  // finishLogin() regenerates the session id; the response carries the new
  // pair. Keeping the pending one would leave every later call unauthenticated.
  std::string rotated;
  auto r = PostJsonWithCookie("/api/v2/auth/login/2fa",
                              nlohmann::json{{"code", code}}, cookie,
                              &rotated);
  if (r.ok && cookie_out != nullptr && !rotated.empty()) {
    *cookie_out = rotated;
  }
  return r;
}

Result<DeviceToken> ApiClient::CreateTokenFromSession(
    const std::string& cookie, const std::string& label, int expires_days,
    const std::vector<std::string>& scopes) {
  nlohmann::json body = {{"label", label}};
  if (expires_days > 0) body["expiresDays"] = expires_days;
  if (!scopes.empty()) body["scopes"] = scopes;
  auto r = PostJsonWithCookie("/api/v2/me/tokens", body, cookie,
                              nullptr, {}, true);
  if (!r.ok) return Result<DeviceToken>::Err(r.error);
  try {
    return Result<DeviceToken>::Ok(ParseDeviceToken(r.value));
  } catch (const std::exception& e) {
    return Result<DeviceToken>::Err({0, "parse_error", e.what()});
  }
}

Result<nlohmann::json> ApiClient::LogoutSession(const std::string& cookie) {
  return PostJsonWithCookie("/api/v2/auth/logout", nlohmann::json::object(),
                            cookie, nullptr);
}

Result<nlohmann::json> ApiClient::SudoStatus(int need) {
  return GetJson("/api/v2/me/sudo.json",
                 {{"need", std::to_string(std::max(1, need))}});
}

Result<nlohmann::json> ApiClient::SudoVerify(const nlohmann::json& body) {
  return PostJson("/api/v2/me/sudo/verify",
                  body.is_object() ? body : nlohmann::json::object());
}

Result<nlohmann::json> ApiClient::SudoSendCode() {
  return PostJson("/api/v2/me/sudo/send-code", nlohmann::json::object());
}

Result<nlohmann::json> ApiClient::RevokeToken(const std::string& id) {
  return PostJson("/api/v2/me/tokens/" + UrlEncode(id) + "/revoke",
                  nlohmann::json::object());
}

Result<nlohmann::json> ApiClient::Approvals() {
  return GetJson("/api/v2/me/approvals.json");
}

Result<nlohmann::json> ApiClient::ApproveApproval(const std::string& id,
                                                  const std::string& code) {
  return PostJson("/api/v2/me/approvals/" + UrlEncode(id) + "/approve",
                  nlohmann::json{{"code", code}});
}

Result<nlohmann::json> ApiClient::DenyApproval(const std::string& id) {
  return PostJson("/api/v2/me/approvals/" + UrlEncode(id) + "/deny",
                  nlohmann::json::object());
}

Result<nlohmann::json> ApiClient::StartSudoApproval(const std::string& next) {
  nlohmann::json body = nlohmann::json::object();
  if (!next.empty()) body["next"] = next;
  return PostJson("/api/v2/me/sudo/approval", body);
}

Result<nlohmann::json> ApiClient::ConsumeSudoApproval(const std::string& id,
                                                      const std::string& token) {
  return PostJson("/api/v2/me/sudo/approval/" + UrlEncode(id) + "/consume",
                  nlohmann::json{{"token", token}});
}

}  // namespace spark
