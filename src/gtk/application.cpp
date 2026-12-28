#include "gtk/application.h"

#include <gdk/gdk.h>
#include <gdk/gdkkeysyms.h>

#include <algorithm>
#include <cstdint>
#include <ctime>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

#include "forum/auth.h"
#include "gtk/detail.h"
#include "gtk/extension_page.h"
#include "gtk/pages/me_page.h"
#include "gtk/pages/plugins_page.h"
#include "gtk/widgets.h"
#include "i18n.h"
#include "instance_sync.h"
#include "shortcut.h"
#include "util.h"

namespace spark::gtk {
namespace {

void AddCss() {
  GtkCssProvider* provider = gtk_css_provider_new();
  gtk_css_provider_load_from_string(
      provider,
      ".sidebar-footer { padding: 12px 16px; }"
      ".sidebar-footer label { font-size: 0.85em; }"
      ".detail-icon { opacity: 0.7; }");
  gtk_style_context_add_provider_for_display(
      gdk_display_get_default(), GTK_STYLE_PROVIDER(provider),
      GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
  g_object_unref(provider);
}

// Page glyphs first, theme icons second. The SVGs ship in
// packaging/icons/ and are installed into hicolor/scalable/actions; they are
// the same Material shapes the Android client uses, so both clients look
// alike. A missing icon package (running from a build tree, or an older
// install) falls back to the theme name instead of showing a broken image.
const char* IconFor(const std::string& id) {
  static const std::map<std::string, std::pair<const char*, const char*>> kIcons = {
      {"home", {"spark-home-symbolic", "go-home-symbolic"}},
      {"news", {"spark-news-symbolic", "x-office-document-symbolic"}},
      {"contact", {"spark-contact-symbolic", "system-users-symbolic"}},
      {"members", {"spark-members-symbolic", "system-users-symbolic"}},
      {"platform", {nullptr, "network-workgroup-symbolic"}},
      {"forum", {"spark-forum-symbolic", "chat-message-new-symbolic"}},
      {"search", {"spark-search-symbolic", "system-search-symbolic"}},
      {"notices", {"spark-notices-symbolic",
                   "preferences-system-notifications-symbolic"}},
      {"me", {"spark-me-symbolic", "avatar-default-symbolic"}},
      {"account", {"spark-me-symbolic", "avatar-default-symbolic"}},
      {"security", {nullptr, "security-high-symbolic"}},
      {"tokens", {nullptr, "dialog-password-symbolic"}},
      {"plugins", {nullptr, "application-x-addon-symbolic"}},
  };
  const auto it = kIcons.find(id);
  if (it == kIcons.end()) return "application-x-executable-symbolic";
  const char* custom = it->second.first;
  if (custom != nullptr) {
    GtkIconTheme* theme = gtk_icon_theme_get_for_display(
        gdk_display_get_default());
    if (theme != nullptr && gtk_icon_theme_has_icon(theme, custom)) {
      return custom;
    }
  }
  return it->second.second;
}

// Picks a label from a plugin-provided {"zh-cn":"..","en-us":".."} object.
std::string LocalizedPluginLabel(const nlohmann::json& label,
                                 const std::string& lang) {
  if (label.is_string()) return label.get<std::string>();
  if (!label.is_object() || label.empty()) return {};
  const std::string tag = ToLower(Trim(lang));
  const std::string base = tag.substr(0, tag.find('-'));
  for (const std::string& key : {tag, base}) {
    if (!key.empty() && label.contains(key) && label.at(key).is_string()) {
      return label.at(key).get<std::string>();
    }
  }
  for (const auto& [key, value] : label.items()) {
    (void)key;
    if (value.is_string()) return value.get<std::string>();
  }
  return {};
}

struct ExtensionSettingsDialog {
  class Application* app = nullptr;
  std::string pluginId;
  AdwDialog* dialog = nullptr;
  std::vector<std::pair<PluginSettingField, GtkWidget*>> fields;
};

struct ExtensionLoginDialog {
  class Application* app = nullptr;
  std::string pluginId;
  AdwDialog* dialog = nullptr;
  GtkWidget* username = nullptr;
  GtkWidget* password = nullptr;
};

GtkWidget* MakeSidebarRow(const std::string& title, const char* icon) {
  GtkWidget* row = gtk_list_box_row_new();
  GtkWidget* box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
  gtk_widget_set_margin_top(box, 8);
  gtk_widget_set_margin_bottom(box, 8);
  gtk_widget_set_margin_start(box, 12);
  gtk_widget_set_margin_end(box, 12);

  GtkWidget* image = gtk_image_new_from_icon_name(icon);
  GtkWidget* label = gtk_label_new(title.c_str());
  gtk_label_set_xalign(GTK_LABEL(label), 0.0f);
  gtk_widget_set_hexpand(label, TRUE);
  gtk_box_append(GTK_BOX(box), image);
  gtk_box_append(GTK_BOX(box), label);
  gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), box);
  return row;
}

void AddInfoRow(GtkWidget* group, const std::string& title,
                const std::string& value) {
  GtkWidget* row = adw_action_row_new();
  adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), title.c_str());
  adw_action_row_set_subtitle(ADW_ACTION_ROW(row), value.c_str());
  adw_action_row_set_subtitle_selectable(ADW_ACTION_ROW(row), TRUE);
  adw_preferences_group_add(ADW_PREFERENCES_GROUP(group), row);
}

// Shared by the "save" and "sync now" buttons in the instance settings.
struct SourceSettingsData {
  Application* app = nullptr;
  GtkWidget* entry = nullptr;
  GtkWidget* main = nullptr;
  GtkWidget* status = nullptr;
  GtkWidget* forum = nullptr;
};

struct ForumLoginSettingsData {
  Application* app = nullptr;
  GtkWidget* username = nullptr;
  GtkWidget* password = nullptr;
  bool busy = false;
};

}  // namespace

Application::Application(AdwApplication* app, Config config,
                         bool startup_sync, std::string unified_push_open)
    : app_(app),
      config_(std::move(config)),
      pending_push_open_(std::move(unified_push_open)),
      api_(config_.EffectiveMain(), config_.insecure, config_.token.plaintext),
      plugins_(&api_, &config_) {
  // The browser session is the default credential; the token is the fallback
  // after it expires. Both come from the same config file.
  api_.SetSession(config_.session.cookie);
  SetTranslationLanguage(UiLanguage(config_));
  startup_sync_ = startup_sync;
  plugins_.LoadAll();
  worker_ = std::make_unique<Worker>([this] {
    if (!running_.load()) return;
    PostToMainThread([this] {
      if (running_.load() && worker_) worker_->Drain();
      DrainPluginNotifications();
    });
  });

  // Extensions may manage the service source through the ABI callbacks. Every
  // call runs on the GTK main loop and reuses the same settings flow as the
  // settings window; modules never see tokens or the config file.
  plugins_.SetInstanceBridge(
      PluginInstanceBridge{
          [this] {
            nlohmann::json overrides = nlohmann::json::object();
            overrides["main"] = config_.instance.mainOverride.value_or("");
            overrides["status"] =
                config_.instance.statusOverride.value_or("");
            overrides["forum"] = config_.instance.forumOverride.value_or("");
            return nlohmann::json{{"can_manage", true},
                                  {"main", config_.EffectiveMain()},
                                  {"status", config_.EffectiveStatus()},
                                  {"forum", config_.EffectiveForum()},
                                  {"sync", config_.instance.syncUrl},
                                  {"overrides", std::move(overrides)}};
          },
          [this](const nlohmann::json& overrides, std::string& error) {
            (void)error;
            std::optional<std::string> main;
            std::optional<std::string> status;
            std::optional<std::string> forum;
            std::optional<std::string> sync;
            if (overrides.contains("main") && overrides["main"].is_string()) {
              main = overrides["main"].get<std::string>();
            }
            if (overrides.contains("status") &&
                overrides["status"].is_string()) {
              status = overrides["status"].get<std::string>();
            }
            if (overrides.contains("forum") && overrides["forum"].is_string()) {
              forum = overrides["forum"].get<std::string>();
            }
            if (overrides.contains("sync") && overrides["sync"].is_string()) {
              sync = overrides["sync"].get<std::string>();
            }
            // A changed forum address is probed with the current token on the
            // worker; a later rejection is reported through Toast, so the
            // request counts as accepted as soon as it enters that flow.
            return SaveInstanceOverrides(std::move(main), std::move(status),
                                         std::move(forum), std::move(sync),
                                         &error);
          },
          [this](std::string& error) { return SyncServiceSource(&error); }},
      [](std::function<void()> fn) { PostToMainThread(std::move(fn)); });
}

Application::~Application() {
  running_.store(false);
  if (worker_) worker_->Stop();
}

void Application::Activate() {
  if (window_ == nullptr) {
    BuildWindow();
    StartStartupSync();
    HandleUnifiedPushAuthState();
    if (!pending_push_open_.empty()) {
      const std::string descriptor = std::move(pending_push_open_);
      pending_push_open_.clear();
      OpenUnifiedPush(descriptor);
    }
  }
  gtk_window_present(GTK_WINDOW(window_));
}

void Application::StartStartupSync() {
  if (!startup_sync_ || !config_.syncOnStart || syncing_) return;
  syncing_ = true;
  const std::string lang = UiLanguage(config_);
  const std::string old_main = config_.EffectiveMain();
  StartInstanceSync(
      config_, *worker_, [this, lang, old_main](const InstanceSyncApply& applied) {
        syncing_ = false;
        if (applied.stale || !applied.ok) return;
        const auto t = [&lang](const char* zh, const char* en) {
          return Tr(zh, en, lang);
        };
        if (applied.mainChanged) {
          ApplyInstanceChange();
          if (applied.mainSignedOut) {
            Toast(t("主服务器已更新并已退出登录，请重新登录: ",
                    "Main server updated; signed out, sign in again: ") +
                  applied.mainUrl);
          } else {
            Toast(t("主服务器已更新: ", "Main server updated: ") +
                  applied.mainUrl);
          }
        } else if (applied.mainHeld) {
          Toast(t("服务源已同步；新主服务器不可达，保留 ",
                  "Service source synced; new main server unreachable, "
                  "kept ") +
                old_main);
        } else if (applied.forumChanged) {
          RefreshPages();
          if (applied.forumSignedOut) {
            Toast(t("论坛地址已更新，请重新登录论坛: ",
                    "Forum address updated; sign in again: ") +
                  applied.forumUrl);
          } else {
            Toast(t("论坛地址已更新: ", "Forum address updated: ") +
                  applied.forumUrl);
          }
        }
      });
}

// Applies a new effective main server immediately instead of asking for a
// restart: ApiClient::SetBaseUrl is safe while workers are requesting, and
// every page is reloaded against the new origin.
void Application::ApplyInstanceChange() {
  api_.SetBaseUrl(config_.EffectiveMain());
  RefreshPages();
}

void Application::RefreshPages() {
  for (const auto& page : pages_) page->Refresh();
}

bool Application::SaveInstanceOverrides(std::optional<std::string> main,
                                        std::optional<std::string> status,
                                        std::optional<std::string> forum,
                                        std::optional<std::string> sync,
                                        std::string* error) {
  Config pending = config_;
  if (main) {
    pending.instance.mainOverride =
        main->empty() ? std::optional<std::string>()
                      : std::optional<std::string>(*main);
  }
  if (status) {
    pending.instance.statusOverride =
        status->empty() ? std::optional<std::string>()
                        : std::optional<std::string>(*status);
  }
  if (forum) {
    pending.instance.forumOverride =
        forum->empty() ? std::optional<std::string>()
                       : std::optional<std::string>(*forum);
  }
  if (sync) {
    pending.instance.syncUrl = sync->empty() ? kDefaultSyncUrl : *sync;
  }

  const std::string lang = UiLanguage(config_);
  const auto t = [&lang](const char* zh, const char* en) {
    return Tr(zh, en, lang);
  };
  const bool all_main_changed =
      pending.EffectiveMain() != config_.EffectiveMain();
  const bool all_forum_changed =
      pending.EffectiveForum() != config_.EffectiveForum();
  const bool status_changed =
      pending.EffectiveStatus() != config_.EffectiveStatus();
  const bool sync_changed =
      pending.instance.syncUrl != config_.instance.syncUrl;

  // Manual address changes do not probe the old credential: a main server
  // change conflicts with the signed-in account and is skipped, keeping the
  // form value so it can be saved after signing out. Other fields still save.
  const bool main_conflict = all_main_changed && config_.HasCredentials();
  if (main_conflict) {
    pending.instance.mainOverride = config_.instance.mainOverride;
  }
  const bool main_changed =
      pending.EffectiveMain() != config_.EffectiveMain();

  // A forum token belongs to the old forum server; changing the address clears
  // it locally instead of probing the new server with the old token.
  const bool forum_signed_out = all_forum_changed && !config_.forum.Empty();
  if (all_forum_changed) {
    pending.forum = ForumAccount{};
  }

  if (!main_changed && !status_changed && !all_forum_changed && !sync_changed) {
    if (main_conflict) {
      const std::string message = t(
          "主服务器地址与当前登录冲突，未保存主服务器；请退出登录后再保存",
          "The main server conflicts with the signed-in account; sign out "
          "before saving it");
      if (error != nullptr) *error = message;
      Toast(message);
      return false;
    }
    Toast(t("没有变更", "No changes"));
    return true;
  }

  const Config previous = config_;
  config_.instance.mainOverride = pending.instance.mainOverride;
  config_.instance.statusOverride = pending.instance.statusOverride;
  config_.instance.forumOverride = pending.instance.forumOverride;
  // A changed sync source applies to the next sync, never immediately: an
  // implicit fetch here would surprise the user and race the settings flow.
  config_.instance.syncUrl = pending.instance.syncUrl;
  if (forum_signed_out || all_forum_changed) {
    config_.forum = pending.forum;
  }
  if (!config_.Save()) {
    const std::string message =
        config_.loadError.empty() ? t("无法保存配置", "Could not save the configuration")
                                  : config_.loadError;
    config_ = previous;
    if (error != nullptr) *error = message;
    Toast(message);
    return false;
  }

  if (main_changed) {
    ApplyInstanceChange();
  } else {
    RefreshPages();
  }
  if (main_conflict) {
    const std::string message = t(
        "主服务器地址与当前登录冲突，未保存主服务器；其他变更已保存。"
        "请退出登录后重新保存主服务器地址",
        "The main server conflicts with the signed-in account, so it was not "
        "saved; other changes were saved. Sign out, then save the main "
        "server again");
    if (error != nullptr) *error = message;
    Toast(message);
    return false;
  }
  if (forum_signed_out) {
    Toast(t("地址已保存；论坛地址已更改，请重新登录论坛",
            "Addresses saved; the forum address changed, sign in to the "
            "forum again"));
  } else {
    Toast(t("地址已保存", "Addresses saved"));
  }
  return true;
}

bool Application::SyncServiceSource(std::string* error) {
  const PageContext ctx = MakeContext();
  if (syncing_) {
    if (error != nullptr) {
      *error = T(ctx, "同步进行中，请稍候", "A sync is already running");
    }
    return false;
  }
  if (worker_ == nullptr) {
    if (error != nullptr) {
      *error = T(ctx, "同步不可用", "Sync is not available");
    }
    return false;
  }

  syncing_ = true;
  StartInstanceSync(
      config_, *worker_, [this, ctx](const InstanceSyncApply& applied) {
        syncing_ = false;
        if (applied.stale) return;
        if (!applied.ok) {
          Toast(T(ctx, "同步失败: ", "Sync failed: ") + applied.error);
          return;
        }
        if (applied.mainChanged) {
          ApplyInstanceChange();
          if (applied.mainSignedOut) {
            Toast(T(ctx, "已同步；主服务器已切换并已退出登录，请重新登录: ",
                     "Synced; main server switched and signed out; sign in "
                     "again: ") +
                  applied.mainUrl);
          } else {
            Toast(T(ctx, "已同步；主服务器: ", "Synced; main server: ") +
                  applied.mainUrl);
          }
        } else if (applied.mainHeld) {
          Toast(T(ctx, "已同步；新主服务器不可达，保留原地址",
                   "Synced; new main server unreachable, kept the old "
                   "address"));
        } else if (applied.forumChanged) {
          RefreshPages();
          if (applied.forumSignedOut) {
            Toast(T(ctx, "已同步；论坛地址已更新，请重新登录论坛: ",
                     "Synced; forum address updated, sign in again: ") +
                  applied.forumUrl);
          } else {
            Toast(T(ctx, "已同步；论坛: ", "Synced; forum: ") +
                  applied.forumUrl);
          }
        } else if (applied.statusChanged) {
          Toast(T(ctx, "已同步；状态服务器: ", "Synced; status server: ") +
                applied.statusUrl);
        } else {
          Toast(T(ctx, "服务源已是最新", "The service source is up to date"));
        }
      });
  return true;
}

void Application::RefreshSettings() {
  if (settings_window_ != nullptr) {
    GtkWidget* window = settings_window_;
    settings_window_ = nullptr;
    gtk_window_destroy(GTK_WINDOW(window));
  }
  ShowSettings();
}

PageContext Application::MakeContext() {
  PageContext ctx;
  ctx.api = &api_;
  ctx.config = &config_;
  ctx.worker = worker_.get();
  ctx.plugins = &plugins_;
  ctx.lang = UiLanguage(config_);
  ctx.toast = [this](const std::string& message) { Toast(message); };
  ctx.push_detail = [this](const std::string& title, GtkWidget* content) {
    PushDetail(title, content);
  };
  ctx.refresh = [this](const std::string& target) {
    for (const auto& page : pages_) {
      if (page->Id() == target) page->Refresh();
    }
  };
  ctx.auth_changed = [this] { RefreshAuthState(); };
  return ctx;
}

void Application::RefreshAuthState() {
  pluginActions_.clear();
  for (const PluginAction& action : plugins_.Actions()) {
    if (PluginScopesAllow(action, config_.token.scopes)) {
      pluginActions_.push_back(action);
    }
  }

  // The action page only exists while at least one action is visible.
  if (stack_ != nullptr) {
    GtkWidget* old = gtk_stack_get_child_by_name(GTK_STACK(stack_), "plugins");
    if (old != nullptr) gtk_stack_remove(GTK_STACK(stack_), old);
  }
  pages_.erase(std::remove_if(pages_.begin(), pages_.end(),
                              [](const std::unique_ptr<Page>& page) {
                                return std::string(page->Id()) == "plugins";
                              }),
               pages_.end());
  if (!pluginActions_.empty() && stack_ != nullptr) {
    auto page = std::make_unique<PluginsPage>(MakeContext());
    gtk_stack_add_named(GTK_STACK(stack_), page->Widget(), page->Id());
    pages_.push_back(std::move(page));
  }

  RebuildTopBarItems();
  if (sidebar_main_list_ != nullptr) RebuildSidebarLists();
  // Extension pages may render sign-in state or call permission-gated APIs.
  for (const auto& page : pages_) {
    const std::string id = page->Id();
    if (id != "me" && id != "plugins") page->Refresh();
  }
  if (window_ != nullptr) HandleUnifiedPushAuthState();
}

void Application::BuildPages() {
  const PageContext ctx = MakeContext();
  // Web content is contributed by extensions now; the window only owns the
  // extension pages, the account page and the optional action page.
  // One page per extension page; the renderer is generic, so a new extension
  // shows up here without touching the GTK frontend.
  for (const PluginPage& page : plugins_.Pages()) {
    pages_.push_back(std::make_unique<ExtensionPage>(ctx, page));
  }
  pages_.push_back(std::make_unique<MePage>(ctx));
  if (HasVisiblePluginActions(ctx)) {
    pages_.push_back(std::make_unique<PluginsPage>(ctx));
  }

  pluginActions_.clear();
  for (const PluginAction& action : plugins_.Actions()) {
    if (PluginScopesAllow(action, config_.token.scopes)) {
      pluginActions_.push_back(action);
    }
  }
  RebuildTopBarItems();
}

void Application::BuildWindow() {
  const PageContext ctx = MakeContext();
  AdwStyleManager* style = adw_style_manager_get_default();
  adw_style_manager_set_color_scheme(style, ADW_COLOR_SCHEME_DEFAULT);
  AddCss();

  window_ = adw_application_window_new(GTK_APPLICATION(app_));
  GtkEventController* keys = gtk_event_controller_key_new();
  g_signal_connect(keys, "key-pressed",
                   G_CALLBACK(&Application::OnWindowKey), this);
  gtk_widget_add_controller(window_, keys);
  gtk_window_set_title(GTK_WINDOW(window_), "Spark ORG");
  gtk_window_set_default_size(GTK_WINDOW(window_), 1100, 760);

  BuildPages();

  GtkWidget* header = adw_header_bar_new();
  sidebar_button_ = MakeToolbarButton(
      "sidebar-show-symbolic",
      T(ctx, "显示/隐藏侧边栏", "Toggle sidebar").c_str());
  g_signal_connect(sidebar_button_, "clicked",
                   G_CALLBACK(&Application::OnToggleSidebar), this);
  adw_header_bar_pack_start(ADW_HEADER_BAR(header), sidebar_button_);

  GtkWidget* refresh_button = MakeToolbarButton(
      "view-refresh-symbolic", T(ctx, "刷新", "Refresh").c_str());
  g_signal_connect(refresh_button, "clicked", G_CALLBACK(+[](GtkButton*,
                                                             gpointer data) {
    Application::OnRefresh(nullptr, nullptr, data);
  }),
                   this);
  adw_header_bar_pack_end(ADW_HEADER_BAR(header), refresh_button);

  GMenu* menu = g_menu_new();
  g_menu_append(menu, T(ctx, "设置", "Settings").c_str(), "app.settings");
  g_menu_append(menu, T(ctx, "关于 Spark ORG", "About Spark ORG").c_str(),
                "app.about");
  g_menu_append(menu, T(ctx, "刷新", "Refresh").c_str(), "app.refresh");
  g_menu_append(menu, T(ctx, "退出", "Quit").c_str(), "app.quit");
  GtkWidget* menu_button = gtk_menu_button_new();
  gtk_menu_button_set_icon_name(GTK_MENU_BUTTON(menu_button),
                                "open-menu-symbolic");
  gtk_menu_button_set_menu_model(GTK_MENU_BUTTON(menu_button),
                                 G_MENU_MODEL(menu));
  adw_header_bar_pack_end(ADW_HEADER_BAR(header), menu_button);
  g_object_unref(menu);

  GtkWidget* sidebar = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  gtk_widget_add_css_class(sidebar, "navigation-sidebar");

  sidebar_stack_ = gtk_stack_new();
  gtk_stack_set_transition_type(
      GTK_STACK(sidebar_stack_),
      GTK_STACK_TRANSITION_TYPE_SLIDE_LEFT_RIGHT);
  gtk_stack_set_transition_duration(GTK_STACK(sidebar_stack_), 250);
  gtk_widget_set_vexpand(sidebar_stack_, TRUE);

  sidebar_main_list_ = gtk_list_box_new();
  gtk_list_box_set_selection_mode(GTK_LIST_BOX(sidebar_main_list_),
                                  GTK_SELECTION_SINGLE);
  gtk_list_box_set_show_separators(GTK_LIST_BOX(sidebar_main_list_), FALSE);
  g_signal_connect(sidebar_main_list_, "row-activated",
                   G_CALLBACK(&Application::OnRowActivated), this);
  gtk_stack_add_named(GTK_STACK(sidebar_stack_),
                      MakeScrolled(sidebar_main_list_), "main");

  sidebar_collapsed_page_ = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  GtkWidget* back_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
  gtk_widget_set_margin_top(back_row, 8);
  gtk_widget_set_margin_bottom(back_row, 4);
  gtk_widget_set_margin_start(back_row, 8);
  gtk_widget_set_margin_end(back_row, 8);
  GtkWidget* back = gtk_button_new_with_label(
      ("‹ " + T(ctx, "返回", "Back")).c_str());
  gtk_widget_add_css_class(back, "flat");
  gtk_widget_set_halign(back, GTK_ALIGN_START);
  g_signal_connect(back, "clicked", G_CALLBACK(&Application::OnSidebarBack),
                   this);
  gtk_box_append(GTK_BOX(back_row), back);
  gtk_box_append(GTK_BOX(sidebar_collapsed_page_), back_row);
  sidebar_collapsed_list_ = gtk_list_box_new();
  gtk_list_box_set_selection_mode(GTK_LIST_BOX(sidebar_collapsed_list_),
                                  GTK_SELECTION_SINGLE);
  gtk_list_box_set_show_separators(GTK_LIST_BOX(sidebar_collapsed_list_),
                                   FALSE);
  g_signal_connect(sidebar_collapsed_list_, "row-activated",
                   G_CALLBACK(&Application::OnCollapsedRowActivated), this);
  gtk_box_append(GTK_BOX(sidebar_collapsed_page_),
                 MakeScrolled(sidebar_collapsed_list_));
  gtk_stack_add_named(GTK_STACK(sidebar_stack_), sidebar_collapsed_page_,
                      "collapsed");

  gtk_box_append(GTK_BOX(sidebar), sidebar_stack_);

  GtkWidget* footer = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  gtk_widget_add_css_class(footer, "sidebar-footer");
  GtkWidget* footer_label = gtk_label_new("Spark ORG " SPARK_TUI_VERSION);
  gtk_label_set_xalign(GTK_LABEL(footer_label), 0.0f);
  gtk_widget_add_css_class(footer_label, "dim-label");
  gtk_box_append(GTK_BOX(footer), footer_label);
  gtk_box_append(GTK_BOX(sidebar), footer);

  stack_ = gtk_stack_new();
  gtk_stack_set_transition_type(GTK_STACK(stack_),
                                GTK_STACK_TRANSITION_TYPE_CROSSFADE);
  for (const auto& page : pages_) {
    gtk_stack_add_named(GTK_STACK(stack_), page->Widget(), page->Id());
  }

  split_ = adw_navigation_split_view_new();
  adw_navigation_split_view_set_sidebar(
      ADW_NAVIGATION_SPLIT_VIEW(split_),
      adw_navigation_page_new(sidebar, "Spark ORG"));
  adw_navigation_split_view_set_content(
      ADW_NAVIGATION_SPLIT_VIEW(split_),
      adw_navigation_page_new(stack_, "Spark ORG"));
  adw_navigation_split_view_set_show_content(
      ADW_NAVIGATION_SPLIT_VIEW(split_), TRUE);
  // The toggle only makes sense in the collapsed (narrow window) layout;
  // the expanded layout always shows the sidebar.
  gtk_widget_set_visible(
      sidebar_button_,
      adw_navigation_split_view_get_collapsed(ADW_NAVIGATION_SPLIT_VIEW(split_)));
  g_signal_connect(split_, "notify::collapsed",
                   G_CALLBACK(&Application::OnSplitCollapsed), this);

  // AdwNavigationSplitView does not collapse on its own. Collapse it below
  // 700sp (roughly a phone in portrait) and only then show the sidebar
  // toggle button.
  AdwBreakpoint* narrow = adw_breakpoint_new(
      adw_breakpoint_condition_parse("max-width: 700sp"));
  const auto add_bool_setter = [](AdwBreakpoint* breakpoint, GObject* object,
                                  const char* property) {
    GValue value = G_VALUE_INIT;
    g_value_init(&value, G_TYPE_BOOLEAN);
    g_value_set_boolean(&value, TRUE);
    adw_breakpoint_add_setter(breakpoint, object, property, &value);
    g_value_unset(&value);
  };
  add_bool_setter(narrow, G_OBJECT(split_), "collapsed");
  add_bool_setter(narrow, G_OBJECT(sidebar_button_), "visible");
  adw_application_window_add_breakpoint(ADW_APPLICATION_WINDOW(window_), narrow);

  GtkWidget* toolbar = adw_toolbar_view_new();
  adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(toolbar), header);
  adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(toolbar), split_);

  navigation_ = adw_navigation_view_new();
  root_page_ = adw_navigation_page_new(toolbar, "Spark ORG");
  adw_navigation_view_add(ADW_NAVIGATION_VIEW(navigation_), root_page_);

  toast_overlay_ = adw_toast_overlay_new();
  adw_toast_overlay_set_child(ADW_TOAST_OVERLAY(toast_overlay_), navigation_);
  adw_application_window_set_content(ADW_APPLICATION_WINDOW(window_),
                                     toast_overlay_);

  RebuildSidebarLists();
  ShowPage(FirstVisiblePage());
  InstallActions();
}

void Application::InstallActions() {
  static const GActionEntry entries[] = {
      {"settings", &Application::OnSettings, nullptr, nullptr, nullptr,
       {0, 0, 0}},
      {"about", &Application::OnAbout, nullptr, nullptr, nullptr, {0, 0, 0}},
      {"quit", &Application::OnQuit, nullptr, nullptr, nullptr, {0, 0, 0}},
      {"refresh", &Application::OnRefresh, nullptr, nullptr, nullptr,
       {0, 0, 0}},
      {"unifiedpush-open", &Application::OnUnifiedPushOpen, "s", nullptr,
       nullptr, {0, 0, 0}},
  };
  g_action_map_add_action_entries(G_ACTION_MAP(app_), entries,
                                  G_N_ELEMENTS(entries), this);
}

Page* Application::CurrentPage() {
  for (const auto& page : pages_) {
    if (current_page_ == page->Id()) return page.get();
  }
  return nullptr;
}

void Application::ShowPage(const std::string& id) {
  if (stack_ == nullptr) return;
  Page* target = nullptr;
  for (const auto& page : pages_) {
    if (id == page->Id()) {
      target = page.get();
      break;
    }
  }
  if (target == nullptr) return;

  gtk_stack_set_visible_child_name(GTK_STACK(stack_), id.c_str());
  current_page_ = id;
  for (const TopBarItem& item : topbar_) {
    if (item.id == "page:" + id && item.visible && item.collapsed) {
      last_collapsed_id_ = item.id;
      UpdateCollapseLabel();
      break;
    }
  }
  if (root_page_ != nullptr) {
    adw_navigation_page_set_title(root_page_, target->Title().c_str());
  }

  SelectSidebarPage(id);

  if (split_ != nullptr &&
      adw_navigation_split_view_get_collapsed(
          ADW_NAVIGATION_SPLIT_VIEW(split_))) {
    adw_navigation_split_view_set_show_content(
        ADW_NAVIGATION_SPLIT_VIEW(split_), TRUE);
  }

  target->OnShown();
}

void Application::RebuildTopBarItems() {
  std::vector<TopBarSpec> specs;
  std::vector<TopBarItem> items;
  specs.reserve(pages_.size() + pluginActions_.size());
  items.reserve(specs.capacity());

  // Extensions may suggest shortcuts. A "page" shortcut describes the
  // contributed page itself (GTK already shows every page in the sidebar, so
  // it only contributes the default visibility); an "action" shortcut adds a
  // pinned entry for a one-shot action.
  const std::vector<PluginTopbarEntry> shortcuts = plugins_.Topbar();
  auto page_shortcut =
      [&](const std::string& pageId) -> const PluginTopbarEntry* {
    for (const PluginTopbarEntry& shortcut : shortcuts) {
      if (shortcut.kind == "page" && shortcut.target == pageId) {
        return &shortcut;
      }
    }
    return nullptr;
  };

  for (const auto& page : pages_) {
    TopBarSpec spec;
    spec.id = std::string("page:") + page->Id();
    if (const PluginTopbarEntry* shortcut = page_shortcut(page->Id())) {
      spec.visible = shortcut->visible;
      spec.collapsed = shortcut->collapsed;
    }
    specs.push_back(spec);

    TopBarItem item;
    item.id = spec.id;
    item.title = page->Title();
    item.kind = TopBarItem::Kind::Page;
    item.pageId = page->Id();
    items.push_back(std::move(item));
  }

  for (int i = 0; i < static_cast<int>(pluginActions_.size()); ++i) {
    const PluginAction& action = pluginActions_[static_cast<std::size_t>(i)];
    TopBarSpec spec;
    spec.id = "plugin:" + action.pluginId + ":" + action.id;
    spec.visible = false;
    spec.collapsed = true;
    specs.push_back(spec);

    TopBarItem item;
    item.id = spec.id;
    item.title = action.title.empty() ? action.id : action.title;
    item.subtitle = action.pluginId;
    for (const PluginInfo& info : plugins_.Plugins()) {
      if (info.id == action.pluginId) {
        item.subtitle = info.name;
        break;
      }
    }
    item.kind = TopBarItem::Kind::PluginAction;
    item.action = i;
    items.push_back(std::move(item));
  }

  const std::string lang = UiLanguage(config_);
  for (const PluginTopbarEntry& shortcut : shortcuts) {
    if (shortcut.kind != "action") continue;
    const auto position = std::find_if(
        pluginActions_.begin(), pluginActions_.end(),
        [&](const PluginAction& action) {
          return action.pluginId == shortcut.pluginId &&
                 action.id == shortcut.target;
        });
    if (position == pluginActions_.end()) continue;
    const bool duplicate =
        std::any_of(items.begin(), items.end(),
                    [&](const TopBarItem& item) {
                      return item.id == shortcut.id;
                    });
    if (duplicate) continue;

    TopBarSpec spec;
    spec.id = shortcut.id;
    spec.visible = shortcut.visible;
    spec.collapsed = shortcut.collapsed;
    specs.push_back(spec);

    TopBarItem item;
    item.id = shortcut.id;
    item.title = LocalizedPluginLabel(shortcut.title, lang);
    if (item.title.empty()) item.title = shortcut.id;
    item.subtitle = shortcut.pluginId;
    for (const PluginInfo& info : plugins_.Plugins()) {
      if (info.id == shortcut.pluginId) {
        item.subtitle = info.name;
        break;
      }
    }
    item.kind = TopBarItem::Kind::PluginAction;
    item.action = static_cast<int>(
        std::distance(pluginActions_.begin(), position));
    items.push_back(std::move(item));
  }

  const std::vector<TopBarState> states =
      MergeTopBarStates(specs, config_.topBar);
  topbar_.clear();
  topbar_.reserve(states.size());
  for (const TopBarState& state : states) {
    const auto it = std::find_if(
        items.begin(), items.end(),
        [&](const TopBarItem& item) { return item.id == state.id; });
    if (it == items.end()) continue;
    TopBarItem item = *it;
    item.visible = state.visible;
    item.collapsed = state.collapsed;
    topbar_.push_back(std::move(item));
  }
}

bool Application::PageIsVisible(const std::string& pageId) const {
  const std::string id = "page:" + pageId;
  for (const TopBarItem& item : topbar_) {
    if (item.id == id) return item.visible;
  }
  return false;
}

std::string Application::FirstVisiblePage() const {
  for (const TopBarItem& item : topbar_) {
    if (item.kind == TopBarItem::Kind::Page && item.visible) {
      return item.pageId;
    }
  }
  return "home";
}

GtkWidget* Application::MakeTopBarRow(const TopBarItem& item) {
  const char* icon = item.kind == TopBarItem::Kind::Page
                         ? IconFor(item.pageId)
                         : "application-x-addon-symbolic";
  GtkWidget* row = MakeSidebarRow(item.title, icon);
  g_object_set_data_full(G_OBJECT(row), "topbar-id",
                         g_strdup(item.id.c_str()), g_free);
  return row;
}

GtkWidget* Application::MakeCollapseRow() {
  GtkWidget* row = gtk_list_box_row_new();
  GtkWidget* box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
  gtk_widget_set_margin_top(box, 8);
  gtk_widget_set_margin_bottom(box, 8);
  gtk_widget_set_margin_start(box, 12);
  gtk_widget_set_margin_end(box, 12);

  GtkWidget* image =
      gtk_image_new_from_icon_name("view-more-horizontal-symbolic");
  GtkWidget* label = gtk_label_new("");
  gtk_label_set_xalign(GTK_LABEL(label), 0.0f);
  gtk_widget_set_hexpand(label, TRUE);
  GtkWidget* triangle = gtk_label_new("▾");
  gtk_widget_add_css_class(triangle, "dim-label");

  gtk_box_append(GTK_BOX(box), image);
  gtk_box_append(GTK_BOX(box), label);
  gtk_box_append(GTK_BOX(box), triangle);
  gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), box);
  g_object_set_data_full(G_OBJECT(row), "topbar-id", g_strdup("collapse"),
                         g_free);

  sidebar_collapse_row_ = row;
  sidebar_collapse_label_ = label;
  UpdateCollapseLabel();
  return row;
}

void Application::UpdateCollapseLabel() {
  if (sidebar_collapse_label_ == nullptr) return;
  const std::string lang = UiLanguage(config_);
  std::string label = Tr("已折叠", "Collapsed", lang);
  for (const TopBarItem& item : topbar_) {
    if (item.id == last_collapsed_id_ && item.visible && item.collapsed) {
      label = item.title;
      break;
    }
  }
  gtk_label_set_text(GTK_LABEL(sidebar_collapse_label_), label.c_str());
}

void Application::RebuildSidebarLists() {
  if (sidebar_main_list_ == nullptr || sidebar_collapsed_list_ == nullptr) {
    return;
  }
  ClearListBox(GTK_LIST_BOX(sidebar_main_list_));
  ClearListBox(GTK_LIST_BOX(sidebar_collapsed_list_));
  sidebar_collapse_row_ = nullptr;
  sidebar_collapse_label_ = nullptr;

  bool has_collapsed = false;
  for (const TopBarItem& item : topbar_) {
    if (!item.visible) continue;
    if (item.collapsed) {
      has_collapsed = true;
      gtk_list_box_append(GTK_LIST_BOX(sidebar_collapsed_list_),
                          MakeTopBarRow(item));
    } else {
      gtk_list_box_append(GTK_LIST_BOX(sidebar_main_list_),
                          MakeTopBarRow(item));
    }
  }
  if (has_collapsed) {
    gtk_list_box_append(GTK_LIST_BOX(sidebar_main_list_),
                        MakeCollapseRow());
  }
  if (!has_collapsed && sidebar_collapsed_) {
    ShowSidebarCollapsed(false);
  }
  UpdateCollapseLabel();

  if (!PageIsVisible(current_page_)) {
    ShowPage(FirstVisiblePage());
  } else {
    SelectSidebarPage(current_page_);
  }
}

void Application::SelectSidebarPage(const std::string& pageId) {
  if (sidebar_main_list_ == nullptr) return;
  const std::string target = "page:" + pageId;
  GtkWidget* child = gtk_widget_get_first_child(sidebar_main_list_);
  bool collapsed_match = false;
  while (child != nullptr) {
    const auto* id =
        static_cast<const char*>(g_object_get_data(G_OBJECT(child), "topbar-id"));
    if (id != nullptr && target == id) {
      gtk_list_box_select_row(GTK_LIST_BOX(sidebar_main_list_),
                              GTK_LIST_BOX_ROW(child));
      return;
    }
    if (id != nullptr && std::string(id) == "collapse") {
      collapsed_match = true;
    }
    child = gtk_widget_get_next_sibling(child);
  }
  if (collapsed_match) {
    for (const TopBarItem& item : topbar_) {
      if (item.id == target && item.visible && item.collapsed &&
          sidebar_collapse_row_ != nullptr) {
        gtk_list_box_select_row(GTK_LIST_BOX(sidebar_main_list_),
                                GTK_LIST_BOX_ROW(sidebar_collapse_row_));
        return;
      }
    }
  }
  gtk_list_box_unselect_all(GTK_LIST_BOX(sidebar_main_list_));
}

void Application::ShowSidebarCollapsed(bool collapsed) {
  if (sidebar_stack_ == nullptr) return;
  sidebar_collapsed_ = collapsed;
  gtk_stack_set_transition_type(
      GTK_STACK(sidebar_stack_),
      collapsed ? GTK_STACK_TRANSITION_TYPE_SLIDE_LEFT
                : GTK_STACK_TRANSITION_TYPE_SLIDE_RIGHT);
  gtk_stack_set_visible_child_name(GTK_STACK(sidebar_stack_),
                                   collapsed ? "collapsed" : "main");

  if (collapsed && sidebar_collapsed_list_ != nullptr &&
      !last_collapsed_id_.empty()) {
    GtkWidget* child = gtk_widget_get_first_child(sidebar_collapsed_list_);
    while (child != nullptr) {
      const auto* id = static_cast<const char*>(
          g_object_get_data(G_OBJECT(child), "topbar-id"));
      if (id != nullptr && last_collapsed_id_ == id) {
        gtk_list_box_select_row(GTK_LIST_BOX(sidebar_collapsed_list_),
                                GTK_LIST_BOX_ROW(child));
        break;
      }
      child = gtk_widget_get_next_sibling(child);
    }
  }
}

void Application::ActivateTopBarId(const std::string& id) {
  if (id == "collapse") {
    ShowSidebarCollapsed(true);
    return;
  }
  if (id.rfind("page:", 0) == 0) {
    ShowPage(id.substr(5));
    return;
  }
  if (id.rfind("plugin:", 0) != 0) return;
  for (const TopBarItem& item : topbar_) {
    if (item.id != id) continue;
    if (item.action >= 0 &&
        item.action < static_cast<int>(pluginActions_.size())) {
      ShowPluginActionDialog(MakeContext(),
                             pluginActions_[static_cast<std::size_t>(item.action)],
                             window_);
    }
    return;
  }
}

void Application::SaveTopBarPrefs() {
  std::vector<TopBarState> states;
  states.reserve(topbar_.size());
  for (const TopBarItem& item : topbar_) {
    states.push_back({item.id, item.visible, item.collapsed});
  }
  config_.topBar = TopBarPrefsFromStates(states);
  config_.Save();
}

void Application::OnCollapsedRowActivated(GtkListBox*, GtkListBoxRow* row,
                                          gpointer data) {
  if (row == nullptr) return;
  auto* self = static_cast<Application*>(data);
  const auto* id = static_cast<const char*>(
      g_object_get_data(G_OBJECT(row), "topbar-id"));
  if (id == nullptr) return;
  self->last_collapsed_id_ = id;
  self->ShowSidebarCollapsed(false);
  self->ActivateTopBarId(id);
  self->UpdateCollapseLabel();
}

void Application::OnCollapseRowActivated(GtkListBox*, GtkListBoxRow*,
                                         gpointer data) {
  static_cast<Application*>(data)->ShowSidebarCollapsed(true);
}

void Application::OnSidebarBack(GtkButton*, gpointer data) {
  static_cast<Application*>(data)->ShowSidebarCollapsed(false);
}

void Application::PushDetail(const std::string& title, GtkWidget* content) {
  if (content == nullptr) return;
  if (navigation_ == nullptr) {
    g_object_ref_sink(content);
    g_object_unref(content);
    return;
  }
  GtkWidget* toolbar = adw_toolbar_view_new();
  GtkWidget* header = adw_header_bar_new();
  adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(toolbar), header);
  adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(toolbar), content);
  AdwNavigationPage* page = adw_navigation_page_new(toolbar, title.c_str());
  adw_navigation_view_push(ADW_NAVIGATION_VIEW(navigation_), page);
}

void Application::Toast(const std::string& message) {
  if (toast_overlay_ == nullptr) return;
  AdwToast* toast = adw_toast_new(message.c_str());
  adw_toast_overlay_add_toast(ADW_TOAST_OVERLAY(toast_overlay_), toast);
}

std::string PluginDisplayName(const std::vector<PluginInfo>& plugins,
                              const std::string& pluginId) {
  for (const PluginInfo& info : plugins) {
    if (info.id == pluginId) {
      return info.name.empty() ? info.id : info.name;
    }
  }
  return pluginId;
}

void Application::DrainPluginNotifications() {
  unsigned int serial = 0;
  for (const PluginNotification& notification :
       plugins_.DrainNotifications()) {
    if (notification.message.empty()) continue;
    const std::string title =
        PluginDisplayName(plugins_.Plugins(), notification.pluginId);
    Toast(notification.message);
    if (!config_.desktopNotifications || app_ == nullptr) continue;
    GNotification* gnotification =
        g_notification_new(title.empty() ? "Spark ORG" : title.c_str());
    g_notification_set_body(gnotification, notification.message.c_str());
    g_notification_set_priority(
        gnotification,
        notification.level >= 2
            ? G_NOTIFICATION_PRIORITY_HIGH
            : (notification.level == 1 ? G_NOTIFICATION_PRIORITY_NORMAL
                                       : G_NOTIFICATION_PRIORITY_LOW));
    GIcon* icon = g_themed_icon_new("spark-tui");
    g_notification_set_icon(gnotification, icon);
    g_object_unref(icon);
    // A unique id keeps successive notices from replacing each other in the
    // notification centre. The pointer tie-breaker avoids collisions when two
    // drains happen within the same second.
    const std::string id =
        "spark-notice-" + std::to_string(std::time(nullptr)) + "-" +
        std::to_string(++serial) + "-" +
        std::to_string(reinterpret_cast<std::uintptr_t>(this) & 0xffff);
    g_application_send_notification(G_APPLICATION(app_), id.c_str(),
                                    gnotification);
    g_object_unref(gnotification);
  }
}

void Application::ShowExtensionSettings(const std::string& pluginId) {
  const PluginSettingsSchema* schema = nullptr;
  for (const PluginSettingsSchema& candidate : plugins_.SettingSchemas()) {
    if (candidate.pluginId == pluginId) {
      schema = &candidate;
      break;
    }
  }
  if (schema == nullptr || schema->fields.empty()) {
    Toast(Tr("这个扩展没有设置项", "This extension has no settings",
             UiLanguage(config_)));
    return;
  }

  std::string name = pluginId;
  for (const PluginInfo& info : plugins_.Plugins()) {
    if (info.id == pluginId) {
      name = info.name.empty() ? info.id : info.name;
      break;
    }
  }

  const nlohmann::json stored = plugins_.Settings(pluginId);
  const nlohmann::json values =
      stored.contains("values") && stored.at("values").is_object()
          ? stored.at("values")
          : nlohmann::json::object();

  AdwDialog* dialog = ADW_DIALOG(adw_dialog_new());
  adw_dialog_set_title(
      dialog, Tr("扩展设置: ", "Extension settings: ",
                 UiLanguage(config_))
                  .append(name)
                  .c_str());
  adw_dialog_set_content_width(dialog, 640);
  adw_dialog_set_content_height(dialog, 600);

  AdwToolbarView* toolbar = ADW_TOOLBAR_VIEW(adw_toolbar_view_new());
  AdwHeaderBar* header = ADW_HEADER_BAR(adw_header_bar_new());
  GtkWidget* save = gtk_button_new_with_label(
      Tr("保存", "Save", UiLanguage(config_)).c_str());
  gtk_widget_add_css_class(save, "suggested-action");
  adw_header_bar_pack_end(header, save);
  adw_toolbar_view_add_top_bar(toolbar, GTK_WIDGET(header));

  GtkWidget* page = adw_preferences_page_new();
  GtkWidget* group = adw_preferences_group_new();
  adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(group), name.c_str());

  auto* context = new ExtensionSettingsDialog();
  context->app = this;
  context->pluginId = pluginId;
  context->dialog = dialog;

  for (const PluginSettingField& field : schema->fields) {
    std::string initial = field.default_value;
    if (values.contains(field.key)) {
      const nlohmann::json& raw = values.at(field.key);
      if (raw.is_string()) {
        initial = raw.get<std::string>();
      } else if (raw.is_boolean()) {
        initial = raw.get<bool>() ? "true" : "false";
      } else if (raw.is_number_integer()) {
        initial = std::to_string(raw.get<long long>());
      } else if (raw.is_number()) {
        initial = std::to_string(raw.get<double>());
      }
    }
    std::string label = LocalizedPluginLabel(field.label, UiLanguage(config_));
    if (label.empty()) label = field.key;

    GtkWidget* row = nullptr;
    if (field.type == "bool") {
      row = adw_switch_row_new();
      adw_switch_row_set_active(ADW_SWITCH_ROW(row), initial == "true");
    } else if (field.type == "choice") {
      row = adw_combo_row_new();
      GtkStringList* model = gtk_string_list_new(nullptr);
      gint selected = GTK_INVALID_LIST_POSITION;
      for (std::size_t i = 0; i < field.choices.size(); ++i) {
        gtk_string_list_append(model, field.choices[i].c_str());
        if (field.choices[i] == initial) {
          selected = static_cast<gint>(i);
        }
      }
      adw_combo_row_set_model(ADW_COMBO_ROW(row), G_LIST_MODEL(model));
      g_object_unref(model);
      if (selected != GTK_INVALID_LIST_POSITION) {
        adw_combo_row_set_selected(ADW_COMBO_ROW(row), selected);
      }
    } else {
      row = field.type == "password" ? adw_password_entry_row_new()
                                     : adw_entry_row_new();
      gtk_editable_set_text(GTK_EDITABLE(row), initial.c_str());
    }
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), label.c_str());
    adw_preferences_group_add(ADW_PREFERENCES_GROUP(group), row);
    context->fields.emplace_back(field, row);
  }

  adw_preferences_page_add(ADW_PREFERENCES_PAGE(page),
                           ADW_PREFERENCES_GROUP(group));
  adw_toolbar_view_set_content(toolbar, page);

  g_object_set_data_full(
      G_OBJECT(save), "extension-settings", context,
      [](gpointer data) {
        delete static_cast<ExtensionSettingsDialog*>(data);
      });
  g_signal_connect(save, "clicked",
                   G_CALLBACK(&Application::OnExtensionSettingsSave), this);
  g_signal_connect(
      dialog, "closed",
      G_CALLBACK(+[](AdwDialog*, gpointer data) {
        static_cast<ExtensionSettingsDialog*>(data)->dialog = nullptr;
      }),
      context);
  adw_dialog_set_child(dialog, GTK_WIDGET(toolbar));
  adw_dialog_present(dialog, window_);
}

void Application::OnExtensionSettingsSave(GtkButton* button, gpointer) {
  auto* context = static_cast<ExtensionSettingsDialog*>(
      g_object_get_data(G_OBJECT(button), "extension-settings"));
  if (context == nullptr || context->app == nullptr) return;
  nlohmann::json values = nlohmann::json::object();
  for (const auto& [field, row] : context->fields) {
    if (field.type == "bool") {
      values[field.key] = adw_switch_row_get_active(ADW_SWITCH_ROW(row)) != 0;
    } else if (field.type == "choice") {
      const guint selected = adw_combo_row_get_selected(ADW_COMBO_ROW(row));
      values[field.key] =
          selected < field.choices.size() ? field.choices[selected] : "";
    } else if (field.type == "number") {
      const char* text = gtk_editable_get_text(GTK_EDITABLE(row));
      const std::string raw = text == nullptr ? "" : text;
      try {
        values[field.key] = std::stoll(raw);
      } catch (const std::exception&) {
        values[field.key] = raw;
      }
    } else {
      const char* text = gtk_editable_get_text(GTK_EDITABLE(row));
      values[field.key] = text == nullptr ? "" : text;
    }
  }
  auto* app = context->app;
  const std::string pluginId = context->pluginId;
  if (context->dialog != nullptr) adw_dialog_close(context->dialog);
  app->worker_->Submit([app, pluginId, values] {
    std::string error;
    const bool ok = app->plugins_.SaveSettings(pluginId, values, error);
    PostToMainThread([app, ok, error] {
      app->Toast(ok ? Tr("设置已保存", "Settings saved",
                         UiLanguage(app->config_))
                    : error);
      if (ok) {
        for (const auto& page : app->pages_) page->Refresh();
      }
    });
  });
}

void Application::ShowExtensionLogin(const std::string& pluginId) {
  std::string name = pluginId;
  for (const PluginInfo& info : plugins_.Plugins()) {
    if (info.id == pluginId) {
      name = info.name.empty() ? info.id : info.name;
      break;
    }
  }

  AdwDialog* dialog = ADW_DIALOG(adw_dialog_new());
  adw_dialog_set_title(
      dialog, Tr("登录: ", "Sign in: ", UiLanguage(config_)).append(name).c_str());
  adw_dialog_set_content_width(dialog, 460);
  adw_dialog_set_content_height(dialog, 360);

  AdwToolbarView* toolbar = ADW_TOOLBAR_VIEW(adw_toolbar_view_new());
  AdwHeaderBar* header = ADW_HEADER_BAR(adw_header_bar_new());
  GtkWidget* submit = gtk_button_new_with_label(
      Tr("登录", "Sign in", UiLanguage(config_)).c_str());
  gtk_widget_add_css_class(submit, "suggested-action");
  adw_header_bar_pack_end(header, submit);
  adw_toolbar_view_add_top_bar(toolbar, GTK_WIDGET(header));

  GtkWidget* page = adw_preferences_page_new();
  GtkWidget* group = adw_preferences_group_new();
  adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(group), name.c_str());
  adw_preferences_group_set_description(
      ADW_PREFERENCES_GROUP(group),
      Tr("密码只用于换取令牌，不会保存。",
         "The password is only used to obtain a token and is not saved.",
         UiLanguage(config_))
          .c_str());
  GtkWidget* username = adw_entry_row_new();
  adw_preferences_row_set_title(
      ADW_PREFERENCES_ROW(username),
      Tr("用户名 / 邮箱", "Username / email", UiLanguage(config_)).c_str());
  GtkWidget* password = adw_password_entry_row_new();
  adw_preferences_row_set_title(
      ADW_PREFERENCES_ROW(password),
      Tr("密码", "Password", UiLanguage(config_)).c_str());
  adw_preferences_group_add(ADW_PREFERENCES_GROUP(group), username);
  adw_preferences_group_add(ADW_PREFERENCES_GROUP(group), password);
  adw_preferences_page_add(ADW_PREFERENCES_PAGE(page),
                           ADW_PREFERENCES_GROUP(group));
  adw_toolbar_view_set_content(toolbar, page);

  auto* context = new ExtensionLoginDialog();
  context->app = this;
  context->pluginId = pluginId;
  context->dialog = dialog;
  context->username = username;
  context->password = password;
  g_object_set_data_full(
      G_OBJECT(submit), "extension-login", context,
      [](gpointer data) { delete static_cast<ExtensionLoginDialog*>(data); });
  g_signal_connect(submit, "clicked",
                   G_CALLBACK(&Application::OnExtensionLoginSubmit), this);
  g_signal_connect(
      dialog, "closed",
      G_CALLBACK(+[](AdwDialog*, gpointer data) {
        static_cast<ExtensionLoginDialog*>(data)->dialog = nullptr;
      }),
      context);
  adw_dialog_set_child(dialog, GTK_WIDGET(toolbar));
  adw_dialog_present(dialog, window_);
}

void Application::OnExtensionLoginSubmit(GtkButton* button, gpointer) {
  auto* context = static_cast<ExtensionLoginDialog*>(
      g_object_get_data(G_OBJECT(button), "extension-login"));
  if (context == nullptr || context->app == nullptr) return;
  const char* username =
      gtk_editable_get_text(GTK_EDITABLE(context->username));
  const char* password =
      gtk_editable_get_text(GTK_EDITABLE(context->password));
  auto* app = context->app;
  const std::string pluginId = context->pluginId;
  const nlohmann::json credentials = {
      {"username", username == nullptr ? "" : username},
      {"password", password == nullptr ? "" : password},
  };
  if (context->dialog != nullptr) adw_dialog_close(context->dialog);
  app->worker_->Submit([app, pluginId, credentials] {
    const nlohmann::json result = app->plugins_.AuthLogin(pluginId, credentials);
    PostToMainThread([app, result] {
      if (result.value("ok", false)) {
        app->ApplyForumLogin(result);
        app->Toast(Tr("已登录", "Signed in", UiLanguage(app->config_)));
        return;
      }
      const nlohmann::json error =
          result.contains("error") && result.at("error").is_object()
              ? result.at("error")
              : nlohmann::json::object();
      app->Toast(error.value("message", Tr("登录失败", "Sign-in failed",
                                           UiLanguage(app->config_))));
    });
  });
}

void Application::ApplyForumLogin(const nlohmann::json& result) {
  if (result.contains("forum") && result.at("forum").is_object()) {
    const nlohmann::json& forum = result.at("forum");
    config_.forum.token = forum.value("token", std::string{});
    config_.forum.userId = forum.value("userId", std::string{});
    config_.forum.username = forum.value("username", std::string{});
    config_.forum.displayName = forum.value("displayName", std::string{});
    config_.Save();
  }
  // The forum account is shown on the account page and may gate extension
  // content, so refresh it together with the plugin navigation.
  RefreshAuthState();
  for (const auto& page : pages_) {
    if (std::string(page->Id()) == "me") page->Refresh();
  }
}

void Application::ApplyForumLogout(const nlohmann::json& result) {
  if (result.value("service", std::string{}) == "forum") {
    config_.forum = {};
    config_.Save();
  }
  RefreshAuthState();
  for (const auto& page : pages_) {
    if (std::string(page->Id()) == "me") page->Refresh();
  }
}

void Application::ShowSettings() {
  if (settings_window_ != nullptr) {
    gtk_window_present(GTK_WINDOW(settings_window_));
    return;
  }
  const PageContext ctx = MakeContext();
  GtkWidget* preferences = adw_preferences_window_new();
  settings_window_ = preferences;
  g_signal_connect(
      preferences, "destroy",
      G_CALLBACK(+[](GtkWidget*, gpointer data) {
        static_cast<Application*>(data)->settings_window_ = nullptr;
      }),
      this);
  gtk_window_set_title(GTK_WINDOW(preferences),
                       T(ctx, "设置", "Settings").c_str());
  gtk_window_set_transient_for(GTK_WINDOW(preferences), GTK_WINDOW(window_));
  gtk_window_set_default_size(GTK_WINDOW(preferences), 680, 560);

  GtkWidget* page = adw_preferences_page_new();

  GtkWidget* instances = adw_preferences_group_new();
  adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(instances),
                                  T(ctx, "实例", "Instances").c_str());
  adw_preferences_group_set_description(
      ADW_PREFERENCES_GROUP(instances),
      T(ctx,
        "主服务器 / 状态服务器 / 论坛留空表示使用同步值或默认值；"
        "地址变更立即生效。",
        "Leave main, status or forum empty to use the synced or default "
        "address; changes take effect immediately.")
          .c_str());

  GtkWidget* sync_row = adw_entry_row_new();
  adw_preferences_row_set_title(ADW_PREFERENCES_ROW(sync_row),
                                T(ctx, "同步源", "Sync source").c_str());
  gtk_editable_set_text(GTK_EDITABLE(sync_row),
                        config_.instance.syncUrl.c_str());
  adw_preferences_group_add(ADW_PREFERENCES_GROUP(instances), sync_row);

  GtkWidget* main_row = adw_entry_row_new();
  adw_preferences_row_set_title(
      ADW_PREFERENCES_ROW(main_row),
      T(ctx, "主服务器（留空自动）", "Main server (empty = automatic)")
          .c_str());
  gtk_editable_set_text(GTK_EDITABLE(main_row),
                        config_.instance.mainOverride.value_or("").c_str());
  adw_preferences_group_add(ADW_PREFERENCES_GROUP(instances), main_row);

  GtkWidget* status_row = adw_entry_row_new();
  adw_preferences_row_set_title(
      ADW_PREFERENCES_ROW(status_row),
      T(ctx, "状态服务器（留空自动）", "Status server (empty = automatic)")
          .c_str());
  gtk_editable_set_text(GTK_EDITABLE(status_row),
                        config_.instance.statusOverride.value_or("").c_str());
  adw_preferences_group_add(ADW_PREFERENCES_GROUP(instances), status_row);

  GtkWidget* forum_row = adw_entry_row_new();
  adw_preferences_row_set_title(
      ADW_PREFERENCES_ROW(forum_row),
      T(ctx, "论坛（留空自动）", "Forum (empty = automatic)").c_str());
  gtk_editable_set_text(GTK_EDITABLE(forum_row),
                        config_.instance.forumOverride.value_or("").c_str());
  adw_preferences_group_add(ADW_PREFERENCES_GROUP(instances), forum_row);

  auto* source_data = g_new0(SourceSettingsData, 1);
  source_data->app = this;
  source_data->entry = sync_row;
  source_data->main = main_row;
  source_data->status = status_row;
  source_data->forum = forum_row;
  g_object_set_data_full(G_OBJECT(preferences), "spark-source-settings",
                         source_data, g_free);

  GtkWidget* save_row = adw_action_row_new();
  adw_preferences_row_set_title(ADW_PREFERENCES_ROW(save_row),
                                T(ctx, "保存同步源", "Save source").c_str());
  GtkWidget* save_button =
      gtk_button_new_with_label(T(ctx, "保存", "Save").c_str());
  gtk_widget_set_valign(save_button, GTK_ALIGN_CENTER);
  adw_action_row_add_suffix(ADW_ACTION_ROW(save_row), save_button);
  g_signal_connect_data(save_button, "clicked",
                        G_CALLBACK(&Application::OnSaveSyncSource),
                        source_data, nullptr, G_CONNECT_DEFAULT);
  adw_preferences_group_add(ADW_PREFERENCES_GROUP(instances), save_row);

  GtkWidget* sync_button_row = adw_action_row_new();
  adw_preferences_row_set_title(ADW_PREFERENCES_ROW(sync_button_row),
                                T(ctx, "立即同步", "Sync now").c_str());
  GtkWidget* sync_button =
      gtk_button_new_with_label(T(ctx, "同步", "Sync").c_str());
  gtk_widget_set_valign(sync_button, GTK_ALIGN_CENTER);
  adw_action_row_add_suffix(ADW_ACTION_ROW(sync_button_row), sync_button);
  g_signal_connect_data(sync_button, "clicked",
                        G_CALLBACK(&Application::OnSyncNow), source_data,
                        nullptr, G_CONNECT_DEFAULT);
  adw_preferences_group_add(ADW_PREFERENCES_GROUP(instances),
                            sync_button_row);

  GtkWidget* save_address_row = adw_action_row_new();
  adw_preferences_row_set_title(
      ADW_PREFERENCES_ROW(save_address_row),
      T(ctx, "保存地址", "Save addresses").c_str());
  GtkWidget* save_address_button =
      gtk_button_new_with_label(T(ctx, "保存", "Save").c_str());
  gtk_widget_set_valign(save_address_button, GTK_ALIGN_CENTER);
  adw_action_row_add_suffix(ADW_ACTION_ROW(save_address_row),
                            save_address_button);
  g_signal_connect_data(save_address_button, "clicked",
                        G_CALLBACK(&Application::OnSaveInstanceOverrides),
                        source_data, nullptr, G_CONNECT_DEFAULT);
  adw_preferences_group_add(ADW_PREFERENCES_GROUP(instances),
                            save_address_row);

  adw_preferences_page_add(ADW_PREFERENCES_PAGE(page),
                           ADW_PREFERENCES_GROUP(instances));

  GtkWidget* notify_group = adw_preferences_group_new();
  adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(notify_group),
                                  T(ctx, "通知", "Notifications").c_str());
  adw_preferences_group_set_description(
      ADW_PREFERENCES_GROUP(notify_group),
      T(ctx,
        "扩展报告的新通知会同时显示在窗口内；开启后还会发送桌面系统通知。",
        "New notices reported by extensions appear in the window; when "
        "enabled they are also sent as desktop notifications.")
          .c_str());
  GtkWidget* desktop_notify = adw_switch_row_new();
  adw_preferences_row_set_title(
      ADW_PREFERENCES_ROW(desktop_notify),
      T(ctx, "桌面通知", "Desktop notifications").c_str());
  adw_switch_row_set_active(ADW_SWITCH_ROW(desktop_notify),
                            config_.desktopNotifications);
  g_signal_connect(desktop_notify, "notify::active",
                   G_CALLBACK(&Application::OnDesktopNotificationsToggled),
                   this);
  adw_preferences_group_add(ADW_PREFERENCES_GROUP(notify_group),
                            desktop_notify);
  adw_preferences_page_add(ADW_PREFERENCES_PAGE(page),
                           ADW_PREFERENCES_GROUP(notify_group));

  adw_preferences_page_add(ADW_PREFERENCES_PAGE(page),
                           ADW_PREFERENCES_GROUP(
                               BuildUnifiedPushSettingsGroup()));

  GtkWidget* appearance = adw_preferences_group_new();
  adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(appearance),
                                  T(ctx, "外观", "Appearance").c_str());
  adw_preferences_group_set_description(
      ADW_PREFERENCES_GROUP(appearance),
      T(ctx,
        "GTK 前端会跟随 GNOME 的深色模式、强调色和高对比度设置。",
        "The GTK frontend follows GNOME's dark mode, accent color and high "
        "contrast settings.")
          .c_str());

  GtkWidget* theme = adw_action_row_new();
  adw_preferences_row_set_title(ADW_PREFERENCES_ROW(theme),
                                T(ctx, "主题", "Theme").c_str());
  adw_action_row_set_subtitle(
      ADW_ACTION_ROW(theme),
      T(ctx, "跟随系统（libadwaita 默认）",
        "Follow the system (libadwaita default)")
          .c_str());
  adw_action_row_add_suffix(
      ADW_ACTION_ROW(theme),
      gtk_label_new(T(ctx, "自动", "Automatic").c_str()));
  adw_preferences_group_add(ADW_PREFERENCES_GROUP(appearance), theme);

  GtkWidget* language = adw_combo_row_new();
  adw_preferences_row_set_title(ADW_PREFERENCES_ROW(language),
                                T(ctx, "语言", "Language").c_str());
  const std::string ui_lang = UiLanguage(config_);
  language_tags_.clear();
  language_tags_.push_back("system");
  for (const std::string& tag : AvailableLanguageTags()) {
    if (std::find(language_tags_.begin(), language_tags_.end(), tag) ==
        language_tags_.end()) {
      language_tags_.push_back(tag);
    }
  }
  std::string preference = ToLower(Trim(config_.language));
  if (preference.empty() || preference == "auto" || preference == "follow") {
    preference = "system";
  }
  if (preference != "system" &&
      std::find(language_tags_.begin(), language_tags_.end(), preference) ==
          language_tags_.end()) {
    language_tags_.push_back(preference);
  }
  GtkStringList* language_model = gtk_string_list_new(nullptr);
  guint selected = 0;
  for (std::size_t i = 0; i < language_tags_.size(); ++i) {
    const std::string label =
        LanguageDisplayName(language_tags_[i], ui_lang);
    gtk_string_list_append(language_model, label.c_str());
    if (language_tags_[i] == preference) selected = static_cast<guint>(i);
  }
  adw_combo_row_set_model(ADW_COMBO_ROW(language),
                          G_LIST_MODEL(language_model));
  g_object_unref(language_model);
  adw_combo_row_set_selected(ADW_COMBO_ROW(language), selected);
  g_signal_connect(language, "notify::selected",
                   G_CALLBACK(&Application::OnLanguageChanged), this);
  adw_preferences_group_add(ADW_PREFERENCES_GROUP(appearance), language);

  GtkWidget* raw = adw_switch_row_new();
  adw_preferences_row_set_title(
      ADW_PREFERENCES_ROW(raw),
      T(ctx, "详情显示底层数据", "Show raw detail data").c_str());
  adw_switch_row_set_active(ADW_SWITCH_ROW(raw), config_.showRawDetails);
  g_signal_connect(raw, "notify::active",
                   G_CALLBACK(&Application::OnRawToggled), this);
  adw_preferences_group_add(ADW_PREFERENCES_GROUP(appearance), raw);

  adw_preferences_page_add(ADW_PREFERENCES_PAGE(page),
                           ADW_PREFERENCES_GROUP(appearance));

  GtkWidget* navigation = adw_preferences_group_new();
  adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(navigation),
                                  T(ctx, "顶栏", "Top bar").c_str());
  GtkWidget* topbar_row = adw_action_row_new();
  adw_preferences_row_set_title(ADW_PREFERENCES_ROW(topbar_row),
                                T(ctx, "顶栏元素", "Top bar entries").c_str());
  adw_action_row_set_subtitle(
      ADW_ACTION_ROW(topbar_row),
      T(ctx, "可见性、折叠与顺序",
        "Visibility, collapsed group and order")
          .c_str());
  adw_action_row_add_suffix(ADW_ACTION_ROW(topbar_row),
                            gtk_image_new_from_icon_name("go-next-symbolic"));
  gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(topbar_row), TRUE);
  g_signal_connect(topbar_row, "activated",
                   G_CALLBACK(&Application::OnTopBarSettings), this);
  adw_preferences_group_add(ADW_PREFERENCES_GROUP(navigation), topbar_row);
  adw_preferences_page_add(ADW_PREFERENCES_PAGE(page),
                           ADW_PREFERENCES_GROUP(navigation));

  // Extension manager. The switch persists immediately; pages and top bar
  // entries are rebuilt at startup, so the change is announced as such.
  GtkWidget* extensions = adw_preferences_group_new();
  adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(extensions),
                                  T(ctx, "扩展", "Extensions").c_str());
  adw_preferences_group_set_description(
      ADW_PREFERENCES_GROUP(extensions),
      T(ctx,
        "停用后扩展不再提供页面、动作和顶栏入口；设置与登录状态保留。",
        "A disabled extension contributes no pages, actions or top bar "
        "entries; its settings and sign-in stay.")
          .c_str());
  const std::vector<PluginEntry> plugin_entries = plugins_.Entries();
  if (plugin_entries.empty()) {
    AddInfoRow(extensions, T(ctx, "未安装扩展", "No extensions installed"),
               "");
  }
  for (const PluginEntry& entry : plugin_entries) {
    GtkWidget* row = adw_switch_row_new();
    adw_preferences_row_set_title(
        ADW_PREFERENCES_ROW(row),
        (entry.info.name.empty() ? entry.info.id : entry.info.name).c_str());
    std::string subtitle;
    if (!entry.info.version.empty()) subtitle = entry.info.version;
    if (entry.serverKind == "host") {
      if (!subtitle.empty()) subtitle += " · ";
      subtitle += entry.serverService;
    } else if (entry.serverKind == "custom") {
      if (!subtitle.empty()) subtitle += " · ";
      subtitle += entry.serverUrl.empty() ? T(ctx, "自定义服务器",
                                              "custom server")
                                          : entry.serverUrl;
    }
    if (!subtitle.empty()) subtitle += " · ";
    subtitle += std::to_string(entry.pageCount) + T(ctx, " 个页面",
                                                      " pages") +
                " · " + std::to_string(entry.actionCount) +
                T(ctx, " 个动作", " actions");
    adw_action_row_set_subtitle(ADW_ACTION_ROW(row), subtitle.c_str());
    adw_switch_row_set_active(ADW_SWITCH_ROW(row), entry.enabled);
    g_object_set_data_full(G_OBJECT(row), "plugin-id",
                           g_strdup(entry.info.id.c_str()), g_free);
    g_signal_connect(row, "notify::active",
                     G_CALLBACK(&Application::OnExtensionToggled), this);

    if (entry.hasSettings) {
      GtkWidget* settings = gtk_button_new_with_label(
          T(ctx, "设置", "Settings").c_str());
      g_object_set_data_full(G_OBJECT(settings), "plugin-id",
                             g_strdup(entry.info.id.c_str()), g_free);
      g_signal_connect(
          settings, "clicked",
          G_CALLBACK(+[](GtkButton* button, gpointer data) {
            auto* self = static_cast<Application*>(data);
            const char* id = static_cast<const char*>(
                g_object_get_data(G_OBJECT(button), "plugin-id"));
            if (id != nullptr) self->ShowExtensionSettings(id);
          }),
          this);
      adw_action_row_add_suffix(ADW_ACTION_ROW(row), settings);
    }

    const nlohmann::json auth = plugins_.AuthStatus(entry.info.id);
    if (auth.value("service", std::string{}) == "forum" &&
        !auth.value("authenticated", false)) {
      GtkWidget* login = gtk_button_new_with_label(
          T(ctx, "登录", "Sign in").c_str());
      g_object_set_data_full(G_OBJECT(login), "plugin-id",
                             g_strdup(entry.info.id.c_str()), g_free);
      g_signal_connect(
          login, "clicked",
          G_CALLBACK(+[](GtkButton* button, gpointer data) {
            auto* self = static_cast<Application*>(data);
            const char* id = static_cast<const char*>(
                g_object_get_data(G_OBJECT(button), "plugin-id"));
            if (id != nullptr) self->ShowExtensionLogin(id);
          }),
          this);
      adw_action_row_add_suffix(ADW_ACTION_ROW(row), login);
    }

    adw_preferences_group_add(ADW_PREFERENCES_GROUP(extensions), row);
  }
  adw_preferences_page_add(ADW_PREFERENCES_PAGE(page),
                           ADW_PREFERENCES_GROUP(extensions));

  // Global shortcuts: the module only declares what it does; the key is
  // typed here and validated by core.
  const std::vector<PluginShortcut> shortcuts = plugins_.Shortcuts();
  if (!shortcuts.empty()) {
    GtkWidget* shortcut_group = adw_preferences_group_new();
    adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(shortcut_group),
                                    T(ctx, "快捷键", "Shortcuts").c_str());
    adw_preferences_group_set_description(
        ADW_PREFERENCES_GROUP(shortcut_group),
        T(ctx,
          "Ctrl+字母 或 F1–F12；清空输入框可取消绑定。",
          "Ctrl+letter or F1-F12; clear the field to remove the binding.")
            .c_str());
    for (const PluginShortcut& shortcut : shortcuts) {
      std::string pluginName = shortcut.pluginId;
      for (const PluginInfo& info : plugins_.Plugins()) {
        if (info.id == shortcut.pluginId) {
          pluginName = info.name.empty() ? info.id : info.name;
          break;
        }
      }
      std::string title = LocalizedPluginLabel(shortcut.title, ctx.lang);
      if (title.empty()) title = shortcut.entryId;
      std::string description =
          LocalizedPluginLabel(shortcut.description, ctx.lang);

      GtkWidget* row = adw_entry_row_new();
      const std::string label =
          pluginName + " / " + (description.empty() ? title : description);
      adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), label.c_str());
      for (const ShortcutBinding& binding : config_.shortcuts) {
        if (binding.id == shortcut.id) {
          gtk_editable_set_text(GTK_EDITABLE(row), binding.key.c_str());
          break;
        }
      }
      g_object_set_data_full(G_OBJECT(row), "shortcut-id",
                             g_strdup(shortcut.id.c_str()), g_free);
      g_signal_connect(row, "apply",
                       G_CALLBACK(&Application::OnShortcutKeyApplied), this);
      adw_preferences_group_add(ADW_PREFERENCES_GROUP(shortcut_group), row);
    }
    adw_preferences_page_add(ADW_PREFERENCES_PAGE(page),
                             ADW_PREFERENCES_GROUP(shortcut_group));
  }

  const std::vector<PluginNotification> notifications = plugins_.Notifications();
  if (!notifications.empty()) {
    GtkWidget* notice_group = adw_preferences_group_new();
    adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(notice_group),
                                    T(ctx, "最近通知", "Recent notifications").c_str());
    const std::size_t count = std::min<std::size_t>(notifications.size(), 10);
    for (std::size_t i = 0; i < count; ++i) {
      const PluginNotification& notification =
          notifications[notifications.size() - 1 - i];
      std::string name = notification.pluginId;
      for (const PluginInfo& info : plugins_.Plugins()) {
        if (info.id == notification.pluginId) {
          name = info.name.empty() ? info.id : info.name;
          break;
        }
      }
      const std::string label =
          (notification.level >= 2 ? T(ctx, "[错误] ", "[error] ")
           : notification.level == 1 ? T(ctx, "[警告] ", "[warn] ")
                                     : std::string{}) +
          name;
      AddInfoRow(notice_group, label, notification.message);
    }
    adw_preferences_page_add(ADW_PREFERENCES_PAGE(page),
                             ADW_PREFERENCES_GROUP(notice_group));
  }

  GtkWidget* accounts = adw_preferences_group_new();
  adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(accounts),
                                  T(ctx, "账号", "Accounts").c_str());
  AddInfoRow(accounts, "Spark ORG",
             !config_.HasCredentials()
                 ? T(ctx, "未登录", "Not signed in")
                 : (config_.token.username.empty() &&
                            config_.session.username.empty()
                        ? T(ctx, "已登录", "Signed in")
                        : (config_.token.username.empty()
                               ? config_.session.username
                               : config_.token.username)));
  AddInfoRow(accounts, T(ctx, "论坛账号", "Forum account"),
             config_.forum.Empty()
                 ? T(ctx, "未登录", "Not signed in")
                 : (config_.forum.displayName.empty()
                        ? config_.forum.username
                        : config_.forum.displayName));
  if (config_.forum.Empty()) {
    GtkWidget* forum_username = adw_entry_row_new();
    adw_preferences_row_set_title(
        ADW_PREFERENCES_ROW(forum_username),
        T(ctx, "论坛用户名 / 邮箱", "Forum username / email").c_str());
    gtk_editable_set_text(GTK_EDITABLE(forum_username),
                          config_.forum.username.c_str());
    adw_preferences_group_add(ADW_PREFERENCES_GROUP(accounts), forum_username);

    GtkWidget* forum_password = adw_password_entry_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(forum_password),
                                  T(ctx, "论坛密码", "Forum password").c_str());
    adw_preferences_group_add(ADW_PREFERENCES_GROUP(accounts), forum_password);

    GtkWidget* login_row = adw_action_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(login_row),
                                  T(ctx, "登录论坛", "Sign in to forum").c_str());
    GtkWidget* login_button =
        gtk_button_new_with_label(T(ctx, "登录", "Sign in").c_str());
    gtk_widget_set_valign(login_button, GTK_ALIGN_CENTER);
    adw_action_row_add_suffix(ADW_ACTION_ROW(login_row), login_button);
    adw_preferences_group_add(ADW_PREFERENCES_GROUP(accounts), login_row);

    auto* forum_data = g_new0(ForumLoginSettingsData, 1);
    forum_data->app = this;
    forum_data->username = forum_username;
    forum_data->password = forum_password;
    g_object_set_data_full(G_OBJECT(preferences), "spark-forum-login",
                           forum_data, g_free);
    g_signal_connect_data(login_button, "clicked",
                          G_CALLBACK(&Application::OnForumLogin), forum_data,
                          nullptr, G_CONNECT_DEFAULT);
  } else {
    GtkWidget* logout_row = adw_action_row_new();
    adw_preferences_row_set_title(
        ADW_PREFERENCES_ROW(logout_row),
        T(ctx, "退出论坛", "Sign out of forum").c_str());
    GtkWidget* logout_button =
        gtk_button_new_with_label(T(ctx, "退出登录", "Sign out").c_str());
    gtk_widget_set_valign(logout_button, GTK_ALIGN_CENTER);
    adw_action_row_add_suffix(ADW_ACTION_ROW(logout_row), logout_button);
    adw_preferences_group_add(ADW_PREFERENCES_GROUP(accounts), logout_row);
    g_signal_connect(logout_button, "clicked",
                     G_CALLBACK(&Application::OnForumLogout), this);
  }
  adw_preferences_page_add(ADW_PREFERENCES_PAGE(page),
                           ADW_PREFERENCES_GROUP(accounts));

  adw_preferences_window_add(ADW_PREFERENCES_WINDOW(preferences),
                             ADW_PREFERENCES_PAGE(page));
  gtk_window_present(GTK_WINDOW(preferences));
}

void Application::ShowTopBarSettings() {
  const std::string lang = UiLanguage(config_);
  AdwDialog* dialog = ADW_DIALOG(adw_dialog_new());
  adw_dialog_set_title(
      dialog, Tr("顶栏元素", "Top bar entries", lang).c_str());
  adw_dialog_set_content_width(dialog, 640);
  adw_dialog_set_content_height(dialog, 620);

  AdwToolbarView* toolbar = ADW_TOOLBAR_VIEW(adw_toolbar_view_new());
  AdwHeaderBar* header = ADW_HEADER_BAR(adw_header_bar_new());
  adw_toolbar_view_add_top_bar(toolbar, GTK_WIDGET(header));

  GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
  gtk_widget_set_margin_top(box, 18);
  gtk_widget_set_margin_bottom(box, 18);
  gtk_widget_set_margin_start(box, 18);
  gtk_widget_set_margin_end(box, 18);
  gtk_box_append(
      GTK_BOX(box),
      MakeDimLabel(
          Tr("列表顺序就是顶栏顺序；折叠的元素收进“已折叠”。",
             "List order is top bar order; collapsed entries go into the "
             "collapsed group.",
             lang),
          true));

  topbar_settings_list_ = gtk_list_box_new();
  gtk_list_box_set_selection_mode(GTK_LIST_BOX(topbar_settings_list_),
                                  GTK_SELECTION_NONE);
  gtk_widget_add_css_class(topbar_settings_list_, "boxed-list");
  FillTopBarSettingsList();
  gtk_box_append(GTK_BOX(box), MakeScrolled(topbar_settings_list_));
  adw_toolbar_view_set_content(toolbar, box);
  adw_dialog_set_child(dialog, GTK_WIDGET(toolbar));

  g_signal_connect(
      dialog, "closed",
      G_CALLBACK(+[](AdwDialog*, gpointer data) {
        static_cast<Application*>(data)->topbar_settings_list_ = nullptr;
      }),
      this);
  adw_dialog_present(dialog, settings_window_ != nullptr ? settings_window_
                                                          : window_);
}

void Application::FillTopBarSettingsList() {
  if (topbar_settings_list_ == nullptr) return;
  ClearListBox(GTK_LIST_BOX(topbar_settings_list_));
  const std::string lang = UiLanguage(config_);

  for (int i = 0; i < static_cast<int>(topbar_.size()); ++i) {
    const TopBarItem& item = topbar_[static_cast<std::size_t>(i)];
    GtkWidget* row = gtk_list_box_row_new();
    gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(row), FALSE);

    GtkWidget* outer = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_set_margin_top(outer, 12);
    gtk_widget_set_margin_bottom(outer, 12);
    gtk_widget_set_margin_start(outer, 12);
    gtk_widget_set_margin_end(outer, 12);

    GtkWidget* head = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget* title = MakeLabel(item.title, "heading", false);
    gtk_widget_set_hexpand(title, TRUE);
    std::string kind = Tr("页面", "Page", lang);
    if (item.kind == TopBarItem::Kind::PluginAction) {
      kind = Tr("插件", "Plugin", lang);
      if (!item.subtitle.empty()) kind += " · " + item.subtitle;
    }
    gtk_box_append(GTK_BOX(head), title);
    gtk_box_append(GTK_BOX(head), MakeDimLabel(kind, false));

    GtkWidget* controls = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget* shown = gtk_switch_new();
    gtk_switch_set_active(GTK_SWITCH(shown), item.visible);
    g_object_set_data(G_OBJECT(shown), "topbar-index", GINT_TO_POINTER(i + 1));
    g_signal_connect(shown, "notify::active",
                     G_CALLBACK(&Application::OnTopBarVisible), this);

    GtkWidget* collapsed = gtk_switch_new();
    gtk_switch_set_active(GTK_SWITCH(collapsed), item.collapsed);
    g_object_set_data(G_OBJECT(collapsed), "topbar-index",
                      GINT_TO_POINTER(i + 1));
    g_signal_connect(collapsed, "notify::active",
                     G_CALLBACK(&Application::OnTopBarCollapsed), this);

    GtkWidget* spacer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_hexpand(spacer, TRUE);

    GtkWidget* up = gtk_button_new_from_icon_name("go-up-symbolic");
    gtk_widget_add_css_class(up, "flat");
    gtk_widget_set_sensitive(up, i > 0);
    g_object_set_data(G_OBJECT(up), "topbar-index", GINT_TO_POINTER(i + 1));
    g_object_set_data(G_OBJECT(up), "topbar-delta", GINT_TO_POINTER(-1));
    g_signal_connect(up, "clicked", G_CALLBACK(&Application::OnTopBarMove),
                     this);

    GtkWidget* down = gtk_button_new_from_icon_name("go-down-symbolic");
    gtk_widget_add_css_class(down, "flat");
    gtk_widget_set_sensitive(down, i + 1 < static_cast<int>(topbar_.size()));
    g_object_set_data(G_OBJECT(down), "topbar-index", GINT_TO_POINTER(i + 1));
    g_object_set_data(G_OBJECT(down), "topbar-delta", GINT_TO_POINTER(1));
    g_signal_connect(down, "clicked", G_CALLBACK(&Application::OnTopBarMove),
                     this);

    gtk_box_append(GTK_BOX(controls),
                   MakeDimLabel(Tr("显示", "Shown", lang), false));
    gtk_box_append(GTK_BOX(controls), shown);
    gtk_box_append(GTK_BOX(controls),
                   MakeDimLabel(Tr("折叠", "Collapse", lang), false));
    gtk_box_append(GTK_BOX(controls), collapsed);
    gtk_box_append(GTK_BOX(controls), spacer);
    gtk_box_append(GTK_BOX(controls), up);
    gtk_box_append(GTK_BOX(controls), down);

    gtk_box_append(GTK_BOX(outer), head);
    gtk_box_append(GTK_BOX(outer), controls);
    gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), outer);
    gtk_list_box_append(GTK_LIST_BOX(topbar_settings_list_), row);
  }
}

void Application::OnTopBarSettings(GtkWidget*, gpointer data) {
  static_cast<Application*>(data)->ShowTopBarSettings();
}

void Application::OnTopBarVisible(GObject* object, GParamSpec*, gpointer data) {
  auto* self = static_cast<Application*>(data);
  const int index =
      GPOINTER_TO_INT(g_object_get_data(object, "topbar-index")) - 1;
  if (index < 0 || index >= static_cast<int>(self->topbar_.size())) return;
  TopBarItem& item = self->topbar_[static_cast<std::size_t>(index)];
  item.visible = gtk_switch_get_active(GTK_SWITCH(object));
  if (!item.visible && item.id == self->last_collapsed_id_) {
    self->last_collapsed_id_.clear();
  }
  self->SaveTopBarPrefs();
  self->RebuildSidebarLists();
}

void Application::OnTopBarCollapsed(GObject* object, GParamSpec*,
                                    gpointer data) {
  auto* self = static_cast<Application*>(data);
  const int index =
      GPOINTER_TO_INT(g_object_get_data(object, "topbar-index")) - 1;
  if (index < 0 || index >= static_cast<int>(self->topbar_.size())) return;
  TopBarItem& item = self->topbar_[static_cast<std::size_t>(index)];
  item.collapsed = gtk_switch_get_active(GTK_SWITCH(object));
  if (!item.collapsed && item.id == self->last_collapsed_id_) {
    self->last_collapsed_id_.clear();
  }
  self->SaveTopBarPrefs();
  self->RebuildSidebarLists();
}

void Application::OnTopBarMove(GtkButton* button, gpointer data) {
  auto* self = static_cast<Application*>(data);
  const int index =
      GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "topbar-index")) - 1;
  const int delta =
      GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "topbar-delta"));
  const int target = index + delta;
  if (index < 0 || index >= static_cast<int>(self->topbar_.size()) ||
      target < 0 || target >= static_cast<int>(self->topbar_.size())) {
    return;
  }
  std::swap(self->topbar_[static_cast<std::size_t>(index)],
            self->topbar_[static_cast<std::size_t>(target)]);
  self->SaveTopBarPrefs();
  self->FillTopBarSettingsList();
  self->RebuildSidebarLists();
}

void Application::ShowAbout() {
  static const char* developers[] = {"Jianyin Li", nullptr};
#if ADW_CHECK_VERSION(1, 5, 0)
  AdwDialog* about = ADW_DIALOG(adw_about_dialog_new());
  adw_about_dialog_set_application_name(ADW_ABOUT_DIALOG(about), "Spark ORG");
  adw_about_dialog_set_application_icon(ADW_ABOUT_DIALOG(about), "spark-tui");
  adw_about_dialog_set_developer_name(ADW_ABOUT_DIALOG(about), "Spark ORG");
  adw_about_dialog_set_version(ADW_ABOUT_DIALOG(about), SPARK_TUI_VERSION);
  adw_about_dialog_set_website(ADW_ABOUT_DIALOG(about),
                               "https://sparkorg.dpdns.org");
  adw_about_dialog_set_issue_url(
      ADW_ABOUT_DIALOG(about),
      "https://github.com/Spark-Org-IM/spark-client/issues");
  adw_about_dialog_set_copyright(ADW_ABOUT_DIALOG(about),
                                 "© 2026 Spark ORG");
  adw_about_dialog_set_license_type(ADW_ABOUT_DIALOG(about),
                                    GTK_LICENSE_MIT_X11);
  adw_about_dialog_set_developers(ADW_ABOUT_DIALOG(about), developers);
  adw_dialog_present(about, window_);
#else
  GtkWidget* about = adw_about_window_new();
  adw_about_window_set_application_name(ADW_ABOUT_WINDOW(about), "Spark ORG");
  adw_about_window_set_application_icon(ADW_ABOUT_WINDOW(about), "spark-tui");
  adw_about_window_set_developer_name(ADW_ABOUT_WINDOW(about), "Spark ORG");
  adw_about_window_set_version(ADW_ABOUT_WINDOW(about), SPARK_TUI_VERSION);
  adw_about_window_set_website(ADW_ABOUT_WINDOW(about),
                               "https://sparkorg.dpdns.org");
  adw_about_window_set_issue_url(
      ADW_ABOUT_WINDOW(about),
      "https://github.com/Spark-Org-IM/spark-client/issues");
  adw_about_window_set_copyright(ADW_ABOUT_WINDOW(about),
                                 "© 2026 Spark ORG");
  adw_about_window_set_license_type(ADW_ABOUT_WINDOW(about),
                                    GTK_LICENSE_MIT_X11);
  adw_about_window_set_developers(ADW_ABOUT_WINDOW(about), developers);
  gtk_window_set_transient_for(GTK_WINDOW(about), GTK_WINDOW(window_));
  gtk_window_present(GTK_WINDOW(about));
#endif
}

void Application::OnRowActivated(GtkListBox*, GtkListBoxRow* row,
                                 gpointer data) {
  if (row == nullptr) return;
  auto* self = static_cast<Application*>(data);
  const auto* id = static_cast<const char*>(
      g_object_get_data(G_OBJECT(row), "topbar-id"));
  if (id != nullptr) self->ActivateTopBarId(id);
}

void Application::OnSettings(GSimpleAction*, GVariant*, gpointer data) {
  static_cast<Application*>(data)->ShowSettings();
}

void Application::OnUnifiedPushOpen(GSimpleAction*, GVariant* parameter,
                                    gpointer data) {
  auto* self = static_cast<Application*>(data);
  self->Activate();
  if (parameter == nullptr || !g_variant_is_of_type(parameter, G_VARIANT_TYPE_STRING)) {
    return;
  }
  self->OpenUnifiedPush(g_variant_get_string(parameter, nullptr));
}

void Application::OnAbout(GSimpleAction*, GVariant*, gpointer data) {
  static_cast<Application*>(data)->ShowAbout();
}

void Application::OnQuit(GSimpleAction*, GVariant*, gpointer data) {
  auto* self = static_cast<Application*>(data);
  g_application_quit(G_APPLICATION(self->app_));
}

void Application::OnRefresh(GSimpleAction*, GVariant*, gpointer data) {
  auto* self = static_cast<Application*>(data);
  Page* page = self->CurrentPage();
  if (page == nullptr) return;
  page->Refresh();
  self->Toast(T(self->MakeContext(), "正在刷新…", "Refreshing…"));
}

void Application::OnSplitCollapsed(GObject* object, GParamSpec*, gpointer data) {
  auto* self = static_cast<Application*>(data);
  if (self->sidebar_button_ == nullptr) return;
  const gboolean collapsed =
      adw_navigation_split_view_get_collapsed(ADW_NAVIGATION_SPLIT_VIEW(object));
  gtk_widget_set_visible(self->sidebar_button_, collapsed);
  if (!collapsed) {
    adw_navigation_split_view_set_show_content(
        ADW_NAVIGATION_SPLIT_VIEW(object), TRUE);
  }
}

void Application::OnToggleSidebar(GtkButton*, gpointer data) {
  auto* self = static_cast<Application*>(data);
  if (self->split_ == nullptr) return;
  const gboolean show_content = adw_navigation_split_view_get_show_content(
      ADW_NAVIGATION_SPLIT_VIEW(self->split_));
  adw_navigation_split_view_set_show_content(
      ADW_NAVIGATION_SPLIT_VIEW(self->split_), !show_content);
}

void Application::OnLanguageChanged(GObject* object, GParamSpec*, gpointer data) {
  auto* self = static_cast<Application*>(data);
  const guint selected = adw_combo_row_get_selected(ADW_COMBO_ROW(object));
  if (selected < self->language_tags_.size()) {
    self->config_.language = self->language_tags_[selected];
  }
  self->config_.Save();
  self->Toast(Tr("语言将在重启后生效", "Language changes take effect after restart",
                 UiLanguage(self->config_)));
}

void Application::OnRawToggled(GObject* object, GParamSpec*, gpointer data) {
  auto* self = static_cast<Application*>(data);
  self->config_.showRawDetails = adw_switch_row_get_active(ADW_SWITCH_ROW(object));
  self->config_.Save();
}

void Application::OnDesktopNotificationsToggled(GObject* object, GParamSpec*,
                                                gpointer data) {
  auto* self = static_cast<Application*>(data);
  self->config_.desktopNotifications =
      adw_switch_row_get_active(ADW_SWITCH_ROW(object)) != 0;
  self->config_.Save();
}

void Application::OnSaveSyncSource(GtkButton*, gpointer data) {
  auto* shared = static_cast<SourceSettingsData*>(data);
  if (shared == nullptr || shared->app == nullptr || shared->entry == nullptr) {
    return;
  }
  auto* app = shared->app;
  const PageContext ctx = app->MakeContext();
  const auto url = NormalizeUrl(
      Trim(gtk_editable_get_text(GTK_EDITABLE(shared->entry))));
  if (!url) {
    app->Toast(T(ctx, "同步源地址无效", "Invalid sync source URL"));
    return;
  }
  if (*url == app->config_.instance.syncUrl) {
    app->Toast(T(ctx, "同步源未变化", "The sync source is unchanged"));
    return;
  }
  app->config_.instance.syncUrl = *url;
  app->config_.Save();
  app->Toast(T(ctx, "同步源已保存", "Sync source saved"));
}

void Application::OnSyncNow(GtkButton*, gpointer data) {
  auto* shared = static_cast<SourceSettingsData*>(data);
  if (shared == nullptr || shared->app == nullptr || shared->entry == nullptr) {
    return;
  }
  auto* app = shared->app;
  const PageContext ctx = app->MakeContext();
  const auto url = NormalizeUrl(
      Trim(gtk_editable_get_text(GTK_EDITABLE(shared->entry))));
  if (!url) {
    app->Toast(T(ctx, "同步源地址无效", "Invalid sync source URL"));
    return;
  }
  if (app->syncing_) {
    app->Toast(T(ctx, "同步进行中，请稍候", "A sync is already running"));
    return;
  }
  app->config_.instance.syncUrl = *url;
  app->config_.Save();
  std::string error;
  if (!app->SyncServiceSource(&error)) {
    app->Toast(T(ctx, "同步未启动: ", "Sync not started: ") + error);
  }
}

void Application::OnSaveInstanceOverrides(GtkButton*, gpointer data) {
  auto* shared = static_cast<SourceSettingsData*>(data);
  if (shared == nullptr || shared->app == nullptr) return;
  auto* app = shared->app;
  const PageContext ctx = app->MakeContext();

  const auto read = [](GtkWidget* row) {
    const char* text = row == nullptr
                           ? nullptr
                           : gtk_editable_get_text(GTK_EDITABLE(row));
    return Trim(text == nullptr ? "" : text);
  };

  // An empty field clears the manual value (automatic); a missing value
  // means "unchanged" and is only used by the plugin bridge.
  std::optional<std::string> main = std::string();
  std::optional<std::string> status = std::string();
  std::optional<std::string> forum = std::string();
  const std::string main_text = read(shared->main);
  if (!main_text.empty()) {
    main = NormalizeUrl(main_text);
    if (!main) {
      app->Toast(T(ctx, "主服务器地址无效", "Invalid main server URL"));
      return;
    }
  }
  const std::string status_text = read(shared->status);
  if (!status_text.empty()) {
    status = NormalizeUrl(status_text);
    if (!status) {
      app->Toast(T(ctx, "状态服务器地址无效", "Invalid status server URL"));
      return;
    }
  }
  const std::string forum_text = read(shared->forum);
  if (!forum_text.empty()) {
    forum = NormalizeUrl(forum_text);
    if (!forum) {
      app->Toast(T(ctx, "论坛服务器地址无效", "Invalid forum server URL"));
      return;
    }
  }
  app->SaveInstanceOverrides(std::move(main), std::move(status),
                             std::move(forum));
}

void Application::OnForumLogin(GtkButton*, gpointer data) {
  auto* ctx_data = static_cast<ForumLoginSettingsData*>(data);
  if (ctx_data == nullptr || ctx_data->app == nullptr || ctx_data->busy) {
    return;
  }
  Application* app = ctx_data->app;
  const char* user = ctx_data->username == nullptr
                         ? nullptr
                         : gtk_editable_get_text(GTK_EDITABLE(ctx_data->username));
  const char* password =
      ctx_data->password == nullptr
          ? nullptr
          : gtk_editable_get_text(GTK_EDITABLE(ctx_data->password));
  const std::string username = Trim(user == nullptr ? "" : user);
  const std::string secret = password == nullptr ? "" : password;
  const std::string lang = UiLanguage(app->config_);
  if (username.empty()) {
    app->Toast(Tr("请输入用户名或邮箱", "Enter a username or email", lang));
    return;
  }
  if (secret.empty()) {
    app->Toast(Tr("请输入密码", "Enter your password", lang));
    return;
  }

  ctx_data->busy = true;
  const std::string forum_url = app->config_.EffectiveForum();
  const bool insecure = app->config_.insecure;
  app->worker_->Submit([app, lang, forum_url, insecure, username, secret] {
    auto auth = ForumSignIn(forum_url, insecure, username, secret);
    if (auth.ok && !auth.value.userId.empty()) {
      auto who = ForumWhoAmI(forum_url, insecure, auth.value.token,
                             auth.value.userId);
      if (who.ok) {
        if (!who.value.username.empty()) {
          auth.value.username = who.value.username;
        }
        if (!who.value.displayName.empty()) {
          auth.value.displayName = who.value.displayName;
        }
      }
    }
    PostToMainThread([app, lang, auth, username] {
      if (app->settings_window_ != nullptr) {
        auto* live = static_cast<ForumLoginSettingsData*>(g_object_get_data(
            G_OBJECT(app->settings_window_), "spark-forum-login"));
        if (live != nullptr) live->busy = false;
      }
      if (!auth.ok) {
        app->Toast(Tr("论坛登录失败: ", "Forum sign-in failed: ", lang) +
                   auth.error.ToString());
        return;
      }
      if (auth.value.token.empty()) {
        app->Toast(Tr("论坛没有返回令牌",
                      "The forum did not return a token", lang));
        return;
      }
      app->config_.forum.token = auth.value.token;
      app->config_.forum.userId = auth.value.userId;
      app->config_.forum.username =
          auth.value.username.empty() ? username : auth.value.username;
      app->config_.forum.displayName = auth.value.displayName;
      if (app->config_.forum.displayName.empty()) {
        app->config_.forum.displayName = app->config_.forum.username;
      }
      app->config_.Save();
      app->Toast(Tr("论坛登录成功", "Signed in to the forum", lang));
      app->RefreshPages();
      if (app->settings_window_ != nullptr) app->RefreshSettings();
    });
  });
}

void Application::OnForumLogout(GtkButton*, gpointer data) {
  auto* self = static_cast<Application*>(data);
  if (self == nullptr) return;
  self->config_.forum = {};
  self->config_.Save();
  self->Toast(Tr("已退出论坛登录", "Signed out of the forum",
                 UiLanguage(self->config_)));
  self->RefreshPages();
  self->RefreshSettings();
}

namespace {

// Maps a GTK key event to the canonical shortcut form used by core.
std::string ShortcutKeyFromGtk(guint keyval, GdkModifierType state) {
  if ((state & GDK_CONTROL_MASK) != 0) {
    const guint lower = gdk_keyval_to_lower(keyval);
    if (lower >= GDK_KEY_a && lower <= GDK_KEY_z) {
      return "ctrl-" + std::string(1, static_cast<char>('a' + lower - GDK_KEY_a));
    }
  }
  if (keyval >= GDK_KEY_F1 && keyval <= GDK_KEY_F12) {
    return "f" + std::to_string(keyval - GDK_KEY_F1 + 1);
  }
  return {};
}

}  // namespace

void Application::OnShortcutKeyApplied(GtkEditable* editable, gpointer data) {
  auto* self = static_cast<Application*>(data);
  GtkWidget* row = GTK_WIDGET(editable);
  const char* id =
      static_cast<const char*>(g_object_get_data(G_OBJECT(row), "shortcut-id"));
  if (id == nullptr) return;
  const char* text = gtk_editable_get_text(editable);
  const std::string value = Trim(text == nullptr ? "" : text);
  if (value.empty()) {
    self->config_.shortcuts.erase(
        std::remove_if(self->config_.shortcuts.begin(),
                       self->config_.shortcuts.end(),
                       [&](const ShortcutBinding& binding) {
                         return binding.id == id;
                       }),
        self->config_.shortcuts.end());
    self->config_.Save();
    self->Toast(Tr("已清除绑定", "Binding cleared",
                   UiLanguage(self->config_)));
    return;
  }
  const auto normalized = NormalizeShortcutKey(value);
  if (!normalized) {
    self->Toast(Tr("只支持 Ctrl+字母 或 F1–F12",
                   "Only Ctrl+letter or F1-F12", UiLanguage(self->config_)));
    return;
  }
  if (ShortcutKeyTaken(self->config_.shortcuts, *normalized, id)) {
    self->Toast(Tr("这个按键已被占用", "That key is already bound",
                   UiLanguage(self->config_)));
    return;
  }
  bool replaced = false;
  for (ShortcutBinding& binding : self->config_.shortcuts) {
    if (binding.id != id) continue;
    binding.key = *normalized;
    replaced = true;
    break;
  }
  if (!replaced) {
    self->config_.shortcuts.push_back(ShortcutBinding{id, *normalized});
  }
  self->config_.Save();
  self->Toast(Tr("已绑定: ", "Bound: ", UiLanguage(self->config_)) +
              *normalized);
}

gboolean Application::OnWindowKey(GtkEventControllerKey*, guint keyval,
                                  guint, GdkModifierType state,
                                  gpointer data) {
  auto* self = static_cast<Application*>(data);
  const std::string key = ShortcutKeyFromGtk(keyval, state);
  if (key.empty()) return FALSE;
  for (const ShortcutBinding& binding : self->config_.shortcuts) {
    if (binding.key != key) continue;
    self->RunGlobalShortcut(binding.id);
    return TRUE;
  }
  return FALSE;
}

void Application::RunGlobalShortcut(const std::string& shortcutId) {
  worker_->Submit([this, shortcutId] {
    nlohmann::json result;
    std::string error;
    const bool ok = plugins_.RunShortcut(shortcutId, nlohmann::json::object(),
                                         result, error);
    PostToMainThread([this, ok, result, error] {
      if (!ok) {
        Toast(error);
        return;
      }
      const std::string message = result.value("message", std::string{});
      if (!message.empty()) Toast(message);
      const std::string page = result.value("page", std::string{});
      if (page.empty()) return;
      const std::string item = result.value("item", std::string{});
      for (const auto& entry : pages_) {
        if (entry->Id() != page) continue;
        if (!item.empty()) entry->OpenItemId(item);
        ShowPage(page);
        break;
      }
    });
  });
}

void Application::OnExtensionToggled(GObject* object, GParamSpec*,
                                     gpointer data) {
  auto* self = static_cast<Application*>(data);
  const char* id =
      static_cast<const char*>(g_object_get_data(object, "plugin-id"));
  if (id == nullptr) return;
  const bool enabled = adw_switch_row_get_active(ADW_SWITCH_ROW(object));
  std::string error;
  if (!self->plugins_.SetEnabled(id, enabled, error)) {
    self->Toast(error);
    return;
  }
  const std::string lang = UiLanguage(self->config_);
  self->Toast(Tr(enabled ? "已启用，重启后生效"
                         : "已停用，重启后生效",
                 enabled ? "Enabled; takes effect after a restart"
                         : "Disabled; takes effect after a restart",
                 lang));
}

}  // namespace spark::gtk
