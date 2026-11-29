#include "forum/client.h"

#include <regex>
#include <string>

namespace spark::forum_ext {
namespace {

ForumError ErrorFromPayload(const nlohmann::json& payload) {
  ForumError e;
  if (payload.is_object() && payload.contains("error") &&
      payload.at("error").is_object()) {
    const auto& error = payload.at("error");
    e.status = error.value("status", 0);
    e.code = error.value("code", std::string{});
    e.message = error.value("message", std::string{});
    return e;
  }
  e.code = "invalid_response";
  e.message = "论坛返回了无法解析的响应";
  return e;
}

// Flarum answers with JSON:API errors: {"errors":[{"code":..,"detail":..}]}.
ForumError ErrorFromFlarum(const nlohmann::json& payload) {
  ForumError e;
  if (payload.is_object() && payload.contains("errors") &&
      payload.at("errors").is_array() && !payload.at("errors").empty() &&
      payload.at("errors").front().is_object()) {
    const auto& first = payload.at("errors").front();
    e.code = first.value("code", std::string{});
    e.message = first.value("detail", std::string{});
    if (e.message.empty()) e.message = first.value("title", std::string{});
  }
  if (e.code.empty() && e.message.empty()) {
    e.code = "forum_error";
    e.message = payload.dump().substr(0, 300);
  }
  return e;
}

bool IsErrorPayload(const nlohmann::json& payload) {
  return payload.is_object() && payload.contains("error") &&
         payload.size() == 1;
}

std::string UrlEncode(const std::string& text) {
  static const char kHex[] = "0123456789ABCDEF";
  std::string out;
  out.reserve(text.size());
  for (const unsigned char c : text) {
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
        (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' ||
        c == '~') {
      out.push_back(static_cast<char>(c));
    } else {
      out.push_back('%');
      out.push_back(kHex[c >> 4]);
      out.push_back(kHex[c & 0x0F]);
    }
  }
  return out;
}

}  // namespace

std::string OriginFromUrl(const std::string& base_url) {
  if (base_url.empty()) return {};
  static const std::regex kUrl(
      R"(^(https?)://(\[[0-9A-Fa-f:.]+\]|[^/:]+)(?::([0-9]+))?(/.*)?$)",
      std::regex::icase);
  std::smatch match;
  if (!std::regex_match(base_url, match, kUrl)) return {};
  std::string origin = match[1].str() + "://" + match[2].str();
  if (match[3].matched) origin += ":" + match[3].str();
  return origin;
}

Result<nlohmann::json> ForumClient::Send(const std::string& method,
                                         const std::string& target,
                                         const Query& query,
                                         const nlohmann::json& body) {
  std::string path = target;
  if (!path.empty() && path.front() != '/') path.insert(path.begin(), '/');
  if (!query.empty()) {
    path += path.find('?') == std::string::npos ? '?' : '&';
    bool first = true;
    for (const auto& [key, value] : query) {
      if (!first) path += '&';
      first = false;
      path += UrlEncode(key) + "=" + UrlEncode(value);
    }
  }

  const std::string raw =
      host_.Request("forum", method, path,
                    body.is_null() || body.empty()
                        ? std::string{}
                        : body.dump());
  if (raw.empty()) {
    return Result<nlohmann::json>::Err(
        {0, "no_host", "宿主没有提供论坛请求代理"});
  }

  nlohmann::json payload = nlohmann::json::parse(raw, nullptr, false);
  if (payload.is_discarded()) {
    return Result<nlohmann::json>::Err(
        {0, "invalid_json", "论坛返回了无法解析的 JSON"});
  }
  if (IsErrorPayload(payload)) {
    return Result<nlohmann::json>::Err(ErrorFromPayload(payload));
  }
  // A Flarum error document is a failed request even though the host reports
  // HTTP 2xx for it in some proxy setups.
  if (payload.is_object() && payload.contains("errors")) {
    return Result<nlohmann::json>::Err(ErrorFromFlarum(payload));
  }
  return Result<nlohmann::json>::Ok(std::move(payload));
}

std::string ForumClient::PathFor(const std::string& next) const {
  if (next.empty()) return "/api/discussions";
  if (next.front() == '/') return next;

  const std::size_t scheme = next.find("://");
  if (scheme == std::string::npos) return next;
  const std::size_t slash = next.find('/', scheme + 3);
  if (slash == std::string::npos) return "/";
  return next.substr(slash);
}

Result<nlohmann::json> ForumClient::GetJson(const std::string& path,
                                            const Query& query) {
  return Send("GET", path, query, nlohmann::json{});
}

Result<nlohmann::json> ForumClient::PostJson(const std::string& path,
                                             const nlohmann::json& body) {
  return Send("POST", path, {}, body);
}

Result<nlohmann::json> ForumClient::PatchJson(const std::string& path,
                                              const nlohmann::json& body) {
  return Send("PATCH", path, {}, body);
}

Result<nlohmann::json> ForumClient::DeleteJson(const std::string& path) {
  return Send("DELETE", path, {}, nlohmann::json{});
}

Result<ForumPage> ForumClient::Discussions(int limit, const std::string& next) {
  Query query;
  const std::string path = PathFor(next);
  if (next.empty()) {
    query.emplace_back("page[limit]", std::to_string(limit));
    query.emplace_back("page[offset]", "0");
    query.emplace_back("sort", "-lastPostedAt");
  }

  auto r = GetJson(path, query);
  if (!r.ok) return Result<ForumPage>::Err(r.error);
  try {
    ForumPage page = ParseForumDiscussions(r.value);
    // Discussion links are `origin + "/d/" + slug`; the API only returns
    // slugs, and the configured origin is already known here.
    if (!origin_.empty()) {
      for (auto& discussion : page.items) {
        if (!discussion.url.empty()) continue;
        const std::string slug = discussion.slug.empty() ? discussion.id
                                                         : discussion.slug;
        if (!slug.empty()) discussion.url = origin_ + "/d/" + slug;
      }
    }
    return Result<ForumPage>::Ok(std::move(page));
  } catch (const std::exception& e) {
    return Result<ForumPage>::Err({0, "parse_error", e.what()});
  }
}

Result<ForumThread> ForumClient::Discussion(const std::string& id) {
  auto r = GetJson("/api/discussions/" + UrlEncode(id));
  if (!r.ok) return Result<ForumThread>::Err(r.error);
  try {
    ForumThread thread = ParseForumThread(r.value);
    const std::string slug =
        thread.discussion.slug.empty() ? thread.discussion.id
                                       : thread.discussion.slug;
    if (!slug.empty() && !origin_.empty()) {
      thread.discussion.url = origin_ + "/d/" + slug;
    }
    return Result<ForumThread>::Ok(std::move(thread));
  } catch (const std::exception& e) {
    return Result<ForumThread>::Err({0, "parse_error", e.what()});
  }
}

Result<ForumUser> ForumClient::User(const std::string& id) {
  auto r = GetJson("/api/users/" + UrlEncode(id));
  if (!r.ok) return Result<ForumUser>::Err(r.error);
  try {
    return Result<ForumUser>::Ok(ParseForumUser(r.value));
  } catch (const std::exception& e) {
    return Result<ForumUser>::Err({0, "parse_error", e.what()});
  }
}

Result<nlohmann::json> ForumClient::UpdateDiscussion(
    const std::string& id, const nlohmann::json& attributes) {
  nlohmann::json body = {
      {"data",
       {
           {"type", "discussions"},
           {"id", id},
           {"attributes", attributes},
       }},
  };
  return PatchJson("/api/discussions/" + UrlEncode(id), body);
}

Result<nlohmann::json> ForumClient::DeleteDiscussion(const std::string& id) {
  return DeleteJson("/api/discussions/" + UrlEncode(id));
}

Result<std::vector<ForumTag>> ForumClient::Tags() {
  auto r = GetJson("/api/tags");
  if (!r.ok) return Result<std::vector<ForumTag>>::Err(r.error);
  try {
    std::vector<ForumTag> tags;
    if (r.value.is_object() && r.value.contains("data") &&
        r.value.at("data").is_array()) {
      for (const auto& entry : r.value.at("data")) {
        if (entry.is_object()) tags.push_back(ParseForumTag(entry));
      }
    }
    return Result<std::vector<ForumTag>>::Ok(std::move(tags));
  } catch (const std::exception& e) {
    return Result<std::vector<ForumTag>>::Err({0, "parse_error", e.what()});
  }
}

Result<nlohmann::json> ForumClient::SetDiscussionTags(
    const std::string& id, const std::vector<std::string>& tagIds) {
  nlohmann::json tags = nlohmann::json::array();
  for (const auto& tag_id : tagIds) {
    tags.push_back({{"type", "tags"}, {"id", tag_id}});
  }
  nlohmann::json body = {
      {"data",
       {
           {"type", "discussions"},
           {"id", id},
           {"relationships", {{"tags", {{"data", tags}}}}},
       }},
  };
  return PatchJson("/api/discussions/" + UrlEncode(id), body);
}

Result<nlohmann::json> ForumClient::Reply(const std::string& discussionId,
                                          const std::string& content) {
  nlohmann::json body = {
      {"data",
       {
           {"type", "posts"},
           {"attributes", {{"content", content}}},
           {"relationships",
            {{"discussion",
              {{"data", {{"type", "discussions"}, {"id", discussionId}}}}}}},
       }},
  };
  return PostJson("/api/posts", body);
}

Result<nlohmann::json> ForumClient::CreateDiscussion(
    const std::string& title, const std::string& content,
    const std::vector<std::string>& tagIds) {
  nlohmann::json tags = nlohmann::json::array();
  for (const auto& tag_id : tagIds) {
    tags.push_back({{"type", "tags"}, {"id", tag_id}});
  }
  nlohmann::json body = {
      {"data",
       {
           {"type", "discussions"},
           {"attributes", {{"title", title}, {"content", content}}},
           {"relationships", {{"tags", {{"data", tags}}}}},
       }},
  };
  return PostJson("/api/discussions", body);
}

Result<nlohmann::json> ForumClient::RawRequest(const std::string& method,
                                               const std::string& path,
                                               const nlohmann::json& body) {
  std::string normalized;
  for (const char c : method) {
    if (c != ' ' && c != '\t') {
      normalized.push_back(static_cast<char>(
          c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c));
    }
  }
  std::string target = path;
  while (!target.empty() && (target.front() == ' ' || target.front() == '\t')) {
    target.erase(target.begin());
  }
  while (!target.empty() && (target.back() == ' ' || target.back() == '\t')) {
    target.pop_back();
  }
  if (target.empty()) {
    return Result<nlohmann::json>::Err({0, "invalid_path", "路径不能为空"});
  }
  target = PathFor(target);
  if (!target.empty() && target.front() != '/') {
    target.insert(target.begin(), '/');
  }

  if (normalized == "get") return GetJson(target);
  if (normalized == "post") return PostJson(target, body);
  if (normalized == "patch") return PatchJson(target, body);
  if (normalized == "delete") return DeleteJson(target);
  return Result<nlohmann::json>::Err(
      {0, "invalid_method", "仅支持 GET / POST / PATCH / DELETE"});
}

Result<ForumAuth> ForumClient::Login(const std::string& identification,
                                     const std::string& password) {
  nlohmann::json body = {
      {"identification", identification},
      {"password", password},
      {"remember", true},
  };
  auto r = PostJson("/api/token", body);
  if (!r.ok) return Result<ForumAuth>::Err(r.error);
  try {
    return Result<ForumAuth>::Ok(ParseForumAuth(r.value));
  } catch (const std::exception& e) {
    return Result<ForumAuth>::Err({0, "parse_error", e.what()});
  }
}

}  // namespace spark::forum_ext
