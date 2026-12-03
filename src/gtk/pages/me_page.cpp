#include "gtk/pages/me_page.h"

#include <algorithm>
#include <chrono>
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
  return MakePillButton(T(ctx_, "登录", "Sign in"), "system-users-symbolic",
                        G_CALLBACK(&MePage::OnLogin), this);
}

void MePage::Load() {
  if (loading_) return;
  const int generation = ++generation_;
  loading_ = true;
  loaded_ = false;

  if (ctx_.config == nullptr || ctx_.config->token.Empty()) {
    loading_ = false;
    loaded_ = true;
    ShowStatus("avatar-default-symbolic", T(ctx_, "未登录", "Not signed in"),
               T(ctx_,
                  "登录会在浏览器里确认，然后回到这个窗口。",
                  "Sign-in is confirmed in your browser and then returns "
                  "here."),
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

      if (!result.ok) {
        if (result.error.status == 401) {
          ctx_.api->SetToken("");
          if (ctx_.config != nullptr) {
            ctx_.config->token = {};
            ctx_.config->Save();
          }
          if (ctx_.auth_changed) ctx_.auth_changed();
          ShowStatus("dialog-password-symbolic",
                     T(ctx_, "登录已过期", "Session expired"),
                     T(ctx_, "令牌已失效，请重新登录。",
                        "The stored token is no longer valid; sign in again."),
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
    AdwDialog* dialog = login_dialog_;
    login_dialog_ = nullptr;
    adw_dialog_close(dialog);
  }
  loaded_ = false;
  if (ctx_.auth_changed) ctx_.auth_changed();
  Load();
  if (ctx_.toast) ctx_.toast(T(ctx_, "登录成功", "Signed in"));
}

void MePage::SignOut() {
  if (signing_out_) return;
  const std::string token = ctx_.api != nullptr ? ctx_.api->Token() : "";
  const std::string id = ctx_.config != nullptr ? ctx_.config->token.id : "";
  // Revoke with the old bearer token before dropping it locally, like the TUI.
  // A failed revoke still signs the user out.
  if (ctx_.api != nullptr && ctx_.worker != nullptr && !id.empty() &&
      !token.empty()) {
    signing_out_ = true;
    ShowStatus("avatar-default-symbolic",
               T(ctx_, "正在退出…", "Signing out…"), "", MakeSpinner());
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

void MePage::OnRetry(GtkButton*, gpointer data) {
  static_cast<MePage*>(data)->Load();
}

void MePage::OnLogin(GtkButton*, gpointer data) {
  static_cast<MePage*>(data)->ShowLoginDialog();
}

void MePage::OnSignOut(GtkButton*, gpointer data) {
  static_cast<MePage*>(data)->SignOut();
}

void MePage::OnCopyCode(GtkButton*, gpointer data) {
  auto* state = static_cast<DeviceLoginUi*>(data);
  if (state == nullptr || state->code_label == nullptr) return;
  GdkClipboard* clipboard = gtk_widget_get_clipboard(state->code_label);
  gdk_clipboard_set_text(clipboard,
                         gtk_label_get_text(GTK_LABEL(state->code_label)),
                         -1);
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
