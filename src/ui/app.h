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
  enum class Tab {
    Home = 0,
    News = 1,
    Contact = 2,
    Platform = 3,
    Search = 4,
    Extensions = 5,
    Me = 6,
  };
  enum class Mode {
    Browse,
    Detail,
    HomeManage,  // home-news picks
    NewsMenu,    // news edit / history / delete
    NewsHistory,  // news revision list
    LoginMenu,    // choose Spark ORG or forum sign-in
    Login,        // Spark ORG device-code flow
    ForumLogin,   // Flarum username / password form
    Settings,          // settings menu
    InstanceSettings,  // service sources / instance addresses
    SourceReview,      // review source changes + token probes
    PluginMenu,        // optional plugin action list
    PluginForm,        // field form for one plugin action
    PluginManager,     // enable / disable installed plugins and extensions
    TopBarSettings,    // visibility / collapsed / order of top bar entries
  };

  struct ListState {
    std::vector<ListItem> items;
    int selected = 0;
    int total = 0;
    bool hasMore = false;
    bool loaded = false;
    bool loading = false;
    int generation = 0;
  };

  struct LoginState {
    bool active = false;
    std::string status;
    DeviceCode code;
  };

  struct LoginMenuState {
    int selected = 0;
  };

  struct ForumLoginState {
    int field = 0;  // 0 username / email, 1 password
    std::size_t cursor = 0;
    std::string username;
    std::string password;
    std::string status;
    bool busy = false;
  };

  struct HomePickEntry {
    std::string slug;
    std::string title;
    bool picked = false;
  };

  struct HomeManageState {
    std::vector<HomePickEntry> items;
    int selected = 0;
    int max = 5;
    bool loading = false;
    bool busy = false;
    std::string error;
    std::string message;
    int generation = 0;
  };

  struct NewsManageState {
    ListItem item;
    int selected = 0;
    bool busy = false;
    std::string message;
    int confirm = 0;  // 1 = delete confirmation
    int generation = 0;
  };

  struct HistoryEntry {
    std::string id;
    std::string op;
    std::string actor;
    std::string note;
    std::string createdAt;
    nlohmann::json payload;
  };

  struct NewsHistoryState {
    std::string slug;
    std::string title;
    std::vector<HistoryEntry> entries;
    int selected = 0;
    bool loading = false;
    std::string error;
    std::string message;
    int confirm = 0;
    int generation = 0;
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
    Tab page = Tab::Home;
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

  struct HomeState {
    std::vector<ListItem> news;
    int total = 0;
    bool loaded = false;
    bool loading = false;
    int generation = 0;
    std::string error;
  };

  // Data loading ------------------------------------------------------------
  void LoadSiteSync();
  void LoadHome();
  void LoadList(Tab tab, bool append);
  void LoadMe();
  void OpenHomeManage();
  void LoadHomeManage();
  void ToggleHomePick();
  void ReorderHomePicks(int direction);
  void StartSourceReview(Config pending, std::vector<std::string> changes);
  void ProbeSourceReview();
  void ApplySourceReview();
  bool SourceReviewBlocked() const;
  void OpenNewsMenu();
  void StartNewsEdit(bool is_new);
  void DeleteSelectedNews();
  void StartNewsHistory();
  void RevertSelectedHistory();
  void OpenNewsEditor(const nlohmann::json& body, bool is_new);
  std::optional<nlohmann::json> EditJsonDocument(
      const nlohmann::json& initial, const std::string& prefix,
      std::string& error);
  std::optional<std::string> EditTextDocument(
      const std::string& initial, const std::string& prefix,
      std::string& error);
  void RunSearch();
  void OpenDetail();
  void StartLogin();
  void PollLogin(DeviceCode code, int generation);
  void OnLoginSuccess(const DeviceToken& token);
  void CancelLogin();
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
  void OpenCurrent();
  void ImportContactPgp();
  void StartStartupSync();
  void OpenSettings();
  void OpenInstanceSettings();
  void OpenPlugins();
  void OpenPluginManager();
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
  void RefreshVisiblePluginActions();
  bool PluginActionAllowed(const PluginAction& action) const;
  void EnsureVisibleTab();
  bool SaveSettings();
  void SyncNow();
  void ApplyInstanceChange();
  void ResetContent();

  // Helpers -----------------------------------------------------------------
  ListState& ListFor(Tab tab);
  ListState& CurrentList();
  bool LoggedIn() const;
  bool ForumLoggedIn() const { return !cfg_.forum.token.empty(); }
  std::string ForumAccountLabel() const;
  std::string T(const std::string& zh, const std::string& en) const;
  std::string UiLanguagePreference() const;
  std::string UiLanguageDisplay() const;
  void SaveConfig();
  void SetStatus(std::string status);
  std::string Hints() const;
  std::string ItemUrl(const ListItem& item) const;
  void MoveSelection(int delta);

  // Rendering ---------------------------------------------------------------
  ftxui::Element Render();
  ftxui::Element Header();
  ftxui::Element TabBar();
  ftxui::Element Content();
  ftxui::Element HomeView();
  ftxui::Element ListView(ListState& list, bool showKind);
  ftxui::Element DetailView();
  ftxui::Element SearchView();
  ftxui::Element HomeManageView();
  ftxui::Element SourceReviewView();
  ftxui::Element NewsMenuView();
  ftxui::Element NewsHistoryView();
  ftxui::Element MeView();
  ftxui::Element LoginMenuView();
  ftxui::Element LoginView();
  ftxui::Element ForumLoginView();
  ftxui::Element SettingsMenuView();
  ftxui::Element InstanceSettingsView();
  ftxui::Element PluginMenuView();
  ftxui::Element PluginFormView();
  ftxui::Element PluginManagerView();
  ftxui::Element TopBarStrip();
  ftxui::Element TopBarSettingsView();
  ftxui::Element HelpView();

  // Events ------------------------------------------------------------------
  bool HandleEvent(ftxui::Event event);
  bool HandleSearchKey(ftxui::Event event);
  bool HandleHomeManageKey(ftxui::Event event);
  bool HandleSourceReviewKey(ftxui::Event event);
  bool HandleNewsMenuKey(ftxui::Event event);
  bool HandleNewsHistoryKey(ftxui::Event event);
  bool HandleLoginMenuKey(ftxui::Event event);
  bool HandleForumLoginKey(ftxui::Event event);
  bool HandleSettingsMenuKey(ftxui::Event event);
  bool HandleInstanceSettingsKey(ftxui::Event event);
  bool HandlePluginMenuKey(ftxui::Event event);
  bool HandlePluginFormKey(ftxui::Event event);
  bool HandlePluginManagerKey(ftxui::Event event);
  bool HandleTopBarSettingsKey(ftxui::Event event);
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
  Tab tab_ = Tab::News;
  Mode mode_ = Mode::Browse;
  bool help_ = false;
  int helpScroll_ = 0;
  bool quitConfirm_ = false;

  std::array<ListState, 3> lists_;  // news / contact / platform
  ListState search_;
  std::string searchQuery_;
  std::size_t searchCursor_ = 0;
  bool searched_ = false;

  HomeState home_;

  nlohmann::json detail_;
  std::string detailTitle_;
  std::string detailKind_;
  bool detailRaw_ = false;
  bool detailLoading_ = false;
  int detailScroll_ = 0;

  nlohmann::json me_;
  bool meRaw_ = false;
  bool meLoading_ = false;
  int meScroll_ = 0;

  LoginState login_;
  LoginMenuState loginMenu_;
  ForumLoginState forumLogin_;
  std::atomic<int> loginGeneration_{0};
  std::atomic<int> forumLoginGeneration_{0};

  HomeManageState homeManage_;
  NewsManageState newsManage_;
  NewsHistoryState newsHistory_;
  SourceReviewState sourceReview_;
  PluginMenuState pluginMenu_;
  PluginFormState pluginForm_;
  PluginManagerState pluginManager_;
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

  SettingsState settings_;

  std::string status_;
};

}  // namespace spark
