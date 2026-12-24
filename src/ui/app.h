#pragma once

#include <array>
#include <atomic>
#include <optional>
#include <string>
#include <vector>

#include <ftxui/component/event.hpp>
#include <ftxui/component/screen_interactive.hpp>
#include <ftxui/dom/elements.hpp>
#include <nlohmann/json.hpp>

#include "api/client.h"
#include "api/models.h"
#include "config.h"
#include "forum/auth.h"
#include "options.h"
#include "plugin/host.h"
#include "ui/extension_view.h"
#include "worker.h"

namespace spark {

class App {
 public:
  App(Options opts, Config cfg);
  int Run();

 private:
  // Web content lives in extensions now; the shell keeps the extension hub
  // and the account page.
  enum class Tab {
    Extensions = 0,
    Me = 1,
  };
  enum class Mode {
    Browse,
    LoginMenu,    // choose Spark ORG or forum sign-in
    Login,        // Spark ORG device-code flow
    PasswordLogin, // Spark ORG username + password (+ second factor)
    ForumLogin,   // Flarum username / password form
    Settings,          // settings menu
    InstanceSettings,  // service sources / instance addresses
    SourceReview,      // review source changes + token probes
    PluginMenu,        // optional plugin action list
    PluginForm,        // field form for one plugin action
    PluginManager,     // enable / disable installed plugins and extensions
    ExtensionSettings, // settings form from settings_schema_json
    ExtensionLogin,    // username / password for an extension's server
    ShortcutSettings,  // global extension shortcuts (user-bound keys)
    Notifications,     // notification history
    TopBarSettings,    // visibility / collapsed / order of top bar entries
    UnifiedPushPrompt,    // one-time offer to enable desktop push
    UnifiedPushSettings,  // Linux UnifiedPush switch / distributor / status
  };

  struct LoginState {
    bool active = false;
    std::string status;
    DeviceCode code;
  };

  struct LoginMenuState {
    int selected = 0;
  };

  // Username/password sign-in for the main site. The session cookie is the
  // default credential; after signing in the user may ask for a personal
  // token as well, which keeps the client usable after the cookie expires.
  // The pending cookies stay in memory only.
  struct PasswordLoginState {
    enum class Step { Credentials, TwoFactor, AskToken, Sudo };

    Step step = Step::Credentials;
    int field = 0;  // 0 username, 1 password, 2 code, 3 sudo factor
    bool save_token = false;  // "同时保存个人令牌" checkbox
    std::string username;
    std::string password;
    std::string saved_password;
    std::string code;
    std::string cookie;
    std::string sudo_code;
    std::string sudo_password;
    bool sudo_use_password = false;
    bool sudo_tried_password = false;
    bool sudo_email_sent = false;
    // True when the sudo code being entered was mailed to the account: the
    // verify call must name the method, because the server otherwise assumes
    // TOTP for bare codes.
    bool sudo_email_code = false;
    std::array<std::size_t, 4> cursors{};
    std::string status;
    bool busy = false;
  };

  struct ForumLoginState {
    int field = 0;  // 0 username / email, 1 password
    std::size_t cursor = 0;
    std::string username;
    std::string password;
    std::string status;
    bool busy = false;
  };

  struct SourceReviewState {
    Config pending;
    std::vector<std::string> changes;
    int spark_probe = 2;  // 2 = not needed, 1 ok, 0 rejected, -1 unreachable
    int forum_probe = 2;
    bool busy = false;
    bool logged_out_spark = false;
    bool logged_out_forum = false;
    int generation = 0;
    int base_generation = 0;
    std::string message;
  };

  struct PluginMenuState {
    int selected = 0;
  };

  struct PluginManagerState {
    int selected = 0;
    std::string message;
    int confirm = 0;         // 1 = clear data confirmation
    std::string prompt;      // "backup" / "import" while typing a path
    std::string buffer;
    std::size_t cursor = 0;
  };

  struct ExtensionSettingsState {
    std::string pluginId;
    std::vector<PluginSettingField> fields;
    std::vector<std::string> values;
    std::vector<std::size_t> cursors;
    int field = 0;
    bool busy = false;
    std::string message;
    int generation = 0;
  };

  struct ExtensionLoginState {
    std::string pluginId;
    int field = 0;  // 0 username, 1 password
    std::string username;
    std::string password;
    std::size_t cursor = 0;
    bool busy = false;
    std::string message;
    int generation = 0;
  };

  struct ShortcutSettingsState {
    int selected = 0;
    bool editing = false;
    std::string message;
  };

  struct PluginFormState {
    int action = 0;
    int field = 0;
    std::vector<std::string> values;
    std::vector<std::size_t> cursors;
    bool busy = false;
    bool from_topbar = false;
    std::string message;
    int generation = 0;
  };

  struct TopBarEntry {
    enum class Kind { Page, PluginAction, PluginPage };
    std::string id;
    std::string title;
    std::string subtitle;
    Kind kind = Kind::Page;
    Tab page = Tab::Extensions;
    int action = -1;  // index into pluginActions_
    // Set for Kind::PluginPage: the extension page opened by this entry.
    std::string extensionPlugin;
    std::string extensionPage;
    bool visible = true;
    bool collapsed = false;
  };

  struct TopBarSettingsState {
    int selected = 0;
    std::string message;
  };

  struct UnifiedPushState {
    int selected = 0;  // 0 switch, 1 distributor, 2 status, 3 register, 4 refresh
    int promptSelected = 0;
    bool busy = false;
    std::string message;
    std::vector<std::string> distributors;
    int generation = 0;
  };

  struct SettingsState {
    int selected = 0;  // settings menu entry
    int field = 0;     // 0 sync, 1 main, 2 status, 3 forum
    std::string sync;
    std::string main;
    std::string status;
    std::string forum;
    std::size_t cursor = 0;
    std::string message;
    bool syncing = false;
  };

  // Data loading ------------------------------------------------------------
  void LoadSiteAsync();
  void ApplySiteInfo();
  void LoadMe();
  void StartSourceReview(Config pending, std::vector<std::string> changes);
  void ProbeSourceReview();
  void ApplySourceReview();
  bool SourceReviewBlocked() const;
  std::optional<std::string> EditTextDocument(
      const std::string& initial, const std::string& prefix,
      std::string& error);
  void StartLogin();
  void PollLogin(DeviceCode code, int generation);
  void OnLoginSuccess(const DeviceToken& token);
  void CancelLogin();
  void OpenPasswordLogin();
  void CancelPasswordLogin();
  void SubmitPasswordLogin();
  void AdoptSession(const std::string& cookie, const std::string& username,
                    int generation);
  void StartSudoForToken(int generation);
  void SubmitSudoForToken();
  void CheckSudoForToken(int generation, const nlohmann::json& status,
                         bool after_verify);
  void FinishPasswordLogin();
  void MintTokenFromSession(const std::string& cookie, int generation);
  void OpenLoginMenu();
  void OpenForumLogin();
  void SubmitForumLogin();
  void OnForumLoginSuccess(const ForumSession& session,
                           const std::string& submitted_username);
  void CancelForumLogin();
  void Logout();
  void LogoutForum();
  void SwitchTab(Tab tab);
  void CycleLanguage();
  void CycleUiLanguage();
  void RefreshCurrent();
  void StartStartupSync();
  void OpenSettings();
  // Linux UnifiedPush (shared core, see src/push/).
  void MaybePromptUnifiedPush();
  void BeginUnifiedPushEnable();
  void StartUnifiedPushRegister(bool enable);
  void StartUnifiedPushUnregister();
  void StartUnifiedPushDistributorChange(
      const std::string& old_distributor);
  void RefreshUnifiedPushDistributors();
  void OpenUnifiedPushSettings();
  void OpenUnifiedPushDescriptor(const std::string& json);
  void RespondUnifiedPushPrompt(bool enable);
  void OpenInstanceSettings();
  void OpenPlugins();
  void OpenPluginManager();
  void OpenExtensionSettings(const std::string& pluginId);
  void SaveExtensionSettings();
  void OpenExtensionLogin(const std::string& pluginId);
  void SubmitExtensionLogin();
  void OpenShortcutSettings();
  void OpenNotifications();
  void RunGlobalShortcut(const std::string& shortcutId);
  void OpenPluginAction(int index);
  void OpenPluginActionFromTopBar(int index);
  void RunPluginAction();
  void ApplyPluginRefresh(const std::string& target);
  void RebuildTopBar();
  void SaveTopBarPrefs();
  void OpenTopBarSettings();
  std::vector<int> TopBarBarItems() const;
  std::string TopBarCollapseLabel() const;
  void MoveTopBarSelection(int delta);
  void ActivateTopBarItem(int index);
  // Steps through the top bar's pages (built-in and contributed) by `delta`
  // and opens the selected one. Returns false when there is no page entry.
  bool CycleTopBarPage(int delta);
  void RefreshVisiblePluginActions();
  // Rebuilds the action list and top bar after the token/scopes changed.
  void RefreshAuthUi();
  // Applies forum credentials returned by PluginHost::AuthLogin on the UI
  // thread and refreshes the account-dependent UI.
  void ApplyPluginForumLogin(const nlohmann::json& result);
  bool PluginActionAllowed(const PluginAction& action) const;
  void EnsureVisibleTab();
  void SyncNow();
  void ApplyInstanceChange();
  bool SaveSettings();
  // Shared service-source sync used by the settings page (F5) and by the
  // plugin instance bridge. Returns false when a sync or source review is
  // already running; the outcome is written to the status line.
  bool SyncServiceSource(std::string& error);

  // Service-source bridge for plugins (plugin/api.h instance_* callbacks).
  // All three run on the UI thread through PluginHost.
  nlohmann::json PluginInstanceInfo() const;
  bool ApplyPluginInstanceSettings(const nlohmann::json& overrides,
                                   std::string& error);

  void ResetContent();

  // Helpers -----------------------------------------------------------------
  bool LoggedIn() const;
  bool ForumLoggedIn() const { return !cfg_.forum.token.empty(); }
  std::string ForumAccountLabel() const;
  std::string T(const std::string& zh, const std::string& en) const;
  std::string UiLanguagePreference() const;
  std::string UiLanguageDisplay() const;
  void SaveConfig();
  void SetStatus(std::string status);
  std::string Hints() const;

  // Rendering ---------------------------------------------------------------
  ftxui::Element Render();
  ftxui::Element Header();
  ftxui::Element TabBar();
  ftxui::Element Content();
  ftxui::Element SourceReviewView();
  ftxui::Element MeView();
  ftxui::Element LoginMenuView();
  ftxui::Element LoginView();
  ftxui::Element PasswordLoginView();
  ftxui::Element ForumLoginView();
  ftxui::Element SettingsMenuView();
  ftxui::Element InstanceSettingsView();
  ftxui::Element PluginMenuView();
  ftxui::Element PluginFormView();
  ftxui::Element PluginManagerView();
  ftxui::Element ExtensionSettingsView();
  ftxui::Element ExtensionLoginView();
  ftxui::Element ShortcutSettingsView();
  ftxui::Element NotificationsView();
  ftxui::Element TopBarStrip();
  ftxui::Element TopBarSettingsView();
  ftxui::Element UnifiedPushPromptView();
  ftxui::Element UnifiedPushSettingsView();
  ftxui::Element HelpView();

  // Events ------------------------------------------------------------------
  bool HandleEvent(ftxui::Event event);
  bool HandleSourceReviewKey(ftxui::Event event);
  bool HandleLoginMenuKey(ftxui::Event event);
  bool HandlePasswordLoginKey(ftxui::Event event);
  bool HandleForumLoginKey(ftxui::Event event);
  bool HandleSettingsMenuKey(ftxui::Event event);
  bool HandleInstanceSettingsKey(ftxui::Event event);
  bool HandlePluginMenuKey(ftxui::Event event);
  bool HandlePluginFormKey(ftxui::Event event);
  bool HandlePluginManagerKey(ftxui::Event event);
  bool HandleExtensionSettingsKey(ftxui::Event event);
  bool HandleExtensionLoginKey(ftxui::Event event);
  bool HandleShortcutSettingsKey(ftxui::Event event);
  bool HandleNotificationsKey(ftxui::Event event);
  bool HandleTopBarSettingsKey(ftxui::Event event);
  bool HandleUnifiedPushPromptKey(ftxui::Event event);
  bool HandleUnifiedPushSettingsKey(ftxui::Event event);
  std::string& SettingsField();

  Options opts_;
  Config cfg_;
  ApiClient api_;
  PluginHost plugins_;
  ftxui::ScreenInteractive screen_ =
      ftxui::ScreenInteractive::Fullscreen();
  Worker worker_;
  // Pages contributed by ABI 2 extensions (the forum is the first one).
  ExtensionView extensions_;

  SiteInfo site_;
  std::string lang_;
  Tab tab_ = Tab::Extensions;
  Mode mode_ = Mode::Browse;
  bool help_ = false;
  int helpScroll_ = 0;
  bool quitConfirm_ = false;

  nlohmann::json me_;
  bool meRaw_ = false;
  bool siteLoading_ = false;
  bool meLoading_ = false;
  int meScroll_ = 0;

  LoginState login_;
  LoginMenuState loginMenu_;
  ForumLoginState forumLogin_;
  PasswordLoginState passwordLogin_;
  std::atomic<int> loginGeneration_{0};
  std::atomic<int> forumLoginGeneration_{0};
  std::atomic<int> passwordLoginGeneration_{0};

  SourceReviewState sourceReview_;
  PluginMenuState pluginMenu_;
  PluginFormState pluginForm_;
  PluginManagerState pluginManager_;
  ExtensionSettingsState extensionSettings_;
  ExtensionLoginState extensionLogin_;
  ShortcutSettingsState shortcutSettings_;
  int notificationScroll_ = 0;
  std::vector<PluginAction> pluginActions_;
  std::vector<TopBarEntry> topBar_;
  int topBarSelected_ = 0;  // index into topBar_, or -1 for the collapsed item
  bool topBarFocused_ = false;
  bool topBarStripOpen_ = false;
  int topBarStripSelected_ = 0;
  std::string topBarCollapsedId_;
  TopBarSettingsState topBarSettings_;
  std::vector<int> visiblePluginActions_;  // indexes into pluginActions_

  // Bumped whenever the user saves instance settings; a startup sync that
  // completes afterwards is discarded so it cannot overwrite newer values.
  int instanceGeneration_ = 0;

  // True while StartInstanceSync is in flight. Mirrored into
  // settings_.syncing so the settings page keeps rendering it.
  bool syncing_ = false;

  SettingsState settings_;
  UnifiedPushState push_;
  bool push_auth_active_ = false;

  std::string status_;
};

}  // namespace spark
