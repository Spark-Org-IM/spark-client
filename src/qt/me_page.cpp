#include "qt/me_page.h"

#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QVBoxLayout>

#include <string>
#include <utility>
#include <vector>

#include "qt/async.h"
#include "qt/widgets.h"

namespace spark::qt {
namespace {

std::string JsonString(const nlohmann::json& object, const char* key) {
  if (!object.is_object() || !object.contains(key) ||
      !object.at(key).is_string()) {
    return {};
  }
  return object.at(key).get<std::string>();
}

std::string Join(const std::vector<std::string>& parts,
                 const std::string& separator) {
  std::string out;
  for (const std::string& part : parts) {
    if (part.empty()) continue;
    if (!out.empty()) out += separator;
    out += part;
  }
  return out;
}

std::vector<std::string> StringList(const nlohmann::json& object,
                                    const char* key) {
  std::vector<std::string> values;
  if (!object.is_object() || !object.contains(key) ||
      !object.at(key).is_array()) {
    return values;
  }
  for (const auto& entry : object.at(key)) {
    if (entry.is_string()) values.push_back(entry.get<std::string>());
  }
  return values;
}

std::string DisplayName(const nlohmann::json& user) {
  for (const char* key : {"fullName", "display_name", "displayName"}) {
    const std::string value = JsonString(user, key);
    if (!value.empty()) return value;
  }
  return {};
}

}  // namespace

MePage::MePage(PageContext ctx) : Page(nullptr), ctx_(std::move(ctx)) {}

QWidget* MePage::Widget() {
  if (root_ == nullptr) Build();
  return root_;
}

void MePage::Build() {
  root_ = new QStackedWidget;

  status_ = new QWidget;
  auto* layout = new QVBoxLayout(status_);
  layout->setContentsMargins(24, 24, 24, 24);
  layout->addStretch(1);
  status_title_ = MakeHeading(Q(""));
  status_title_->setAlignment(Qt::AlignCenter);
  status_title_->setWordWrap(true);
  layout->addWidget(status_title_);
  status_body_ = MakeDimLabel(Q(""), true);
  status_body_->setAlignment(Qt::AlignCenter);
  layout->addWidget(status_body_);
  status_actions_ = new QHBoxLayout;
  status_actions_->addStretch(1);
  status_actions_->addStretch(1);
  layout->addLayout(status_actions_);
  layout->addStretch(1);
  root_->addWidget(status_);

  ShowStatus(T(ctx_, "账号", "Account"), "");
}

void MePage::OnShown() {
  if (!loaded_ && !loading_) Load();
}

void MePage::Refresh() { Load(); }

void MePage::Load() {
  if (loading_) return;
  const int generation = ++generation_;
  loading_ = true;
  loaded_ = false;

  if (ctx_.config == nullptr || ctx_.config->token.Empty()) {
    loading_ = false;
    loaded_ = true;
    ShowStatus(T(ctx_, "未登录", "Not signed in"),
               T(ctx_,
                  "请先在终端运行 spark-tui 并登录；Qt 登录界面将在后续版本"
                  "接入。",
                  "Sign in with spark-tui in a terminal first; the Qt sign-in "
                  "flow is coming in a later version."));
    return;
  }

  ShowStatus(T(ctx_, "加载中…", "Loading…"), "");

  ctx_.worker->Submit([this, generation] {
    auto result = ctx_.api->Me();
    PostToMainThread([this, generation, result] {
      if (generation != generation_) return;
      loading_ = false;
      loaded_ = true;

      if (!result.ok) {
        if (result.error.status == 401) {
          ctx_.api->SetToken("");
          if (ctx_.config != nullptr) {
            ctx_.config->token = {};
            ctx_.config->Save();
          }
          ShowStatus(T(ctx_, "登录已过期", "Session expired"),
                     T(ctx_, "请重新运行 spark-tui 登录。",
                        "Sign in again with spark-tui."));
          return;
        }
        ShowError(result.error.ToString());
        return;
      }

      const nlohmann::json& data = result.value;
      const nlohmann::json* user = &data;
      if (data.is_object() && data.contains("user") &&
          data.at("user").is_object()) {
        user = &data.at("user");
      }

      auto* page = new QWidget;
      auto* layout = new QVBoxLayout(page);
      layout->setContentsMargins(18, 24, 18, 32);
      layout->setSpacing(18);

      const std::string username = JsonString(*user, "username");
      QLabel* title = MakeLabel(
          Q(username.empty() ? T(ctx_, "账号", "Account") : username), true,
          true);
      QFont font = title->font();
      font.setBold(true);
      font.setPointSizeF(font.pointSizeF() + 6.0);
      title->setFont(font);
      layout->addWidget(title);

      const std::string meta =
          Join({DisplayName(*user), JsonString(*user, "role")}, " · ");
      if (!meta.empty()) layout->addWidget(MakeDimLabel(Q(meta), true));

      auto* frame = new QWidget;
      auto* form = new QFormLayout(frame);
      form->setContentsMargins(0, 0, 0, 0);
      form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
      form->setRowWrapPolicy(QFormLayout::WrapLongRows);
      const auto add_field = [form, this](const char* zh, const char* en,
                                          const std::string& value) {
        if (value.empty()) return;
        form->addRow(Q(T(ctx_, zh, en)), MakeLabel(Q(value), true, true));
      };
      add_field("显示名", "Display name", DisplayName(*user));
      add_field("最近在线", "Last seen", JsonString(*user, "lastSeenAt"));
      add_field("显示邮箱", "Display email",
                JsonString(*user, "displayEmail"));
      add_field("声明邮箱", "Declared emails",
                Join(StringList(*user, "emails"), ", "));
      add_field("PGP 指纹", "PGP fingerprint",
                JsonString(*user, "pgpFingerprint"));
      add_field("PGP 算法", "PGP algorithm",
                JsonString(*user, "pgpAlgorithm"));
      add_field("PGP 创建时间", "PGP created",
                JsonString(*user, "pgpCreatedAt"));
      layout->addWidget(frame);

      if (ctx_.config != nullptr && !ctx_.config->forum.Empty()) {
        layout->addWidget(MakeHeading(T(ctx_, "论坛账号", "Forum account")));
        auto* forum = new QWidget;
        auto* forum_form = new QFormLayout(forum);
        forum_form->setContentsMargins(0, 0, 0, 0);
        if (!ctx_.config->forum.username.empty()) {
          forum_form->addRow(Q(T(ctx_, "用户名", "Username")),
                             MakeLabel(Q(ctx_.config->forum.username), true,
                                       true));
        }
        if (!ctx_.config->forum.displayName.empty()) {
          forum_form->addRow(
              Q(T(ctx_, "显示名", "Display name")),
              MakeLabel(Q(ctx_.config->forum.displayName), true, true));
        }
        layout->addWidget(forum);
      }

      layout->addStretch(1);

      QWidget* old = root_->widget(1);
      if (old != nullptr) {
        root_->removeWidget(old);
        old->deleteLater();
      }
      content_ = MakeScrolled(MakeClamp(page));
      root_->addWidget(content_);
      root_->setCurrentWidget(content_);
    });
  });
}

void MePage::ShowStatus(const std::string& title,
                        const std::string& description, QWidget* action) {
  status_title_->setText(Q(title));
  status_body_->setText(Q(description));
  while (QLayoutItem* item = status_actions_->takeAt(0)) {
    if (QWidget* widget = item->widget()) widget->deleteLater();
    delete item;
  }
  status_actions_->addStretch(1);
  if (action != nullptr) status_actions_->addWidget(action);
  status_actions_->addStretch(1);
  root_->setCurrentWidget(status_);
}

void MePage::ShowError(const std::string& message) {
  QPushButton* retry = new QPushButton(Q(T(ctx_, "重试", "Retry")));
  retry->setMaximumWidth(160);
  connect(retry, &QPushButton::clicked, this, [this] { Load(); });
  ShowStatus(T(ctx_, "读取账号失败", "Could not load the account"), message,
             retry);
}

}  // namespace spark::qt
