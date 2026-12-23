#pragma once

#include <optional>
#include <string>
#include <vector>

namespace spark {

// A browser sign-in / sudo elevation waiting for approval (server 0.18+).
struct PushApproval {
  long long id = 0;
  std::string kind;  // "login" / "sudo" / anything else => generic
  std::string detail;
  std::string ip;
  std::string userAgent;
  int expiresIn = 0;
  std::string createdAt;

  bool IsLogin() const { return kind == "login"; }
};

// One UnifiedPush message, already validated for display.
struct PushPayload {
  std::string id;    // stable de-duplication key
  std::string event; // notice.publish / push.test / forum.* / approval.request
  std::string title;
  std::string body;
  std::string level = "info"; // info / success / warn / danger
  std::string link;           // only http(s) URLs survive parsing
  std::string sentAt;
  std::optional<PushApproval> approval;
};

// Parses one UnifiedPush message body. Accepts, in order:
//   1. the site's {event, notice} / {event: approval.request, approval} JSON;
//   2. an ntfy-style {title, message | body, click, level} object;
//   3. plain text (for example a distributor test message).
// Returns null when there is nothing worth showing.
std::optional<PushPayload> ParsePushPayload(const std::string& raw,
                                            const std::string& language);

// Only http(s) URLs are accepted; anything else becomes an empty string.
std::string SafePushLink(const std::string& raw);

// "success" / "warn" / "danger", defaulting to "info".
std::string NormalizePushLevel(const std::string& raw);

// Returns true when `id` was not in the de-duplication ring yet, and appends
// it there (keeping the newest `limit` entries). Duplicate returns false.
bool RememberPushMessage(std::string& id, std::vector<std::string>& seen,
                         std::size_t limit = 100);

// Item id for the home extension's notification centre ("notice:<id>"),
// derived from a notice.publish payload. Empty when the message has no real
// notice id (a distributor test or plain-text message).
std::string PushNoticeItemId(const PushPayload& payload);

// Serialises a parsed message for helper processes (notification relay and
// click handler) so they need no access to the account config.
std::string PushPayloadToJson(const PushPayload& payload);

// Parses the descriptor produced by PushPayloadToJson().
std::optional<PushPayload> PushPayloadFromJson(const std::string& raw);

// Normalises the 2-hex-digit consent code shown by the browser (trims
// whitespace, uppercases). Returns an empty string when invalid.
std::string NormalizePushApprovalCode(const std::string& raw);

}  // namespace spark
