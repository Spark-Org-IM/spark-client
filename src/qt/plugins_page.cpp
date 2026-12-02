#include "qt/plugins_page.h"

#include <QPushButton>
#include <QVBoxLayout>
#include <QWidget>

#include <utility>

#include "qt/widgets.h"

namespace spark::qt {

PluginsPage::PluginsPage(PageContext ctx, std::vector<PluginAction> actions,
                         OpenFn open)
    : ctx_(std::move(ctx)),
      actions_(std::move(actions)),
      open_(std::move(open)) {}

QWidget* PluginsPage::Widget() {
  if (root_ == nullptr) Build();
  return root_;
}

void PluginsPage::Build() {
  root_ = new QWidget;
  auto* outer = new QVBoxLayout(root_);
  outer->setContentsMargins(18, 18, 18, 18);
  outer->setSpacing(10);

  outer->addWidget(MakeHeading(T(ctx_, "插件动作", "Plugin actions")));
  outer->addWidget(MakeDimLabel(
      T(ctx_,
        "已安装插件提供的操作。动作出现在侧栏还是只在这里，取决于顶栏设置；"
        "执行结果会显示在状态栏。",
        "Actions provided by installed plugins. Whether an action also appears "
        "in the sidebar depends on the top bar settings; results are shown in "
        "the status bar."),
      true));

  auto* body = new QWidget;
  auto* list = new QVBoxLayout(body);
  list->setContentsMargins(0, 0, 0, 0);
  list->setSpacing(8);
  for (const PluginAction& action : actions_) {
    auto* button = new QPushButton(Q(action.title));
    if (!action.description.empty()) button->setToolTip(Q(action.description));
    connect(button, &QPushButton::clicked, this,
            [this, action] { open_(action); });
    list->addWidget(button);
    if (!action.description.empty()) {
      list->addWidget(MakeDimLabel(Q(action.description), true));
    }
  }
  list->addStretch(1);

  outer->addWidget(MakeScrolled(MakeClamp(body)), 1);
}

}  // namespace spark::qt
