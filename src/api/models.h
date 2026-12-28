#pragma once

#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "i18n.h"

namespace spark {

struct SiteInfo {
  std::string name;
  std::string apiVersion;
  std::string defaultLanguage;
  std::vector<std::string> languages;
};

// Formats the `date` field of a news item using its declared accuracy, e.g.
// {"start": "2026-09-25 00:00:00", "accuracy": "day"} -> "2026-09-25".
std::string FormatDateField(const nlohmann::json& object);

struct DeviceCode {
  std::string deviceCode;
  std::string userCode;
  std::string verificationUri;
  std::string verificationUriComplete;
  int expiresIn = 600;
  int interval = 5;
  std::vector<std::string> scopes;
};

struct DeviceToken {
  std::string plaintext;
  nlohmann::json token;
};

struct ApiError {
  int status = 0;
  std::string code;
  std::string message;

  std::string ToString() const {
    std::string out;
    if (status > 0) out += "HTTP " + std::to_string(status) + ": ";
    if (!code.empty()) out += code;
    if (!message.empty()) {
      if (!code.empty()) out += " — ";
      out += message;
    }
    if (out.empty()) out = Tr("未知错误", "Unknown error");
    return out;
  }
};

template <class T>
struct Result {
  bool ok = false;
  T value{};
  ApiError error{};

  static Result Ok(T v) {
    Result r;
    r.ok = true;
    r.value = std::move(v);
    return r;
  }
  static Result Err(ApiError e) {
    Result r;
    r.ok = false;
    r.error = std::move(e);
    return r;
  }
};

// Parsers (throw nlohmann::json exceptions only on structurally invalid input;
// callers wrap them).
SiteInfo ParseSite(const nlohmann::json& j);
DeviceCode ParseDeviceCode(const nlohmann::json& j);
DeviceToken ParseDeviceToken(const nlohmann::json& j);

}  // namespace spark
