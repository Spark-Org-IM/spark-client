#include <unistd.h>

#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>

#include "api/client.h"
#include "config.h"
#include "plugin/host.h"
#include "plugin/sdk.h"

namespace {

int Fail(const char* message) {
  std::fprintf(stderr, "plugin test failed: %s\n", message);
  return 1;
}

struct TempDir {
  std::filesystem::path path;

  TempDir() {
    path = std::filesystem::temp_directory_path() /
           ("spark-plugin-test-" + std::to_string(::getpid()));
    std::error_code error;
    std::filesystem::remove_all(path, error);
    std::filesystem::create_directories(path, error);
  }

  ~TempDir() {
    std::error_code error;
    std::filesystem::remove_all(path, error);
  }
};

// Minimal host context for exercising the SDK's struct_size probes without
// loading a real shared object.
struct FakeHost {
  int notifyCalls = 0;
  std::string lastMessage;
  int loginCalls = 0;
  std::string lastCredentials;
  std::string settings = "{\"values\":{}}";
};

char* Dup(const std::string& value) {
  char* out = static_cast<char*>(std::malloc(value.size() + 1));
  if (out == nullptr) return nullptr;
  std::memcpy(out, value.c_str(), value.size() + 1);
  return out;
}

void FakeNotify(void* userdata, int level, const char* message) {
  auto* self = static_cast<FakeHost*>(userdata);
  ++self->notifyCalls;
  self->lastMessage = message == nullptr ? "" : message;
  (void)level;
}

char* FakeAuthStatus(void*) {
  return Dup(R"({"authenticated":true,"service":"forum"})");
}

char* FakeAuthLogin(void* userdata, const char* credentials) {
  auto* self = static_cast<FakeHost*>(userdata);
  ++self->loginCalls;
  self->lastCredentials = credentials == nullptr ? "" : credentials;
  return Dup(R"({"ok":true})");
}

char* FakeAuthLogout(void*) { return Dup(R"({"ok":true})"); }

char* FakePluginSettings(void* userdata) {
  auto* self = static_cast<FakeHost*>(userdata);
  return Dup(self->settings);
}

char* FakePluginSettingsSave(void* userdata, const char* values) {
  auto* self = static_cast<FakeHost*>(userdata);
  self->settings = values == nullptr ? "{}" : values;
  return Dup(self->settings);
}

}  // namespace

// The host only loads plugins; this test therefore never assumes that one was
// built together with it. Real plugin modules are tested in their own project.
int main() {
  spark::Config config;
  config.token.plaintext = "secret-account-token";
  config.forum.token = "secret-forum-token";

  spark::ApiClient api(config.EffectiveMain(), false, config.token.plaintext);
  spark::PluginHost host(&api, &config);

  // A missing or empty directory is a normal installation without plugins.
  if (host.LoadDirectory("/nonexistent/spark-plugin-directory") != 0) {
    return Fail("a missing plugin directory must not load anything");
  }
  if (!host.Plugins().empty() || !host.Actions().empty()) {
    return Fail("missing plugin directory produced entries");
  }

  // Broken modules are skipped instead of aborting startup.
  {
    const TempDir tmp;
    {
      std::ofstream broken(tmp.path / "broken.so");
      broken << "this is not a shared object";
    }
    {
      std::ofstream ignored(tmp.path / "readme.txt");
      ignored << "not a plugin";
    }
    if (host.LoadDirectory(tmp.path.string()) != 0) {
      return Fail("a broken plugin was loaded");
    }
    if (!host.Plugins().empty()) {
      return Fail("a broken plugin was registered");
    }
  }

  // Credentials must never be part of the settings handed to a plugin.
  const std::string settings = spark::SanitizedSettings(config).dump();
  if (settings.find("secret") != std::string::npos ||
      settings.find("token") != std::string::npos) {
    return Fail("sanitized settings leaked credentials");
  }

  // Action scopes gate the UI. An empty token scope list means the token
  // predates scope storage, so the server makes the final decision.
  {
    spark::PluginAction action;
    action.scopes = {"news.edit"};
    const std::vector<std::string> none;
    const std::vector<std::string> wildcard = {"*"};
    const std::vector<std::string> allowed = {"news.edit", "profile.read"};
    const std::vector<std::string> denied = {"news.read"};
    if (!spark::PluginScopesAllow(action, none)) {
      return Fail("empty token scopes must not hide actions");
    }
    if (!spark::PluginScopesAllow(action, wildcard)) {
      return Fail("wildcard token scope must allow actions");
    }
    if (!spark::PluginScopesAllow(action, allowed)) {
      return Fail("matching token scope must allow actions");
    }
    if (spark::PluginScopesAllow(action, denied)) {
      return Fail("missing token scope must hide actions");
    }
  }

  // The SDK only calls the extension-surface callbacks a host actually has.
  // An ABI 2 host that predates them ends at `request`; newer plugin code
  // must degrade to a no-op instead of calling past struct_size.
  {
    FakeHost fake;
    spark_host_api legacy{};
    legacy.struct_size =
        offsetof(spark_host_api, notify);
    legacy.abi_version = SPARK_PLUGIN_ABI_VERSION;
    legacy.userdata = &fake;
    spark::plugin::Host sdk(&legacy);
    sdk.Notify(1, "hello");
    if (fake.notifyCalls != 0) {
      return Fail("notify must be skipped on a host without it");
    }
    if (!sdk.PluginSettings().empty() ||
        !sdk.SavePluginSettings("{}").empty()) {
      return Fail("plugin settings must be empty on a host without them");
    }
    if (!sdk.AuthStatus().empty() || !sdk.AuthLogout().empty()) {
      return Fail("auth callbacks must be empty on a host without them");
    }
  }
  {
    FakeHost fake;
    spark_host_api full{};
    full.struct_size = sizeof(spark_host_api);
    full.abi_version = SPARK_PLUGIN_ABI_VERSION;
    full.userdata = &fake;
    full.notify = &FakeNotify;
    full.auth_status = &FakeAuthStatus;
    full.auth_login = &FakeAuthLogin;
    full.auth_logout = &FakeAuthLogout;
    full.plugin_settings = &FakePluginSettings;
    full.plugin_settings_save = &FakePluginSettingsSave;
    spark::plugin::Host sdk(&full);

    sdk.Notify(2, "boom");
    if (fake.notifyCalls != 1 || fake.lastMessage != "boom") {
      return Fail("notify was not forwarded to the host");
    }
    if (sdk.AuthStatus().find("forum") == std::string::npos) {
      return Fail("auth status was not forwarded to the host");
    }
    if (sdk.AuthLogin(R"({"username":"u"})") != R"({"ok":true})" ||
        fake.loginCalls != 1 ||
        fake.lastCredentials != R"({"username":"u"})") {
      return Fail("auth login was not forwarded to the host");
    }
    if (sdk.AuthLogout() != R"({"ok":true})") {
      return Fail("auth logout was not forwarded to the host");
    }
    if (sdk.PluginSettings().find("values") == std::string::npos) {
      return Fail("plugin settings were not forwarded to the host");
    }
    if (sdk.SavePluginSettings(R"({"page_size":"30"})") !=
            R"({"page_size":"30"})" ||
        fake.settings != R"({"page_size":"30"})") {
      return Fail("plugin settings save was not forwarded to the host");
    }
  }

  // $SPARK_PLUGIN_PATH is a path list; duplicates must collapse.
  setenv("SPARK_PLUGIN_PATH", "/tmp/spark-a:/tmp/spark-a:/tmp/spark-b", 1);
  const auto paths = spark::PluginSearchPaths();
  if (paths.size() < 2 || paths[0] != "/tmp/spark-a" ||
      paths[1] != "/tmp/spark-b") {
    return Fail("SPARK_PLUGIN_PATH was not parsed correctly");
  }

  std::printf("plugin tests passed\n");
  return 0;
}
