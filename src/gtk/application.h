#pragma once

#include <adwaita.h>
#include <gtk/gtk.h>

#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "api/client.h"
#include "config.h"
#include "gtk/page.h"
#include "plugin/host.h"
#include "push/payload.h"
#include "worker.h"

namespace spark::gtk {

class Application {
 public:
  Application(AdwApplication* app, Config config, bool startup_sync = true,
              std::string unified_push_open = {});
  ~Application();

  Application(const Application&) = delete;
  Application& operator=(const Application&) = delete;

  void Activate();

  // Rebuilds plugin actions / navigation and refreshes pages after the
  // account token or scopes changed (sign-in, sign-out, expired token).
  void RefreshAuthState();

  // Handles a notification/approval descriptor delivered by
  // `spark-client --unifiedpush-open` (also forwarded to a running instance
  // through org.freedesktop.Application.ActivateAction).
  void OpenUnifiedPush(const std::string& json);

 private:
  void BuildWindow();
  void BuildPages();
  void InstallActions();
  PageContext MakeContext();
  Page* CurrentPage();
  void ShowPage(const std::string& id);
  void PushDetail(const std::string& title, GtkWidget* content);
  void Toast(const std::string& message);
  // Shows the messages extensions queued through the host.
  void DrainPluginNotifications();
  void ShowSettings();
  void StartStartupSync();
  void ApplyInstanceChange();
  void RefreshPages();
  // Applies the manual addresses the caller provided. An empty optional means
  // "leave unchanged"; an engaged optional with an empty string clears the
  // override. `sync` empty falls back to kDefaultSyncUrl. A new forum address
  // is probed with the current token before the change is committed.
  bool SaveInstanceOverrides(std::optional<std::string> main,
                             std::optional<std::string> status,
                             std::optional<std::string> forum,
                             std::optional<std::string> sync = std::nullopt,
                             std::string* error = nullptr);
  // Shared by the settings "Sync now" button and the plugin instance bridge.
  // Returns false with `error` when a sync is already running or cannot start;
  // on success the outcome is reported through Toast and ApplyInstanceChange.
  bool SyncServiceSource(std::string* error);
  void RefreshSettings();
  void ShowAbout();
  void ShowTopBarSettings();
  // Applies credentials returned by PluginHost::AuthLogin / AuthLogout on the
  // UI thread, then refreshes the account-dependent UI.
  void ApplyForumLogin(const nlohmann::json& result);
  void ApplyForumLogout(const nlohmann::json& result);

  // Linux UnifiedPush (D-Bus Connector2). Registration runs on the worker;
  // the result is applied back on the UI thread.
  void HandleUnifiedPushAuthState();
  void PromptUnifiedPush();
  void BeginUnifiedPushEnable();
  void ShowUnifiedPushDistributorDialog(
      const std::vector<std::string>& available);
  void StartUnifiedPushRegister(bool enable);
  void StartUnifiedPushUnregister();
  void StartUnifiedPushDistributorChange(const std::string& old_distributor);
  void OpenPushApproval(const PushPayload& payload);
  void OpenPushNotice(const std::string& id);
  GtkWidget* BuildUnifiedPushSettingsGroup();

  struct TopBarItem {
    enum class Kind { Page, PluginAction };
    std::string id;
    std::string title;
    std::string subtitle;
    Kind kind = Kind::Page;
    std::string pageId;
    int action = -1;  // index into pluginActions_
    bool visible = true;
    bool collapsed = false;
  };

  void RebuildTopBarItems();
  void SaveTopBarPrefs();
  void RebuildSidebarLists();
  void FillTopBarSettingsList();
  void ShowSidebarCollapsed(bool collapsed);
  void UpdateCollapseLabel();
  void SelectSidebarPage(const std::string& pageId);
  void ActivateTopBarId(const std::string& id);
  bool PageIsVisible(const std::string& pageId) const;
  std::string FirstVisiblePage() const;
  GtkWidget* MakeTopBarRow(const TopBarItem& item);
  GtkWidget* MakeCollapseRow();

  static void OnRowActivated(GtkListBox* box, GtkListBoxRow* row,
                             gpointer data);
  static void OnCollapsedRowActivated(GtkListBox* box, GtkListBoxRow* row,
                                      gpointer data);
  static void OnCollapseRowActivated(GtkListBox* box, GtkListBoxRow* row,
                                     gpointer data);
  static void OnSidebarBack(GtkButton* button, gpointer data);
  static void OnTopBarSettings(GtkWidget* row, gpointer data);
  static void OnTopBarVisible(GObject* object, GParamSpec* spec,
                              gpointer data);
  static void OnTopBarCollapsed(GObject* object, GParamSpec* spec,
                                gpointer data);
  static void OnTopBarMove(GtkButton* button, gpointer data);
  static void OnSettings(GSimpleAction* action, GVariant* parameter,
                         gpointer data);
  static void OnUnifiedPushOpen(GSimpleAction* action, GVariant* parameter,
                                gpointer data);
  static void OnAbout(GSimpleAction* action, GVariant* parameter,
                      gpointer data);
  static void OnQuit(GSimpleAction* action, GVariant* parameter,
                     gpointer data);
  static void OnRefresh(GSimpleAction* action, GVariant* parameter,
                        gpointer data);
  static void OnToggleSidebar(GtkButton* button, gpointer data);
  static void OnSplitCollapsed(GObject* object, GParamSpec* spec,
                               gpointer data);
  static void OnLanguageChanged(GObject* object, GParamSpec* spec,
                                gpointer data);
  static void OnRawToggled(GObject* object, GParamSpec* spec, gpointer data);
  static void OnDesktopNotificationsToggled(GObject* object, GParamSpec* spec,
                                            gpointer data);
  static void OnSaveSyncSource(GtkButton* button, gpointer data);
  static void OnSyncNow(GtkButton* button, gpointer data);
  static void OnSaveInstanceOverrides(GtkButton* button, gpointer data);
  static void OnForumLogin(GtkButton* button, gpointer data);
  static void OnForumLogout(GtkButton* button, gpointer data);
  static void OnExtensionToggled(GObject* object, GParamSpec* spec,
                                 gpointer data);
  void ShowExtensionSettings(const std::string& pluginId);
  void ShowExtensionLogin(const std::string& pluginId);
  static void OnExtensionSettingsSave(GtkButton* button, gpointer data);
  static void OnExtensionLoginSubmit(GtkButton* button, gpointer data);
  static void OnShortcutKeyApplied(GtkEditable* editable, gpointer data);
  static gboolean OnWindowKey(GtkEventControllerKey* controller, guint keyval,
                              guint keycode, GdkModifierType state,
                              gpointer data);
  void RunGlobalShortcut(const std::string& shortcutId);

  AdwApplication* app_ = nullptr;
  Config config_;
  ApiClient api_;
  PluginHost plugins_;
  std::vector<std::unique_ptr<Page>> pages_;
  std::vector<PluginAction> pluginActions_;
  std::vector<TopBarItem> topbar_;
  std::unique_ptr<Worker> worker_;
  std::atomic<bool> running_{true};
  bool startup_sync_ = true;
  bool syncing_ = false;

  GtkWidget* window_ = nullptr;
  GtkWidget* navigation_ = nullptr;
  AdwNavigationPage* root_page_ = nullptr;
  GtkWidget* split_ = nullptr;
  GtkWidget* sidebar_button_ = nullptr;
  GtkWidget* stack_ = nullptr;
  GtkWidget* sidebar_stack_ = nullptr;
  GtkWidget* sidebar_main_list_ = nullptr;
  GtkWidget* sidebar_collapsed_list_ = nullptr;
  GtkWidget* sidebar_collapsed_page_ = nullptr;
  GtkWidget* sidebar_collapse_row_ = nullptr;
  GtkWidget* sidebar_collapse_label_ = nullptr;
  GtkWidget* topbar_settings_list_ = nullptr;
  GtkWidget* settings_window_ = nullptr;
  GtkWidget* toast_overlay_ = nullptr;
  bool sidebar_collapsed_ = false;
  std::string last_collapsed_id_;
  std::string current_page_ = "home";
  std::string pending_push_open_;
  std::vector<std::string> language_tags_;
  bool push_busy_ = false;
  bool push_prompt_open_ = false;
  bool push_auth_active_ = false;
  bool push_suppress_switch_ = false;
};

}  // namespace spark::gtk
