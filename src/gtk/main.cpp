#include <adwaita.h>
#include <gio/gio.h>
#include <gtk/gtk.h>

#include <iostream>
#include <optional>
#include <string>
#include <utility>

#include "config.h"
#include "i18n.h"
#include "gtk/application.h"
#include "options.h"
#include "util.h"

namespace {

bool ApplyUrl(const std::string& raw, std::optional<std::string>& target,
              std::string& error) {
  const auto normalized = spark::NormalizeUrl(raw);
  if (!normalized) {
    error = spark::Tr("无效地址: ", "Invalid address: ") + raw;
    return false;
  }
  target = *normalized;
  return true;
}

bool ApplyOptions(const spark::Options& opts, spark::Config& config,
                  std::string& error) {
  if (!opts.language.empty()) config.language = opts.language;
  spark::SetTranslationLanguage(config.language);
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
      error = spark::Tr("无效的服务源地址: ", "Invalid service-source URL: ") +
              opts.syncUrl;
      return false;
    }
    config.instance.syncUrl = *sync;
  }
  if (opts.insecure) config.insecure = true;
  return true;
}

void OnActivate(GtkApplication*, gpointer data) {
  static_cast<spark::gtk::Application*>(data)->Activate();
}

// Forwards an already running primary instance through the standard
// org.freedesktop.Application.ActivateAction entry point (the GAction
// "unifiedpush-open" is exported by Application::InstallActions()).
bool ForwardUnifiedPushOpen(const std::string& json) {
  GError* error = nullptr;
  GDBusConnection* connection =
      g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &error);
  if (connection == nullptr) {
    if (error != nullptr) g_error_free(error);
    return false;
  }
  GVariantBuilder params;
  g_variant_builder_init(&params, G_VARIANT_TYPE("av"));
  g_variant_builder_add(&params, "v", g_variant_new_string(json.c_str()));
  GVariantBuilder platform;
  g_variant_builder_init(&platform, G_VARIANT_TYPE("a{sv}"));
  GVariant* arguments = g_variant_new(
      "(s@ava{sv})", "unifiedpush-open", g_variant_builder_end(&params),
      g_variant_builder_end(&platform));
  GVariant* reply = g_dbus_connection_call_sync(
      connection, "org.sparkorg.Spark", "/org/sparkorg/Spark",
      "org.freedesktop.Application", "ActivateAction", arguments, nullptr,
      G_DBUS_CALL_FLAGS_NONE, 3000, nullptr, &error);
  g_object_unref(connection);
  if (error != nullptr) g_error_free(error);
  if (reply == nullptr) return false;
  g_variant_unref(reply);
  return true;
}

}  // namespace

int main(int argc, char** argv) {
  spark::Options opts = spark::ParseOptions(argc, argv);
  if (opts.showHelp) {
    std::cout << spark::Usage(opts.language);
    return 0;
  }
  if (opts.showVersion) {
    std::cout << "spark-gtk " SPARK_TUI_VERSION << "\n";
    return 0;
  }
  if (!opts.unifiedPushOpen.empty() &&
      ForwardUnifiedPushOpen(opts.unifiedPushOpen)) {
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

  AdwApplication* app = adw_application_new("org.sparkorg.Spark",
                                            G_APPLICATION_DEFAULT_FLAGS);
  int status = 0;
  {
    // The Application owns the worker pool and every page. Destroy it before
    // dropping the GApplication so widgets are torn down in a known order.
    spark::gtk::Application application(app, std::move(config), !opts.noSync,
                                        opts.unifiedPushOpen);
    g_signal_connect(app, "activate", G_CALLBACK(OnActivate), &application);
    // Our options are already applied above; GTK would reject them as
    // unknown, so hand the application only the program name.
    status = g_application_run(G_APPLICATION(app), 1, argv);
    g_signal_handlers_disconnect_by_data(app, &application);
  }
  g_object_unref(app);
  return status;
}
