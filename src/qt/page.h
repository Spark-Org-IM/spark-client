#pragma once

#include <QObject>
#include <QWidget>

#include <functional>
#include <string>

#include "api/client.h"
#include "config.h"
#include "i18n.h"
#include "plugin/host.h"
#include "worker.h"

namespace spark::qt {

using ToastFn = std::function<void(const std::string& message)>;
// Refreshes the pages affected by a plugin action ("me", or the id of the
// extension page that triggered it).
using RefreshFn = std::function<void(const std::string& target)>;
// Rebuilds scope-dependent UI (plugin actions, top bar) and refreshes pages
// after the Spark ORG token or the forum account changed.
using AuthChangedFn = std::function<void()>;

// Everything a page needs to talk to the shared core and to the window. The
// objects pointed to are owned by Application and outlive every page.
struct PageContext {
  ApiClient* api = nullptr;
  Config* config = nullptr;
  Worker* worker = nullptr;
  PluginHost* plugins = nullptr;
  std::string lang = "zh-cn";
  ToastFn toast;
  RefreshFn refresh;
  AuthChangedFn auth_changed;
};

inline std::string UiLanguage(const Config& config) {
  if (config.language.empty() || config.language == "system") {
    return SystemLanguageTag();
  }
  return config.language;
}

inline std::string T(const PageContext& ctx, const char* zh, const char* en) {
  return Tr(zh, en, ctx.lang);
}

// A top-level page shown in the content stack. Pages build their widget
// lazily and fetch data the first time they are shown.
class Page : public QObject {
 public:
  explicit Page(QObject* parent = nullptr) : QObject(parent) {}
  ~Page() override = default;

  virtual QWidget* Widget() = 0;
  virtual std::string Title() const = 0;
  virtual const char* Id() const = 0;

  // Called when the page becomes visible. Implementations load data here at
  // most once and then keep it cached.
  virtual void OnShown() {}
  // Opens a specific item (a global shortcut may point at one). Pages that
  // have no items ignore it.
  virtual void OpenItemId(const std::string& id) { (void)id; }
  // Explicit user refresh; always reloads.
  virtual void Refresh() { OnShown(); }
  // Plain (no modifier) key pressed while this page is visible.
  virtual bool HandlePlainKey(const std::string& key) {
    (void)key;
    return false;
  }
};

}  // namespace spark::qt
