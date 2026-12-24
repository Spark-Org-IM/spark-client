#pragma once

#include <QDialog>
#include <QListWidget>
#include <QMainWindow>
#include <QObject>
#include <QStackedWidget>

class QPushButton;
class QSystemTrayIcon;
class QVBoxLayout;

#include <atomic>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "api/client.h"
#include "config.h"
#include "plugin/host.h"
#include "push/payload.h"
#include "qt/page.h"
#include "worker.h"

namespace spark::qt {

class Application : public QObject {
 public:
  // `startup_sync` mirrors --no-sync: when false the service source is not
  // fetched on launch, but the settings page can still sync on demand.
  explicit Application(Config config, bool startup_sync = true,
                       std::string unified_push_open = {});
  ~Application() override;

  Application(const Application&) = delete;
  Application& operator=(const Application&) = delete;

  // Creates the window on first call, then shows it.
  void Activate();

  // Rebuilds plugin actions / navigation and refreshes pages after the
  // account token or scopes changed (sign-in, sign-out, expired token).
  void RefreshAuthState();

  bool eventFilter(QObject* watched, QEvent* event) override;

  // Handles a notification/approval descriptor produced by
  // `spark-client --unifiedpush-open`.
  void OpenUnifiedPush(const std::string& json);

 private:
  void BuildWindow();
  void BuildPages();
  PageContext MakeContext();
  Page* CurrentPage();
  void ShowPage(const std::string& id);
  void Toast(const std::string& message);
  void DrainPluginNotifications();
  void ShowSettings();
  void UpdateTray();
  void ShowTrayMessage(const std::string& title, const std::string& body,
                       int level);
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
  void ShowPluginActionDialog(const PluginAction& action);
  void ShowExtensionSettings(const std::string& pluginId);
  void ShowExtensionLogin(const std::string& pluginId);
  // Applies credentials returned by PluginHost::AuthLogin / AuthLogout on the
  // UI thread, then refreshes the account-dependent UI.
  void ApplyForumLogin(const nlohmann::json& result);
  void ApplyForumLogout(const nlohmann::json& result);
  void ShowTopBarSettings();
  void FillTopBarRows(QVBoxLayout* rows);
  void SaveTopBarPrefs();
  void RunGlobalShortcut(const std::string& shortcutId);

  // Linux UnifiedPush (D-Bus Connector2). Registration runs on the worker and
  // the resulting config is applied back on the UI thread.
  void HandleUnifiedPushAuthState();
  void PromptUnifiedPush();
  void BeginUnifiedPushEnable();
  void ShowUnifiedPushDistributorDialog(
      const std::vector<std::string>& available);
  void StartUnifiedPushRegister(bool enable);
  void StartUnifiedPushUnregister();
  void StartUnifiedPushDistributorChange(
      const std::string& old_distributor);
  void OpenPushApproval(const PushPayload& payload);
  void OpenPushNotice(const std::string& id);
  QWidget* BuildUnifiedPushSettingsSection();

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
  void RebuildSidebar();
  void ShowCollapsedList(bool show);
  void UpdateCollapsedLabel();
  void SetSidebarVisible(bool visible);
  void ApplyWindowWidth(int width);
  void SelectSidebarPage(const std::string& pageId);
  void ActivateTopBarId(const std::string& id);
  bool PageIsVisible(const std::string& pageId) const;
  std::string FirstVisiblePage() const;

  Config config_;
  ApiClient api_;
  PluginHost plugins_;
  std::vector<std::unique_ptr<Page>> pages_;
  std::vector<PluginAction> pluginActions_;
  std::vector<TopBarItem> topbar_;
  std::unique_ptr<Worker> worker_;
  bool startup_sync_ = true;
  bool syncing_ = false;
  std::atomic<bool> running_{true};

  QMainWindow* window_ = nullptr;
  QStackedWidget* stack_ = nullptr;
  // The sidebar is a stack: the regular list, and the "Collapsed" sub-list
  // with its back row. Hiding the stack hides the whole navigation column.
  QStackedWidget* sidebar_stack_ = nullptr;
  QListWidget* sidebar_ = nullptr;
  QListWidget* collapsed_list_ = nullptr;
  QWidget* collapsed_page_ = nullptr;
  QPushButton* sidebar_toggle_ = nullptr;
  QDialog* settings_dialog_ = nullptr;
  QSystemTrayIcon* tray_ = nullptr;
  // Set when the user explicitly quits (tray menu / about to quit) so the
  // window close event is no longer intercepted and hidden to the tray.
  bool quitting_ = false;
  // Title of the collapsed entry last opened, shown on the "Collapsed" row.
  std::string last_collapsed_id_;
  // True while the window is narrower than the breakpoint; only used to
  // detect crossings so a manual toggle is not undone on every resize.
  bool narrow_ = false;
  std::string current_page_ = "me";
  std::string pending_push_open_;
  bool push_busy_ = false;
  bool push_prompt_open_ = false;
  bool push_auth_active_ = false;
  int push_generation_ = 0;
};

}  // namespace spark::qt
