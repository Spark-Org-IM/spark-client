#include "qt/application.h"

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QEvent>
#include <QDialogButtonBox>
#include <QFont>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QIcon>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPixmap>
#include <QPointer>
#include <QPushButton>
#include <QResizeEvent>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStatusBar>
#include <QSystemTrayIcon>
#include <QTextEdit>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "forum/auth.h"
#include "instance_sync.h"
#include "qt/async.h"
#include "qt/extension_page.h"
#include "qt/me_page.h"
#include "qt/notifications.h"
#include "qt/plugins_page.h"
#include "qt/widgets.h"
#include "shortcut.h"
#include "topbar.h"
#include "util.h"

namespace spark::qt {
namespace {

constexpr const char* kWindowTitle = "Spark ORG";
// Same threshold as the GTK frontend's AdwBreakpoint ("max-width: 700sp"):
// below it the sidebar starts hidden and the header button brings it back.
constexpr int kNarrowWidth = 700;

QString PluginName(const std::vector<PluginInfo>& plugins,
                   const std::string& pluginId) {
  for (const PluginInfo& info : plugins) {
    if (info.id == pluginId) {
      return Q(info.name.empty() ? info.id : info.name);
    }
  }
  return Q(pluginId);
}

// Navigation glyphs are the Material icons from the Android client, shipped
// as white-on-transparent PNG masks (packaging/icons/render-qt-icons.py), so
// Qt can tint them with the palette. Qt has no equivalent of GTK's automatic
// -symbolic recolouring, and the qsvg plugin is not part of the Windows Qt
// base install, hence PNG rather than the SVG.
QPixmap TintedMask(const QString& path, const QColor& color) {
  const QPixmap mask(path);
  if (mask.isNull()) return mask;
  QPixmap tinted(mask.size());
  tinted.fill(Qt::transparent);
  QPainter painter(&tinted);
  painter.drawPixmap(0, 0, mask);
  painter.setCompositionMode(QPainter::CompositionMode_SourceIn);
  painter.fillRect(tinted.rect(), color);
  return tinted;
}

QIcon PageIcon(const std::string& id) {
  static const std::map<std::string, std::string> kNames = {
      {"home", "spark-home-symbolic"},
      {"news", "spark-news-symbolic"},
      {"contact", "spark-contact-symbolic"},
      {"members", "spark-members-symbolic"},
      {"forum", "spark-forum-symbolic"},
      {"search", "spark-search-symbolic"},
      {"notices", "spark-notices-symbolic"},
      {"me", "spark-me-symbolic"},
      {"account", "spark-me-symbolic"},
      {"security", "spark-me-symbolic"},
      {"tokens", "spark-me-symbolic"},
  };
  const auto it = kNames.find(id);
  if (it == kNames.end()) return QIcon();

  const QPalette palette = QApplication::palette();
  const QColor normal = palette.color(QPalette::WindowText);
  const QColor selected = palette.color(QPalette::HighlightedText);
  const QColor disabled = palette.color(QPalette::Disabled, QPalette::WindowText);

  QIcon icon;
  const QString base = ":/spark/icons/" + Q(it->second.c_str());
  for (int size : {16, 22, 32, 48}) {
    const QString path = base + "-" + QString::number(size) + ".png";
    // Selected keeps the icon legible on the highlight colour; Disabled dims
    // the collapsed entries to match their greyed-out labels.
    icon.addPixmap(TintedMask(path, normal), QIcon::Normal);
    icon.addPixmap(TintedMask(path, selected), QIcon::Selected);
    icon.addPixmap(TintedMask(path, disabled), QIcon::Disabled);
  }
  return icon;
}

// Reads a settings value as the string the form widgets use.
std::string SettingValue(const nlohmann::json& values, const std::string& key,
                         const std::string& fallback) {
  if (!values.is_object() || !values.contains(key)) return fallback;
  const nlohmann::json& raw = values.at(key);
  if (raw.is_string()) return raw.get<std::string>();
  if (raw.is_boolean()) return raw.get<bool>() ? "true" : "false";
  if (raw.is_number_integer()) return std::to_string(raw.get<long long>());
  if (raw.is_number()) return std::to_string(raw.get<double>());
  return fallback;
}

std::string ShortcutFromKeyEvent(const QKeyEvent* event) {
  const Qt::KeyboardModifiers modifiers = event->modifiers();
  if ((modifiers & Qt::ControlModifier) != 0) {
    const int key = event->key();
    if (key >= Qt::Key_A && key <= Qt::Key_Z) {
      return "ctrl-" + std::string(1, static_cast<char>('a' + key - Qt::Key_A));
    }
  }
  if ((modifiers & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier)) ==
      0) {
    const int key = event->key();
    if (key >= Qt::Key_F1 && key <= Qt::Key_F12) {
      return "f" + std::to_string(key - Qt::Key_F1 + 1);
    }
  }
  return {};
}

bool TextInputHasFocus() {
  QWidget* focus = QApplication::focusWidget();
  return qobject_cast<QLineEdit*>(focus) != nullptr ||
         qobject_cast<QPlainTextEdit*>(focus) != nullptr ||
         qobject_cast<QTextEdit*>(focus) != nullptr ||
         qobject_cast<QComboBox*>(focus) != nullptr;
}

}  // namespace

Application::Application(Config config, bool startup_sync,
                         std::string unified_push_open)
    : config_(std::move(config)),
      api_(config_.EffectiveMain(), config_.insecure, config_.token.plaintext),
      plugins_(&api_, &config_) {
  pending_push_open_ = std::move(unified_push_open);
  // The browser session is the default credential; the token is the fallback
  // after it expires. Both come from the same config file.
  api_.SetSession(config_.session.cookie);
  SetTranslationLanguage(UiLanguage(config_));
  startup_sync_ = startup_sync;
  plugins_.LoadAll();
  worker_ = std::make_unique<Worker>([this] {
    PostToMainThread([this] {
      if (!running_.load()) return;
      if (worker_) worker_->Drain();
      DrainPluginNotifications();
    });
  });

  // Extensions may manage the service source through the ABI callbacks. Every
  // call runs on the UI thread and reuses the same settings flow as the
  // settings dialog; modules never see tokens or the config file.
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
  window_->show();
  window_->raise();
  window_->activateWindow();
}

void Application::StartStartupSync() {
  if (!startup_sync_ || !config_.syncOnStart || syncing_) return;
  syncing_ = true;
  const PageContext ctx = MakeContext();
  const std::string old_main = config_.EffectiveMain();
  StartInstanceSync(
      config_, *worker_, [this, ctx, old_main](const InstanceSyncApply& applied) {
        syncing_ = false;
        if (applied.stale || !applied.ok) return;
        if (applied.mainChanged) {
          ApplyInstanceChange();
          if (applied.mainSignedOut) {
            Toast(T(ctx, "主服务器已更新并已退出登录，请重新登录: ",
                     "Main server updated; signed out, sign in again: ") +
                  applied.mainUrl);
          } else {
            Toast(T(ctx, "主服务器已更新: ", "Main server updated: ") +
                  applied.mainUrl);
          }
        } else if (applied.mainHeld) {
          Toast(T(ctx, "服务源已同步；新主服务器不可达，保留 ",
                   "Service source synced; new main server unreachable, kept ") +
                old_main);
        } else if (applied.forumChanged) {
          RefreshPages();
          if (applied.forumSignedOut) {
            Toast(T(ctx, "论坛地址已更新，请重新登录论坛: ",
                     "Forum address updated; sign in again: ") +
                  applied.forumUrl);
          } else {
            Toast(T(ctx, "论坛地址已更新: ", "Forum address updated: ") +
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

  const PageContext ctx = MakeContext();
  const auto t = [&ctx](const char* zh, const char* en) {
    return T(ctx, zh, en);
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
  if (settings_dialog_ != nullptr) {
    QDialog* dialog = settings_dialog_;
    settings_dialog_ = nullptr;
    dialog->close();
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
  QWidget* old_widget = nullptr;
  for (auto it = pages_.begin(); it != pages_.end(); ++it) {
    if (std::string((*it)->Id()) != "plugins") continue;
    old_widget = (*it)->Widget();
    pages_.erase(it);
    break;
  }
  if (old_widget != nullptr && stack_ != nullptr) {
    stack_->removeWidget(old_widget);
    old_widget->deleteLater();
  }
  if (!pluginActions_.empty() && stack_ != nullptr) {
    const PageContext ctx = MakeContext();
    auto page = std::make_unique<PluginsPage>(
        ctx, pluginActions_, [this](const PluginAction& action) {
          ShowPluginActionDialog(action);
        });
    stack_->addWidget(page->Widget());
    pages_.push_back(std::move(page));
  }

  RebuildTopBarItems();
  if (sidebar_ != nullptr) RebuildSidebar();
  // Extension pages may render sign-in state or call permission-gated APIs.
  for (const auto& page : pages_) {
    const std::string id = page->Id();
    if (id != "me" && id != "plugins") page->Refresh();
  }
  if (window_ != nullptr) HandleUnifiedPushAuthState();
}

void Application::BuildPages() {
  const PageContext ctx = MakeContext();

  pluginActions_.clear();
  for (const PluginAction& action : plugins_.Actions()) {
    if (PluginScopesAllow(action, config_.token.scopes)) {
      pluginActions_.push_back(action);
    }
  }

  // Content is contributed by extensions now; the window only owns the
  // extension pages, the plugin-action overview and the account page. An
  // action may be hidden from the sidebar (the default), in which case this
  // page is the only way to discover it — the GTK frontend does the same.
  for (const PluginPage& page : plugins_.Pages()) {
    pages_.push_back(std::make_unique<ExtensionPage>(ctx, page));
  }
  pages_.push_back(std::make_unique<MePage>(ctx));
  // Keep the same sidebar order as GTK: extensions, account, plugin actions.
  if (!pluginActions_.empty()) {
    pages_.push_back(std::make_unique<PluginsPage>(
        ctx, pluginActions_, [this](const PluginAction& action) {
          ShowPluginActionDialog(action);
        }));
  }
  RebuildTopBarItems();
}

void Application::BuildWindow() {
  window_ = new QMainWindow;
  window_->setWindowTitle(kWindowTitle);
  window_->resize(1100, 760);
  window_->setMinimumSize(720, 480);

  auto* central = new QWidget;
  auto* outer = new QVBoxLayout(central);
  outer->setContentsMargins(0, 0, 0, 0);
  outer->setSpacing(0);

  // Header bar: title, refresh and the hamburger menu, mirroring the GTK
  // layout (header on top, sidebar left, content right).
  auto* header = new QWidget;
  auto* header_layout = new QHBoxLayout(header);
  header_layout->setContentsMargins(12, 8, 12, 8);
  header_layout->setSpacing(8);

  auto* title = MakeLabel(Q(kWindowTitle));
  QFont title_font = title->font();
  title_font.setBold(true);
  title->setFont(title_font);
  header_layout->addWidget(title);
  header_layout->addStretch(1);

  // The sidebar can be hidden to give the content the full width. Below the
  // narrow breakpoint it starts hidden, like GTK's collapsed split view.
  sidebar_toggle_ =
      new QPushButton(Q(T(MakeContext(), "侧栏", "Sidebar")));
  sidebar_toggle_->setCheckable(true);
  sidebar_toggle_->setChecked(true);
  connect(sidebar_toggle_, &QPushButton::toggled, this, [this](bool on) {
    if (sidebar_stack_ != nullptr) sidebar_stack_->setVisible(on);
  });
  header_layout->addWidget(sidebar_toggle_);

  const auto refresh_page = [this] {
    if (Page* page = CurrentPage()) {
      page->Refresh();
      Toast(T(MakeContext(), "正在刷新…", "Refreshing…"));
    }
  };
  auto* refresh = new QPushButton(Q(T(MakeContext(), "刷新", "Refresh")));
  connect(refresh, &QPushButton::clicked, this, refresh_page);
  header_layout->addWidget(refresh);

  auto* menu_button = new QToolButton;
  menu_button->setText("☰");
  menu_button->setPopupMode(QToolButton::InstantPopup);
  auto* menu = new QMenu(menu_button);
  menu->addAction(Q(T(MakeContext(), "刷新", "Refresh")), this, refresh_page);
  menu->addAction(Q(T(MakeContext(), "设置", "Settings")), this,
                  [this] { ShowSettings(); });
  menu->addAction(Q(T(MakeContext(), "关于 Spark ORG", "About Spark ORG")),
                  this, [this] { ShowAbout(); });
  menu->addAction(Q(T(MakeContext(), "退出", "Quit")), this, [this] {
    if (window_ != nullptr) window_->close();
  });
  menu_button->setMenu(menu);
  header_layout->addWidget(menu_button);
  outer->addWidget(header);

  BuildPages();

  stack_ = new QStackedWidget;
  for (const auto& page : pages_) stack_->addWidget(page->Widget());

  sidebar_ = new QListWidget;
  connect(sidebar_, &QListWidget::itemClicked, this,
          [this](QListWidgetItem* item) {
            if (item == nullptr) return;
            const std::string id = S(item->data(Qt::UserRole).toString());
            if (id == "collapse") {
              ShowCollapsedList(true);
              return;
            }
            ActivateTopBarId(id);
          });

  // "Collapsed" sub-page: a back row plus the collapsed entries, mirroring
  // the GTK sidebar. Clicking an entry runs it and returns to the main list.
  collapsed_page_ = new QWidget;
  auto* collapsed_layout = new QVBoxLayout(collapsed_page_);
  collapsed_layout->setContentsMargins(0, 0, 0, 0);
  collapsed_layout->setSpacing(0);
  auto* back_row = new QHBoxLayout;
  back_row->setContentsMargins(8, 8, 8, 4);
  auto* back = new QPushButton(
      Q("‹ " + T(MakeContext(), "返回", "Back")));
  back->setFlat(true);
  connect(back, &QPushButton::clicked, this,
          [this] { ShowCollapsedList(false); });
  back_row->addWidget(back);
  back_row->addStretch(1);
  collapsed_layout->addLayout(back_row);
  collapsed_list_ = new QListWidget;
  connect(collapsed_list_, &QListWidget::itemClicked, this,
          [this](QListWidgetItem* item) {
            if (item == nullptr) return;
            last_collapsed_id_ = S(item->data(Qt::UserRole).toString());
            ShowCollapsedList(false);
            ActivateTopBarId(last_collapsed_id_);
            UpdateCollapsedLabel();
          });
  collapsed_layout->addWidget(collapsed_list_, 1);

  sidebar_stack_ = new QStackedWidget;
  sidebar_stack_->setMaximumWidth(260);
  sidebar_stack_->setMinimumWidth(180);
  sidebar_stack_->addWidget(sidebar_);
  sidebar_stack_->addWidget(collapsed_page_);

  auto* split = new QSplitter;
  split->addWidget(sidebar_stack_);
  split->addWidget(stack_);
  split->setStretchFactor(0, 0);
  split->setStretchFactor(1, 1);
  split->setSizes({230, 870});
  outer->addWidget(split, 1);

  window_->setCentralWidget(central);
  window_->statusBar()->setSizeGripEnabled(false);

  RebuildSidebar();
  ShowPage(FirstVisiblePage());
  ApplyWindowWidth(window_->width());

  if (config_.trayIcon) UpdateTray();
  connect(qApp, &QCoreApplication::aboutToQuit, this, [this] {
    quitting_ = true;
  });
  qApp->installEventFilter(this);
}

void Application::UpdateTray() {
  const bool want = config_.trayIcon;
  if (!want && tray_ != nullptr) {
    tray_->hide();
    return;
  }
  if (!want || !QSystemTrayIcon::isSystemTrayAvailable()) return;
  if (tray_ == nullptr) {
    QIcon icon(":/spark/icons/spark-news-symbolic-32.png");
    if (icon.isNull()) icon = window_ != nullptr ? window_->windowIcon() : QIcon();
    tray_ = new QSystemTrayIcon(icon, window_);
    connect(tray_, &QObject::destroyed, this, [this] { tray_ = nullptr; });
    tray_->setToolTip(Q("Spark ORG"));
    auto* menu = new QMenu(window_);
    auto* show_action = menu->addAction(Q(T(MakeContext(), "显示主窗口",
                                             "Show window")));
    connect(show_action, &QAction::triggered, this, [this] {
      if (window_ == nullptr) return;
      window_->showNormal();
      window_->raise();
      window_->activateWindow();
    });
    menu->addSeparator();
    auto* quit_action = menu->addAction(Q(T(MakeContext(), "退出", "Quit")));
    connect(quit_action, &QAction::triggered, this, [this] {
      quitting_ = true;
      if (tray_ != nullptr) tray_->hide();
      qApp->quit();
    });
    tray_->setContextMenu(menu);
    connect(tray_, &QSystemTrayIcon::activated, this,
            [this](QSystemTrayIcon::ActivationReason reason) {
              if (reason != QSystemTrayIcon::Trigger &&
                  reason != QSystemTrayIcon::DoubleClick) {
                return;
              }
              if (window_ == nullptr) return;
              if (window_->isVisible()) {
                window_->hide();
              } else {
                window_->showNormal();
                window_->raise();
                window_->activateWindow();
              }
            });
  }
  tray_->show();
}

void Application::ShowTrayMessage(const std::string& title,
                                  const std::string& body, int level) {
  if (tray_ == nullptr || !tray_->isVisible()) return;
  tray_->showMessage(
      Q(title.empty() ? "Spark ORG" : title), Q(body),
      level >= 2 ? QSystemTrayIcon::Critical
      : level == 1 ? QSystemTrayIcon::Warning
                   : QSystemTrayIcon::Information,
      6000);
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

  stack_->setCurrentWidget(target->Widget());
  current_page_ = id;
  window_->setWindowTitle(Q(target->Title()) + " — " + kWindowTitle);
  // A page opened from the collapsed group (a shortcut, for example) keeps
  // that group's row labelled with the page name, like GTK.
  for (const TopBarItem& item : topbar_) {
    if (item.id == "page:" + id && item.visible && item.collapsed) {
      last_collapsed_id_ = item.id;
      UpdateCollapsedLabel();
      break;
    }
  }
  SelectSidebarPage(id);
  target->OnShown();
}

void Application::RebuildTopBarItems() {
  std::vector<TopBarSpec> specs;
  std::vector<TopBarItem> items;
  specs.reserve(pages_.size() + pluginActions_.size());
  items.reserve(specs.capacity());

  // Extensions may suggest shortcuts. A "page" shortcut describes the
  // contributed page itself (the sidebar already shows every page, so it only
  // contributes the default visibility); an "action" shortcut adds a pinned
  // entry for a one-shot action.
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
    const bool duplicate = std::any_of(
        items.begin(), items.end(),
        [&](const TopBarItem& item) { return item.id == shortcut.id; });
    if (duplicate) continue;

    TopBarSpec spec;
    spec.id = shortcut.id;
    spec.visible = shortcut.visible;
    spec.collapsed = shortcut.collapsed;
    specs.push_back(spec);

    TopBarItem item;
    item.id = shortcut.id;
    item.title = S(LocalizedPluginLabel(shortcut.title, lang));
    if (item.title.empty()) item.title = shortcut.id;
    item.subtitle = shortcut.pluginId;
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
  return "me";
}

void Application::RebuildSidebar() {
  if (sidebar_ == nullptr || collapsed_list_ == nullptr) return;
  sidebar_->clear();
  collapsed_list_->clear();

  const auto add_row = [](QListWidget* list, const TopBarItem& item) {
    QString label = Q(item.title);
    if (item.kind == TopBarItem::Kind::PluginAction) {
      if (!item.subtitle.empty()) label += "  ·  " + Q(item.subtitle);
    }
    auto* row = new QListWidgetItem(label, list);
    row->setData(Qt::UserRole, Q(item.id));
    if (item.kind == TopBarItem::Kind::Page) {
      row->setIcon(PageIcon(item.pageId));
    }
  };

  bool has_collapsed = false;
  for (const TopBarItem& item : topbar_) {
    if (!item.visible) continue;
    if (item.collapsed) {
      has_collapsed = true;
      add_row(collapsed_list_, item);
    } else {
      add_row(sidebar_, item);
    }
  }

  // The last row opens the collapsed sub-list instead of showing every
  // collapsed entry inline. Its label tracks the entry opened most recently.
  if (has_collapsed) {
    auto* row = new QListWidgetItem(Q(""), sidebar_);
    row->setData(Qt::UserRole, Q("collapse"));
    const bool remembered = std::any_of(
        topbar_.begin(), topbar_.end(), [this](const TopBarItem& item) {
          return item.id == last_collapsed_id_ && item.visible &&
                 item.collapsed;
        });
    if (!remembered) last_collapsed_id_.clear();
  } else if (sidebar_stack_ != nullptr &&
             sidebar_stack_->currentWidget() == collapsed_page_) {
    ShowCollapsedList(false);
  }
  UpdateCollapsedLabel();

  if (!PageIsVisible(current_page_)) {
    ShowPage(FirstVisiblePage());
  } else {
    SelectSidebarPage(current_page_);
  }
}

void Application::UpdateCollapsedLabel() {
  if (sidebar_ == nullptr) return;
  QListWidgetItem* row = nullptr;
  for (int i = 0; i < sidebar_->count(); ++i) {
    QListWidgetItem* candidate = sidebar_->item(i);
    if (candidate != nullptr &&
        candidate->data(Qt::UserRole).toString() == Q("collapse")) {
      row = candidate;
      break;
    }
  }
  if (row == nullptr) return;

  const std::string lang = UiLanguage(config_);
  QString label = Q(Tr("已折叠", "Collapsed", lang)) + Q("  ▾");
  if (!last_collapsed_id_.empty()) {
    for (const TopBarItem& item : topbar_) {
      if (item.id != last_collapsed_id_ || !item.visible || !item.collapsed) {
        continue;
      }
      label = Q(item.title) + Q("  ▾");
      break;
    }
  }
  row->setText(label);
}

void Application::ShowCollapsedList(bool show) {
  if (sidebar_stack_ == nullptr || collapsed_page_ == nullptr) return;
  sidebar_stack_->setCurrentWidget(show ? collapsed_page_
                                        : static_cast<QWidget*>(sidebar_));
  if (!show || collapsed_list_ == nullptr || last_collapsed_id_.empty()) return;
  for (int i = 0; i < collapsed_list_->count(); ++i) {
    QListWidgetItem* item = collapsed_list_->item(i);
    if (item != nullptr &&
        item->data(Qt::UserRole).toString() == Q(last_collapsed_id_)) {
      collapsed_list_->setCurrentItem(item);
      break;
    }
  }
}

void Application::SelectSidebarPage(const std::string& pageId) {
  if (sidebar_ == nullptr) return;
  const QString target = Q("page:" + pageId);
  for (int i = 0; i < sidebar_->count(); ++i) {
    QListWidgetItem* item = sidebar_->item(i);
    if (item != nullptr && item->data(Qt::UserRole).toString() == target) {
      sidebar_->setCurrentItem(item);
      return;
    }
  }
  // Collapsed pages are not rows in the main list; select the group row that
  // leads to them instead.
  for (const TopBarItem& item : topbar_) {
    if (Q(item.id) != target || !item.visible || !item.collapsed) continue;
    for (int i = 0; i < sidebar_->count(); ++i) {
      QListWidgetItem* row = sidebar_->item(i);
      if (row != nullptr &&
          row->data(Qt::UserRole).toString() == Q("collapse")) {
        sidebar_->setCurrentItem(row);
        return;
      }
    }
    break;
  }
  sidebar_->clearSelection();
}

void Application::SetSidebarVisible(bool visible) {
  if (sidebar_stack_ != nullptr) sidebar_stack_->setVisible(visible);
  if (sidebar_toggle_ != nullptr &&
      sidebar_toggle_->isChecked() != visible) {
    const QSignalBlocker blocker(sidebar_toggle_);
    sidebar_toggle_->setChecked(visible);
  }
}

void Application::ApplyWindowWidth(int width) {
  const bool narrow = width < kNarrowWidth;
  if (narrow == narrow_) return;
  narrow_ = narrow;
  // Entering the narrow layout hides the sidebar; leaving it shows the
  // sidebar again, like an AdwNavigationSplitView that is no longer collapsed.
  SetSidebarVisible(!narrow);
}

void Application::ActivateTopBarId(const std::string& id) {
  if (id.rfind("page:", 0) == 0) {
    ShowPage(id.substr(5));
    return;
  }
  if (id.rfind("plugin:", 0) != 0) return;
  for (const TopBarItem& item : topbar_) {
    if (item.id != id) continue;
    if (item.action >= 0 &&
        item.action < static_cast<int>(pluginActions_.size())) {
      ShowPluginActionDialog(
          pluginActions_[static_cast<std::size_t>(item.action)]);
    }
    return;
  }
}

void Application::Toast(const std::string& message) {
  if (window_ == nullptr) return;
  window_->statusBar()->showMessage(Q(message), 6000);
}

void Application::DrainPluginNotifications() {
  for (const PluginNotification& notification :
       plugins_.DrainNotifications()) {
    if (notification.message.empty()) continue;
    const std::string title =
        S(PluginName(plugins_.Plugins(), notification.pluginId));
    Toast(notification.message);
    bool shown = false;
    if (config_.desktopNotifications) {
      shown = ShowSystemNotification(title, notification.message,
                                     notification.level);
    }
    if (!shown && config_.trayNotifications) {
      ShowTrayMessage(title, notification.message, notification.level);
    }
  }
}

void Application::ShowPluginActionDialog(const PluginAction& action) {
  struct State {
    bool alive = true;
  };
  const auto state = std::make_shared<State>();
  const PageContext ctx = MakeContext();

  auto* dialog = new QDialog(window_);
  dialog->setWindowTitle(Q(action.title));
  dialog->resize(520, 460);

  auto* layout = new QVBoxLayout(dialog);
  layout->setContentsMargins(18, 18, 18, 18);
  layout->setSpacing(10);
  if (!action.description.empty()) {
    layout->addWidget(MakeDimLabel(Q(action.description), true));
  }

  std::vector<QWidget*> inputs;
  for (const PluginField& field : action.fields) {
    layout->addWidget(
        MakeLabel(Q(field.label + (field.required ? " *" : ""))));
    QWidget* input = nullptr;
    if (field.type == "multiline") {
      auto* text = new QPlainTextEdit;
      text->setPlainText(Q(field.initial));
      text->setMinimumHeight(120);
      input = text;
    } else {
      auto* line = new QLineEdit(Q(field.initial));
      line->setPlaceholderText(Q(field.label));
      input = line;
    }
    inputs.push_back(input);
    layout->addWidget(input);
  }

  auto* status = MakeDimLabel(Q(""), true);
  layout->addWidget(status);
  layout->addStretch(1);

  auto* buttons = new QHBoxLayout;
  buttons->addStretch(1);
  auto* run = new QPushButton(Q(T(ctx, "执行", "Run")));
  run->setDefault(true);
  buttons->addWidget(run);
  auto* cancel = new QPushButton(Q(T(ctx, "取消", "Cancel")));
  buttons->addWidget(cancel);
  layout->addLayout(buttons);

  connect(cancel, &QPushButton::clicked, dialog, &QDialog::reject);
  connect(run, &QPushButton::clicked, this,
          [this, state, ctx, action, inputs, status, run, dialog] {
    if (!state->alive) return;
    nlohmann::json input = nlohmann::json::object();
    for (std::size_t i = 0; i < action.fields.size(); ++i) {
      std::string value;
      if (auto* text = qobject_cast<QPlainTextEdit*>(inputs[i])) {
        value = Trim(S(text->toPlainText()));
      } else if (auto* line = qobject_cast<QLineEdit*>(inputs[i])) {
        value = Trim(S(line->text()));
      }
      const PluginField& field = action.fields[i];
      if (field.required && value.empty()) {
        status->setText(Q(T(ctx, "请填写: ", "Required: ")) + Q(field.label));
        inputs[i]->setFocus();
        return;
      }
      input[field.key] = value;
    }

    run->setEnabled(false);
    status->setText(Q(T(ctx, "正在执行…", "Running…")));
    const std::string pluginId = action.pluginId;
    const std::string actionId = action.id;
    const std::shared_ptr<State> shared = state;
    worker_->Submit([this, shared, ctx, pluginId, actionId, input, run, status,
                     dialog] {
      nlohmann::json result;
      std::string error;
      const bool ok =
          ctx.plugins->Run(pluginId, actionId, input, result, error);
      PostToMainThread([this, shared, ctx, ok, result, error, run, status,
                        dialog] {
        if (!shared->alive) return;
        if (ok) {
          const std::string message = result.value("message", std::string{});
          const std::string refresh = result.value("refresh", std::string{});
          if (ctx.toast) {
            ctx.toast(message.empty() ? T(ctx, "完成", "Done") : message);
          }
          if (ctx.refresh && !refresh.empty()) ctx.refresh(refresh);
          dialog->accept();
          return;
        }
        run->setEnabled(true);
        status->setText(Q(T(ctx, "执行失败: ", "Failed: ")) + Q(error));
      });
    });
  });

  dialog->setAttribute(Qt::WA_DeleteOnClose);
  dialog->open();
  connect(dialog, &QDialog::finished, this,
          [state] { state->alive = false; });
}

void Application::ShowExtensionSettings(const std::string& pluginId) {
  const PageContext ctx = MakeContext();
  // Keep a copy: SettingSchemas() returns by value, so a pointer into the
  // temporary would dangle as soon as the loop ends.
  const std::vector<PluginSettingsSchema> schemas = plugins_.SettingSchemas();
  const PluginSettingsSchema* schema = nullptr;
  for (const PluginSettingsSchema& candidate : schemas) {
    if (candidate.pluginId == pluginId) {
      schema = &candidate;
      break;
    }
  }
  if (schema == nullptr || schema->fields.empty()) {
    Toast(T(ctx, "这个扩展没有设置项", "This extension has no settings"));
    return;
  }
  // The dialog is modeless, so the field copy must outlive this function.
  const auto fields =
      std::make_shared<std::vector<PluginSettingField>>(schema->fields);
  const std::string schema_plugin_id = schema->pluginId;

  const QString name = PluginName(plugins_.Plugins(), pluginId);
  const nlohmann::json stored = plugins_.Settings(pluginId);
  const nlohmann::json values =
      stored.contains("values") && stored.at("values").is_object()
          ? stored.at("values")
          : nlohmann::json::object();

  auto* dialog = new QDialog(window_);
  dialog->setWindowTitle(Q(T(ctx, "扩展设置: ", "Extension settings: ")) + name);
  dialog->resize(560, 520);

  auto* outer = new QVBoxLayout(dialog);
  auto* scroll = new QScrollArea;
  scroll->setWidgetResizable(true);
  scroll->setFrameShape(QFrame::NoFrame);
  auto* body = new QWidget;
  auto* form = new QFormLayout(body);
  form->setContentsMargins(18, 18, 18, 18);
  form->setSpacing(10);
  form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
  form->setRowWrapPolicy(QFormLayout::WrapLongRows);

  std::vector<QWidget*> inputs;
  for (const PluginSettingField& field : *fields) {
    const std::string initial =
        SettingValue(values, field.key, field.default_value);
    QString label = LocalizedPluginLabel(field.label, ctx.lang);
    if (label.isEmpty()) label = Q(field.key);

    QWidget* input = nullptr;
    if (field.type == "bool") {
      auto* check = new QCheckBox;
      check->setChecked(initial == "true");
      input = check;
    } else if (field.type == "choice") {
      auto* combo = new QComboBox;
      for (const std::string& choice : field.choices) combo->addItem(Q(choice));
      combo->setCurrentText(Q(initial));
      input = combo;
    } else {
      auto* line = new QLineEdit(Q(initial));
      if (field.type == "password") line->setEchoMode(QLineEdit::Password);
      input = line;
    }
    inputs.push_back(input);
    form->addRow(label, input);
  }
  scroll->setWidget(body);
  outer->addWidget(scroll, 1);

  auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save |
                                       QDialogButtonBox::Cancel);
  buttons->button(QDialogButtonBox::Save)->setText(Q(T(ctx, "保存", "Save")));
  buttons->button(QDialogButtonBox::Cancel)->setText(Q(T(ctx, "取消", "Cancel")));
  outer->addWidget(buttons);
  connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
  connect(buttons, &QDialogButtonBox::accepted, this,
          [this, ctx, inputs, fields, dialog, schema_plugin_id] {
    nlohmann::json updated = nlohmann::json::object();
    for (std::size_t i = 0; i < fields->size(); ++i) {
      const PluginSettingField& field = (*fields)[i];
      if (field.type == "bool") {
        updated[field.key] =
            qobject_cast<QCheckBox*>(inputs[i])->isChecked();
      } else if (field.type == "choice") {
        updated[field.key] =
            S(qobject_cast<QComboBox*>(inputs[i])->currentText());
      } else if (field.type == "number") {
        const std::string raw =
            S(qobject_cast<QLineEdit*>(inputs[i])->text());
        try {
          updated[field.key] = std::stoll(raw);
        } catch (const std::exception&) {
          updated[field.key] = raw;
        }
      } else {
        updated[field.key] = S(qobject_cast<QLineEdit*>(inputs[i])->text());
      }
    }
    dialog->accept();
    const std::string pluginId = schema_plugin_id;
    worker_->Submit([this, ctx, pluginId, updated] {
      std::string error;
      const bool ok = plugins_.SaveSettings(pluginId, updated, error);
      PostToMainThread([this, ctx, ok, error] {
        Toast(ok ? T(ctx, "设置已保存", "Settings saved") : error);
        if (ok) {
          for (const auto& page : pages_) page->Refresh();
        }
      });
    });
  });

  dialog->setAttribute(Qt::WA_DeleteOnClose);
  dialog->open();
}

void Application::ShowExtensionLogin(const std::string& pluginId) {
  const PageContext ctx = MakeContext();
  const QString name = PluginName(plugins_.Plugins(), pluginId);

  auto* dialog = new QDialog(window_);
  dialog->setWindowTitle(Q(T(ctx, "登录: ", "Sign in: ")) + name);
  dialog->resize(440, 300);

  auto* layout = new QVBoxLayout(dialog);
  layout->setContentsMargins(18, 18, 18, 18);
  layout->setSpacing(10);
  layout->addWidget(MakeDimLabel(
      T(ctx, "密码只用于换取令牌，不会保存。",
        "The password is only used to obtain a token and is not saved."),
      true));

  auto* form = new QFormLayout;
  auto* username = new QLineEdit;
  auto* password = new QLineEdit;
  password->setEchoMode(QLineEdit::Password);
  form->addRow(Q(T(ctx, "用户名", "Username")), username);
  form->addRow(Q(T(ctx, "密码", "Password")), password);
  layout->addLayout(form);

  auto* status = MakeDimLabel(Q(""), true);
  layout->addWidget(status);
  layout->addStretch(1);

  auto* buttons = new QHBoxLayout;
  buttons->addStretch(1);
  auto* submit = new QPushButton(Q(T(ctx, "登录", "Sign in")));
  submit->setDefault(true);
  buttons->addWidget(submit);
  auto* cancel = new QPushButton(Q(T(ctx, "取消", "Cancel")));
  buttons->addWidget(cancel);
  layout->addLayout(buttons);

  connect(cancel, &QPushButton::clicked, dialog, &QDialog::reject);
  connect(submit, &QPushButton::clicked, this,
          [this, ctx, pluginId, username, password, status, submit, dialog] {
    const nlohmann::json credentials = {
        {"username", S(username->text())},
        {"password", S(password->text())},
    };
    submit->setEnabled(false);
    status->setText(Q(T(ctx, "正在登录…", "Signing in…")));
    worker_->Submit([this, ctx, pluginId, credentials] {
      const nlohmann::json result = plugins_.AuthLogin(pluginId, credentials);
      PostToMainThread([this, ctx, result] {
        if (result.value("ok", false)) {
          ApplyForumLogin(result);
          Toast(T(ctx, "已登录", "Signed in"));
          return;
        }
        const nlohmann::json error =
            result.contains("error") && result.at("error").is_object()
                ? result.at("error")
                : nlohmann::json::object();
        Toast(error.value("message", T(ctx, "登录失败", "Sign-in failed")));
      });
    });
    dialog->accept();
  });

  dialog->setAttribute(Qt::WA_DeleteOnClose);
  dialog->open();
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

void Application::ShowAbout() {
  const PageContext ctx = MakeContext();
  const std::string about =
      T(ctx, "Spark ORG 客户端", "Spark ORG client") + "\n" +
      T(ctx, "版本 ", "Version ") + SPARK_TUI_VERSION + "\n\n" +
      T(ctx,
        "Qt 前端（动态链接 Qt，LGPLv3）\n\n"
        "主页: https://sparkorg.dpdns.org\n"
        "问题反馈: https://github.com/Spark-Org-IM/spark-client/issues\n"
        "许可证: MIT\n"
        "开发者: Spark ORG, Jianyin Li\n\n"
        "© 2026 Spark ORG",
        "Qt frontend (dynamically linked Qt, LGPLv3)\n\n"
        "Website: https://sparkorg.dpdns.org\n"
        "Issues: https://github.com/Spark-Org-IM/spark-client/issues\n"
        "License: MIT\n"
        "Developers: Spark ORG, Jianyin Li\n\n"
        "© 2026 Spark ORG");
  QMessageBox::about(window_, Q(T(ctx, "关于 Spark ORG", "About Spark ORG")),
                     Q(about));
}

void Application::ShowSettings() {
  // Only one settings window, like the GTK preferences window: re-opening the
  // menu entry raises the existing dialog instead of stacking a second copy.
  if (settings_dialog_ != nullptr) {
    settings_dialog_->show();
    settings_dialog_->raise();
    settings_dialog_->activateWindow();
    return;
  }
  const PageContext ctx = MakeContext();

  auto* dialog = new QDialog(window_);
  dialog->setWindowTitle(Q(T(ctx, "设置", "Settings")));
  dialog->resize(680, 640);
  settings_dialog_ = dialog;
  connect(dialog, &QObject::destroyed, this, [this, dialog] {
    if (settings_dialog_ == dialog) settings_dialog_ = nullptr;
  });
  connect(dialog, &QDialog::finished, this, [this, dialog] {
    if (settings_dialog_ == dialog) settings_dialog_ = nullptr;
  });

  auto* outer = new QVBoxLayout(dialog);
  auto* scroll = new QScrollArea;
  scroll->setWidgetResizable(true);
  scroll->setFrameShape(QFrame::NoFrame);
  auto* body = new QWidget;
  auto* layout = new QVBoxLayout(body);
  layout->setContentsMargins(18, 18, 18, 18);
  layout->setSpacing(14);

  const auto add_section = [layout](const std::string& title) {
    if (!title.empty()) layout->addWidget(MakeHeading(title));
  };

  add_section(T(ctx, "实例", "Instances"));
  auto* instances = new QFormLayout;
  auto* sync_edit = new QLineEdit(Q(config_.instance.syncUrl));
  sync_edit->setPlaceholderText(Q(kDefaultSyncUrl));
  instances->addRow(Q(T(ctx, "同步源", "Sync source")), sync_edit);
  auto* main_edit =
      new QLineEdit(Q(config_.instance.mainOverride.value_or("")));
  main_edit->setPlaceholderText(Q(config_.instance.autoMain.value_or(
      kDefaultMainUrl)));
  instances->addRow(Q(T(ctx, "主服务器", "Main server")), main_edit);
  auto* status_edit =
      new QLineEdit(Q(config_.instance.statusOverride.value_or("")));
  status_edit->setPlaceholderText(Q(config_.instance.autoStatus.value_or(
      kDefaultStatusUrl)));
  instances->addRow(Q(T(ctx, "状态服务器", "Status server")), status_edit);
  auto* forum_edit =
      new QLineEdit(Q(config_.instance.forumOverride.value_or("")));
  forum_edit->setPlaceholderText(Q(config_.instance.autoForum.value_or(
      kDefaultForumUrl)));
  instances->addRow(Q(T(ctx, "论坛", "Forum")), forum_edit);
  layout->addLayout(instances);

  auto* source_row = new QWidget;
  auto* source_layout = new QHBoxLayout(source_row);
  source_layout->setContentsMargins(0, 0, 0, 0);
  source_layout->setSpacing(8);
  auto* save_source = new QPushButton(Q(T(ctx, "保存同步源", "Save source")));
  auto* sync_now = new QPushButton(Q(T(ctx, "立即同步", "Sync now")));
  auto* save_address = new QPushButton(Q(T(ctx, "保存地址", "Save addresses")));
  source_layout->addWidget(save_source);
  source_layout->addWidget(sync_now);
  source_layout->addWidget(save_address);
  source_layout->addStretch(1);
  layout->addWidget(source_row);
  layout->addWidget(MakeDimLabel(
      T(ctx,
        "主服务器 / 状态服务器 / 论坛留空表示使用同步值或默认值；"
        "地址变更立即生效。",
        "Leave main, status or forum empty to use the synced or default "
        "address; changes take effect immediately."),
      true));

  const QPointer<QLineEdit> sync_edit_ptr(sync_edit);
  const QPointer<QLineEdit> main_edit_ptr(main_edit);
  const QPointer<QLineEdit> status_edit_ptr(status_edit);
  const QPointer<QLineEdit> forum_edit_ptr(forum_edit);
  connect(save_source, &QPushButton::clicked, this,
          [this, ctx, sync_edit_ptr] {
            if (sync_edit_ptr == nullptr) return;
            const auto url =
                NormalizeUrl(Trim(sync_edit_ptr->text().toStdString()));
            if (!url) {
              Toast(T(ctx, "同步源地址无效", "Invalid sync source URL"));
              return;
            }
            if (*url == config_.instance.syncUrl) {
              Toast(T(ctx, "同步源未变化", "The sync source is unchanged"));
              return;
            }
            config_.instance.syncUrl = *url;
            config_.Save();
            Toast(T(ctx, "同步源已保存", "Sync source saved"));
          });
  connect(save_address, &QPushButton::clicked, this,
          [this, ctx, main_edit_ptr, status_edit_ptr, forum_edit_ptr] {
            if (main_edit_ptr == nullptr || status_edit_ptr == nullptr ||
                forum_edit_ptr == nullptr) {
              return;
            }
            // An empty field clears the manual value (automatic); a missing
            // value means "unchanged" and is only used by the plugin bridge.
            std::optional<std::string> main = std::string();
            std::optional<std::string> status = std::string();
            std::optional<std::string> forum = std::string();
            const std::string main_text = Trim(S(main_edit_ptr->text()));
            if (!main_text.empty()) {
              main = NormalizeUrl(main_text);
              if (!main) {
                Toast(T(ctx, "主服务器地址无效", "Invalid main server URL"));
                return;
              }
            }
            const std::string status_text = Trim(S(status_edit_ptr->text()));
            if (!status_text.empty()) {
              status = NormalizeUrl(status_text);
              if (!status) {
                Toast(
                    T(ctx, "状态服务器地址无效", "Invalid status server URL"));
                return;
              }
            }
            const std::string forum_text = Trim(S(forum_edit_ptr->text()));
            if (!forum_text.empty()) {
              forum = NormalizeUrl(forum_text);
              if (!forum) {
                Toast(T(ctx, "论坛服务器地址无效", "Invalid forum server URL"));
                return;
              }
            }
            SaveInstanceOverrides(std::move(main), std::move(status),
                                  std::move(forum));
          });
  connect(sync_now, &QPushButton::clicked, this,
          [this, ctx, sync_edit_ptr] {
            if (sync_edit_ptr == nullptr) return;
            const auto url =
                NormalizeUrl(Trim(sync_edit_ptr->text().toStdString()));
            if (!url) {
              Toast(T(ctx, "同步源地址无效", "Invalid sync source URL"));
              return;
            }
            if (syncing_) {
              Toast(T(ctx, "同步进行中，请稍候",
                       "A sync is already running"));
              return;
            }
            config_.instance.syncUrl = *url;
            config_.Save();
            std::string error;
            if (!SyncServiceSource(&error)) {
              Toast(T(ctx, "同步未启动: ", "Sync not started: ") + error);
            }
          });

  add_section(T(ctx, "外观", "Appearance"));
  auto* appearance = new QFormLayout;
  auto* language = new QComboBox;
  auto language_tags = std::make_shared<std::vector<std::string>>();
  language_tags->push_back("system");
  for (const std::string& tag : AvailableLanguageTags()) {
    if (std::find(language_tags->begin(), language_tags->end(), tag) ==
        language_tags->end()) {
      language_tags->push_back(tag);
    }
  }
  std::string preference = ToLower(Trim(config_.language));
  if (preference.empty() || preference == "auto" || preference == "follow") {
    preference = "system";
  }
  if (preference != "system" &&
      std::find(language_tags->begin(), language_tags->end(), preference) ==
          language_tags->end()) {
    language_tags->push_back(preference);
  }
  const std::string qt_ui_lang = UiLanguage(config_);
  int selected_language = 0;
  for (std::size_t i = 0; i < language_tags->size(); ++i) {
    language->addItem(Q(LanguageDisplayName((*language_tags)[i], qt_ui_lang)));
    if ((*language_tags)[i] == preference) {
      selected_language = static_cast<int>(i);
    }
  }
  language->setCurrentIndex(selected_language);
  connect(language, &QComboBox::currentIndexChanged, this,
          [this, language_tags](int index) {
            if (index < 0 ||
                index >= static_cast<int>(language_tags->size())) {
              return;
            }
            config_.language = (*language_tags)[static_cast<std::size_t>(index)];
            config_.Save();
            Toast(Tr("语言将在重启后生效",
                     "Language changes take effect after restart",
                     UiLanguage(config_)));
          });
  appearance->addRow(Q(T(ctx, "语言", "Language")), language);

  auto* raw = new QCheckBox;
  raw->setChecked(config_.showRawDetails);
  connect(raw, &QCheckBox::toggled, this, [this](bool checked) {
    config_.showRawDetails = checked;
    config_.Save();
  });
  appearance->addRow(Q(T(ctx, "详情显示底层数据", "Show raw detail data")), raw);
  layout->addLayout(appearance);

  add_section(T(ctx, "通知", "Notifications"));
  auto* notification_form = new QFormLayout;
  auto* desktop_notify = new QCheckBox;
  desktop_notify->setChecked(config_.desktopNotifications);
  connect(desktop_notify, &QCheckBox::toggled, this, [this](bool checked) {
    config_.desktopNotifications = checked;
    config_.Save();
  });
  notification_form->addRow(
      Q(T(ctx, "桌面通知", "Desktop notifications")), desktop_notify);

  auto* tray_icon = new QCheckBox;
  tray_icon->setChecked(config_.trayIcon);
  connect(tray_icon, &QCheckBox::toggled, this, [this](bool checked) {
    config_.trayIcon = checked;
    config_.Save();
    UpdateTray();
  });
  notification_form->addRow(Q(T(ctx, "系统托盘图标", "System tray icon")),
                            tray_icon);

  auto* tray_notify = new QCheckBox;
  tray_notify->setChecked(config_.trayNotifications);
  connect(tray_notify, &QCheckBox::toggled, this, [this](bool checked) {
    config_.trayNotifications = checked;
    config_.Save();
  });
  notification_form->addRow(
      Q(T(ctx, "托盘通知（桌面通知不可用时）",
          "Tray notifications (when desktop notifications fail)")),
      tray_notify);
  layout->addLayout(notification_form);

  add_section(T(ctx, "顶栏", "Top bar"));
  auto* topbar_row = new QWidget;
  auto* topbar_layout = new QHBoxLayout(topbar_row);
  topbar_layout->setContentsMargins(0, 0, 0, 0);
  topbar_layout->setSpacing(8);
  topbar_layout->addWidget(MakeDimLabel(
      T(ctx, "可见性、折叠与顺序", "Visibility, collapsing and order"), false),
      1);
  auto* edit_topbar =
      new QPushButton(Q(T(ctx, "编辑顶栏元素", "Edit top bar entries")));
  connect(edit_topbar, &QPushButton::clicked, this,
          [this] { ShowTopBarSettings(); });
  topbar_layout->addWidget(edit_topbar);
  layout->addWidget(topbar_row);

  add_section(T(ctx, "扩展", "Extensions"));
  layout->addWidget(MakeDimLabel(
      T(ctx,
        "停用后扩展不再提供页面、动作和顶栏入口；设置与登录状态保留，重启后"
        "生效。",
        "A disabled extension contributes no pages, actions or top bar "
        "entries; its settings and sign-in stay. Restart to apply."),
      true));

  const std::vector<PluginEntry> entries = plugins_.Entries();
  if (entries.empty()) {
    layout->addWidget(
        MakeDimLabel(T(ctx, "未安装扩展", "No extensions installed"), false));
  }
  for (const PluginEntry& entry : entries) {
    auto* row = new QWidget;
    auto* row_layout = new QHBoxLayout(row);
    row_layout->setContentsMargins(0, 0, 0, 0);
    row_layout->setSpacing(8);

    auto* enabled = new QCheckBox(
        entry.info.name.empty() ? Q(entry.info.id) : Q(entry.info.name));
    enabled->setChecked(entry.enabled);
    const std::string pluginId = entry.info.id;
    connect(enabled, &QCheckBox::toggled, this,
            [this, pluginId](bool checked) {
              std::string error;
              if (!plugins_.SetEnabled(pluginId, checked, error)) {
                Toast(error);
                return;
              }
              Toast(Tr(checked ? "已启用，重启后生效"
                               : "已停用，重启后生效",
                       checked ? "Enabled; takes effect after a restart"
                               : "Disabled; takes effect after a restart",
                       UiLanguage(config_)));
            });
    row_layout->addWidget(enabled);
    if (!entry.info.version.empty()) {
      row_layout->addWidget(MakeDimLabel(Q(entry.info.version), false));
    }
    row_layout->addStretch(1);
    if (entry.hasSettings) {
      auto* settings = new QPushButton(Q(T(ctx, "设置", "Settings")));
      connect(settings, &QPushButton::clicked, this,
              [this, pluginId] { ShowExtensionSettings(pluginId); });
      row_layout->addWidget(settings);
    }
    const nlohmann::json auth = plugins_.AuthStatus(pluginId);
    if (auth.value("service", std::string{}) == "forum" &&
        !auth.value("authenticated", false)) {
      auto* login = new QPushButton(Q(T(ctx, "登录", "Sign in")));
      connect(login, &QPushButton::clicked, this,
              [this, pluginId] { ShowExtensionLogin(pluginId); });
      row_layout->addWidget(login);
    }
    layout->addWidget(row);
  }

  const std::vector<PluginNotification> notifications = plugins_.Notifications();
  if (!notifications.empty()) {
    add_section(T(ctx, "最近通知", "Recent notifications"));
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
      auto* row = new QWidget;
      auto* row_layout = new QVBoxLayout(row);
      row_layout->setContentsMargins(0, 0, 0, 0);
      row_layout->setSpacing(2);
      row_layout->addWidget(MakeLabel(Q(label), false));
      row_layout->addWidget(MakeDimLabel(Q(notification.message), true));
      layout->addWidget(row);
    }
  }

  const std::vector<PluginShortcut> shortcuts = plugins_.Shortcuts();
  if (!shortcuts.empty()) {
    add_section(T(ctx, "快捷键", "Shortcuts"));
    layout->addWidget(MakeDimLabel(
        T(ctx, "Ctrl+字母 或 F1–F12；清空输入框可取消绑定。",
          "Ctrl+letter or F1-F12; clear the field to remove the binding."),
        true));
    for (const PluginShortcut& shortcut : shortcuts) {
      auto* row = new QWidget;
      auto* row_layout = new QHBoxLayout(row);
      row_layout->setContentsMargins(0, 0, 0, 0);
      row_layout->setSpacing(8);
      std::string title = S(LocalizedPluginLabel(shortcut.title, ctx.lang));
      if (title.empty()) title = shortcut.entryId;
      std::string description =
          S(LocalizedPluginLabel(shortcut.description, ctx.lang));
      auto* label = MakeLabel(
          PluginName(plugins_.Plugins(), shortcut.pluginId) + " / " +
              Q(description.empty() ? title : description),
          true);
      row_layout->addWidget(label, 1);
      auto* key = new QLineEdit;
      key->setPlaceholderText(Q(T(ctx, "未绑定", "Unbound")));
      for (const ShortcutBinding& binding : config_.shortcuts) {
        if (binding.id == shortcut.id) key->setText(Q(binding.key));
      }
      const std::string shortcutId = shortcut.id;
      connect(key, &QLineEdit::editingFinished, this,
              [this, key, shortcutId] {
                const std::string value = Trim(S(key->text()));
                if (value.empty()) {
                  config_.shortcuts.erase(
                      std::remove_if(config_.shortcuts.begin(),
                                     config_.shortcuts.end(),
                                     [&](const ShortcutBinding& binding) {
                                       return binding.id == shortcutId;
                                     }),
                      config_.shortcuts.end());
                  config_.Save();
                  Toast(Tr("已清除绑定", "Binding cleared",
                           UiLanguage(config_)));
                  return;
                }
                const auto normalized = NormalizeShortcutKey(value);
                if (!normalized) {
                  Toast(Tr("只支持 Ctrl+字母 或 F1–F12",
                           "Only Ctrl+letter or F1-F12",
                           UiLanguage(config_)));
                  return;
                }
                if (ShortcutKeyTaken(config_.shortcuts, *normalized,
                                     shortcutId)) {
                  Toast(Tr("这个按键已被占用", "That key is already bound",
                           UiLanguage(config_)));
                  return;
                }
                bool replaced = false;
                for (ShortcutBinding& binding : config_.shortcuts) {
                  if (binding.id != shortcutId) continue;
                  binding.key = *normalized;
                  replaced = true;
                  break;
                }
                if (!replaced) {
                  config_.shortcuts.push_back(
                      ShortcutBinding{shortcutId, *normalized});
                }
                config_.Save();
                Toast(Tr("已绑定: ", "Bound: ", UiLanguage(config_)) + *normalized);
              });
      row_layout->addWidget(key);
      layout->addWidget(row);
    }
  }

  add_section(T(ctx, "账号", "Accounts"));
  auto* accounts = new QFormLayout;
  accounts->addRow(
      Q("Spark ORG"),
      MakeLabel(!config_.HasCredentials()
                    ? T(ctx, "未登录", "Not signed in")
                    : (config_.token.username.empty() &&
                               config_.session.username.empty()
                           ? T(ctx, "已登录", "Signed in")
                           : (config_.token.username.empty()
                                  ? config_.session.username
                                  : config_.token.username)),
                false, true));
  accounts->addRow(
      Q(T(ctx, "论坛账号", "Forum account")),
      MakeLabel(config_.forum.Empty()
                    ? T(ctx, "未登录", "Not signed in")
                    : (config_.forum.displayName.empty()
                           ? config_.forum.username
                           : config_.forum.displayName),
                false, true));
  if (config_.forum.Empty()) {
    auto* forum_user = new QLineEdit(Q(config_.forum.username));
    forum_user->setPlaceholderText(
        Q(T(ctx, "用户名或邮箱", "Username or email")));
    auto* forum_pass = new QLineEdit;
    forum_pass->setEchoMode(QLineEdit::Password);
    accounts->addRow(Q(T(ctx, "论坛用户名", "Forum username")), forum_user);
    accounts->addRow(Q(T(ctx, "论坛密码", "Forum password")), forum_pass);

    auto* forum_row = new QWidget;
    auto* forum_layout = new QHBoxLayout(forum_row);
    forum_layout->setContentsMargins(0, 0, 0, 0);
    auto* forum_status = MakeDimLabel(Q(""), true);
    auto* sign_in =
        new QPushButton(Q(T(ctx, "登录论坛", "Sign in to forum")));
    forum_layout->addWidget(forum_status, 1);
    forum_layout->addWidget(sign_in);
    accounts->addRow(forum_row);

    const QPointer<QDialog> settings(dialog);
    connect(sign_in, &QPushButton::clicked, this,
            [this, ctx, forum_user, forum_pass, forum_status, sign_in,
             settings] {
              const std::string username = Trim(S(forum_user->text()));
              const std::string password = S(forum_pass->text());
              if (username.empty()) {
                forum_status->setText(
                    Q(T(ctx, "请输入用户名或邮箱",
                        "Enter a username or email")));
                forum_user->setFocus();
                return;
              }
              if (password.empty()) {
                forum_status->setText(
                    Q(T(ctx, "请输入密码", "Enter your password")));
                forum_pass->setFocus();
                return;
              }
              sign_in->setEnabled(false);
              forum_status->setText(
                  Q(T(ctx, "正在登录论坛…", "Signing in to the forum…")));
              const std::string forum_url = config_.EffectiveForum();
              const bool insecure = config_.insecure;
              const QPointer<QPushButton> sign_in_ptr(sign_in);
              const QPointer<QLabel> status_ptr(forum_status);
              worker_->Submit([this, ctx, forum_url, insecure, username,
                               password, settings, sign_in_ptr, status_ptr] {
                auto auth =
                    ForumSignIn(forum_url, insecure, username, password);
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
                PostToMainThread(
                    [this, ctx, auth, username, settings, sign_in_ptr,
                     status_ptr] {
                      if (!auth.ok) {
                        if (sign_in_ptr != nullptr) {
                          sign_in_ptr->setEnabled(true);
                        }
                        if (status_ptr != nullptr) {
                          status_ptr->setText(
                              Q(T(ctx, "论坛登录失败: ",
                                  "Forum sign-in failed: ")) +
                              Q(auth.error.ToString()));
                        }
                        return;
                      }
                      if (auth.value.token.empty()) {
                        if (sign_in_ptr != nullptr) {
                          sign_in_ptr->setEnabled(true);
                        }
                        if (status_ptr != nullptr) {
                          status_ptr->setText(Q(T(ctx,
                              "论坛没有返回令牌",
                              "The forum did not return a token")));
                        }
                        return;
                      }

                      config_.forum.token = auth.value.token;
                      config_.forum.userId = auth.value.userId;
                      config_.forum.username =
                          auth.value.username.empty() ? username
                                                      : auth.value.username;
                      config_.forum.displayName = auth.value.displayName;
                      if (config_.forum.displayName.empty()) {
                        config_.forum.displayName = config_.forum.username;
                      }
                      config_.Save();
                      Toast(T(ctx, "论坛登录成功",
                               "Signed in to the forum"));
                      RefreshPages();
                      if (settings != nullptr) {
                        RefreshSettings();
                      }
                    });
              });
            });
  } else {
    auto* sign_out =
        new QPushButton(Q(T(ctx, "退出论坛", "Sign out of forum")));
    const QPointer<QDialog> settings(dialog);
    connect(sign_out, &QPushButton::clicked, this, [this, ctx, settings] {
      config_.forum = {};
      config_.Save();
      Toast(T(ctx, "已退出论坛登录", "Signed out of the forum"));
      RefreshPages();
      if (settings != nullptr) {
        RefreshSettings();
      }
    });
    auto* forum_row = new QWidget;
    auto* forum_layout = new QHBoxLayout(forum_row);
    forum_layout->setContentsMargins(0, 0, 0, 0);
    forum_layout->addWidget(
        MakeDimLabel(T(ctx, "论坛令牌已保存",
                       "A forum token is stored"),
                     true),
        1);
    forum_layout->addWidget(sign_out);
    accounts->addRow(forum_row);
  }
  layout->addLayout(accounts);
#ifdef Q_OS_LINUX
  layout->addWidget(BuildUnifiedPushSettingsSection());
#endif

  layout->addStretch(1);
  scroll->setWidget(body);
  outer->addWidget(scroll, 1);

  auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close);
  buttons->button(QDialogButtonBox::Close)->setText(Q(T(ctx, "关闭", "Close")));
  outer->addWidget(buttons);
  connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);

  // GTK's preferences window is a normal top-level window, not a modal
  // dialog: it stays open while the app is used and re-opening it only
  // raises the existing instance.
  dialog->setAttribute(Qt::WA_DeleteOnClose);
  dialog->setWindowModality(Qt::NonModal);
  dialog->show();
}

void Application::SaveTopBarPrefs() {
  std::vector<TopBarState> states;
  states.reserve(topbar_.size());
  for (const TopBarItem& item : topbar_) {
    states.push_back(TopBarState{item.id, item.visible, item.collapsed});
  }
  config_.topBar = TopBarPrefsFromStates(states);
  config_.Save();
}

void Application::ShowTopBarSettings() {
  const PageContext ctx = MakeContext();

  // Open on top of the settings window when it is the caller, like GTK
  // presenting the dialog with the preferences window as its parent.
  QWidget* dialog_parent =
      settings_dialog_ != nullptr ? static_cast<QWidget*>(settings_dialog_)
                                 : static_cast<QWidget*>(window_);
  auto* dialog = new QDialog(dialog_parent);
  dialog->setWindowTitle(Q(T(ctx, "顶栏元素", "Top bar entries")));
  dialog->resize(640, 620);

  auto* outer = new QVBoxLayout(dialog);
  auto* scroll = new QScrollArea;
  scroll->setWidgetResizable(true);
  scroll->setFrameShape(QFrame::NoFrame);
  auto* body = new QWidget;
  auto* body_layout = new QVBoxLayout(body);
  body_layout->setContentsMargins(16, 16, 16, 16);
  body_layout->setSpacing(10);
  body_layout->addWidget(MakeDimLabel(
      T(ctx,
        "列表顺序就是顶栏顺序；折叠的元素收进“已折叠”。",
        "List order is top bar order; collapsed entries go into the "
        "collapsed group."),
      true));

  auto* rows = new QVBoxLayout;
  rows->setSpacing(8);
  body_layout->addLayout(rows);
  body_layout->addStretch(1);

  FillTopBarRows(rows);

  scroll->setWidget(body);
  outer->addWidget(scroll, 1);

  auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close);
  buttons->button(QDialogButtonBox::Close)->setText(Q(T(ctx, "关闭", "Close")));
  outer->addWidget(buttons);
  connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);

  dialog->setAttribute(Qt::WA_DeleteOnClose);
  dialog->open();
}

void Application::FillTopBarRows(QVBoxLayout* rows) {
  const PageContext ctx = MakeContext();
  ClearLayout(rows);
  for (int i = 0; i < static_cast<int>(topbar_.size()); ++i) {
    const TopBarItem& entry = topbar_[static_cast<std::size_t>(i)];
    auto* row = new QWidget;
    auto* row_layout = new QVBoxLayout(row);
    row_layout->setContentsMargins(0, 0, 0, 0);
    row_layout->setSpacing(6);

    auto* head = new QHBoxLayout;
    head->addWidget(MakeLabel(Q(entry.title), false, true));
    std::string kind = T(ctx, "页面", "Page");
    if (entry.kind == TopBarItem::Kind::PluginAction) {
      kind = T(ctx, "插件", "Plugin");
      if (!entry.subtitle.empty()) kind += " · " + entry.subtitle;
    }
    head->addWidget(MakeDimLabel(Q(kind), false));
    head->addStretch(1);
    row_layout->addLayout(head);

    auto* controls = new QHBoxLayout;
    auto* shown = new QCheckBox(Q(T(ctx, "显示", "Shown")));
    shown->setChecked(entry.visible);
    connect(shown, &QCheckBox::toggled, this, [this, i](bool checked) {
      if (i >= static_cast<int>(topbar_.size())) return;
      topbar_[static_cast<std::size_t>(i)].visible = checked;
      SaveTopBarPrefs();
      RebuildSidebar();
    });
    auto* collapsed = new QCheckBox(Q(T(ctx, "折叠", "Collapse")));
    collapsed->setChecked(entry.collapsed);
    connect(collapsed, &QCheckBox::toggled, this, [this, i](bool checked) {
      if (i >= static_cast<int>(topbar_.size())) return;
      topbar_[static_cast<std::size_t>(i)].collapsed = checked;
      SaveTopBarPrefs();
      RebuildSidebar();
    });
    controls->addWidget(shown);
    controls->addWidget(collapsed);
    controls->addStretch(1);

    // Moving swaps the model and rebuilds the list. The rows are children of
    // the dialog, so `rows` stays valid for as long as any of these buttons
    // exist; ClearLayout() only schedules the old widget for deletion.
    const auto move = [this, rows](int index, int delta) {
      const int target = index + delta;
      if (index < 0 || index >= static_cast<int>(topbar_.size()) ||
          target < 0 || target >= static_cast<int>(topbar_.size())) {
        return;
      }
      std::swap(topbar_[static_cast<std::size_t>(index)],
                topbar_[static_cast<std::size_t>(target)]);
      SaveTopBarPrefs();
      RebuildSidebar();
      FillTopBarRows(rows);
    };
    auto* up = new QPushButton("↑");
    up->setEnabled(i > 0);
    connect(up, &QPushButton::clicked, this, [move, i] { move(i, -1); });
    auto* down = new QPushButton("↓");
    down->setEnabled(i + 1 < static_cast<int>(topbar_.size()));
    connect(down, &QPushButton::clicked, this, [move, i] { move(i, 1); });
    controls->addWidget(up);
    controls->addWidget(down);
    row_layout->addLayout(controls);

    rows->addWidget(row);
  }
}

void Application::RunGlobalShortcut(const std::string& shortcutId) {
  const PageContext ctx = MakeContext();
  worker_->Submit([this, ctx, shortcutId] {
    nlohmann::json result;
    std::string error;
    const bool ok =
        plugins_.RunShortcut(shortcutId, nlohmann::json::object(), result,
                             error);
    PostToMainThread([this, ctx, ok, result, error] {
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

bool Application::eventFilter(QObject* watched, QEvent* event) {
  if (window_ != nullptr && watched == window_ &&
      event->type() == QEvent::Close) {
    if (!quitting_ && config_.trayIcon && tray_ != nullptr &&
        tray_->isVisible()) {
      event->ignore();
      window_->hide();
      if (config_.trayNotifications) {
        ShowTrayMessage("Spark ORG",
                        T(MakeContext(), "已最小化到系统托盘，点击托盘图标可重新打开",
                          "Minimised to the system tray; click the tray icon "
                          "to reopen"),
                        0);
      }
      return true;
    }
    return QObject::eventFilter(watched, event);
  }
  if (window_ != nullptr && watched == window_ &&
      event->type() == QEvent::Resize) {
    ApplyWindowWidth(static_cast<QResizeEvent*>(event)->size().width());
    return QObject::eventFilter(watched, event);
  }
  if (event->type() != QEvent::KeyPress || window_ == nullptr) {
    return QObject::eventFilter(watched, event);
  }
  if (QApplication::activeModalWidget() != nullptr) {
    return QObject::eventFilter(watched, event);
  }
  // GTK attaches its key controller to the main window, so shortcuts do not
  // fire while another window (for example the settings window) has focus.
  if (!window_->isActiveWindow()) {
    return QObject::eventFilter(watched, event);
  }
  auto* key = static_cast<QKeyEvent*>(event);
  if (key->isAutoRepeat()) return QObject::eventFilter(watched, event);

  if (!TextInputHasFocus()) {
    const std::string shortcut = ShortcutFromKeyEvent(key);
    if (!shortcut.empty()) {
      for (const ShortcutBinding& binding : config_.shortcuts) {
        if (binding.key == shortcut) {
          RunGlobalShortcut(binding.id);
          return true;
        }
      }
    }

    // Plain keys belong to the visible page (extension page shortcuts). They
    // are only routed when the page content has focus, so the sidebar keeps
    // its own type-to-select behaviour.
    QWidget* focus = QApplication::focusWidget();
    const bool in_content =
        focus != nullptr && stack_ != nullptr &&
        (focus == stack_ || stack_->isAncestorOf(focus));
    if (in_content && key->modifiers() == Qt::NoModifier) {
      const QString text = key->text();
      if (text.size() == 1 && text.at(0).isPrint() &&
          text.at(0).unicode() < 128) {
        if (auto* page = dynamic_cast<ExtensionPage*>(CurrentPage())) {
          if (page->HandlePlainKey(S(text.toLower()))) return true;
        }
      }
    }
  }

  return QObject::eventFilter(watched, event);
}

}  // namespace spark::qt
