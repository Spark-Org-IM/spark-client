#include "qt/me_page.h"

#include <QCheckBox>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFont>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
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
#include "util.h"

namespace spark::qt {
namespace {

std::string JsonString(const nlohmann::json& object, const char* key) {
  if (!object.is_object() || !object.contains(key) ||
      !object.at(key).is_string()) {
    return {};
  }
  return object.at(key).get<std::string>();
}

// Widgets and the pending session for the password sign-in dialog. The
// dialog owns the widgets; the generation counter makes late worker results
// harmless after it closes.
struct PasswordLoginState {
  QDialog* dialog = nullptr;
  QLineEdit* username = nullptr;
  QLineEdit* password = nullptr;
  QLabel* code_label = nullptr;
  QLineEdit* code = nullptr;
  QLabel* status = nullptr;
  QPushButton* submit = nullptr;
  QCheckBox* save_token = nullptr;
  std::string cookie;
  std::string login_username;
  std::string login_password;
  // 0 username+password, 1 second factor, 2 sudo confirmation for the token.
  int phase = 0;
  // The code entered in phase 2 came from the mailbox, so /me/sudo/verify
  // must be told the method explicitly.
  bool sudo_email = false;
  bool sudo_tried_password = false;
  bool sudo_email_sent = false;
  bool sudo_password_input = false;
  bool busy = false;
};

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

  if (ctx_.config == nullptr || !ctx_.config->HasCredentials()) {
    loading_ = false;
    loaded_ = true;
    ShowStatus(
        T(ctx_, "未登录", "Not signed in"),
        T(ctx_,
          "可以用浏览器确认登录，或直接输入用户名和密码（支持两步验证）。",
          "Sign in by confirming in your browser, or with a username and "
          "password (two-factor supported)."),
        MakeLoginActions());
    return;
  }

  ShowStatus(T(ctx_, "加载中…", "Loading…"), "");

  ctx_.worker->Submit([this, generation] {
    auto result = ctx_.api->Me();
    PostToMainThread([this, generation, result] {
      if (generation != generation_) return;
      loading_ = false;
      loaded_ = true;
      if (ctx_.api->ConsumeSessionExpired()) {
        if (ctx_.config != nullptr) {
          ctx_.config->session = {};
          ctx_.config->Save();
        }
        if (ctx_.toast) {
          ctx_.toast(T(ctx_, "会话已过期，已改用保存的个人令牌",
                       "The session expired; using the saved personal token"));
        }
      }

      if (!result.ok) {
        const bool token_rejected = ctx_.api->ConsumeTokenRejected();
        if (result.error.status == 401 && token_rejected &&
            ctx_.config != nullptr && !ctx_.config->token.Empty()) {
          ctx_.api->SetToken("");
          ctx_.config->token = {};
          ctx_.config->Save();
          if (ctx_.auth_changed) ctx_.auth_changed();
        }
        if (result.error.status == 401 && ctx_.config != nullptr &&
            !ctx_.config->HasCredentials()) {
          ShowStatus(T(ctx_, "登录已过期", "Session expired"),
                     T(ctx_, "登录凭据已失效，请重新登录。",
                        "The stored credentials are no longer valid; sign in "
                        "again."),
                     MakeLoginActions());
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
      const auto add_field = [form, this](const std::string& label,
                                          const std::string& value) {
        if (value.empty()) return;
        form->addRow(Q(label), MakeLabel(Q(value), true, true));
      };
      add_field(T(ctx_, "显示名", "Display name"), DisplayName(*user));
      add_field(T(ctx_, "最近在线", "Last seen"),
                JsonString(*user, "lastSeenAt"));
      add_field(T(ctx_, "显示邮箱", "Display email"),
                JsonString(*user, "displayEmail"));
      add_field(T(ctx_, "声明邮箱", "Declared emails"),
                Join(StringList(*user, "emails"), ", "));
      add_field(T(ctx_, "PGP 指纹", "PGP fingerprint"),
                JsonString(*user, "pgpFingerprint"));
      add_field(T(ctx_, "PGP 算法", "PGP algorithm"),
                JsonString(*user, "pgpAlgorithm"));
      add_field(T(ctx_, "PGP 创建时间", "PGP created"),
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

QWidget* MePage::MakeLoginActions() {
  auto* actions = new QWidget;
  auto* row = new QHBoxLayout(actions);
  row->setContentsMargins(0, 0, 0, 0);
  row->setSpacing(8);
  auto* browser =
      new QPushButton(Q(T(ctx_, "浏览器登录", "Sign in with browser")));
  connect(browser, &QPushButton::clicked, this,
          [this] { ShowLoginDialog(); });
  auto* password =
      new QPushButton(Q(T(ctx_, "用户名密码登录", "Sign in with password")));
  connect(password, &QPushButton::clicked, this,
          [this] { ShowPasswordLogin(); });
  row->addWidget(browser);
  row->addWidget(password);
  return actions;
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
      // A flaky link must not end the flow: the browser approval may still
      // arrive, so keep polling with a mild backoff until the code expires.
      if (result.error.status == 0 || result.error.status >= 500) {
        interval = std::min(interval + 2, 30);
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

void MePage::ShowPasswordLogin() {
  // One login dialog at a time, like the device-code flow.
  if (login_dialog_ != nullptr) {
    login_dialog_->raise();
    login_dialog_->activateWindow();
    return;
  }
  const int generation = ++login_generation_;

  auto state = std::make_shared<PasswordLoginState>();
  auto* dialog = new QDialog(root_ != nullptr ? root_->window() : nullptr);
  dialog->setWindowTitle(
      Q(T(ctx_, "用户名密码登录", "Sign in with password")));
  dialog->setMinimumWidth(480);
  state->dialog = dialog;

  auto* layout = new QVBoxLayout(dialog);
  layout->setContentsMargins(24, 20, 24, 20);
  layout->setSpacing(12);
  layout->addWidget(MakeDimLabel(
      T(ctx_,
        "密码只用于本次登录。登录后默认保存浏览器会话（约两周）；可以额外"
        "保存个人令牌，让客户端在会话过期后继续工作。启用两步验证的账号还需"
        "要验证器 6 位代码或一次性恢复码。",
        "The password is used only for this sign-in. A browser session (about "
        "two weeks) is stored by default; optionally also save a personal "
        "token so the client keeps working after it expires. Two-factor "
        "accounts also need the 6-digit authenticator code or a recovery "
        "code."),
      true));

  auto* form = new QFormLayout;
  auto* username = new QLineEdit;
  auto* password = new QLineEdit;
  password->setEchoMode(QLineEdit::Password);
  form->addRow(Q(T(ctx_, "用户名", "Username")), username);
  form->addRow(Q(T(ctx_, "密码", "Password")), password);
  auto* code_label = new QLabel(Q(T(ctx_, "验证码", "Verification code")));
  auto* code = new QLineEdit;
  code->setPlaceholderText(Q(T(ctx_, "6 位验证器代码或一次性恢复码",
                               "6-digit authenticator code or recovery code")));
  form->addRow(code_label, code);
  code_label->setVisible(false);
  code->setVisible(false);
  layout->addLayout(form);

  auto* save_token = new QCheckBox(
      Q(T(ctx_, "同时保存个人令牌（会话过期后自动续期）",
          "Also save a personal token (keeps working after the session "
          "expires)")));
  save_token->setChecked(false);
  layout->addWidget(save_token);
  state->save_token = save_token;

  auto* status = MakeDimLabel(Q(""), true);
  status->setWordWrap(true);
  layout->addWidget(status);
  state->status = status;
  layout->addStretch(1);

  auto* buttons = new QHBoxLayout;
  buttons->addStretch(1);
  auto* submit = new QPushButton(Q(T(ctx_, "登录", "Sign in")));
  submit->setDefault(true);
  buttons->addWidget(submit);
  state->submit = submit;
  auto* cancel = new QPushButton(Q(T(ctx_, "取消", "Cancel")));
  buttons->addWidget(cancel);
  layout->addLayout(buttons);

  // Exchange the live session for a long-lived personal token. The session is
  // kept as the default credential; the token only fills in after it expires.
  auto mint = [this, generation, state]() {
    if (ctx_.worker == nullptr || ctx_.api == nullptr) {
      state->status->setText(Q(T(ctx_, "后台工作线程不可用。",
                                  "The background worker is unavailable.")));
      return;
    }
    state->submit->setEnabled(false);
    state->status->setText(
        Q(T(ctx_, "正在保存个人令牌…", "Saving a personal token…")));
    const std::string cookie = state->cookie;
    const std::string label =
        T(ctx_, "Spark 桌面客户端", "Spark desktop client");
    ctx_.worker->Submit([this, generation, cookie, label, state] {
      auto token = ctx_.api->CreateTokenFromSession(cookie, label);
      PostToMainThread([this, generation, token, state] {
        if (generation != login_generation_) return;
        state->submit->setEnabled(true);
        if (!token.ok || token.value.plaintext.empty()) {
          state->status->setText(Q(T(
              ctx_,
              "登录成功，但令牌没有保存；会话仍然有效。关闭窗口即可。",
              "Signed in, but the token was not saved; the session is still "
              "valid. Close the dialog to continue.")));
          return;
        }
        SaveToken(token.value);
      });
    });
  };

  auto check_ref = std::make_shared<
      std::function<void(const nlohmann::json&, bool)>>();
  auto verify_ref = std::make_shared<std::function<void(const nlohmann::json&)>>();

  *verify_ref = [this, generation, state, check_ref](
                    const nlohmann::json& body) {
    if (ctx_.worker == nullptr || ctx_.api == nullptr) return;
    state->busy = true;
    state->submit->setEnabled(false);
    state->status->setText(Q(T(ctx_, "正在确认身份…", "Verifying identity…")));
    ctx_.worker->Submit([this, generation, body, state, check_ref] {
      auto reply = ctx_.api->SudoVerify(body);
      nlohmann::json after = nlohmann::json::object();
      bool after_ok = false;
      if (reply.ok) {
        auto status = ctx_.api->SudoStatus(1);
        after_ok = status.ok;
        if (status.ok) after = status.value;
      }
      PostToMainThread([this, generation, reply, after, after_ok, state,
                        check_ref] {
        if (generation != login_generation_) return;
        state->busy = false;
        state->submit->setEnabled(true);
        if (!reply.ok) {
          const std::string code = reply.error.code;
          state->status->setText(Q(
              code == "sudo_locked"
                  ? T(ctx_, "验证失败次数过多，请稍后再试；会话仍然有效。",
                      "Too many failed verifications; try again later. The "
                      "session is still valid.")
                  : T(ctx_, "身份确认失败，令牌未保存；会话仍然有效，可再试一次。",
                      "Identity check failed; no token was saved. The session "
                      "is still valid; try again.")));
          return;
        }
        if (!after_ok) {
          state->status->setText(Q(T(
              ctx_, "无法确认提权状态，令牌未保存；关闭窗口即可。",
              "Could not read the elevation state; no token was saved. Close "
              "the dialog to continue.")));
          return;
        }
        state->code->clear();
        (*check_ref)(after, true);
      });
    });
  };

  *check_ref = [this, generation, state, mint, verify_ref](
                   const nlohmann::json& status, bool after_verify) {
    if (generation != login_generation_) return;
    if (!status.is_object() || status.empty()) {
      state->status->setText(Q(T(
          ctx_, "无法读取身份验证方式，已只保留会话。关闭窗口即可。",
          "Could not read the verification methods; only the session was "
          "saved. Close the dialog to continue.")));
      return;
    }
    if (!status.value("required", true)) {
      mint();
      return;
    }
    bool has_password = false;
    bool has_totp = false;
    bool has_email = false;
    bool has_app = false;
    if (status.contains("methods") && status.at("methods").is_array()) {
      for (const auto& method : status.at("methods")) {
        if (!method.is_string()) continue;
        const std::string name = method.get<std::string>();
        if (name == "password") has_password = true;
        if (name == "totp" || name == "recovery_code") has_totp = true;
        if (name == "email") has_email = true;
        if (name == "app") has_app = true;
      }
    }
    const int need = status.value("need", 1);
    const int points = status.value("points", 0);

    if (has_password && !state->sudo_tried_password &&
        !state->login_password.empty()) {
      state->sudo_tried_password = true;
      (*verify_ref)(nlohmann::json{{"password", state->login_password}});
      return;
    }

    const bool use_email = has_email && (!has_totp || after_verify);
    if (use_email) {
      state->phase = 2;
      state->sudo_password_input = false;
      state->sudo_email = true;
      state->username->setEnabled(false);
      state->password->setEnabled(false);
      state->save_token->setEnabled(false);
      state->code_label->setText(Q(T(ctx_, "身份确认", "Confirm identity")));
      state->code->setPlaceholderText(
          Q(T(ctx_, "邮件里的 6 位验证码", "The 6-digit emailed code")));
      state->code_label->setVisible(true);
      state->code->setVisible(true);
      state->code->setFocus();
      if (!state->sudo_email_sent) {
        state->busy = true;
        state->submit->setEnabled(false);
        state->status->setText(
            Q(T(ctx_, "正在发送邮箱验证码…", "Sending the email code…")));
        ctx_.worker->Submit([this, generation, state, need, points] {
          auto sent = ctx_.api->SudoSendCode();
          PostToMainThread([this, generation, state, sent, need, points] {
            if (generation != login_generation_) return;
            state->busy = false;
            state->submit->setEnabled(true);
            state->sudo_email_sent = sent.ok;
            if (!sent.ok) {
              state->status->setText(Q(T(
                  ctx_, "无法发送邮箱验证码，令牌未保存；关闭窗口即可。",
                  "Could not send the email code; no token was saved. Close "
                  "the dialog to continue.")));
              return;
            }
            state->status->setText(Q(
                T(ctx_, "验证码已发送到账号邮箱；输入后即可保存令牌。",
                    "A code was emailed to the account address; enter it to "
                    "save a token.") +
                " (" + std::to_string(points) + "/" + std::to_string(need) +
                ")"));
          });
        });
        return;
      }
      state->status->setText(Q(
          T(ctx_, "请继续输入邮箱验证码（用于保存令牌）。",
              "Enter the emailed code to continue saving the token.") +
          " (" + std::to_string(points) + "/" + std::to_string(need) + ")"));
      return;
    }

    if (has_totp) {
      state->phase = 2;
      state->sudo_password_input = false;
      state->sudo_email = false;
      state->username->setEnabled(false);
      state->password->setEnabled(false);
      state->save_token->setEnabled(false);
      state->code_label->setText(Q(T(ctx_, "身份确认", "Confirm identity")));
      state->code->clear();
      state->code->setPlaceholderText(Q(T(
          ctx_, "验证器当前的 6 位代码或一个恢复码",
          "The authenticator's current 6-digit code or a recovery code")));
      state->code_label->setVisible(true);
      state->code->setVisible(true);
      state->code->setFocus();
      std::string message = T(
          ctx_, "为了保存令牌，请继续输入验证器代码或恢复码。",
          "To save a token, enter another authenticator or recovery code.");
      if (after_verify) {
        message += " (" + std::to_string(points) + "/" +
                   std::to_string(need) + ")";
      }
      state->status->setText(Q(message));
      return;
    }

    if (has_password) {
      state->phase = 2;
      state->sudo_password_input = true;
      state->sudo_email = false;
      state->username->setEnabled(false);
      state->password->setEnabled(false);
      state->save_token->setEnabled(false);
      state->code_label->setText(Q(T(ctx_, "身份确认", "Confirm identity")));
      state->code->clear();
      state->code->setPlaceholderText(
          Q(T(ctx_, "当前密码", "Current password")));
      state->code_label->setVisible(true);
      state->code->setVisible(true);
      state->code->setFocus();
      state->status->setText(Q(T(
          ctx_, "请输入当前密码确认身份（用于保存令牌）",
          "Enter your current password to confirm (for saving a token)")));
      return;
    }

    (void)has_app;
    state->status->setText(Q(T(
        ctx_,
        "该账号的提权方式（通行密钥 / GPG / 第三方登录 / 手机批准）在桌面端"
        "暂不支持，已只保存会话。关闭窗口即可。",
        "This account elevates with a passkey, GPG, a linked provider or "
        "phone approval, which the desktop client does not support here yet; "
        "only the session was saved. Close the dialog to continue.")));
  };

  auto adopt = [this, generation, state, mint, verify_ref, check_ref](
                   const std::string& cookie, const std::string& user) {
    if (generation != login_generation_) return;
    if (cookie.empty()) {
      state->status->setText(
          Q(T(ctx_, "服务器没有返回会话，无法登录",
              "The server returned no session; cannot sign in")));
      return;
    }
    if (ctx_.api != nullptr) {
      ctx_.api->SetSession(cookie);
      ctx_.api->SetToken("");
    }
    if (ctx_.config != nullptr) {
      ctx_.config->token = {};
      ctx_.config->session = {};
      ctx_.config->session.cookie = cookie;
      ctx_.config->session.username = user;
      ctx_.config->Save();
    }
    state->cookie = cookie;
    if (ctx_.auth_changed) ctx_.auth_changed();
    if (!state->save_token->isChecked()) {
      FinishSessionLogin();
      return;
    }
    state->status->setText(
        Q(T(ctx_, "正在检查身份验证方式…", "Checking how to verify…")));
    if (ctx_.worker == nullptr || ctx_.api == nullptr) return;
    ctx_.worker->Submit([this, generation, state, mint, verify_ref, check_ref] {
      auto status = ctx_.api->SudoStatus(1);
      PostToMainThread([this, generation, state, status, mint, verify_ref,
                        check_ref] {
        if (generation != login_generation_) return;
        if (!status.ok) {
          FinishSessionLogin();
          return;
        }
        (*check_ref)(status.value, false);
      });
    });
  };

  connect(cancel, &QPushButton::clicked, dialog, &QDialog::reject);
  connect(submit, &QPushButton::clicked, this,
          [this, generation, state, adopt, verify_ref] {
            if (state->busy) return;
            if (state->phase == 2) {
              const std::string entered = Trim(S(state->code->text()));
              if (entered.empty()) {
                state->status->setText(
                    Q(T(ctx_, "请输入验证码", "Enter the code")));
                state->code->setFocus();
                return;
              }
              nlohmann::json body{{"code", entered}};
              if (state->sudo_email) body["method"] = "email";
              if (state->sudo_password_input) {
                body = nlohmann::json{{"password", entered}};
              }
              (*verify_ref)(body);
              return;
            }
            if (state->phase == 0) {
              const std::string user = Trim(S(state->username->text()));
              const std::string pass = S(state->password->text());
              if (user.empty()) {
                state->status->setText(
                    Q(T(ctx_, "请输入用户名", "Enter your username")));
                state->username->setFocus();
                return;
              }
              if (pass.empty()) {
                state->status->setText(
                    Q(T(ctx_, "请输入密码", "Enter your password")));
                state->password->setFocus();
                return;
              }
              if (ctx_.worker == nullptr || ctx_.api == nullptr) return;
              state->busy = true;
              state->submit->setEnabled(false);
              state->status->setText(
                  Q(T(ctx_, "正在登录…", "Signing in…")));
              state->login_password = pass;
              ctx_.worker->Submit([this, generation, user, pass, state, adopt] {
                std::string cookie;
                auto reply = ctx_.api->LoginWithPassword(user, pass, &cookie);
                PostToMainThread([this, generation, reply, cookie, user, state,
                                  adopt] {
                  if (generation != login_generation_) return;
                  state->busy = false;
                  state->submit->setEnabled(true);
                  if (!reply.ok) {
                    const std::string code = reply.error.code;
                    if (code == "invalid_credentials") {
                      state->status->setText(
                          Q(T(ctx_, "用户名或密码错误",
                              "Incorrect username or password")));
                    } else if (code == "login_locked") {
                      state->status->setText(Q(T(
                          ctx_,
                          "尝试次数过多，账号已临时锁定，请稍后再试",
                          "Too many attempts; the account is temporarily "
                          "locked")));
                    } else {
                      state->status->setText(
                          Q(T(ctx_, "登录失败: ", "Sign-in failed: ") +
                            reply.error.ToString()));
                    }
                    return;
                  }
                  if (reply.value.value("twofaRequired", false)) {
                    if (cookie.empty()) {
                      state->status->setText(Q(T(
                          ctx_,
                          "服务器没有返回会话，无法完成两步验证",
                          "The server returned no session for the second "
                          "step")));
                      return;
                    }
                    state->cookie = cookie;
                    state->login_username = user;
                    state->phase = 1;
                    state->username->setEnabled(false);
                    state->password->setEnabled(false);
                    state->password->clear();
                    state->code_label->setVisible(true);
                    state->code->setVisible(true);
                    state->code->setFocus();
                    state->status->setText(Q(T(
                        ctx_,
                        "请输入验证器 6 位代码或一次性恢复码",
                        "Enter the 6-digit authenticator code or a recovery "
                        "code")));
                    return;
                  }
                  state->login_username = user;
                  adopt(cookie, user);
                });
              });
              return;
            }

            // phase 1: the login second factor.
            const std::string entered = Trim(S(state->code->text()));
            if (entered.empty()) {
              state->status->setText(
                  Q(T(ctx_, "请输入验证码", "Enter the code")));
              state->code->setFocus();
              return;
            }
            if (state->cookie.empty()) {
              state->phase = 0;
              state->status->setText(Q(T(
                  ctx_, "两步验证会话已过期，请重新输入密码",
                  "The second-step session expired; enter the password again")));
              state->username->setEnabled(true);
              state->password->setEnabled(true);
              state->code_label->setVisible(false);
              state->code->setVisible(false);
              return;
            }
            if (ctx_.worker == nullptr || ctx_.api == nullptr) return;
            state->busy = true;
            state->submit->setEnabled(false);
            state->status->setText(Q(T(ctx_, "正在验证…", "Verifying…")));
            const std::string pending = state->cookie;
            const std::string user = state->login_username;
            ctx_.worker->Submit([this, generation, pending, entered, user,
                                 state, adopt] {
              std::string rotated = pending;
              auto reply =
                  ctx_.api->LoginWithTwoFactor(pending, entered, &rotated);
              PostToMainThread([this, generation, reply, rotated, user, state,
                                adopt] {
                if (generation != login_generation_) return;
                state->busy = false;
                state->submit->setEnabled(true);
                if (!reply.ok) {
                  const std::string code = reply.error.code;
                  if (code == "invalid_code") {
                    state->status->setText(Q(T(ctx_, "验证码无效或已使用",
                                                "The code is invalid or "
                                                "already used")));
                  } else if (code == "too_many_attempts") {
                    state->status->setText(Q(T(
                        ctx_, "验证码错误次数过多，请重新输入密码",
                        "Too many wrong codes; enter the password again")));
                  } else if (code == "twofa_expired") {
                    state->status->setText(Q(T(
                        ctx_, "两步验证会话已过期，请重新输入密码",
                        "The second-step session expired; enter the password "
                        "again")));
                  } else if (code == "twofa_locked") {
                    state->status->setText(Q(T(
                        ctx_, "两步验证已被锁定，请用恢复码或联系管理员",
                        "Two-factor is locked; use a recovery code or contact "
                        "an admin")));
                  } else {
                    state->status->setText(
                        Q(T(ctx_, "验证失败: ", "Verification failed: ") +
                          reply.error.ToString()));
                  }
                  if (code == "too_many_attempts" ||
                      code == "twofa_expired") {
                    state->phase = 0;
                    state->cookie.clear();
                    state->code->clear();
                    state->username->setEnabled(true);
                    state->password->setEnabled(true);
                    state->code_label->setVisible(false);
                    state->code->setVisible(false);
                    state->password->setFocus();
                  }
                  return;
                }
                state->cookie = rotated;
                adopt(rotated, user);
              });
            });
          });

  login_dialog_ = dialog;
  connect(dialog, &QDialog::finished, this, [this](int) {
    ++login_generation_;
    login_dialog_ = nullptr;
  });

  dialog->setAttribute(Qt::WA_DeleteOnClose);
  dialog->open();
}

void MePage::SaveToken(const DeviceToken& token) {
  if (ctx_.api != nullptr) ctx_.api->SetToken(token.plaintext);
  if (ctx_.config != nullptr) {
    StoredToken fresh;
    fresh.plaintext = token.plaintext;
    fresh.username = ctx_.config->session.username;
    if (token.token.is_object()) {
      const nlohmann::json& object = token.token;
      if (object.contains("username") && object.at("username").is_string()) {
        fresh.username = object.at("username").get<std::string>();
      } else if (object.contains("user") && object.at("user").is_object() &&
                 object.at("user").contains("username") &&
                 object.at("user").at("username").is_string()) {
        fresh.username =
            object.at("user").at("username").get<std::string>();
      }
      if (object.contains("id")) {
        fresh.id = object.at("id").is_string()
                       ? object.at("id").get<std::string>()
                       : object.at("id").dump();
      }
      if (object.contains("label") && object.at("label").is_string()) {
        fresh.label = object.at("label").get<std::string>();
      }
      if (object.contains("expires_at") &&
          object.at("expires_at").is_string()) {
        fresh.expiresAt = object.at("expires_at").get<std::string>();
      } else if (object.contains("expiresAt") &&
                 object.at("expiresAt").is_string()) {
        fresh.expiresAt = object.at("expiresAt").get<std::string>();
      }
      fresh.expired = object.value("expired", false);
      if (object.contains("scopes") && object.at("scopes").is_array()) {
        for (const auto& scope : object.at("scopes")) {
          if (scope.is_string()) {
            fresh.scopes.push_back(scope.get<std::string>());
          }
        }
      }
    }
    ctx_.config->token = std::move(fresh);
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
  if (ctx_.toast) ctx_.toast(T(ctx_, "已登录", "Signed in"));
}

void MePage::FinishSessionLogin() {
  ++login_generation_;
  if (login_dialog_ != nullptr) {
    QDialog* dialog = login_dialog_;
    login_dialog_ = nullptr;
    dialog->accept();
  }
  loaded_ = false;
  if (ctx_.auth_changed) ctx_.auth_changed();
  Load();
  if (ctx_.toast) ctx_.toast(T(ctx_, "登录成功（会话）", "Signed in (session)"));
}

void MePage::SignOut() {
  if (signing_out_) return;
  const std::string token = ctx_.api != nullptr ? ctx_.api->Token() : "";
  const std::string id =
      ctx_.config != nullptr ? ctx_.config->token.id : "";
  const std::string cookie =
      ctx_.api != nullptr ? ctx_.api->Session() : "";
  // Explicit sign-out revokes only the active credential (session first,
  // otherwise the personal token), like Android. A failed revoke still signs
  // the user out locally.
  if (ctx_.api != nullptr && ctx_.worker != nullptr &&
      (!cookie.empty() || (!id.empty() && !token.empty()))) {
    signing_out_ = true;
    ShowStatus(T(ctx_, "正在退出…", "Signing out…"), "");
    const std::string base = ctx_.api->BaseUrl();
    const bool insecure = ctx_.api->Insecure();
    ctx_.worker->Submit([this, base, insecure, id, token, cookie] {
      ApiClient client(base, insecure, cookie.empty() ? token : "");
      if (!cookie.empty()) {
        client.LogoutSession(cookie);
      } else {
        client.RevokeToken(id);
      }
      PostToMainThread([this] { FinishSignOut(); });
    });
    return;
  }
  FinishSignOut();
}

void MePage::FinishSignOut() {
  signing_out_ = false;
  ++generation_;
  if (ctx_.api != nullptr) {
    ctx_.api->SetToken("");
    ctx_.api->SetSession("");
  }
  if (ctx_.config != nullptr) {
    ctx_.config->token = {};
    ctx_.config->session = {};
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
