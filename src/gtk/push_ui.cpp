#include "gtk/application.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "gtk/async.h"
#include "gtk/extension_page.h"
#include "gtk/widgets.h"
#include "i18n.h"
#include "push/distributor.h"
#include "push/payload.h"
#include "push/service.h"
#include "util.h"

namespace spark::gtk {
namespace {

using Clock = std::chrono::steady_clock;

template <typename Fn>
void ConnectClicked(GtkWidget* widget, Fn fn) {
  using FnType = Fn;
  auto* stored = new FnType(std::move(fn));
  g_signal_connect_data(
      widget, "clicked",
      G_CALLBACK(+[](GtkButton*, gpointer data) {
        (*static_cast<FnType*>(data))();
      }),
      stored,
      [](gpointer data, GClosure*) { delete static_cast<FnType*>(data); },
      G_CONNECT_DEFAULT);
}

template <typename Fn>
void ConnectNotify(GObject* object, const char* signal, Fn fn) {
  using FnType = Fn;
  auto* stored = new FnType(std::move(fn));
  g_signal_connect_data(
      object, signal,
      G_CALLBACK(+[](GObject* self, GParamSpec*, gpointer data) {
        (*static_cast<FnType*>(data))(self);
      }),
      stored,
      [](gpointer data, GClosure*) { delete static_cast<FnType*>(data); },
      G_CONNECT_DEFAULT);
}

std::string FormatRemaining(long long seconds, const std::string& lang) {
  if (seconds <= 0) {
    return Tr("已过期", "Expired", lang);
  }
  const long long minutes = seconds / 60;
  const long long rest = seconds % 60;
  if (minutes > 0) {
    return Tr("剩余时间: ", "Time left: ", lang) +
           std::to_string(minutes) + ":" + (rest < 10 ? "0" : "") +
           std::to_string(rest);
  }
  return Tr("剩余时间: ", "Time left: ", lang) + std::to_string(rest) +
         Tr(" 秒", " s", lang);
}

struct PushChoiceState {
  bool chosen = false;
};

struct PushChoiceContext {
  Application* app = nullptr;
  std::shared_ptr<PushChoiceState> state;
};

struct ApprovalDialogState {
  Application* app = nullptr;
  AdwDialog* dialog = nullptr;
  GtkWidget* entry = nullptr;
  GtkWidget* status = nullptr;
  GtkWidget* remaining = nullptr;
  GtkWidget* approve = nullptr;
  GtkWidget* deny = nullptr;
  PushApproval approval;
  std::string lang;
  Clock::time_point deadline;
  guint timer = 0;
  bool busy = false;
  bool alive = true;
};

}  // namespace

void Application::HandleUnifiedPushAuthState() {
  const bool logged_in = config_.HasCredentials();
  if (!logged_in) {
    push_auth_active_ = false;
    return;
  }
  if (config_.push.prompted) {
    if (!push_auth_active_) {
      push_auth_active_ = true;
      if (config_.push.enabled) StartUnifiedPushRegister(true);
    }
    return;
  }
  if (!push_auth_active_) {
    push_auth_active_ = true;
    PromptUnifiedPush();
  }
}

void Application::PromptUnifiedPush() {
  if (push_prompt_open_ || window_ == nullptr) return;
  push_prompt_open_ = true;
  const std::string lang = UiLanguage(config_);
  AdwDialog* alert = adw_alert_dialog_new(
      Tr("开启桌面推送？", "Enable desktop push?", lang).c_str(),
      Tr("在 Linux 上通过 UnifiedPush 分发器接收新通知、公告和登录审批，"
         "应用关闭时也能收到。需要安装支持 UnifiedPush 的分发器。",
         "Receive new notices, announcements and sign-in approvals through "
         "a UnifiedPush distributor on Linux, even while Spark ORG is "
         "closed. A UnifiedPush distributor must be installed.",
         lang)
          .c_str());
  adw_alert_dialog_add_response(ADW_ALERT_DIALOG(alert), "enable",
                                Tr("启用", "Enable", lang).c_str());
  adw_alert_dialog_add_response(ADW_ALERT_DIALOG(alert), "later",
                                Tr("暂不启用", "Not now", lang).c_str());
  adw_alert_dialog_set_response_appearance(ADW_ALERT_DIALOG(alert), "enable",
                                           ADW_RESPONSE_SUGGESTED);
  adw_alert_dialog_set_response_appearance(ADW_ALERT_DIALOG(alert), "later",
                                           ADW_RESPONSE_DEFAULT);
  adw_alert_dialog_set_default_response(ADW_ALERT_DIALOG(alert), "enable");
  adw_alert_dialog_set_close_response(ADW_ALERT_DIALOG(alert), "later");
  g_signal_connect_data(
      alert, "response",
      G_CALLBACK(+[](AdwAlertDialog*, const char* response, gpointer data) {
        auto* self = static_cast<Application*>(data);
        self->push_prompt_open_ = false;
        self->config_.push.prompted = true;
        if (response != nullptr && std::string(response) == "enable") {
          self->config_.push.enabled = true;
          self->config_.Save();
          if (self->settings_window_ != nullptr) self->RefreshSettings();
          self->BeginUnifiedPushEnable();
        } else {
          self->config_.push.enabled = false;
          self->config_.Save();
          if (self->settings_window_ != nullptr) self->RefreshSettings();
        }
      }),
      this, nullptr, G_CONNECT_DEFAULT);
  adw_dialog_present(alert, window_);
}

void Application::BeginUnifiedPushEnable() {
  if (push_busy_ || worker_ == nullptr || window_ == nullptr) return;
  push_busy_ = true;
  const std::string lang = UiLanguage(config_);
  worker_->Submit([this, lang] {
    const std::vector<std::string> available = ListUnifiedPushDistributors();
    PostToMainThread([this, available, lang] {
      if (!running_.load()) return;
      push_busy_ = false;
      auto has = [&](const std::string& name) {
        return !name.empty() &&
               std::find(available.begin(), available.end(), name) !=
                   available.end();
      };
      std::string chosen;
      if (const char* env = std::getenv("UNIFIEDPUSH_DISTRIBUTOR");
          env != nullptr && has(env)) {
        chosen = env;
      }
      if (chosen.empty() && has(config_.push.distributor)) {
        chosen = config_.push.distributor;
      }
      if (available.empty()) {
        StartUnifiedPushRegister(true);
        return;
      }
      if (chosen.empty() && available.size() > 1) {
        ShowUnifiedPushDistributorDialog(available);
        return;
      }
      if (chosen.empty()) chosen = available.front();
      if (config_.push.distributor != chosen) {
        config_.push.distributor = chosen;
        config_.Save();
      }
      StartUnifiedPushRegister(true);
    });
  });
}

void Application::ShowUnifiedPushDistributorDialog(
    const std::vector<std::string>& available) {
  if (window_ == nullptr) return;
  const std::string lang = UiLanguage(config_);
  auto state = std::make_shared<PushChoiceState>();
  AdwDialog* dialog = ADW_DIALOG(adw_dialog_new());
  adw_dialog_set_title(
      dialog, Tr("请选择 UnifiedPush 分发器",
                 "Choose a UnifiedPush distributor", lang)
                  .c_str());
  adw_dialog_set_content_width(dialog, 440);

  AdwToolbarView* toolbar = ADW_TOOLBAR_VIEW(adw_toolbar_view_new());
  adw_toolbar_view_add_top_bar(toolbar,
                               GTK_WIDGET(adw_header_bar_new()));
  GtkWidget* content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
  gtk_widget_set_margin_top(content, 18);
  gtk_widget_set_margin_bottom(content, 24);
  gtk_widget_set_margin_start(content, 24);
  gtk_widget_set_margin_end(content, 24);
  gtk_box_append(
      GTK_BOX(content),
      MakeDimLabel(Tr("检测到多个分发器，请选择接收推送的一个：",
                      "Several distributors are available; choose the one "
                      "that receives push messages:",
                      lang),
                   true));
  for (const std::string& name : available) {
    GtkWidget* button = gtk_button_new_with_label(
        UnifiedPushDistributorLabel(name).c_str());
    if (name == config_.push.distributor) {
      gtk_widget_add_css_class(button, "suggested-action");
    }
    ConnectClicked(button, [this, name, dialog, state] {
      state->chosen = true;
      config_.push.prompted = true;
      config_.push.enabled = true;
      config_.push.distributor = name;
      config_.Save();
      adw_dialog_close(dialog);
      StartUnifiedPushRegister(true);
    });
    gtk_box_append(GTK_BOX(content), button);
  }
  adw_toolbar_view_set_content(toolbar, MakeScrolled(MakeClamp(content, 480)));
  adw_dialog_set_child(dialog, GTK_WIDGET(toolbar));

  auto* context = new PushChoiceContext();
  context->app = this;
  context->state = state;
  g_signal_connect_data(
      dialog, "closed",
      G_CALLBACK(+[](AdwDialog*, gpointer data) {
        auto* context = static_cast<PushChoiceContext*>(data);
        if (context->state->chosen) return;
        auto* self = context->app;
        self->config_.push.prompted = true;
        self->config_.push.enabled = false;
        self->config_.Save();
        if (self->settings_window_ != nullptr) self->RefreshSettings();
      }),
      context,
      [](gpointer data, GClosure*) {
        delete static_cast<PushChoiceContext*>(data);
      },
      G_CONNECT_DEFAULT);
  adw_dialog_present(dialog, window_);
}

void Application::StartUnifiedPushRegister(bool enable) {
  if (!enable) {
    StartUnifiedPushUnregister();
    return;
  }
  if (push_busy_ || worker_ == nullptr) return;
  push_busy_ = true;
  const Config base = config_;
  const std::string lang = UiLanguage(config_);
  worker_->Submit([this, base, lang] {
    PushRegisterResult result = RegisterUnifiedPush(base, 15000);
    PostToMainThread([this, result, lang] {
      if (!running_.load()) return;
      push_busy_ = false;
      config_.push = result.push;
      if (result.ok && result.error.empty()) {
        Toast(Tr("UnifiedPush 已注册", "UnifiedPush registered", lang));
      } else if (result.error == "endpoint_pending") {
        Toast(Tr("UnifiedPush 已注册，等待端点",
                 "UnifiedPush registered; waiting for endpoint", lang));
      } else {
        Toast(Tr("UnifiedPush 注册失败: ",
                 "UnifiedPush registration failed: ", lang) +
              PushRegistrationErrorText(result.error, lang));
      }
      if (settings_window_ != nullptr) RefreshSettings();
    });
  });
}

void Application::StartUnifiedPushUnregister() {
  if (push_busy_ || worker_ == nullptr) return;
  push_busy_ = true;
  const Config base = config_;
  const std::string lang = UiLanguage(config_);
  worker_->Submit([this, base, lang] {
    PushUnregisterResult result = UnregisterUnifiedPush(base);
    PostToMainThread([this, result, lang] {
      if (!running_.load()) return;
      push_busy_ = false;
      config_.push = result.push;
      Toast(result.ok
                ? Tr("已关闭 UnifiedPush", "UnifiedPush disabled", lang)
                : Tr("已关闭 UnifiedPush（分发器未响应）",
                     "UnifiedPush disabled (the distributor did not respond)",
                     lang));
      if (settings_window_ != nullptr) RefreshSettings();
    });
  });
}

void Application::StartUnifiedPushDistributorChange(
    const std::string& old_distributor) {
  if (push_busy_ || worker_ == nullptr) return;
  push_busy_ = true;
  const Config base = config_;
  const std::string lang = UiLanguage(config_);
  worker_->Submit([this, base, old_distributor, lang] {
    const std::string new_distributor = base.push.distributor;
    if (!old_distributor.empty() && old_distributor != new_distributor &&
        !base.push.token.empty()) {
      Config previous = base;
      previous.push.distributor = old_distributor;
      UnregisterUnifiedPush(previous);
    }
    Config fresh = Config::Load(base.configPath);
    if (fresh.configPath.empty()) fresh.configPath = base.configPath;
    fresh.push.enabled = true;
    fresh.push.prompted = true;
    fresh.push.distributor = new_distributor;
    fresh.Save();
    PushRegisterResult result = RegisterUnifiedPush(fresh, 15000);
    PostToMainThread([this, result, lang] {
      if (!running_.load()) return;
      push_busy_ = false;
      config_.push = result.push;
      if (result.ok && result.error.empty()) {
        Toast(Tr("已切换分发器并完成注册",
                 "Distributor switched and registered", lang));
      } else {
        Toast(Tr("UnifiedPush 注册失败: ",
                 "UnifiedPush registration failed: ", lang) +
              PushRegistrationErrorText(result.error, lang));
      }
      if (settings_window_ != nullptr) RefreshSettings();
    });
  });
}

GtkWidget* Application::BuildUnifiedPushSettingsGroup() {
  const std::string lang = UiLanguage(config_);
  const auto tr = [&lang](const char* zh, const char* en) {
    return Tr(zh, en, lang);
  };
  GtkWidget* group = adw_preferences_group_new();
  adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(group),
                                  tr("推送", "Push").c_str());
  adw_preferences_group_set_description(
      ADW_PREFERENCES_GROUP(group),
      tr("Linux 上通过 UnifiedPush 分发器接收通知、公告和登录审批；"
         "应用关闭时也能收到。",
         "Receive notices, announcements and sign-in approvals through a "
         "UnifiedPush distributor on Linux, even while the app is closed.")
          .c_str());

  GtkWidget* push_switch = adw_switch_row_new();
  adw_preferences_row_set_title(ADW_PREFERENCES_ROW(push_switch),
                                tr("UnifiedPush 推送",
                                   "UnifiedPush notifications")
                                    .c_str());
  adw_switch_row_set_active(ADW_SWITCH_ROW(push_switch),
                            config_.push.enabled);
  ConnectNotify(G_OBJECT(push_switch), "notify::active", [this](GObject* object) {
    if (push_suppress_switch_) return;
    const bool active =
        adw_switch_row_get_active(ADW_SWITCH_ROW(object)) != 0;
    if (active == config_.push.enabled) return;
    if (push_busy_) {
      push_suppress_switch_ = true;
      adw_switch_row_set_active(ADW_SWITCH_ROW(object),
                                config_.push.enabled);
      push_suppress_switch_ = false;
      Toast(Tr("推送正在处理中，请稍候",
               "A push operation is already running", UiLanguage(config_)));
      return;
    }
    config_.push.prompted = true;
    config_.push.enabled = active;
    config_.Save();
    if (active) {
      BeginUnifiedPushEnable();
    } else {
      StartUnifiedPushUnregister();
    }
  });
  adw_preferences_group_add(ADW_PREFERENCES_GROUP(group), push_switch);

  const std::vector<std::string> available = ListUnifiedPushDistributors();
  auto names = std::make_shared<std::vector<std::string>>(available);
  GtkWidget* distributor_row = adw_combo_row_new();
  adw_preferences_row_set_title(ADW_PREFERENCES_ROW(distributor_row),
                                tr("分发器", "Distributor").c_str());
  GtkStringList* model = gtk_string_list_new(nullptr);
  if (available.empty()) {
    gtk_string_list_append(model, tr("未找到分发器", "No distributor found").c_str());
  } else {
    for (const std::string& name : available) {
      const std::string label = UnifiedPushDistributorLabel(name);
      gtk_string_list_append(model, label.c_str());
    }
  }
  adw_combo_row_set_model(ADW_COMBO_ROW(distributor_row),
                          G_LIST_MODEL(model));
  g_object_unref(model);
  guint selected = 0;
  if (!available.empty()) {
    const auto it = std::find(available.begin(), available.end(),
                              config_.push.distributor);
    if (it != available.end()) {
      selected = static_cast<guint>(it - available.begin());
    }
  }
  adw_combo_row_set_selected(ADW_COMBO_ROW(distributor_row), selected);
  if (available.size() <= 1) {
    gtk_widget_set_sensitive(distributor_row, available.size() > 1);
  }
  ConnectNotify(G_OBJECT(distributor_row), "notify::selected",
                [this, names](GObject* object) {
                  const guint index =
                      adw_combo_row_get_selected(ADW_COMBO_ROW(object));
                  if (index >= names->size()) return;
                  const std::string name = (*names)[index];
                  if (name == config_.push.distributor) return;
                  const std::string old = config_.push.distributor;
                  config_.push.prompted = true;
                  config_.push.distributor = name;
                  config_.Save();
                  if (config_.push.enabled) {
                    StartUnifiedPushDistributorChange(old);
                  }
                });
  adw_preferences_group_add(ADW_PREFERENCES_GROUP(group), distributor_row);

  GtkWidget* status_row = adw_action_row_new();
  adw_preferences_row_set_title(ADW_PREFERENCES_ROW(status_row),
                                tr("状态", "Status").c_str());
  std::string status;
  if (push_busy_) {
    status = tr("正在处理…", "Working…");
  } else if (!config_.push.enabled) {
    status = tr("已关闭", "Push off");
  } else if (!config_.push.lastError.empty() &&
             config_.push.lastError != "endpoint_pending") {
    status =
        PushRegistrationErrorText(config_.push.lastError, lang);
    if (!config_.push.endpoint.empty()) {
      status = config_.push.endpoint + "\n" + status;
    }
  } else if (!config_.push.endpoint.empty()) {
    status = config_.push.endpoint;
  } else {
    status = tr("尚未注册", "Not registered");
  }
  adw_action_row_set_subtitle(ADW_ACTION_ROW(status_row), status.c_str());
  adw_action_row_set_subtitle_selectable(ADW_ACTION_ROW(status_row), TRUE);
  adw_preferences_group_add(ADW_PREFERENCES_GROUP(group), status_row);

  GtkWidget* register_row = adw_action_row_new();
  adw_preferences_row_set_title(ADW_PREFERENCES_ROW(register_row),
                                tr("重新注册", "Register again").c_str());
  adw_action_row_set_subtitle(
      ADW_ACTION_ROW(register_row),
      tr("重新向分发器获取端点并同步站点 Hook",
         "Request a fresh endpoint and reconcile the site hook")
          .c_str());
  GtkWidget* register_button =
      gtk_button_new_with_label(tr("重新注册", "Register").c_str());
  gtk_widget_set_valign(register_button, GTK_ALIGN_CENTER);
  gtk_widget_set_sensitive(register_button,
                           config_.push.enabled && !push_busy_);
  ConnectClicked(register_button, [this] {
    if (!config_.push.enabled) {
      Toast(Tr("请先开启 UnifiedPush 推送",
               "Enable UnifiedPush notifications first",
               UiLanguage(config_)));
      return;
    }
    StartUnifiedPushRegister(true);
  });
  adw_action_row_add_suffix(ADW_ACTION_ROW(register_row), register_button);
  adw_preferences_group_add(ADW_PREFERENCES_GROUP(group), register_row);
  return group;
}

void Application::OpenUnifiedPush(const std::string& json) {
  const auto payload = PushPayloadFromJson(json);
  if (!payload) return;
  if (payload->approval) {
    OpenPushApproval(*payload);
    return;
  }
  const std::string notice_item = PushNoticeItemId(*payload);
  if (!notice_item.empty()) {
    OpenPushNotice(notice_item);
    return;
  }
  if (!payload->link.empty()) {
    OpenUrl(payload->link);
    return;
  }
  if (payload->event == "notice.publish") {
    OpenPushNotice({});
    return;
  }
  const std::string lang = UiLanguage(config_);
  const std::string title =
      payload->title.empty() ? "Spark ORG" : payload->title;
  Toast(payload->body.empty() ? title : title + ": " + payload->body);
  (void)lang;
}

void Application::OpenPushNotice(const std::string& id) {
  const std::string item =
      id.empty() || id.rfind("notice:", 0) == 0 ? id : "notice:" + id;
  ExtensionPage* target = nullptr;
  for (const auto& page : pages_) {
    auto* extension = dynamic_cast<ExtensionPage*>(page.get());
    if (extension == nullptr) continue;
    if (extension->PluginId() == "home" &&
        extension->Id() == std::string("my-notices")) {
      target = extension;
      break;
    }
  }
  if (target == nullptr) {
    Toast(Tr("未找到个人通知页面，请启用主页扩展",
             "The personal notices page is unavailable; enable the Home "
             "extension",
             UiLanguage(config_)));
    return;
  }
  if (!item.empty()) target->OpenItemId(item);
  ShowPage(target->Id());
}

void Application::OpenPushApproval(const PushPayload& payload) {
  if (!payload.approval) return;
  auto state = std::make_shared<ApprovalDialogState>();
  state->app = this;
  state->approval = *payload.approval;
  state->lang = UiLanguage(config_);
  state->deadline =
      Clock::now() +
      std::chrono::seconds(std::max(1, state->approval.expiresIn));
  const std::string lang = state->lang;
  const auto tr = [&lang](const char* zh, const char* en) {
    return Tr(zh, en, lang);
  };

  AdwDialog* dialog = ADW_DIALOG(adw_dialog_new());
  state->dialog = dialog;
  std::string heading = tr("审批请求", "Approval request");
  if (state->approval.IsLogin()) {
    heading = tr("确认登录", "Confirm sign-in");
  } else if (state->approval.kind == "sudo") {
    heading = tr("提权确认", "Confirm elevation");
  }
  adw_dialog_set_title(dialog, heading.c_str());
  adw_dialog_set_content_width(dialog, 500);

  AdwToolbarView* toolbar = ADW_TOOLBAR_VIEW(adw_toolbar_view_new());
  adw_toolbar_view_add_top_bar(toolbar, GTK_WIDGET(adw_header_bar_new()));

  GtkWidget* content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
  gtk_widget_set_margin_top(content, 18);
  gtk_widget_set_margin_bottom(content, 24);
  gtk_widget_set_margin_start(content, 24);
  gtk_widget_set_margin_end(content, 24);
  gtk_box_append(GTK_BOX(content), MakeHeading(heading));

  auto add_detail = [&](const std::string& label,
                        const std::string& value) {
    if (Trim(value).empty()) return;
    gtk_box_append(GTK_BOX(content), MakeDimLabel(label, false));
    GtkWidget* value_label = MakeBodyLabel(value);
    gtk_label_set_selectable(GTK_LABEL(value_label), TRUE);
    gtk_label_set_wrap(GTK_LABEL(value_label), TRUE);
    gtk_box_append(GTK_BOX(content), value_label);
  };
  add_detail(tr("详情", "Details"), state->approval.detail);
  add_detail(tr("IP 地址", "IP address"), state->approval.ip);
  add_detail(tr("浏览器 / 客户端", "Browser / client"),
             state->approval.userAgent);

  state->remaining =
      MakeDimLabel(FormatRemaining(state->approval.expiresIn, lang), true);
  gtk_box_append(GTK_BOX(content), state->remaining);

  state->entry = gtk_entry_new();
  gtk_entry_set_placeholder_text(
      GTK_ENTRY(state->entry),
      tr("输入浏览器上显示的两位确认码", "Enter the two-character code")
          .c_str());
  gtk_entry_set_max_length(GTK_ENTRY(state->entry), 8);
  gtk_box_append(GTK_BOX(content), state->entry);
  state->status = MakeDimLabel("", true);
  gtk_box_append(GTK_BOX(content), state->status);

  GtkWidget* buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  gtk_widget_set_halign(buttons, GTK_ALIGN_END);
  state->deny = gtk_button_new_with_label(tr("拒绝", "Deny").c_str());
  gtk_widget_add_css_class(state->deny, "destructive-action");
  state->approve =
      gtk_button_new_with_label(tr("批准", "Approve").c_str());
  gtk_widget_add_css_class(state->approve, "suggested-action");
  gtk_box_append(GTK_BOX(buttons), state->deny);
  gtk_box_append(GTK_BOX(buttons), state->approve);
  gtk_box_append(GTK_BOX(content), buttons);

  adw_toolbar_view_set_content(toolbar,
                               MakeScrolled(MakeClamp(content, 560)));
  adw_dialog_set_child(dialog, GTK_WIDGET(toolbar));

  g_object_set_data_full(
      G_OBJECT(dialog), "spark-push-approval",
      new std::shared_ptr<ApprovalDialogState>(state),
      [](gpointer data) {
        delete static_cast<std::shared_ptr<ApprovalDialogState>*>(data);
      });

  g_signal_connect_data(
      dialog, "closed",
      G_CALLBACK(+[](AdwDialog*, gpointer data) {
        auto* state = static_cast<ApprovalDialogState*>(data);
        state->alive = false;
        if (state->timer != 0) {
          g_source_remove(state->timer);
          state->timer = 0;
        }
      }),
      state.get(), nullptr, G_CONNECT_DEFAULT);

  state->timer = g_timeout_add_seconds(
      1,
      +[](gpointer data) -> gboolean {
        auto* state = static_cast<ApprovalDialogState*>(data);
        if (!state->alive || state->remaining == nullptr) {
          state->timer = 0;
          return G_SOURCE_REMOVE;
        }
        const auto now = Clock::now();
        const long long left =
            std::chrono::duration_cast<std::chrono::seconds>(state->deadline -
                                                             now)
                .count();
        gtk_label_set_text(GTK_LABEL(state->remaining),
                           FormatRemaining(left, state->lang).c_str());
        if (left <= 0) {
          gtk_widget_set_sensitive(state->approve, FALSE);
          gtk_widget_set_sensitive(state->deny, FALSE);
          state->timer = 0;
          return G_SOURCE_REMOVE;
        }
        return G_SOURCE_CONTINUE;
      },
      state.get());

  ConnectClicked(state->approve, [this, state] {
    if (state->busy || !state->alive) return;
    const char* raw = gtk_editable_get_text(GTK_EDITABLE(state->entry));
    const std::string code =
        NormalizePushApprovalCode(raw == nullptr ? "" : raw);
    if (code.empty()) {
      gtk_label_set_text(
          GTK_LABEL(state->status),
          Tr("输入浏览器上显示的两位确认码", "Enter the two-character code",
             state->lang)
              .c_str());
      return;
    }
    state->busy = true;
    gtk_widget_set_sensitive(state->approve, FALSE);
    gtk_widget_set_sensitive(state->deny, FALSE);
    gtk_label_set_text(GTK_LABEL(state->status),
                       Tr("正在批准…", "Approving…", state->lang).c_str());
    const long long id = state->approval.id;
    const std::string lang = state->lang;
    worker_->Submit([this, state, id, code, lang] {
      const Result<nlohmann::json> reply =
          api_.ApproveApproval(std::to_string(id), code);
      PostToMainThread([this, state, reply, lang] {
        if (!running_.load() || !state->alive) return;
        state->busy = false;
        if (reply.ok) {
          adw_dialog_close(state->dialog);
          Toast(Tr("已批准此请求", "Request approved", lang));
          return;
        }
        gtk_widget_set_sensitive(state->approve, TRUE);
        gtk_widget_set_sensitive(state->deny, TRUE);
        gtk_label_set_text(
            GTK_LABEL(state->status),
            (Tr("批准失败: ", "Approval failed: ", lang) +
             reply.error.ToString())
                .c_str());
      });
    });
  });

  ConnectClicked(state->deny, [this, state] {
    if (state->busy || !state->alive) return;
    state->busy = true;
    gtk_widget_set_sensitive(state->approve, FALSE);
    gtk_widget_set_sensitive(state->deny, FALSE);
    gtk_label_set_text(GTK_LABEL(state->status),
                       Tr("正在拒绝…", "Denying…", state->lang).c_str());
    const long long id = state->approval.id;
    const std::string lang = state->lang;
    worker_->Submit([this, state, id, lang] {
      const Result<nlohmann::json> reply =
          api_.DenyApproval(std::to_string(id));
      PostToMainThread([this, state, reply, lang] {
        if (!running_.load() || !state->alive) return;
        state->busy = false;
        if (reply.ok) {
          adw_dialog_close(state->dialog);
          Toast(Tr("已拒绝此请求", "Request denied", lang));
          return;
        }
        gtk_widget_set_sensitive(state->approve, TRUE);
        gtk_widget_set_sensitive(state->deny, TRUE);
        gtk_label_set_text(
            GTK_LABEL(state->status),
            (Tr("拒绝失败: ", "Denial failed: ", lang) +
             reply.error.ToString())
                .c_str());
      });
    });
  });

  adw_dialog_present(dialog, window_);
}

}  // namespace spark::gtk
