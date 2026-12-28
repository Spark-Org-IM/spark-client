#pragma once

#include <string>

namespace spark {

struct Options {
  std::string baseUrl;   // manual main-server override (--base-url)
  std::string syncUrl;   // service-source document
  std::string statusUrl; // manual status-server override
  std::string forumUrl;  // manual Flarum forum override
  std::string language;
  std::string configPath;
  std::string ui;         // auto / tui / gtk (--ui)
  // Hidden UnifiedPush helper entry points (spark-client dispatcher).
  bool unifiedPushBg = false;
  std::string unifiedPushRelay;
  std::string unifiedPushClick;
  std::string unifiedPushOpen;
  bool insecure = false;
  bool noSync = false;
  bool showHelp = false;
  bool showVersion = false;
};

Options ParseOptions(int argc, char** argv);
std::string Usage(const std::string& lang = {});

}  // namespace spark
