#include "api/models.h"

#include "util.h"

namespace spark {

std::string FormatDateField(const nlohmann::json& object) {
  if (!object.is_object() || !object.contains("date")) return {};
  const auto& date = object.at("date");
  if (date.is_string()) return date.get<std::string>();
  if (date.is_object()) {
    return FormatDateByAccuracy(date.value("start", std::string{}),
                                date.value("accuracy", std::string{}));
  }
  return {};
}

SiteInfo ParseSite(const nlohmann::json& j) {
  SiteInfo site;
  site.name = j.value("name", "");
  site.apiVersion = j.value("apiVersion", "");
  site.defaultLanguage = j.value("defaultLanguage", "zh-cn");
  if (j.contains("languages") && j.at("languages").is_array()) {
    for (const auto& lang : j.at("languages")) {
      if (lang.is_string()) site.languages.push_back(lang.get<std::string>());
    }
  }
  if (site.languages.empty()) site.languages.push_back(site.defaultLanguage);
  return site;
}

DeviceCode ParseDeviceCode(const nlohmann::json& j) {
  DeviceCode code;
  code.deviceCode = j.value("device_code", "");
  code.userCode = j.value("user_code", "");
  code.verificationUri = j.value("verification_uri", "");
  code.verificationUriComplete = j.value("verification_uri_complete", "");
  code.expiresIn = j.value("expires_in", 600);
  code.interval = j.value("interval", 5);
  if (j.contains("scopes") && j.at("scopes").is_array()) {
    for (const auto& s : j.at("scopes")) {
      if (s.is_string()) code.scopes.push_back(s.get<std::string>());
    }
  }
  return code;
}

DeviceToken ParseDeviceToken(const nlohmann::json& j) {
  DeviceToken token;
  token.plaintext = j.value("plaintext", "");
  if (j.contains("token")) token.token = j.at("token");
  return token;
}

}  // namespace spark
