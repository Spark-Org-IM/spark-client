#pragma once

#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "forum/models.h"
#include "plugin/sdk.h"

namespace spark::forum_ext {

// Minimal error type for the extension. The host owns the transport and the
// forum token; this class only shapes paths and JSON:API bodies.
struct ForumError {
  int status = 0;
  std::string code;
  std::string message;
};

template <class T>
struct Result {
  bool ok = false;
  T value{};
  ForumError error{};

  static Result Ok(T v) {
    Result r;
    r.ok = true;
    r.value = std::move(v);
    return r;
  }
  static Result Err(ForumError e) {
    Result r;
    r.ok = false;
    r.error = std::move(e);
    return r;
  }
};

// Reduces a configured forum URL ("https://forum.example/sub") to its origin,
// which is what user-facing links are built from. Returns an empty string when
// the URL cannot be parsed.
std::string OriginFromUrl(const std::string& baseUrl);

// Read-only Flarum client plus the username/password token exchange.
//
// Every request goes through `Host::Request("forum", ...)`, so the user's
// forum token never enters the extension: the host resolves the base URL from
// the configuration and adds the `Authorization: Token ...` header.
class ForumClient {
 public:
  explicit ForumClient(const plugin::Host& host) : host_(host) {}

  // First page when `next` is empty; otherwise follows links.next.
  Result<ForumPage> Discussions(int limit = 20, const std::string& next = {});
  Result<ForumThread> Discussion(const std::string& id);
  Result<ForumUser> User(const std::string& id);
  Result<std::vector<ForumTag>> Tags();
  Result<ForumAuth> Login(const std::string& identification,
                          const std::string& password);

  // Moderation: attributes may contain isSticky / isLocked / isHidden / title.
  Result<nlohmann::json> UpdateDiscussion(const std::string& id,
                                          const nlohmann::json& attributes);
  Result<nlohmann::json> DeleteDiscussion(const std::string& id);
  Result<nlohmann::json> SetDiscussionTags(
      const std::string& id, const std::vector<std::string>& tagIds);
  Result<nlohmann::json> Reply(const std::string& discussionId,
                               const std::string& content);
  Result<nlohmann::json> CreateDiscussion(
      const std::string& title, const std::string& content,
      const std::vector<std::string>& tagIds);

  // Generic escape hatch for the API console: `/api/...` or an absolute URL
  // pointing at the forum origin.
  Result<nlohmann::json> RawRequest(const std::string& method,
                                    const std::string& path,
                                    const nlohmann::json& body);

  // Public origin of the forum, used to build user-facing links. Read it
  // once from the host settings, which carry the non-secret "forum" URL.
  void SetOrigin(std::string origin) { origin_ = std::move(origin); }
  std::string Origin() const { return origin_; }

 private:
  using Query = std::vector<std::pair<std::string, std::string>>;

  Result<nlohmann::json> GetJson(const std::string& path,
                                 const Query& query = {});
  Result<nlohmann::json> PostJson(const std::string& path,
                                  const nlohmann::json& body);
  Result<nlohmann::json> PatchJson(const std::string& path,
                                   const nlohmann::json& body);
  Result<nlohmann::json> DeleteJson(const std::string& path);
  Result<nlohmann::json> Send(const std::string& method,
                              const std::string& target,
                              const Query& query,
                              const nlohmann::json& body);

  std::string PathFor(const std::string& next) const;

  const plugin::Host& host_;
  // Scheme, host and optional port of the forum, parsed from the host
  // settings so links can be built without another round trip.
  std::string origin_;
};

}  // namespace spark::forum_ext
