#include "gtk/pages/me_page.h"

#include <algorithm>
#include <chrono>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <utility>

#include "gtk/async.h"
#include "gtk/detail.h"
#include "gtk/widgets.h"
#include "util.h"

namespace spark::gtk {
namespace {

// State shared by the device-code dialog's widgets and the poll loop. The
// widgets die with the dialog; the generation counter makes late results
// harmless.
struct DeviceLoginUi {
  MePage* page = nullptr;
  std::shared_ptr<DeviceCode> code;
  GtkWidget* code_label = nullptr;
  GtkWidget* link_label = nullptr;
  GtkWidget* status = nullptr;
  GtkWidget* copy = nullptr;
  GtkWidget* open = nullptr;
};

std::string JsonString(const nlohmann::json& object, const char* key) {
  if (!object.is_object() || !object.contains(key) ||
      !object.at(key).is_string()) {
    return {};
  }
  return object.at(key).get<std::string>();
}

}  // namespace

// Widgets and the pending session for the password sign-in dialog. The
// dialog owns the widgets; the generation counter makes late worker results
// harmless after it closes.
struct PasswordLoginUi {
  MePage* page = nullptr;
  GtkWidget* username = nullptr;
  GtkWidget* password = nullptr;
  GtkWidget* code_label = nullptr;
  GtkWidget* code = nullptr;
  GtkWidget* status = nullptr;
  GtkWidget* submit = nullptr;
  GtkWidget* save_token = nullptr;
  std::string cookie;
  std::string login_username;
  std::string login_password;
  // 0 username+password, 1 second factor, 2 sudo confirmation for the token.
  int phase = 0;
  // The phase-2 code is a mailed one when the account has no TOTP/recovery
  // code; /me/sudo/verify then needs method:"email".
  bool sudo_email = false;
  bool sudo_tried_password = false;
  bool sudo_email_sent = false;
  bool sudo_password_input = false;
  bool busy = false;
  int generation = 0;
};

MePage::MePage(PageContext ctx) : ctx_(std::move(ctx)) {}

GtkWidget* MePage::Widget() {
  if (root_ == nullptr) Build();
  return root_;
}

void MePage::Build() {
  root_ = gtk_stack_new();
  gtk_stack_set_transition_type(GTK_STACK(root_),
                                GTK_STACK_TRANSITION_TYPE_CROSSFADE);
  status_ = MakeStatusPage("avatar-default-symbolic", Title(), "");
  gtk_stack_add_named(GTK_STACK(root_), status_, "status");
  gtk_stack_set_visible_child_name(GTK_STACK(root_), "status");
}

void MePage::OnShown() {
  if (!loaded_ && !loading_) Load();
}

void MePage::Refresh() { Load(); }

GtkWidget* MePage::MakeLoginButton() {
  GtkWidget* box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  gtk_widget_set_halign(box, GTK_ALIGN_CENTER);
  GtkWidget* browser = MakePillButton(
      T(ctx_, "浏览器登录", "Sign in with browser"), "web-browser-symbolic",
      G_CALLBACK(&MePage::OnLogin), this);
  GtkWidget* password = MakePillButton(
      T(ctx_, "用户名密码登录", "Sign in with password"),
      "dialog-password-symbolic", G_CALLBACK(&MePage::OnPasswordLogin), this);
  gtk_box_append(GTK_BOX(box), browser);
  gtk_box_append(GTK_BOX(box), password);
  return box;
}

void MePage::Load() {
  if (loading_) return;
  const int generation = ++generation_;
  loading_ = true;
  loaded_ = false;

  if (ctx_.config == nullptr || !ctx_.config->HasCredentials()) {
    loading_ = false;
    loaded_ = true;
    ShowStatus("avatar-default-symbolic", T(ctx_, "未登录", "Not signed in"),
               T(ctx_,
                  "可以用浏览器确认登录，或直接输入用户名和密码（支持两步"
                  "验证）。",
                  "Sign in by confirming in your browser, or with a username "
                  "and password (two-factor supported)."),
               MakeLoginButton());
    return;
  }

  ShowStatus("avatar-default-symbolic", T(ctx_, "加载中…", "Loading…"), "",
             MakeSpinner());

  if (ctx_.worker == nullptr || ctx_.api == nullptr) {
    loading_ = false;
    loaded_ = true;
    ShowStatus("dialog-warning-symbolic",
               T(ctx_, "后台工作线程不可用。",
                  "The background worker is not available."),
               "");
    return;
  }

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
          ShowStatus("dialog-password-symbolic",
                     T(ctx_, "登录已过期", "Session expired"),
                     T(ctx_, "登录凭据已失效，请重新登录。",
                        "The stored credentials are no longer valid; sign in "
                        "again."),
                     MakeLoginButton());
          return;
        }
        ShowError(result.error.ToString());
        return;
      }

      const nlohmann::json* user = &result.value;
      if (result.value.is_object() && result.value.contains("user") &&
          result.value.at("user").is_object()) {
        user = &result.value.at("user");
      }
      const std::string username = JsonString(*user, "username");
      if (ctx_.config != nullptr && !username.empty() &&
          ctx_.config->token.username != username) {
        ctx_.config->token.username = username;
        ctx_.config->session.username = username;
        ctx_.config->Save();
      }

      GtkWidget* sign_out =
          MakePillButton(T(ctx_, "退出登录", "Sign out"),
                         "system-log-out-symbolic",
                         G_CALLBACK(&MePage::OnSignOut), this);
      GtkWidget* old =
          gtk_stack_get_child_by_name(GTK_STACK(root_), "content");
      if (old != nullptr) gtk_stack_remove(GTK_STACK(root_), old);
      gtk_stack_add_named(GTK_STACK(root_),
                          BuildMeDetail(ctx_, result.value, sign_out),
                          "content");
      gtk_stack_set_visible_child_name(GTK_STACK(root_), "content");
    });
  });
}

void MePage::ShowStatus(const std::string& icon, const std::string& title,
                        const std::string& description, GtkWidget* child) {
  adw_status_page_set_icon_name(ADW_STATUS_PAGE(status_), icon.c_str());
  adw_status_page_set_title(ADW_STATUS_PAGE(status_), title.c_str());
  adw_status_page_set_description(ADW_STATUS_PAGE(status_), description.c_str());
  adw_status_page_set_child(ADW_STATUS_PAGE(status_), child);
  gtk_stack_set_visible_child_name(GTK_STACK(root_), "status");
}

void MePage::ShowError(const std::string& message) {
  GtkWidget* retry = MakePillButton(T(ctx_, "重试", "Retry"),
                                    "view-refresh-symbolic",
                                    G_CALLBACK(&MePage::OnRetry), this);
  ShowStatus("dialog-warning-symbolic",
             T(ctx_, "读取账号失败", "Could not load the account"), message,
             retry);
}

void MePage::ShowLoginDialog() {
  // One dialog at a time: a second click would otherwise leave the first
  // dialog's poll loop orphaned and clobber login_dialog_.
  if (login_dialog_ != nullptr) return;
  const int generation = ++login_generation_;

  GtkWidget* parent =
      root_ == nullptr ? nullptr : GTK_WIDGET(gtk_widget_get_root(root_));

  auto state = std::make_shared<DeviceLoginUi>();
  state->page = this;
  state->code = std::make_shared<DeviceCode>();

  AdwDialog* dialog = ADW_DIALOG(adw_dialog_new());
  adw_dialog_set_title(dialog, T(ctx_, "登录", "Sign in").c_str());
  adw_dialog_set_content_width(dialog, 460);
  adw_dialog_set_content_height(dialog, 340);

  AdwToolbarView* toolbar = ADW_TOOLBAR_VIEW(adw_toolbar_view_new());
  AdwHeaderBar* header = ADW_HEADER_BAR(adw_header_bar_new());
  GtkWidget* cancel =
      gtk_button_new_with_label(T(ctx_, "取消", "Cancel").c_str());
  adw_header_bar_pack_start(header, cancel);
  adw_toolbar_view_add_top_bar(toolbar, GTK_WIDGET(header));

  GtkWidget* content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
  gtk_widget_set_margin_top(content, 24);
  gtk_widget_set_margin_bottom(content, 24);
  gtk_widget_set_margin_start(content, 24);
  gtk_widget_set_margin_end(content, 24);

  GtkWidget* title = MakeLabel(
      T(ctx_, "在浏览器中确认登录", "Confirm in your browser"), "title-2",
      true);
  gtk_box_append(GTK_BOX(content), title);

  GtkWidget* code = MakeLabel("", "title-1", false);
  gtk_widget_add_css_class(code, "monospace");
  gtk_label_set_selectable(GTK_LABEL(code), TRUE);
  gtk_box_append(GTK_BOX(content), code);

  GtkWidget* link = MakeLabel("", "dim-label", true);
  gtk_label_set_selectable(GTK_LABEL(link), TRUE);
  gtk_box_append(GTK_BOX(content), link);

  GtkWidget* status = MakeDimLabel(
      T(ctx_, "正在申请设备码…", "Requesting a device code…"), true);
  gtk_box_append(GTK_BOX(content), status);

  GtkWidget* buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  GtkWidget* copy = MakePillButton(
      T(ctx_, "复制代码", "Copy code"), "edit-copy-symbolic",
      G_CALLBACK(&MePage::OnCopyCode), state.get());
  GtkWidget* open = MakePillButton(
      T(ctx_, "在浏览器打开", "Open in browser"), "web-browser-symbolic",
      G_CALLBACK(&MePage::OnOpenCode), state.get());
  gtk_widget_set_sensitive(copy, FALSE);
  gtk_widget_set_sensitive(open, FALSE);
  gtk_box_append(GTK_BOX(buttons), copy);
  gtk_box_append(GTK_BOX(buttons), open);
  gtk_box_append(GTK_BOX(content), buttons);

  adw_toolbar_view_set_content(toolbar, MakeScrolled(MakeClamp(content)));
  adw_dialog_set_child(dialog, GTK_WIDGET(toolbar));

  state->code_label = code;
  state->link_label = link;
  state->status = status;
  state->copy = copy;
  state->open = open;
  g_object_set_data_full(
      G_OBJECT(dialog), "device-login-state",
      new std::shared_ptr<DeviceLoginUi>(state),
      [](gpointer data) {
        delete static_cast<std::shared_ptr<DeviceLoginUi>*>(data);
      });

  g_signal_connect(cancel, "clicked",
                   G_CALLBACK(+[](GtkButton*, gpointer data) {
                     adw_dialog_close(ADW_DIALOG(data));
                   }),
                   dialog);
  g_signal_connect(dialog, "closed",
                   G_CALLBACK(&MePage::OnDeviceDialogClosed), this);
  login_dialog_ = dialog;
  g_object_add_weak_pointer(G_OBJECT(dialog),
                            reinterpret_cast<gpointer*>(&login_dialog_));
  adw_dialog_present(dialog, parent);

  if (ctx_.worker == nullptr || ctx_.api == nullptr) {
    gtk_label_set_text(GTK_LABEL(status),
                       T(ctx_, "后台工作线程不可用。",
                          "The background worker is not available.")
                           .c_str());
    return;
  }

  ctx_.worker->Submit([this, generation, state] {
    auto result = ctx_.api->StartDeviceCode();
    PostToMainThread([this, generation, state, result] {
      if (generation != login_generation_.load()) return;
      if (!result.ok) {
        gtk_label_set_text(
            GTK_LABEL(state->status),
            (T(ctx_, "申请失败: ", "Request failed: ") +
             result.error.ToString())
                .c_str());
        return;
      }
      *state->code = result.value;
      const std::string url = state->code->verificationUriComplete.empty()
                                  ? state->code->verificationUri
                                  : state->code->verificationUriComplete;
      gtk_label_set_text(GTK_LABEL(state->code_label),
                         state->code->userCode.c_str());
      gtk_label_set_text(GTK_LABEL(state->link_label), url.c_str());
      gtk_widget_set_sensitive(state->copy, TRUE);
      gtk_widget_set_sensitive(state->open, !url.empty());
      gtk_label_set_text(
          GTK_LABEL(state->status),
          T(ctx_, "等待浏览器确认…", "Waiting for approval…").c_str());
      PollLogin(*state->code, generation);
    });
  });
}

void MePage::PollLogin(const DeviceCode& code, int generation) {
  if (ctx_.worker == nullptr || ctx_.api == nullptr) return;
  ctx_.worker->Submit([this, code, generation] {
    using namespace std::chrono;
    const auto deadline = steady_clock::now() + seconds(code.expiresIn);
    int interval = std::max(1, code.interval);

    while (!ctx_.worker->Stopping() && generation == login_generation_.load() &&
           steady_clock::now() < deadline) {
      for (int i = 0; i < interval * 4; ++i) {
        if (ctx_.worker->Stopping() ||
            generation != login_generation_.load()) {
          return;
        }
        std::this_thread::sleep_for(milliseconds(250));
      }
      auto result = ctx_.api->PollDeviceToken(code.deviceCode);
      if (generation != login_generation_.load()) return;
      if (result.ok) {
        const DeviceToken token = result.value;
        PostToMainThread([this, generation, token] {
          if (generation != login_generation_.load()) return;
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
        if (generation != login_generation_.load()) return;
        ++login_generation_;
        if (login_dialog_ != nullptr) {
          AdwDialog* dialog = login_dialog_;
          login_dialog_ = nullptr;
          adw_dialog_close(dialog);
        }
        ShowStatus("dialog-warning-symbolic",
                   T(ctx_, "登录失败", "Sign-in failed"), message,
                   MakeLoginButton());
      });
      return;
    }

    PostToMainThread([this, generation] {
      if (generation != login_generation_.load()) return;
      ++login_generation_;
      if (login_dialog_ != nullptr) {
        AdwDialog* dialog = login_dialog_;
        login_dialog_ = nullptr;
        adw_dialog_close(dialog);
      }
      ShowStatus("dialog-warning-symbolic",
                 T(ctx_, "设备码已过期", "The device code expired"),
                 T(ctx_, "请重新点击“登录”。", "Choose Sign in again."),
                 MakeLoginButton());
    });
  });
}

void MePage::ShowPasswordLogin() {
  if (login_dialog_ != nullptr) return;
  const int generation = ++login_generation_;
  GtkWidget* parent =
      root_ == nullptr ? nullptr : GTK_WIDGET(gtk_widget_get_root(root_));

  auto state = std::make_shared<PasswordLoginUi>();
  state->page = this;
  state->generation = generation;

  AdwDialog* dialog = ADW_DIALOG(adw_dialog_new());
  adw_dialog_set_title(
      dialog, T(ctx_, "用户名密码登录", "Sign in with password").c_str());
  adw_dialog_set_content_width(dialog, 480);

  AdwToolbarView* toolbar = ADW_TOOLBAR_VIEW(adw_toolbar_view_new());
  AdwHeaderBar* header = ADW_HEADER_BAR(adw_header_bar_new());
  GtkWidget* cancel =
      gtk_button_new_with_label(T(ctx_, "取消", "Cancel").c_str());
  adw_header_bar_pack_start(header, cancel);
  adw_toolbar_view_add_top_bar(toolbar, GTK_WIDGET(header));

  GtkWidget* content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
  gtk_widget_set_margin_top(content, 24);
  gtk_widget_set_margin_bottom(content, 24);
  gtk_widget_set_margin_start(content, 24);
  gtk_widget_set_margin_end(content, 24);

  gtk_box_append(GTK_BOX(content),
                 MakeDimLabel(
                     T(ctx_,
                       "密码只用于本次登录。登录后默认保存浏览器会话（约两周）；"
                       "可以额外保存个人令牌，让客户端在会话过期后继续工作。"
                       "启用两步验证的账号还需要验证器 6 位代码或一次性恢复码。",
                       "The password is used only for this sign-in. A browser "
                       "session (about two weeks) is stored by default; "
                       "optionally also save a personal token so the client "
                       "keeps working after it expires. Two-factor accounts "
                       "also need the 6-digit authenticator code or a "
                       "recovery code."),
                     true));

  gtk_box_append(
      GTK_BOX(content),
      MakeDimLabel(T(ctx_, "用户名", "Username"), false));
  GtkWidget* username = gtk_entry_new();
  gtk_entry_set_placeholder_text(GTK_ENTRY(username),
                                 T(ctx_, "用户名", "Username").c_str());
  gtk_box_append(GTK_BOX(content), username);

  gtk_box_append(GTK_BOX(content),
                 MakeDimLabel(T(ctx_, "密码", "Password"), false));
  GtkWidget* password = gtk_entry_new();
  gtk_entry_set_visibility(GTK_ENTRY(password), FALSE);
  gtk_entry_set_input_purpose(GTK_ENTRY(password),
                              GTK_INPUT_PURPOSE_PASSWORD);
  gtk_box_append(GTK_BOX(content), password);

  GtkWidget* save_token = gtk_check_button_new_with_label(
      T(ctx_, "同时保存个人令牌（会话过期后自动续期）",
        "Also save a personal token (keeps working after the session expires)")
          .c_str());
  gtk_check_button_set_active(GTK_CHECK_BUTTON(save_token), FALSE);
  gtk_box_append(GTK_BOX(content), save_token);

  GtkWidget* code_label =
      MakeDimLabel(T(ctx_, "验证码", "Verification code"), false);
  GtkWidget* code = gtk_entry_new();
  gtk_entry_set_placeholder_text(
      GTK_ENTRY(code),
      T(ctx_, "6 位验证器代码或一次性恢复码",
        "6-digit authenticator code or recovery code")
          .c_str());
  gtk_widget_set_visible(code_label, FALSE);
  gtk_widget_set_visible(code, FALSE);
  gtk_box_append(GTK_BOX(content), code_label);
  gtk_box_append(GTK_BOX(content), code);

  GtkWidget* status = MakeDimLabel("", true);
  gtk_box_append(GTK_BOX(content), status);

  GtkWidget* submit = MakePillButton(
      T(ctx_, "登录", "Sign in"), "system-users-symbolic",
      G_CALLBACK(&MePage::OnPasswordSubmit), state.get());
  gtk_widget_set_halign(submit, GTK_ALIGN_CENTER);
  gtk_box_append(GTK_BOX(content), submit);

  state->username = username;
  state->password = password;
  state->code_label = code_label;
  state->code = code;
  state->status = status;
  state->submit = submit;
  state->save_token = save_token;

  adw_toolbar_view_set_content(toolbar, MakeScrolled(MakeClamp(content)));
  adw_dialog_set_child(dialog, GTK_WIDGET(toolbar));

  g_object_set_data_full(
      G_OBJECT(dialog), "password-login-state",
      new std::shared_ptr<PasswordLoginUi>(state),
      [](gpointer data) {
        delete static_cast<std::shared_ptr<PasswordLoginUi>*>(data);
      });

  g_signal_connect(cancel, "clicked",
                   G_CALLBACK(+[](GtkButton*, gpointer data) {
                     adw_dialog_close(ADW_DIALOG(data));
                   }),
                   dialog);
  g_signal_connect(dialog, "closed",
                   G_CALLBACK(&MePage::OnDeviceDialogClosed), this);
  login_dialog_ = dialog;
  g_object_add_weak_pointer(G_OBJECT(dialog),
                            reinterpret_cast<gpointer*>(&login_dialog_));
  adw_dialog_present(dialog, parent);

  if (ctx_.worker == nullptr || ctx_.api == nullptr) {
    gtk_label_set_text(GTK_LABEL(status),
                       T(ctx_, "后台工作线程不可用。",
                          "The background worker is not available.")
                           .c_str());
  }
}

void MePage::OnPasswordSubmit(GtkButton*, gpointer data) {
  auto* state = static_cast<PasswordLoginUi*>(data);
  if (state == nullptr || state->page == nullptr || state->busy) return;
  MePage* page = state->page;
  const PageContext& ctx = page->ctx_;

  if (state->phase == 2) {
    const char* text = gtk_editable_get_text(GTK_EDITABLE(state->code));
    const std::string entered =
        Trim(text == nullptr ? std::string{} : std::string(text));
    if (entered.empty()) {
      gtk_label_set_text(GTK_LABEL(state->status),
                         T(ctx, "请输入验证码", "Enter the code").c_str());
      gtk_widget_grab_focus(state->code);
      return;
    }
    nlohmann::json body{{"code", entered}};
    if (state->sudo_email) body["method"] = "email";
    if (state->sudo_password_input) {
      body = nlohmann::json{{"password", entered}};
    }
    page->SubmitSudoForToken(state, body);
    return;
  }

  if (state->phase == 0) {
    const char* user_text =
        gtk_editable_get_text(GTK_EDITABLE(state->username));
    const char* pass_text =
        gtk_editable_get_text(GTK_EDITABLE(state->password));
    const std::string user =
        Trim(user_text == nullptr ? std::string{} : std::string(user_text));
    const std::string pass = pass_text == nullptr ? std::string{} : pass_text;
    if (user.empty()) {
      gtk_label_set_text(GTK_LABEL(state->status),
                         T(ctx, "请输入用户名", "Enter your username")
                             .c_str());
      gtk_widget_grab_focus(state->username);
      return;
    }
    if (pass.empty()) {
      gtk_label_set_text(GTK_LABEL(state->status),
                         T(ctx, "请输入密码", "Enter your password").c_str());
      gtk_widget_grab_focus(state->password);
      return;
    }
    if (page->ctx_.worker == nullptr || page->ctx_.api == nullptr) return;
    state->login_password = pass;
    state->busy = true;
    gtk_widget_set_sensitive(state->submit, FALSE);
    gtk_label_set_text(GTK_LABEL(state->status),
                       T(ctx, "正在登录…", "Signing in…").c_str());
    page->ctx_.worker->Submit([page, state, user, pass] {
      std::string cookie;
      auto reply = page->ctx_.api->LoginWithPassword(user, pass, &cookie);
      PostToMainThread([page, state, reply, cookie, user] {
        if (state->generation != page->login_generation_.load()) return;
        state->busy = false;
        gtk_widget_set_sensitive(state->submit, TRUE);
        const PageContext& ctx = page->ctx_;
        if (!reply.ok) {
          const std::string code = reply.error.code;
          if (code == "invalid_credentials") {
            gtk_label_set_text(
                GTK_LABEL(state->status),
                T(ctx, "用户名或密码错误", "Incorrect username or password")
                    .c_str());
          } else if (code == "login_locked") {
            gtk_label_set_text(
                GTK_LABEL(state->status),
                T(ctx, "尝试次数过多，账号已临时锁定，请稍后再试",
                  "Too many attempts; the account is temporarily locked")
                    .c_str());
          } else {
            gtk_label_set_text(
                GTK_LABEL(state->status),
                (T(ctx, "登录失败: ", "Sign-in failed: ") +
                 reply.error.ToString())
                    .c_str());
          }
          return;
        }
        if (reply.value.value("twofaRequired", false)) {
          if (cookie.empty()) {
            gtk_label_set_text(
                GTK_LABEL(state->status),
                T(ctx, "服务器没有返回会话，无法完成两步验证",
                  "The server returned no session for the second step")
                    .c_str());
            return;
          }
          state->cookie = cookie;
          state->login_username = user;
          state->phase = 1;
          gtk_widget_set_sensitive(state->username, FALSE);
          gtk_widget_set_sensitive(state->password, FALSE);
          gtk_editable_set_text(GTK_EDITABLE(state->password), "");
          gtk_widget_set_visible(state->code_label, TRUE);
          gtk_widget_set_visible(state->code, TRUE);
          gtk_widget_grab_focus(state->code);
          gtk_label_set_text(
              GTK_LABEL(state->status),
              T(ctx, "请输入验证器 6 位代码或一次性恢复码",
                "Enter the 6-digit authenticator code or a recovery code")
                  .c_str());
          return;
        }
        state->login_username = user;
        page->AdoptSession(state, cookie, user);
      });
    });
    return;
  }

  // phase 1: the login second factor.
  const char* code_text = gtk_editable_get_text(GTK_EDITABLE(state->code));
  const std::string entered =
      Trim(code_text == nullptr ? std::string{} : std::string(code_text));
  if (entered.empty()) {
    gtk_label_set_text(GTK_LABEL(state->status),
                       T(ctx, "请输入验证码", "Enter the code").c_str());
    gtk_widget_grab_focus(state->code);
    return;
  }
  if (state->cookie.empty()) {
    state->phase = 0;
    gtk_label_set_text(
        GTK_LABEL(state->status),
        T(ctx, "两步验证会话已过期，请重新输入密码",
          "The second-step session expired; enter the password again")
            .c_str());
    gtk_widget_set_sensitive(state->username, TRUE);
    gtk_widget_set_sensitive(state->password, TRUE);
    gtk_widget_set_visible(state->code_label, FALSE);
    gtk_widget_set_visible(state->code, FALSE);
    return;
  }
  if (page->ctx_.worker == nullptr || page->ctx_.api == nullptr) return;
  state->busy = true;
  gtk_widget_set_sensitive(state->submit, FALSE);
  gtk_label_set_text(GTK_LABEL(state->status),
                     T(ctx, "正在验证…", "Verifying…").c_str());
  const std::string pending = state->cookie;
  const std::string user = state->login_username;
  page->ctx_.worker->Submit([page, state, pending, entered, user] {
    std::string rotated = pending;
    auto reply = page->ctx_.api->LoginWithTwoFactor(pending, entered, &rotated);
    PostToMainThread([page, state, reply, rotated, user] {
      if (state->generation != page->login_generation_.load()) return;
      state->busy = false;
      gtk_widget_set_sensitive(state->submit, TRUE);
      const PageContext& ctx = page->ctx_;
      if (!reply.ok) {
        const std::string code = reply.error.code;
        if (code == "invalid_code") {
          gtk_label_set_text(
              GTK_LABEL(state->status),
              T(ctx, "验证码无效或已使用", "The code is invalid or already used")
                  .c_str());
        } else if (code == "too_many_attempts") {
          gtk_label_set_text(
              GTK_LABEL(state->status),
              T(ctx, "验证码错误次数过多，请重新输入密码",
                "Too many wrong codes; enter the password again")
                  .c_str());
        } else if (code == "twofa_expired") {
          gtk_label_set_text(
              GTK_LABEL(state->status),
              T(ctx, "两步验证会话已过期，请重新输入密码",
                "The second-step session expired; enter the password again")
                  .c_str());
        } else if (code == "twofa_locked") {
          gtk_label_set_text(
              GTK_LABEL(state->status),
              T(ctx, "两步验证已被锁定，请用恢复码或联系管理员",
                "Two-factor is locked; use a recovery code or contact an "
                "admin")
                  .c_str());
        } else {
          gtk_label_set_text(
              GTK_LABEL(state->status),
              (T(ctx, "验证失败: ", "Verification failed: ") +
               reply.error.ToString())
                  .c_str());
        }
        if (code == "too_many_attempts" || code == "twofa_expired") {
          state->phase = 0;
          state->cookie.clear();
          gtk_editable_set_text(GTK_EDITABLE(state->code), "");
          gtk_widget_set_sensitive(state->username, TRUE);
          gtk_widget_set_sensitive(state->password, TRUE);
          gtk_widget_set_visible(state->code_label, FALSE);
          gtk_widget_set_visible(state->code, FALSE);
          gtk_widget_grab_focus(state->password);
        }
        return;
      }
      state->cookie = rotated;
      page->AdoptSession(state, rotated, user);
    });
  });
}

// The session is live. Store it as the default credential, then optionally
// mint a token that outlives it (sudo mode is required for that since 0.16).
void MePage::AdoptSession(PasswordLoginUi* state, const std::string& cookie,
                          const std::string& user) {
  if (state == nullptr || state->generation != login_generation_.load()) return;
  if (cookie.empty()) {
    gtk_label_set_text(GTK_LABEL(state->status),
                       T(ctx_, "服务器没有返回会话，无法登录",
                         "The server returned no session; cannot sign in")
                           .c_str());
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
  state->login_username = user;
  if (ctx_.auth_changed) ctx_.auth_changed();

  if (state->save_token == nullptr ||
      !gtk_check_button_get_active(GTK_CHECK_BUTTON(state->save_token))) {
    FinishSessionLogin();
    return;
  }
  BeginSudoForToken(state);
}

void MePage::BeginSudoForToken(PasswordLoginUi* state) {
  if (state == nullptr || state->generation != login_generation_.load()) return;
  if (ctx_.worker == nullptr || ctx_.api == nullptr) return;
  gtk_label_set_text(GTK_LABEL(state->status),
                     T(ctx_, "正在检查身份验证方式…",
                       "Checking how to verify…")
                         .c_str());
  state->busy = true;
  ctx_.worker->Submit([this, state] {
    auto status = ctx_.api->SudoStatus(1);
    PostToMainThread([this, state, status] {
      if (state->generation != login_generation_.load()) return;
      state->busy = false;
      if (!status.ok) {
        gtk_label_set_text(
            GTK_LABEL(state->status),
            T(ctx_, "无法读取身份验证方式，已只保留会话。关闭窗口即可。",
              "Could not read the verification methods; only the session was "
              "saved. Close the dialog to continue.")
                .c_str());
        return;
      }
      CheckSudoForToken(state, status.value, false);
    });
  });
}

void MePage::CheckSudoForToken(PasswordLoginUi* state,
                               const nlohmann::json& status,
                               bool after_verify) {
  if (state == nullptr || state->generation != login_generation_.load()) return;
  if (!status.is_object() || status.empty()) {
    gtk_label_set_text(
        GTK_LABEL(state->status),
        T(ctx_, "无法读取身份验证方式，已只保留会话。关闭窗口即可。",
          "Could not read the verification methods; only the session was "
          "saved. Close the dialog to continue.")
            .c_str());
    return;
  }
  if (!status.value("required", true)) {
    MintSessionToken(state->cookie, state->generation, state);
    return;
  }
  if (state->cookie.empty()) {
    gtk_label_set_text(
        GTK_LABEL(state->status),
        T(ctx_, "会话已失效，令牌未保存；按取消关闭即可。",
          "The session is gone; no token was saved. Close the dialog to "
          "continue.")
            .c_str());
    return;
  }

  bool has_password = false;
  bool has_totp = false;
  bool has_email = false;
  if (status.contains("methods") && status.at("methods").is_array()) {
    for (const auto& method : status.at("methods")) {
      if (!method.is_string()) continue;
      const std::string name = method.get<std::string>();
      if (name == "password") has_password = true;
      if (name == "totp" || name == "recovery_code") has_totp = true;
      if (name == "email") has_email = true;
    }
  }
  const int need = status.value("need", 1);
  const int points = status.value("points", 0);

  if (has_password && !state->sudo_tried_password &&
      !state->login_password.empty()) {
    state->sudo_tried_password = true;
    SubmitSudoForToken(state, nlohmann::json{{"password", state->login_password}});
    return;
  }

  auto show_input = std::make_shared<std::function<void(
      bool, bool, const std::string&, const std::string&, const std::string&)>>(
      [this, state](bool password_input, bool email_mode,
                    const std::string& label, const std::string& placeholder,
                    const std::string& message) {
        state->phase = 2;
        state->sudo_password_input = password_input;
        state->sudo_email = email_mode;
        gtk_widget_set_sensitive(state->username, FALSE);
        gtk_widget_set_sensitive(state->password, FALSE);
        gtk_widget_set_sensitive(state->save_token, FALSE);
        gtk_label_set_text(GTK_LABEL(state->code_label), label.c_str());
        gtk_editable_set_text(GTK_EDITABLE(state->code), "");
        gtk_entry_set_placeholder_text(GTK_ENTRY(state->code),
                                       placeholder.c_str());
        gtk_widget_set_visible(state->code_label, TRUE);
        gtk_widget_set_visible(state->code, TRUE);
        gtk_widget_grab_focus(state->code);
        gtk_label_set_text(GTK_LABEL(state->status), message.c_str());
      });

  const std::string progress =
      T(ctx_, "（当前 ", " (current ") + std::to_string(points) + "/" +
      std::to_string(need) + T(ctx_, " 点）", " points)");

  const bool use_email = has_email && (!has_totp || after_verify);
  if (use_email) {
    if (!state->sudo_email_sent) {
      state->busy = true;
      gtk_widget_set_sensitive(state->submit, FALSE);
      gtk_label_set_text(GTK_LABEL(state->status),
                         T(ctx_, "正在发送邮箱验证码…",
                           "Sending the email code…")
                             .c_str());
      ctx_.worker->Submit([this, state, show_input] {
        auto sent = ctx_.api->SudoSendCode();
        PostToMainThread([this, state, sent, show_input] {
          if (state->generation != login_generation_.load()) return;
          state->busy = false;
          gtk_widget_set_sensitive(state->submit, TRUE);
          state->sudo_email_sent = sent.ok;
          if (!sent.ok) {
            gtk_label_set_text(
                GTK_LABEL(state->status),
                (T(ctx_, "无法发送邮箱验证码，令牌未保存；关闭窗口即可。",
                   "Could not send the email code; no token was saved. Close "
                   "the dialog to continue.") +
                 (sent.error.ToString().empty()
                      ? std::string{}
                      : " " + sent.error.ToString()))
                    .c_str());
            return;
          }
          (*show_input)(false, true, T(ctx_, "身份确认", "Confirm identity"),
                        T(ctx_, "邮件里的 6 位验证码",
                           "The 6-digit emailed code"),
                     T(ctx_,
                       "验证码已发送到账号邮箱；输入后即可保存令牌。",
                       "A code was emailed to the account address; enter it "
                       "to save a token."));
        });
      });
      return;
    }
    (*show_input)(false, true, T(ctx_, "身份确认", "Confirm identity"),
                  T(ctx_, "邮件里的 6 位验证码", "The 6-digit emailed code"),
               T(ctx_, "请继续输入邮箱验证码（用于保存令牌）。",
                  "Enter the emailed code to continue saving the token.") +
                   progress);
    return;
  }

  if (has_totp) {
    (*show_input)(false, false, T(ctx_, "身份确认", "Confirm identity"),
                  T(ctx_, "验证器当前的 6 位代码或一个恢复码",
                     "The authenticator's current 6-digit code or a recovery "
                     "code"),
               T(ctx_,
                 "为了保存令牌，请继续输入验证器代码或恢复码。",
                 "To save a token, enter another authenticator or recovery "
                 "code.") +
                   (after_verify ? progress : std::string{}));
    return;
  }

  if (has_password) {
    (*show_input)(true, false, T(ctx_, "身份确认", "Confirm identity"),
                  T(ctx_, "当前密码", "Current password"),
               T(ctx_,
                 "请输入当前密码确认身份（用于保存令牌）",
                 "Enter your current password to confirm (for saving a "
                 "token)"));
    return;
  }

  gtk_label_set_text(
      GTK_LABEL(state->status),
      T(ctx_,
        "该账号的提权方式（通行密钥 / GPG / 第三方登录 / 手机批准）在桌面端暂"
        "不支持，已只保存会话。关闭窗口即可。",
        "This account elevates with a passkey, GPG, a linked provider or "
        "phone approval, which the desktop client does not support here yet; "
        "only the session was saved. Close the dialog to continue.")
          .c_str());
}

void MePage::SubmitSudoForToken(PasswordLoginUi* state,
                                const nlohmann::json& body) {
  if (state == nullptr || state->generation != login_generation_.load()) return;
  if (ctx_.worker == nullptr || ctx_.api == nullptr) return;
  state->busy = true;
  gtk_widget_set_sensitive(state->submit, FALSE);
  gtk_label_set_text(GTK_LABEL(state->status),
                     T(ctx_, "正在确认身份…", "Verifying identity…").c_str());
  ctx_.worker->Submit([this, state, body] {
    auto reply = ctx_.api->SudoVerify(body);
    nlohmann::json after = nlohmann::json::object();
    bool after_ok = false;
    if (reply.ok) {
      auto status = ctx_.api->SudoStatus(1);
      after_ok = status.ok;
      if (status.ok) after = status.value;
    }
    PostToMainThread([this, state, reply, after, after_ok] {
      if (state->generation != login_generation_.load()) return;
      state->busy = false;
      gtk_widget_set_sensitive(state->submit, TRUE);
      if (!reply.ok) {
        const std::string code = reply.error.code;
        if (code == "invalid_code" || code == "invalid_password") {
          gtk_label_set_text(
              GTK_LABEL(state->status),
              T(ctx_, "验证码或密码不正确；令牌未保存，会话仍然有效。可再试一次。",
                "The code or password is wrong; no token was saved and the "
                "session is still valid. Try again.")
                  .c_str());
        } else if (code == "sudo_locked") {
          gtk_label_set_text(
              GTK_LABEL(state->status),
              T(ctx_, "验证失败次数过多，请稍后再试。",
                "Too many failed verifications; try again later.")
                  .c_str());
        } else {
          gtk_label_set_text(
              GTK_LABEL(state->status),
              (T(ctx_, "身份确认失败，令牌未保存；会话仍然有效。",
                 "Identity check failed; no token was saved; the session is "
                 "still valid.") +
               " " + reply.error.ToString())
                  .c_str());
        }
        return;
      }
      if (!after_ok) {
        gtk_label_set_text(
            GTK_LABEL(state->status),
            T(ctx_, "无法确认提权状态，令牌未保存；关闭窗口即可。",
              "Could not read the elevation state; no token was saved. Close "
              "the dialog to continue.")
                .c_str());
        return;
      }
      state->sudo_tried_password = true;
      CheckSudoForToken(state, after, true);
    });
  });
}

void MePage::MintSessionToken(const std::string& cookie, int generation,
                              PasswordLoginUi* state) {
  if (ctx_.worker == nullptr || ctx_.api == nullptr || state == nullptr) return;
  gtk_widget_set_sensitive(state->submit, FALSE);
  gtk_label_set_text(GTK_LABEL(state->status),
                     T(ctx_, "正在保存个人令牌…", "Saving a personal token…")
                         .c_str());
  const std::string label =
      T(ctx_, "Spark 桌面客户端", "Spark desktop client");
  ctx_.worker->Submit([this, cookie, label, generation, state] {
    auto token = ctx_.api->CreateTokenFromSession(cookie, label);
    PostToMainThread([this, generation, token, state] {
      if (generation != login_generation_.load()) return;
      if (!token.ok || token.value.plaintext.empty()) {
        gtk_widget_set_sensitive(state->submit, TRUE);
        gtk_label_set_text(
            GTK_LABEL(state->status),
            T(ctx_,
              "登录成功，但令牌没有保存；会话仍然有效。关闭窗口即可。",
              "Signed in, but the token was not saved; the session is still "
              "valid. Close the dialog to continue.")
                .c_str());
        return;
      }
      SaveToken(token.value);
    });
  });
}

void MePage::FinishSessionLogin() {
  ++login_generation_;
  if (login_dialog_ != nullptr) {
    AdwDialog* dialog = login_dialog_;
    login_dialog_ = nullptr;
    adw_dialog_close(dialog);
  }
  loaded_ = false;
  if (ctx_.auth_changed) ctx_.auth_changed();
  Load();
  if (ctx_.toast) ctx_.toast(T(ctx_, "登录成功（会话）", "Signed in (session)"));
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
    AdwDialog* dialog = login_dialog_;
    login_dialog_ = nullptr;
    adw_dialog_close(dialog);
  }
  loaded_ = false;
  if (ctx_.auth_changed) ctx_.auth_changed();
  Load();
  if (ctx_.toast) ctx_.toast(T(ctx_, "已登录", "Signed in"));
}

void MePage::SignOut() {
  if (signing_out_) return;
  const std::string token = ctx_.api != nullptr ? ctx_.api->Token() : "";
  const std::string id = ctx_.config != nullptr ? ctx_.config->token.id : "";
  const std::string cookie = ctx_.api != nullptr ? ctx_.api->Session() : "";
  // Explicit sign-out revokes only the active credential (session first,
  // otherwise the personal token), like Android. A failed revoke still signs
  // the user out locally.
  if (ctx_.api != nullptr && ctx_.worker != nullptr &&
      (!cookie.empty() || (!id.empty() && !token.empty()))) {
    signing_out_ = true;
    ShowStatus("avatar-default-symbolic",
               T(ctx_, "正在退出…", "Signing out…"), "", MakeSpinner());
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

void MePage::OnRetry(GtkButton*, gpointer data) {
  static_cast<MePage*>(data)->Load();
}

void MePage::OnLogin(GtkButton*, gpointer data) {
  static_cast<MePage*>(data)->ShowLoginDialog();
}

void MePage::OnPasswordLogin(GtkButton*, gpointer data) {
  static_cast<MePage*>(data)->ShowPasswordLogin();
}

void MePage::OnSignOut(GtkButton*, gpointer data) {
  static_cast<MePage*>(data)->SignOut();
}

void MePage::OnCopyCode(GtkButton*, gpointer data) {
  auto* state = static_cast<DeviceLoginUi*>(data);
  if (state == nullptr || state->code_label == nullptr) return;
  GdkClipboard* clipboard = gtk_widget_get_clipboard(state->code_label);
  gdk_clipboard_set_text(clipboard,
                         gtk_label_get_text(GTK_LABEL(state->code_label)));
  if (state->status != nullptr) {
    gtk_label_set_text(
        GTK_LABEL(state->status),
        T(state->page->ctx_, "已复制", "Copied").c_str());
  }
}

void MePage::OnOpenCode(GtkButton*, gpointer data) {
  auto* state = static_cast<DeviceLoginUi*>(data);
  if (state == nullptr || !state->code) return;
  const std::string target = state->code->verificationUriComplete.empty()
                                 ? state->code->verificationUri
                                 : state->code->verificationUriComplete;
  if (!target.empty()) OpenUrl(target);
}

void MePage::OnDeviceDialogClosed(AdwDialog*, gpointer data) {
  auto* self = static_cast<MePage*>(data);
  if (self == nullptr) return;
  ++self->login_generation_;
  self->login_dialog_ = nullptr;
}

}  // namespace spark::gtk
