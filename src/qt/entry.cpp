#include <QApplication>
#include <QTimer>

#include <iostream>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "config.h"
#include "i18n.h"
#include "options.h"
#include "qt/application.h"
#include "util.h"

#ifdef _WIN32
#include <windows.h>
#endif

// On Windows the frontend is built as lib/sparkqt.dll so the launcher at the
// archive root can point the DLL loader at lib/ before Qt is loaded (native
// imports are resolved before main(), and Qt cannot be delay-loaded because of
// its data imports). Everywhere else this file provides plain main().
#if defined(_WIN32) && defined(SPARK_QT_BUILD_DLL)
#define SPARK_QT_API __declspec(dllexport)
#else
#define SPARK_QT_API
#endif

namespace spark::qt {
namespace {

bool ApplyUrl(const std::string& raw, std::optional<std::string>& target,
              std::string& error) {
  const auto normalized = NormalizeUrl(raw);
  if (!normalized) {
    error = Tr("无效地址: ", "Invalid address: ") + raw;
    return false;
  }
  target = *normalized;
  return true;
}

bool ApplyOptions(const Options& opts, Config& config, std::string& error) {
  if (!opts.language.empty()) config.language = opts.language;
  SetTranslationLanguage(config.language);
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
    const auto sync = NormalizeUrl(opts.syncUrl);
    if (!sync) {
      error = Tr("无效的服务源地址: ", "Invalid service-source URL: ") +
              opts.syncUrl;
      return false;
    }
    config.instance.syncUrl = *sync;
  }
  if (opts.insecure) config.insecure = true;
  return true;
}

#ifdef _WIN32
// When the DLL is loaded directly (for example by a debugger) the launcher has
// not run yet. Point the loader at <exe>/lib so Qt and its plugins resolve.
void PointLoaderAtLibDir() {
  wchar_t buffer[MAX_PATH];
  const DWORD length = GetModuleFileNameW(nullptr, buffer, MAX_PATH);
  if (length == 0 || length >= MAX_PATH) return;
  const std::wstring path(buffer, length);
  const std::wstring::size_type slash = path.find_last_of(L"\\/");
  if (slash == std::wstring::npos) return;
  const std::wstring dir = path.substr(0, slash + 1) + L"lib";
  if (GetFileAttributesW(dir.c_str()) != INVALID_FILE_ATTRIBUTES) {
    SetDllDirectoryW(dir.c_str());
  }
}
#endif

}  // namespace

int Run(int argc, char** argv) {
  // Hidden CI check: build the window, then quit. It proves the launcher, the
  // frontend DLL, the Qt platform plugin and the window code all work. The
  // flag is stripped before ParseOptions(), which rejects unknown arguments.
  bool selftest = false;
  std::vector<char*> args;
  args.reserve(static_cast<std::size_t>(argc) + 1);
  for (int i = 0; i < argc; ++i) {
    if (std::string(argv[i]) == "--selftest") {
      selftest = true;
      continue;
    }
    args.push_back(argv[i]);
  }
  args.push_back(nullptr);
  int filtered_argc = static_cast<int>(args.size()) - 1;

  Options opts = ParseOptions(filtered_argc, args.data());
  if (opts.showHelp) {
    std::cout << Usage(opts.language);
    return 0;
  }
  if (opts.showVersion) {
    std::cout << "spark-qt " SPARK_TUI_VERSION "\n";
    return 0;
  }

  const std::string config_path =
      opts.configPath.empty() ? DefaultConfigPath() : opts.configPath;
  Config config = Config::Load(config_path);
  std::string error;
  if (!ApplyOptions(opts, config, error)) {
    std::cerr << error << "\n";
    return 2;
  }

#ifdef _WIN32
  PointLoaderAtLibDir();
#endif

  QApplication app(filtered_argc, args.data());
  app.setApplicationName("Spark ORG");
  app.setApplicationVersion(SPARK_TUI_VERSION);
  app.setApplicationDisplayName("Spark ORG");
  app.setDesktopFileName("spark-qt");

  Application application(std::move(config), !opts.noSync,
                          opts.unifiedPushOpen);
  application.Activate();
  if (selftest) QTimer::singleShot(1500, &app, &QCoreApplication::quit);
  return app.exec();
}

}  // namespace spark::qt

extern "C" SPARK_QT_API int SparkQtMain(int argc, char** argv) {
  return spark::qt::Run(argc, argv);
}

#ifdef SPARK_QT_STANDALONE
int main(int argc, char** argv) { return spark::qt::Run(argc, argv); }
#endif
