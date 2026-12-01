#pragma once

#include <QListWidget>
#include <QMainWindow>
#include <QObject>
#include <QStackedWidget>

class QVBoxLayout;

#include <atomic>
#include <memory>
#include <string>
#include <vector>

#include "api/client.h"
#include "config.h"
#include "plugin/host.h"
#include "qt/page.h"
#include "worker.h"

namespace spark::qt {

class Application : public QObject {
 public:
  explicit Application(Config config);
  ~Application() override;

  Application(const Application&) = delete;
  Application& operator=(const Application&) = delete;

  // Creates the window on first call, then shows it.
  void Activate();

  bool eventFilter(QObject* watched, QEvent* event) override;

 private:
  void BuildWindow();
  void BuildPages();
  PageContext MakeContext();
  Page* CurrentPage();
  void ShowPage(const std::string& id);
  void Toast(const std::string& message);
  void DrainPluginNotifications();
  void ShowSettings();
  void ShowAbout();
  void ShowPluginActionDialog(const PluginAction& action);
  void ShowExtensionSettings(const std::string& pluginId);
  void ShowExtensionLogin(const std::string& pluginId);
  void ShowTopBarSettings();
  void FillTopBarRows(QVBoxLayout* rows);
  void SaveTopBarPrefs();
  void RunGlobalShortcut(const std::string& shortcutId);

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
  std::atomic<bool> running_{true};

  QMainWindow* window_ = nullptr;
  QStackedWidget* stack_ = nullptr;
  QListWidget* sidebar_ = nullptr;
  std::string current_page_ = "me";
};

}  // namespace spark::qt
