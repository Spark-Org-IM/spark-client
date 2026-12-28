#include "forum/auth.h"

#include "i18n.h"

#include <regex>
#include <string>

#include <httplib.h>

namespace spark {
namespace {

// Splits a configured base URL into the origin httplib wants and the path
// prefix the forum is mounted under.
void SplitBaseUrl(const std::string& baseUrl, std::string& origin,
                  std::string& prefix) {
  origin.clear();
  prefix.clear();
  static const std::regex kUrl(
      R"(^(https?)://(\[[0-9A-Fa-f:.]+\]|[^/:]+)(?::([0-9]+))?(/.*)?$)",
      std::regex::icase);
  std::smatch match;
  if (!std::regex_match(baseUrl, match, kUrl)) {
    origin = baseUrl;
    return;
  }
  origin = match[1].str() + "://" + match[2].str();
  if (match[3].matched) origin += ":" + match[3].str();
  if (match[4].matched) {
    prefix = match[4].str();
    while (!prefix.empty() && prefix.back() == '/') prefix.pop_back();
  }
  // Tolerate a stored forum address that still ends in /api. The endpoints
  // below append /api/... themselves, so leaving it would double the prefix.
  if (prefix.size() >= 4) {
    const std::string tail = prefix.substr(prefix.size() - 4);
    if (tail == "/api" || tail == "/API" || tail == "/Api" || tail == "/aPI") {
      prefix.erase(prefix.size() - 4);
      while (!prefix.empty() && prefix.back() == '/') prefix.pop_back();
    }
  }
}

ApiError NetworkError(httplib::Error error) {
  ApiError e;
  e.status = 0;
  e.code = "network_error";
  e.message = Tr("无法连接论坛服务器（",
                 "Cannot connect to the forum server (") +
              std::to_string(static_cast<int>(error)) + "）";
  return e;
}

ApiError HttpError(int status, const std::string& body) {
  ApiError e;
  e.status = status;
  e.code = "http_" + std::to_string(status);
  const nlohmann::json parsed = nlohmann::json::parse(body, nullptr, false);
  if (parsed.is_object() && parsed.contains("errors") &&
      parsed.at("errors").is_array() && !parsed.at("errors").empty() &&
      parsed.at("errors").front().is_object()) {
    const auto& first = parsed.at("errors").front();
    e.code = first.value("code", e.code);
    e.message = first.value("detail", first.value("title", std::string{}));
  }
  if (e.message.empty()) e.message = body.substr(0, 300);
  return e;
}

nlohmann::json ParseBody(const std::string& body) {
  nlohmann::json parsed = nlohmann::json::parse(body, nullptr, false);
  return parsed.is_discarded() ? nlohmann::json::object() : parsed;
}

}  // namespace

Result<ForumSession> ForumSignIn(const std::string& baseUrl, bool insecure,
                                 const std::string& identification,
                                 const std::string& password) {
  std::string origin;
  std::string prefix;
  SplitBaseUrl(baseUrl, origin, prefix);

  httplib::Client cli(origin);
  cli.set_connection_timeout(5, 0);
  cli.set_read_timeout(20, 0);
  cli.set_write_timeout(20, 0);
  cli.set_follow_location(true);
  cli.enable_server_certificate_verification(!insecure);

  const nlohmann::json payload = {
      {"identification", identification},
      {"password", password},
      {"remember", true},
  };
  const httplib::Headers headers = {
      {"Accept", "application/vnd.api+json"},
      {"User-Agent", "spark-tui/" SPARK_TUI_VERSION},
  };
  auto res = cli.Post((prefix + "/api/token").c_str(), headers,
                      payload.dump(), "application/json");
  if (!res) return Result<ForumSession>::Err(NetworkError(res.error()));
  if (res->status >= 400) {
    return Result<ForumSession>::Err(HttpError(res->status, res->body));
  }

  const nlohmann::json body = ParseBody(res->body);
  ForumSession session;
  session.token = body.value("token", std::string{});
  if (body.contains("userId")) {
    const auto& id = body.at("userId");
    if (id.is_string()) {
      session.userId = id.get<std::string>();
    } else if (id.is_number_integer()) {
      session.userId = std::to_string(id.get<long long>());
    }
  }
  if (session.token.empty()) {
    ApiError e;
    e.code = "no_token";
    e.message = Tr("论坛没有返回令牌", "The forum did not return a token");
    return Result<ForumSession>::Err(std::move(e));
  }
  return Result<ForumSession>::Ok(std::move(session));
}

Result<ForumSession> ForumWhoAmI(const std::string& baseUrl, bool insecure,
                                 const std::string& token,
                                 const std::string& userId) {
  std::string origin;
  std::string prefix;
  SplitBaseUrl(baseUrl, origin, prefix);

  httplib::Client cli(origin);
  cli.set_connection_timeout(5, 0);
  cli.set_read_timeout(20, 0);
  cli.set_follow_location(true);
  cli.enable_server_certificate_verification(!insecure);

  const httplib::Headers headers = {
      {"Accept", "application/vnd.api+json"},
      {"Authorization", "Token " + token},
      {"User-Agent", "spark-tui/" SPARK_TUI_VERSION},
  };
  auto res = cli.Get((prefix + "/api/users/" + userId).c_str(), headers);
  if (!res) return Result<ForumSession>::Err(NetworkError(res.error()));
  if (res->status >= 400) {
    return Result<ForumSession>::Err(HttpError(res->status, res->body));
  }

  const nlohmann::json body = ParseBody(res->body);
  ForumSession session;
  session.token = token;
  session.userId = userId;
  if (body.is_object() && body.contains("data") &&
      body.at("data").is_object()) {
    const auto& data = body.at("data");
    if (data.contains("attributes") && data.at("attributes").is_object()) {
      const auto& attributes = data.at("attributes");
      session.username = attributes.value("username", std::string{});
      session.displayName = attributes.value("displayName", std::string{});
    }
  }
  return Result<ForumSession>::Ok(std::move(session));
}

bool ForumTokenWorks(const std::string& baseUrl, bool insecure,
                     const std::string& token, std::string& error) {
  std::string origin;
  std::string prefix;
  SplitBaseUrl(baseUrl, origin, prefix);

  httplib::Client cli(origin);
  cli.set_connection_timeout(5, 0);
  cli.set_read_timeout(20, 0);
  cli.set_follow_location(true);
  cli.enable_server_certificate_verification(!insecure);

  const httplib::Headers headers = {
      {"Accept", "application/vnd.api+json"},
      {"Authorization", "Token " + token},
      {"User-Agent", "spark-tui/" SPARK_TUI_VERSION},
  };
  // /api/users?filter[self]=1 is the cheapest authenticated read Flarum
  // exposes; any 2xx means the token is accepted.
  auto res = cli.Get((prefix + "/api/users?page[limit]=1").c_str(), headers);
  if (!res) {
    error = NetworkError(res.error()).message;
    return false;
  }
  if (res->status >= 400) {
    error = HttpError(res->status, res->body).message;
    return false;
  }
  return true;
}

}  // namespace spark
