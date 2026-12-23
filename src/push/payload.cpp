#include "push/payload.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "util.h"

namespace spark {
namespace {

constexpr std::size_t kMaxBody = 2000;

const char* const kAllowedEvents[] = {
    "notice.publish", "push.test", "forum.flag", "forum.approval",
    "approval.request"};

bool EventAllowed(const std::string& event) {
  for (const char* allowed : kAllowedEvents) {
    if (event == allowed) return true;
  }
  return false;
}

std::string FallbackId(const std::string& text) {
  // FNV-1a: stable across runs, unlike std::hash.
  std::uint64_t hash = 1469598103934665603ULL;
  for (const unsigned char c : text) {
    hash ^= c;
    hash *= 1099511628211ULL;
  }
  static const char* kHex = "0123456789abcdef";
  std::string out = "h";
  for (int shift = 60; shift >= 0; shift -= 4) {
    out.push_back(kHex[(hash >> shift) & 0xF]);
  }
  return out;
}

std::string JsonString(const nlohmann::json& object, const char* key) {
  if (!object.is_object() || !object.contains(key)) return {};
  const nlohmann::json& value = object.at(key);
  if (value.is_string()) return value.get<std::string>();
  if (value.is_number_integer()) return std::to_string(value.get<long long>());
  return {};
}

long long JsonInt64(const nlohmann::json& object, const char* key,
                    long long fallback = 0) {
  if (!object.is_object() || !object.contains(key)) return fallback;
  const nlohmann::json& value = object.at(key);
  if (value.is_number_integer()) return value.get<long long>();
  if (value.is_number_unsigned()) {
    return static_cast<long long>(value.get<unsigned long long>());
  }
  if (value.is_string()) {
    try {
      return std::stoll(value.get<std::string>());
    } catch (...) {
      return fallback;
    }
  }
  return fallback;
}

std::string NormalizedLanguage(const std::string& language) {
  const std::string lower = ToLower(Trim(language));
  if (lower.rfind("zh", 0) == 0 || lower == "cn" || lower == "chinese") {
    return "zh";
  }
  return "en";
}

// Picks a localized field: a plain string, or a language map preferring the
// UI language and falling back to any non-empty translation.
std::string Localized(const nlohmann::json* value, const std::string& language) {
  if (value == nullptr || value->is_null()) return {};
  if (value->is_string()) return value->get<std::string>();
  if (!value->is_object()) return {};
  const std::vector<std::string> candidates =
      language == "zh"
          ? std::vector<std::string>{"zh", "zh-cn", "zh-hans", "zh_cn", "en",
                                     "en-us"}
          : std::vector<std::string>{"en", "en-us", "en_us", "zh", "zh-cn",
                                     "zh-hans"};
  for (const std::string& key : candidates) {
    if (!value->contains(key)) continue;
    const auto& candidate = value->at(key);
    if (candidate.is_string()) {
      const std::string text = candidate.get<std::string>();
      if (!Trim(text).empty()) return text;
    }
  }
  for (const auto& [key, candidate] : value->items()) {
    (void)key;
    if (candidate.is_string()) {
      const std::string text = candidate.get<std::string>();
      if (!Trim(text).empty()) return text;
    }
  }
  return {};
}

std::string LocalizedField(const nlohmann::json& object, const char* key,
                           const std::string& language) {
  if (!object.is_object() || !object.contains(key)) return {};
  return Localized(&object.at(key), language);
}

}  // namespace

std::string SafePushLink(const std::string& raw) {
  const std::string link = Trim(raw);
  const std::string lower = ToLower(link);
  if (lower.rfind("https://", 0) == 0 || lower.rfind("http://", 0) == 0) {
    return link;
  }
  return {};
}

std::string NormalizePushLevel(const std::string& raw) {
  const std::string lower = ToLower(Trim(raw));
  if (lower == "success" || lower == "warn" || lower == "danger") {
    return lower;
  }
  return "info";
}

bool RememberPushMessage(std::string& id, std::vector<std::string>& seen,
                         std::size_t limit) {
  if (id.empty()) return false;
  if (std::find(seen.begin(), seen.end(), id) != seen.end()) return false;
  seen.push_back(id);
  if (seen.size() > limit) {
    seen.erase(seen.begin(), seen.begin() +
                               static_cast<std::ptrdiff_t>(seen.size() - limit));
  }
  return true;
}

std::optional<PushPayload> ParsePushPayload(const std::string& raw,
                                            const std::string& language) {
  const std::string text = Trim(raw);
  if (text.empty()) return std::nullopt;
  const std::string lang = NormalizedLanguage(language);

  const nlohmann::json json =
      nlohmann::json::parse(text, nullptr, /*allow_exceptions=*/false);
  if (json.is_discarded() || !json.is_object()) {
    // Plain text: show it as-is, with a generic title.
    PushPayload payload;
    payload.id = FallbackId(text);
    payload.event = "text";
    payload.title = "Spark ORG";
    payload.body = text.substr(0, kMaxBody);
    payload.level = "info";
    return payload;
  }

  // Phone approval: {"event":"approval.request","approval":{...}}.
  if (json.value("event", std::string{}) == "approval.request" &&
      json.contains("approval") && json.at("approval").is_object()) {
    const nlohmann::json& approval = json.at("approval");
    PushApproval parsed;
    parsed.id = JsonInt64(approval, "id");
    parsed.kind = Trim(JsonString(approval, "kind"));
    parsed.detail = Trim(JsonString(approval, "detail"));
    parsed.ip = Trim(JsonString(approval, "ip"));
    parsed.userAgent = Trim(JsonString(approval, "userAgent"));
    parsed.expiresIn = static_cast<int>(JsonInt64(approval, "expiresIn"));
    parsed.createdAt = Trim(JsonString(approval, "createdAt"));
    if (parsed.detail.size() > kMaxBody) parsed.detail.resize(kMaxBody);
    // A request without an id, with no validity left, or with nothing to
    // identify it is useless and dropped instead of shown as a dead banner.
    if (parsed.id <= 0 || parsed.expiresIn <= 0 ||
        (parsed.detail.empty() && parsed.ip.empty())) {
      return std::nullopt;
    }
    PushPayload payload;
    payload.id = "a" + std::to_string(parsed.id);
    payload.event = "approval.request";
    payload.title = "Spark ORG";
    payload.body = parsed.detail;
    payload.level = "warn";
    payload.sentAt = Trim(JsonString(json, "sentAt"));
    payload.approval = std::move(parsed);
    return payload;
  }

  if (json.contains("notice") && json.at("notice").is_object()) {
    const nlohmann::json& notice = json.at("notice");
    std::string event = Trim(JsonString(json, "event"));
    if (event.empty()) event = "notice.publish";
    if (!EventAllowed(event)) return std::nullopt;
    std::string title = LocalizedField(notice, "titleI18n", lang);
    if (Trim(title).empty()) title = LocalizedField(notice, "title", lang);
    std::string body = LocalizedField(notice, "bodyI18n", lang);
    if (Trim(body).empty()) body = LocalizedField(notice, "body", lang);
    const long long noticeId = JsonInt64(notice, "id");
    PushPayload payload;
    payload.id =
        noticeId > 0 ? "n" + std::to_string(noticeId) : FallbackId(text);
    payload.event = event;
    payload.title = Trim(title).empty() ? "Spark ORG" : title;
    payload.body = body.substr(0, kMaxBody);
    payload.level = NormalizePushLevel(JsonString(notice, "level"));
    payload.link = SafePushLink(JsonString(notice, "link"));
    payload.sentAt = Trim(JsonString(json, "sentAt"));
    if (Trim(title).empty() && Trim(body).empty()) return std::nullopt;
    return payload;
  }

  // ntfy-style object: {"title": "...", "message": "..."}.
  std::string ntfyTitle = JsonString(json, "title");
  std::string ntfyBody = JsonString(json, "message");
  if (Trim(ntfyBody).empty()) ntfyBody = JsonString(json, "body");
  if (!Trim(ntfyTitle).empty() || !Trim(ntfyBody).empty()) {
    PushPayload payload;
    const std::string explicitId = Trim(JsonString(json, "id"));
    payload.id = explicitId.empty() ? FallbackId(text) : explicitId;
    payload.event = "notice.publish";
    payload.title = Trim(ntfyTitle).empty() ? "Spark ORG" : ntfyTitle;
    payload.body = ntfyBody.substr(0, kMaxBody);
    payload.level = NormalizePushLevel(JsonString(json, "level"));
    payload.link = SafePushLink(JsonString(json, "click"));
    return payload;
  }

  return std::nullopt;
}

std::string PushNoticeItemId(const PushPayload& payload) {
  if (payload.event == "approval.request" || payload.id.empty()) return {};
  std::string id = payload.id;
  if (id.size() > 1 && id.front() == 'n' &&
      std::all_of(id.begin() + 1, id.end(),
                  [](unsigned char c) { return std::isdigit(c) != 0; })) {
    id = id.substr(1);
  }
  if (!std::all_of(id.begin(), id.end(),
                   [](unsigned char c) { return std::isdigit(c) != 0; })) {
    return {};
  }
  return "notice:" + id;
}

std::string PushPayloadToJson(const PushPayload& payload) {
  nlohmann::json out = nlohmann::json::object();
  out["id"] = payload.id;
  out["event"] = payload.event;
  out["title"] = payload.title;
  out["body"] = payload.body;
  out["level"] = payload.level;
  out["link"] = payload.link;
  out["sentAt"] = payload.sentAt;
  if (payload.approval) {
    const PushApproval& approval = *payload.approval;
    out["type"] = "approval";
    out["approval"] = {
        {"id", approval.id},           {"kind", approval.kind},
        {"detail", approval.detail},   {"ip", approval.ip},
        {"userAgent", approval.userAgent},
        {"expiresIn", approval.expiresIn},
        {"createdAt", approval.createdAt},
    };
  } else if (!PushNoticeItemId(payload).empty()) {
    out["type"] = "notice";
  } else if (!payload.link.empty()) {
    out["type"] = "link";
  } else {
    out["type"] = "notice";
  }
  return out.dump();
}

std::optional<PushPayload> PushPayloadFromJson(const std::string& raw) {
  const nlohmann::json json =
      nlohmann::json::parse(raw, nullptr, /*allow_exceptions=*/false);
  if (json.is_discarded() || !json.is_object()) return std::nullopt;
  PushPayload payload;
  payload.id = JsonString(json, "id");
  payload.event = JsonString(json, "event");
  payload.title = JsonString(json, "title");
  if (payload.title.empty()) payload.title = "Spark ORG";
  payload.body = JsonString(json, "body").substr(0, kMaxBody);
  payload.level = NormalizePushLevel(JsonString(json, "level"));
  payload.link = SafePushLink(JsonString(json, "link"));
  payload.sentAt = JsonString(json, "sentAt");
  if (json.contains("approval") && json.at("approval").is_object()) {
    const nlohmann::json& approval = json.at("approval");
    PushApproval parsed;
    parsed.id = JsonInt64(approval, "id");
    parsed.kind = Trim(JsonString(approval, "kind"));
    parsed.detail = Trim(JsonString(approval, "detail"));
    parsed.ip = Trim(JsonString(approval, "ip"));
    parsed.userAgent = Trim(JsonString(approval, "userAgent"));
    parsed.expiresIn = static_cast<int>(JsonInt64(approval, "expiresIn"));
    parsed.createdAt = Trim(JsonString(approval, "createdAt"));
    if (parsed.id <= 0) return std::nullopt;
    payload.event = "approval.request";
    payload.approval = std::move(parsed);
  }
  if (payload.body.empty() && payload.title.empty()) return std::nullopt;
  return payload;
}

std::string NormalizePushApprovalCode(const std::string& raw) {
  std::string out;
  for (const unsigned char c : raw) {
    if (std::isspace(c)) continue;
    char ch = static_cast<char>(c);
    if (ch >= 'a' && ch <= 'z') ch = static_cast<char>(ch - 'a' + 'A');
    out.push_back(ch);
  }
  if (out.size() != 2) return {};
  for (const char c : out) {
    const bool digit = c >= '0' && c <= '9';
    const bool hex = c >= 'A' && c <= 'F';
    if (!digit && !hex) return {};
  }
  return out;
}

}  // namespace spark
