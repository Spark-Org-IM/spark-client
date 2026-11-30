#include <QApplication>
#include <QString>

#ifdef _WIN32
#include <windows.h>
#endif

#include <iostream>
#include <optional>
#include <string>
#include <utility>

#include "config.h"
#include "options.h"
#include "qt/application.h"
#include "util.h"

namespace {

bool ApplyUrl(const std::string& raw, std::optional<std::string>& target,
              std::string& error) {
  const auto normalized = spark::NormalizeUrl(raw);
  if (!normalized) {
    error = "无效地址: " + raw;
    return false;
  }
  target = *normalized;
  return true;
}

bool ApplyOptions(const spark::Options& opts, spark::Config& config,
                  std::string& error) {
  if (!opts.baseUrl.empty() &&
      !ApplyUrl(opts.baseUrl, config.instance.mainOverride, error)) {
    return false;
  }
  if (!opts.statusUrl.empty() &&
      !ApplyUrl(opts.statusUrl, config.instance.statusOverride, error)) {
    return false;
  }
  if (!opts.forumUrl.empty() &&
      !ApplyUrl(opts.forumUrl, config.instance.forumOverride, error)) {
    return false;
  }
  if (!opts.syncUrl.empty()) {
    const auto sync = spark::NormalizeUrl(opts.syncUrl);
    if (!sync) {
      error = "无效同步源地址: " + opts.syncUrl;
      return false;
    }
    config.instance.syncUrl = *sync;
  }
  if (!opts.language.empty()) config.language = opts.language;
  if (opts.insecure) config.insecure = true;
  return true;
}

#ifdef _WIN32
// The release archive keeps Qt in <exe>/lib instead of next to the exe.
// The Qt DLLs are delay-loaded (CMake /DELAYLOAD), so pointing the loader at
// that directory before the first Qt call makes the DLLs and their runtime
// dependencies resolve from lib/. Qt's own plugins come from qt.conf
// (Plugins=lib/plugins).
void PointLoaderAtLibDir() {
  wchar_t buffer[MAX_PATH];
  const DWORD length = GetModuleFileNameW(nullptr, buffer, MAX_PATH);
  if (length == 0 || length >= MAX_PATH) return;
  std::wstring path(buffer, length);
  const std::wstring::size_type slash = path.find_last_of(L"\\/");
  if (slash == std::wstring::npos) return;
  const std::wstring dir = path.substr(0, slash + 1) + L"lib";
  if (GetFileAttributesW(dir.c_str()) != INVALID_FILE_ATTRIBUTES) {
    SetDllDirectoryW(dir.c_str());
  }
}
#endif

}  // namespace

int main(int argc, char** argv) {
  spark::Options opts = spark::ParseOptions(argc, argv);
  if (opts.showHelp) {
    std::cout << spark::Usage();
    return 0;
  }
  if (opts.showVersion) {
    std::cout << "spark-qt " SPARK_TUI_VERSION "\n";
    return 0;
  }

  const std::string config_path =
      opts.configPath.empty() ? spark::DefaultConfigPath() : opts.configPath;
  spark::Config config = spark::Config::Load(config_path);
  std::string error;
  if (!ApplyOptions(opts, config, error)) {
    std::cerr << error << "\n";
    return 2;
  }

#ifdef _WIN32
  PointLoaderAtLibDir();
#endif

  QApplication app(argc, argv);
  app.setApplicationName("Spark ORG");
  app.setApplicationVersion(SPARK_TUI_VERSION);
  app.setApplicationDisplayName("Spark ORG");
  app.setDesktopFileName("spark-qt");

  spark::qt::Application application(std::move(config));
  application.Activate();
  return app.exec();
}
