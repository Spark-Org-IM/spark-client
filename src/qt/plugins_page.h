#pragma once

#include <functional>
#include <string>
#include <vector>

#include "plugin/host.h"
#include "qt/page.h"

class QWidget;

namespace spark::qt {

// Optional plugin actions contributed by installed shared objects. The page is
// only added when the current token can use at least one action, so a normal
// install keeps the same sidebar (the GTK frontend has the same page).
class PluginsPage : public Page {
 public:
  using OpenFn = std::function<void(const PluginAction& action)>;

  PluginsPage(PageContext ctx, std::vector<PluginAction> actions,
              OpenFn open);

  QWidget* Widget() override;
  std::string Title() const override { return T(ctx_, "插件", "Plugins"); }
  const char* Id() const override { return "plugins"; }

 private:
  void Build();

  PageContext ctx_;
  std::vector<PluginAction> actions_;
  OpenFn open_;
  QWidget* root_ = nullptr;
};

}  // namespace spark::qt
