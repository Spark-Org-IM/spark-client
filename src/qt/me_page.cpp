#include "qt/me_page.h"

#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFont>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>
#include <chrono>
#include <memory>
#include <string>
#include <thread>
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
    auto* sign_in = new QPushButton(Q(T(ctx_, "登录", "Sign in")));
    sign_in->setMaximumWidth(160);
    connect(sign_in, &QPushButton::clicked, this,
            [this] { ShowLoginDialog(); });
    ShowStatus(
        T(ctx_, "未登录", "Not signed in"),
        T(ctx_,
          "登录会在浏览器里确认，然后回到这个窗口。",
          "Sign-in is confirmed in your browser and then returns here."),
        sign_in);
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
          if (ctx_.auth_changed) ctx_.auth_changed();
          auto* sign_in = new QPushButton(Q(T(ctx_, "重新登录", "Sign in")));
          sign_in->setMaximumWidth(160);
          connect(sign_in, &QPushButton::clicked, this,
                  [this] { ShowLoginDialog(); });
          ShowStatus(T(ctx_, "登录已过期", "Session expired"),
                     T(ctx_, "令牌已失效，请重新登录。",
                        "The stored token is no longer valid; sign in again."),
                     sign_in);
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
      if (ctx_.config != nullptr && !username.empty() &&
          ctx_.config->token.username != username) {
        ctx_.config->token.username = username;
        ctx_.config->Save();
      }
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

      auto* actions = new QHBoxLayout;
      auto* sign_out = new QPushButton(Q(T(ctx_, "退出登录", "Sign out")));
      connect(sign_out, &QPushButton::clicked, this, [this] { SignOut(); });
      actions->addWidget(sign_out);
      actions->addStretch(1);
      layout->addLayout(actions);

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

void MePage::ShowLoginDialog() {
  // One dialog at a time: a second click would otherwise leave the first
  // dialog's poll loop orphaned and clobber login_dialog_.
  if (login_dialog_ != nullptr) {
    login_dialog_->raise();
    login_dialog_->activateWindow();
    return;
  }
  const int generation = ++login_generation_;

  auto* dialog = new QDialog(root_ != nullptr ? root_->window() : nullptr);
  dialog->setWindowTitle(Q(T(ctx_, "登录", "Sign in")));
  dialog->setMinimumWidth(460);

  auto* layout = new QVBoxLayout(dialog);
  layout->setContentsMargins(24, 20, 24, 20);
  layout->setSpacing(12);

  auto* title = MakeHeading(Q(T(ctx_, "在浏览器中确认登录", "Confirm in your browser")));
  title->setWordWrap(true);
  layout->addWidget(title);

  auto* code = MakeLabel(Q(""), true, true);
  QFont code_font = code->font();
  code_font.setPointSizeF(code_font.pointSizeF() + 8.0);
  code_font.setBold(true);
  code->setFont(code_font);
  layout->addWidget(code);

  auto* link = new QLabel;
  link->setTextFormat(Qt::RichText);
  link->setOpenExternalLinks(true);
  link->setWordWrap(true);
  layout->addWidget(link);

  auto* status = MakeDimLabel(Q(T(ctx_, "正在申请设备码…", "Requesting a device code…")), true);
  layout->addWidget(status);

  auto* open = new QPushButton(Q(T(ctx_, "在浏览器打开", "Open in browser")));
  open->setEnabled(false);
  layout->addWidget(open);

  auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close);
  buttons->button(QDialogButtonBox::Close)->setText(Q(T(ctx_, "关闭", "Close")));
  layout->addWidget(buttons);
  connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
  // Closing the dialog cancels the poll loop.
  login_dialog_ = dialog;
  connect(dialog, &QDialog::finished, this, [this](int) {
    ++login_generation_;
    login_dialog_ = nullptr;
  });

  auto code_ptr = std::make_shared<DeviceCode>();
  connect(open, &QPushButton::clicked, this, [code_ptr] {
    const std::string target = code_ptr->verificationUriComplete.empty()
                                   ? code_ptr->verificationUri
                                   : code_ptr->verificationUriComplete;
    if (!target.empty()) QDesktopServices::openUrl(QUrl(Q(target)));
  });
  if (ctx_.worker == nullptr || ctx_.api == nullptr) {
    status->setText(Q(T(ctx_, "后台工作线程不可用。",
                         "The background worker is not available.")));
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->open();
    return;
  }

  ctx_.worker->Submit([this, generation, code_ptr, code, link, status, open] {
    auto result = ctx_.api->StartDeviceCode();
    PostToMainThread([this, generation, result, code_ptr, code, link, status,
                      open] {
      if (generation != login_generation_) return;
      if (!result.ok) {
        status->setText(Q(T(ctx_, "申请失败: ", "Request failed: ") +
                          result.error.ToString()));
        return;
      }
      *code_ptr = result.value;
      const std::string user_code = code_ptr->userCode;
      code->setText(Q(user_code));
      std::string url = code_ptr->verificationUriComplete.empty()
                            ? code_ptr->verificationUri
                            : code_ptr->verificationUriComplete;
      if (url.empty()) url = code_ptr->verificationUri;
      link->setText(Q("<a href=\"" + url + "\">" + url + "</a>"));
      status->setText(Q(T(ctx_, "等待浏览器确认…", "Waiting for approval…")));
      open->setEnabled(!url.empty());
      PollLogin(*code_ptr, generation);
    });
  });

  dialog->setAttribute(Qt::WA_DeleteOnClose);
  dialog->open();
}

void MePage::PollLogin(const DeviceCode& code, int generation) {
  if (ctx_.worker == nullptr || ctx_.api == nullptr) return;
  ctx_.worker->Submit([this, code, generation] {
    using namespace std::chrono;
    const auto deadline = steady_clock::now() + seconds(code.expiresIn);
    int interval = std::max(1, code.interval);

    while (!ctx_.worker->Stopping() && generation == login_generation_ &&
           steady_clock::now() < deadline) {
      for (int i = 0; i < interval * 4; ++i) {
        if (ctx_.worker->Stopping() || generation != login_generation_) return;
        std::this_thread::sleep_for(milliseconds(250));
      }
      auto result = ctx_.api->PollDeviceToken(code.deviceCode);
      if (generation != login_generation_) return;
      if (result.ok) {
        const DeviceToken token = result.value;
        PostToMainThread([this, generation, token] {
          if (generation != login_generation_) return;
          SaveToken(token);
        });
        return;
      }
      if (result.error.code == "authorization_pending") continue;
      if (result.error.code == "slow_down") {
        interval += 5;
        continue;
      }
      const std::string message = result.error.ToString();
      PostToMainThread([this, generation, message] {
        if (generation != login_generation_) return;
        ++login_generation_;
        if (login_dialog_ != nullptr) {
          QDialog* dialog = login_dialog_;
          login_dialog_ = nullptr;
          dialog->accept();
        }
        ShowStatus(T(ctx_, "登录失败", "Sign-in failed"), message, nullptr);
      });
      return;
    }

    PostToMainThread([this, generation] {
      if (generation != login_generation_) return;
      ++login_generation_;
      if (login_dialog_ != nullptr) {
        QDialog* dialog = login_dialog_;
        login_dialog_ = nullptr;
        dialog->accept();
      }
      ShowStatus(T(ctx_, "设备码已过期", "The device code expired"),
                 T(ctx_, "请重新点击“登录”。", "Choose Sign in again."),
                 nullptr);
    });
  });
}

void MePage::SaveToken(const DeviceToken& token) {
  if (ctx_.api != nullptr) ctx_.api->SetToken(token.plaintext);
  if (ctx_.config != nullptr) {
    ctx_.config->token.plaintext = token.plaintext;
    ctx_.config->token.username.clear();
    if (token.token.is_object()) {
      const nlohmann::json& object = token.token;
      if (object.contains("username") && object.at("username").is_string()) {
        ctx_.config->token.username = object.at("username").get<std::string>();
      } else if (object.contains("user") && object.at("user").is_object() &&
                 object.at("user").contains("username") &&
                 object.at("user").at("username").is_string()) {
        ctx_.config->token.username =
            object.at("user").at("username").get<std::string>();
      }
      if (object.contains("id")) {
        ctx_.config->token.id = object.at("id").is_string()
                                    ? object.at("id").get<std::string>()
                                    : object.at("id").dump();
      }
      if (object.contains("label") && object.at("label").is_string()) {
        ctx_.config->token.label = object.at("label").get<std::string>();
      }
      ctx_.config->token.scopes.clear();
      if (object.contains("scopes") && object.at("scopes").is_array()) {
        for (const auto& scope : object.at("scopes")) {
          if (scope.is_string()) {
            ctx_.config->token.scopes.push_back(scope.get<std::string>());
          }
        }
      }
    }
    ctx_.config->Save();
  }
  ++login_generation_;
  if (login_dialog_ != nullptr) {
    QDialog* dialog = login_dialog_;
    login_dialog_ = nullptr;
    dialog->accept();
  }
  loaded_ = false;
  if (ctx_.auth_changed) ctx_.auth_changed();
  Load();
  if (ctx_.toast) ctx_.toast(T(ctx_, "登录成功", "Signed in"));
}

void MePage::SignOut() {
  if (signing_out_) return;
  const std::string token = ctx_.api != nullptr ? ctx_.api->Token() : "";
  const std::string id =
      ctx_.config != nullptr ? ctx_.config->token.id : "";
  // Revoke with the old bearer token before dropping it locally, like the TUI.
  // A failed revoke still signs the user out.
  if (ctx_.api != nullptr && ctx_.worker != nullptr && !id.empty() &&
      !token.empty()) {
    signing_out_ = true;
    ShowStatus(T(ctx_, "正在退出…", "Signing out…"), "");
    const std::string base = ctx_.api->BaseUrl();
    const bool insecure = ctx_.api->Insecure();
    ctx_.worker->Submit([this, base, insecure, id, token] {
      ApiClient client(base, insecure, token);
      client.RevokeToken(id);
      PostToMainThread([this] { FinishSignOut(); });
    });
    return;
  }
  FinishSignOut();
}

void MePage::FinishSignOut() {
  signing_out_ = false;
  ++generation_;
  if (ctx_.api != nullptr) ctx_.api->SetToken("");
  if (ctx_.config != nullptr) {
    ctx_.config->token = {};
    ctx_.config->Save();
  }
  loaded_ = false;
  if (ctx_.auth_changed) ctx_.auth_changed();
  Load();
  if (ctx_.toast) ctx_.toast(T(ctx_, "已登出", "Signed out"));
}

void MePage::ShowError(const std::string& message) {
  QPushButton* retry = new QPushButton(Q(T(ctx_, "重试", "Retry")));
  retry->setMaximumWidth(160);
  connect(retry, &QPushButton::clicked, this, [this] { Load(); });
  ShowStatus(T(ctx_, "读取账号失败", "Could not load the account"), message,
             retry);
}

}  // namespace spark::qt
