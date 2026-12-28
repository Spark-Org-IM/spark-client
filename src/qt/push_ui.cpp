#include "qt/application.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPointer>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "i18n.h"
#include "push/distributor.h"
#include "push/payload.h"
#include "push/service.h"
#include "qt/async.h"
#include "qt/widgets.h"
#include "util.h"

namespace spark::qt {
namespace {

using Clock = std::chrono::steady_clock;

std::string FormatRemaining(long long seconds, const std::string& lang) {
  if (seconds <= 0) {
    return Tr("已过期", "Expired", lang);
  }
  const long long minutes = seconds / 60;
  const long long rest = seconds % 60;
  if (minutes > 0) {
    return Tr("剩余时间: ", "Time left: ", lang) + std::to_string(minutes) +
           ":" + (rest < 10 ? "0" : "") + std::to_string(rest);
  }
  return Tr("剩余时间: ", "Time left: ", lang) + std::to_string(rest) +
         Tr(" 秒", " s", lang);
}

struct ApprovalState {
  bool alive = true;
  bool busy = false;
  std::string lang;
  PushApproval approval;
  Clock::time_point deadline;
  QPointer<QDialog> dialog;
  QPointer<QLineEdit> entry;
  QPointer<QLabel> status;
  QPointer<QLabel> remaining;
  QPointer<QPushButton> approve;
  QPointer<QPushButton> deny;
};

}  // namespace

void Application::HandleUnifiedPushAuthState() {
#ifdef Q_OS_LINUX
  if (!config_.HasCredentials()) {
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
#endif
}

void Application::PromptUnifiedPush() {
#ifdef Q_OS_LINUX
  if (push_prompt_open_ || window_ == nullptr) return;
  push_prompt_open_ = true;
  const std::string lang = UiLanguage(config_);
  auto* box = new QMessageBox(window_);
  box->setAttribute(Qt::WA_DeleteOnClose);
  box->setWindowTitle(Q(Tr("开启桌面推送？", "Enable desktop push?", lang)));
  box->setIcon(QMessageBox::Information);
  box->setText(Q(Tr("开启桌面推送？", "Enable desktop push?", lang)));
  box->setInformativeText(Q(Tr(
      "在 Linux 上通过 UnifiedPush 分发器接收新通知、公告和登录审批，"
      "应用关闭时也能收到。需要安装支持 UnifiedPush 的分发器。",
      "Receive new notices, announcements and sign-in approvals through a "
      "UnifiedPush distributor on Linux, even while Spark ORG is closed. A "
      "UnifiedPush distributor must be installed.",
      lang)));
  QPushButton* enable =
      box->addButton(Q(Tr("启用", "Enable", lang)), QMessageBox::AcceptRole);
  QPushButton* later = box->addButton(Q(Tr("暂不启用", "Not now", lang)),
                                      QMessageBox::RejectRole);
  box->setDefaultButton(enable);
  connect(box, &QDialog::finished, this, [this, box, enable, later, lang](int) {
    push_prompt_open_ = false;
    const bool on = box->clickedButton() == enable;
    (void)later;
    config_.push.prompted = true;
    config_.push.enabled = on;
    config_.Save();
    if (settings_dialog_ != nullptr) RefreshSettings();
    if (on) {
      BeginUnifiedPushEnable();
    }
  });
  box->open();
#endif
}

void Application::BeginUnifiedPushEnable() {
#ifdef Q_OS_LINUX
  if (push_busy_ || window_ == nullptr) return;
  push_busy_ = true;
  const int generation = ++push_generation_;
  const std::string lang = UiLanguage(config_);
  worker_->Submit([this, generation, lang] {
    const std::vector<std::string> available = ListUnifiedPushDistributors();
    PostToMainThread([this, available, generation, lang] {
      if (!running_.load() || generation != push_generation_) return;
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
#endif
}

void Application::ShowUnifiedPushDistributorDialog(
    const std::vector<std::string>& available) {
#ifdef Q_OS_LINUX
  if (window_ == nullptr) return;
  const std::string lang = UiLanguage(config_);
  auto* dialog = new QDialog(window_);
  dialog->setAttribute(Qt::WA_DeleteOnClose);
  dialog->setWindowTitle(
      Q(Tr("请选择 UnifiedPush 分发器", "Choose a UnifiedPush distributor",
           lang)));
  dialog->resize(440, 320);
  auto* layout = new QVBoxLayout(dialog);
  layout->setContentsMargins(18, 18, 18, 18);
  layout->setSpacing(10);
  layout->addWidget(MakeDimLabel(
      Tr("检测到多个分发器，请选择接收推送的一个：",
         "Several distributors are available; choose the one that receives "
         "push messages:",
         lang),
      true));
  auto chosen = std::make_shared<bool>(false);
  for (const std::string& name : available) {
    auto* button = new QPushButton(Q(UnifiedPushDistributorLabel(name)));
    if (name == config_.push.distributor) {
      button->setDefault(true);
    }
    connect(button, &QPushButton::clicked, this,
            [this, name, dialog, chosen] {
              *chosen = true;
              config_.push.prompted = true;
              config_.push.enabled = true;
              config_.push.distributor = name;
              config_.Save();
              dialog->accept();
              StartUnifiedPushRegister(true);
            });
    layout->addWidget(button);
  }
  layout->addStretch(1);
  connect(dialog, &QDialog::finished, this, [this, chosen, lang](int) {
    if (*chosen) return;
    config_.push.prompted = true;
    config_.push.enabled = false;
    config_.Save();
    if (settings_dialog_ != nullptr) RefreshSettings();
    (void)lang;
  });
  dialog->open();
#endif
}

void Application::StartUnifiedPushRegister(bool enable) {
#ifdef Q_OS_LINUX
  if (!enable) {
    StartUnifiedPushUnregister();
    return;
  }
  if (push_busy_ || window_ == nullptr) return;
  push_busy_ = true;
  const int generation = ++push_generation_;
  const Config base = config_;
  const std::string lang = UiLanguage(config_);
  worker_->Submit([this, base, generation, lang] {
    PushRegisterResult result = RegisterUnifiedPush(base, 15000);
    PostToMainThread([this, result, generation, lang] {
      if (!running_.load() || generation != push_generation_) return;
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
      if (settings_dialog_ != nullptr) RefreshSettings();
    });
  });
#endif
}

void Application::StartUnifiedPushUnregister() {
#ifdef Q_OS_LINUX
  if (push_busy_ || window_ == nullptr) return;
  push_busy_ = true;
  const int generation = ++push_generation_;
  const Config base = config_;
  const std::string lang = UiLanguage(config_);
  worker_->Submit([this, base, generation, lang] {
    PushUnregisterResult result = UnregisterUnifiedPush(base);
    PostToMainThread([this, result, generation, lang] {
      if (!running_.load() || generation != push_generation_) return;
      push_busy_ = false;
      config_.push = result.push;
      Toast(result.ok
                ? Tr("已关闭 UnifiedPush", "UnifiedPush disabled", lang)
                : Tr("已关闭 UnifiedPush（分发器未响应）",
                     "UnifiedPush disabled (the distributor did not respond)",
                     lang));
      if (settings_dialog_ != nullptr) RefreshSettings();
    });
  });
#endif
}

void Application::StartUnifiedPushDistributorChange(
    const std::string& old_distributor) {
#ifdef Q_OS_LINUX
  if (push_busy_ || window_ == nullptr) return;
  push_busy_ = true;
  const int generation = ++push_generation_;
  const Config base = config_;
  const std::string lang = UiLanguage(config_);
  worker_->Submit([this, base, old_distributor, generation, lang] {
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
    PostToMainThread([this, result, generation, lang] {
      if (!running_.load() || generation != push_generation_) return;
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
      if (settings_dialog_ != nullptr) RefreshSettings();
    });
  });
#endif
}

QWidget* Application::BuildUnifiedPushSettingsSection() {
  const PageContext ctx = MakeContext();
  const std::string lang = ctx.lang;
  auto* section = new QWidget;
  auto* layout = new QVBoxLayout(section);
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(8);
  layout->addWidget(MakeHeading(T(ctx, "推送", "Push")));
  layout->addWidget(MakeDimLabel(
      T(ctx,
        "Linux 上通过 UnifiedPush 分发器接收通知、公告和登录审批；"
        "应用关闭时也能收到。",
        "Receive notices, announcements and sign-in approvals through a "
        "UnifiedPush distributor on Linux, even while the app is closed."),
      true));

  auto* toggle = new QCheckBox(
      Q(T(ctx, "启用 UnifiedPush 推送", "Enable UnifiedPush notifications")));
  toggle->setChecked(config_.push.enabled);
  connect(toggle, &QCheckBox::toggled, this, [this, toggle, ctx] {
    if (push_busy_) {
      const QSignalBlocker blocker(toggle);
      toggle->setChecked(config_.push.enabled);
      Toast(T(ctx, "推送正在处理中，请稍候",
              "A push operation is already running"));
      return;
    }
    const bool active = toggle->isChecked();
    if (active == config_.push.enabled) return;
    config_.push.prompted = true;
    config_.push.enabled = active;
    config_.Save();
    if (active) {
      BeginUnifiedPushEnable();
    } else {
      StartUnifiedPushUnregister();
    }
  });
  layout->addWidget(toggle);

  const std::vector<std::string> available = ListUnifiedPushDistributors();
  auto* distributor_label =
      MakeLabel(Q(T(ctx, "分发器", "Distributor")));
  layout->addWidget(distributor_label);
  auto* combo = new QComboBox;
  combo->setAccessibleName(Q(T(ctx, "分发器", "Distributor")));
  if (available.empty()) {
    combo->addItem(Q(T(ctx, "未找到分发器", "No distributor found")));
    combo->setEnabled(false);
  } else {
    for (const std::string& name : available) {
      combo->addItem(Q(UnifiedPushDistributorLabel(name)), Q(name));
    }
    const auto it = std::find(available.begin(), available.end(),
                              config_.push.distributor);
    if (it != available.end()) {
      combo->setCurrentIndex(static_cast<int>(it - available.begin()));
    } else {
      combo->setCurrentIndex(0);
    }
    if (available.size() <= 1) combo->setEnabled(false);
  }
  connect(combo, &QComboBox::currentIndexChanged, this, [this, combo, ctx] {
    const int index = combo->currentIndex();
    if (index < 0) return;
    const std::string name = S(combo->itemData(index).toString());
    if (name.empty() || name == config_.push.distributor) return;
    const std::string old = config_.push.distributor;
    config_.push.prompted = true;
    config_.push.distributor = name;
    config_.Save();
    if (config_.push.enabled) {
      StartUnifiedPushDistributorChange(old);
    }
  });
  layout->addWidget(combo);

  std::string status;
  if (push_busy_) {
    status = T(ctx, "正在处理…", "Working…");
  } else if (!config_.push.enabled) {
    status = T(ctx, "已关闭", "Push off");
  } else if (!config_.push.lastError.empty() &&
             config_.push.lastError != "endpoint_pending") {
    status = PushRegistrationErrorText(config_.push.lastError, lang);
    if (!config_.push.endpoint.empty()) {
      status = config_.push.endpoint + "\n" + status;
    }
  } else if (!config_.push.endpoint.empty()) {
    status = config_.push.endpoint;
  } else {
    status = T(ctx, "尚未注册", "Not registered");
  }
  layout->addWidget(
      MakeLabel(T(ctx, "状态: ", "Status: ") + status, true, true));

  auto* buttons = new QWidget;
  auto* button_layout = new QHBoxLayout(buttons);
  button_layout->setContentsMargins(0, 0, 0, 0);
  button_layout->setSpacing(8);
  auto* refresh =
      new QPushButton(Q(T(ctx, "刷新分发器列表", "Refresh distributors")));
  auto* register_button =
      new QPushButton(Q(T(ctx, "重新注册", "Register again")));
  register_button->setEnabled(config_.push.enabled && !push_busy_);
  connect(refresh, &QPushButton::clicked, this, [this] {
    if (settings_dialog_ != nullptr) RefreshSettings();
  });
  connect(register_button, &QPushButton::clicked, this, [this, ctx] {
    if (!config_.push.enabled) {
      Toast(T(ctx, "请先开启 UnifiedPush 推送",
              "Enable UnifiedPush notifications first"));
      return;
    }
    StartUnifiedPushRegister(true);
  });
  button_layout->addWidget(refresh);
  button_layout->addWidget(register_button);
  button_layout->addStretch(1);
  layout->addWidget(buttons);
  return section;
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
  Toast(payload->title + ": " + payload->body);
}

void Application::OpenPushNotice(const std::string& id) {
  const std::string item =
      id.empty() || id.rfind("notice:", 0) == 0 ? id : "notice:" + id;
  Page* target = nullptr;
  for (const auto& page : pages_) {
    if (std::string(page->Id()) == "my-notices") {
      target = page.get();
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
  auto state = std::make_shared<ApprovalState>();
  state->approval = *payload.approval;
  state->lang = UiLanguage(config_);
  state->deadline =
      Clock::now() +
      std::chrono::seconds(std::max(1, state->approval.expiresIn));
  const std::string lang = state->lang;

  auto* dialog = new QDialog(window_);
  state->dialog = dialog;
  dialog->setAttribute(Qt::WA_DeleteOnClose);
  dialog->setWindowModality(Qt::WindowModal);
  dialog->resize(500, 420);
  auto* layout = new QVBoxLayout(dialog);
  layout->setContentsMargins(20, 20, 20, 20);
  layout->setSpacing(10);

  std::string heading = Tr("审批请求", "Approval request", lang);
  if (state->approval.IsLogin()) {
    heading = Tr("确认登录", "Confirm sign-in", lang);
  } else if (state->approval.kind == "sudo") {
    heading = Tr("提权确认", "Confirm elevation", lang);
  }
  dialog->setWindowTitle(Q(heading));
  layout->addWidget(MakeHeading(heading));

  const auto add_detail = [&](const std::string& label,
                              const std::string& value) {
    if (Trim(value).empty()) return;
    layout->addWidget(MakeDimLabel(label));
    layout->addWidget(MakeLabel(value, true, true));
  };
  add_detail(Tr("详情", "Details", lang), state->approval.detail);
  add_detail(Tr("IP 地址", "IP address", lang), state->approval.ip);
  add_detail(Tr("浏览器 / 客户端", "Browser / client", lang),
             state->approval.userAgent);

  state->remaining = new QLabel(
      Q(FormatRemaining(state->approval.expiresIn, lang)));
  layout->addWidget(state->remaining);

  state->entry = new QLineEdit;
  state->entry->setPlaceholderText(
      Q(Tr("输入浏览器上显示的两位确认码",
           "Enter the two-character code", lang)));
  state->entry->setMaxLength(8);
  layout->addWidget(state->entry);

  state->status = new QLabel;
  state->status->setWordWrap(true);
  layout->addWidget(state->status);

  auto* buttons = new QWidget;
  auto* button_layout = new QHBoxLayout(buttons);
  button_layout->setContentsMargins(0, 0, 0, 0);
  button_layout->addStretch(1);
  state->deny =
      new QPushButton(Q(Tr("拒绝", "Deny", lang)));
  state->approve =
      new QPushButton(Q(Tr("批准", "Approve", lang)));
  state->approve->setDefault(true);
  button_layout->addWidget(state->deny);
  button_layout->addWidget(state->approve);
  layout->addWidget(buttons);

  auto* timer = new QTimer(dialog);
  connect(timer, &QTimer::timeout, this, [state] {
    if (!state->alive) return;
    const long long left =
        std::chrono::duration_cast<std::chrono::seconds>(state->deadline -
                                                         Clock::now())
            .count();
    if (state->remaining != nullptr) {
      state->remaining->setText(Q(FormatRemaining(left, state->lang)));
    }
    if (left <= 0) {
      if (state->approve != nullptr) state->approve->setEnabled(false);
      if (state->deny != nullptr) state->deny->setEnabled(false);
    }
  });
  timer->start(1000);

  connect(state->entry, &QLineEdit::returnPressed, this, [state] {
    if (state->approve != nullptr && state->approve->isEnabled()) {
      state->approve->click();
    }
  });

  connect(dialog, &QDialog::finished, this, [state, timer](int) {
    state->alive = false;
    timer->stop();
  });

  connect(state->approve, &QPushButton::clicked, this, [this, state] {
    if (state->busy || !state->alive || state->entry == nullptr) return;
    const std::string code =
        NormalizePushApprovalCode(S(state->entry->text()));
    if (code.empty()) {
      if (state->status != nullptr) {
        state->status->setText(Q(Tr("输入浏览器上显示的两位确认码",
                                    "Enter the two-character code",
                                    state->lang)));
      }
      return;
    }
    state->busy = true;
    if (state->approve != nullptr) state->approve->setEnabled(false);
    if (state->deny != nullptr) state->deny->setEnabled(false);
    if (state->status != nullptr) {
      state->status->setText(
          Q(Tr("正在批准…", "Approving…", state->lang)));
    }
    const long long id = state->approval.id;
    const std::string lang = state->lang;
    worker_->Submit([this, state, id, code, lang] {
      const Result<nlohmann::json> reply =
          api_.ApproveApproval(std::to_string(id), code);
      PostToMainThread([this, state, reply, lang] {
        if (!running_.load() || !state->alive) return;
        state->busy = false;
        if (reply.ok) {
          if (state->dialog != nullptr) state->dialog->accept();
          Toast(Tr("已批准此请求", "Request approved", lang));
          return;
        }
        if (state->approve != nullptr) state->approve->setEnabled(true);
        if (state->deny != nullptr) state->deny->setEnabled(true);
        if (state->status != nullptr) {
          state->status->setText(
              Q(Tr("批准失败: ", "Approval failed: ", lang) +
                reply.error.ToString()));
        }
      });
    });
  });

  connect(state->deny, &QPushButton::clicked, this, [this, state] {
    if (state->busy || !state->alive) return;
    state->busy = true;
    if (state->approve != nullptr) state->approve->setEnabled(false);
    if (state->deny != nullptr) state->deny->setEnabled(false);
    if (state->status != nullptr) {
      state->status->setText(
          Q(Tr("正在拒绝…", "Denying…", state->lang)));
    }
    const long long id = state->approval.id;
    const std::string lang = state->lang;
    worker_->Submit([this, state, id, lang] {
      const Result<nlohmann::json> reply =
          api_.DenyApproval(std::to_string(id));
      PostToMainThread([this, state, reply, lang] {
        if (!running_.load() || !state->alive) return;
        state->busy = false;
        if (reply.ok) {
          if (state->dialog != nullptr) state->dialog->accept();
          Toast(Tr("已拒绝此请求", "Request denied", lang));
          return;
        }
        if (state->approve != nullptr) state->approve->setEnabled(true);
        if (state->deny != nullptr) state->deny->setEnabled(true);
        if (state->status != nullptr) {
          state->status->setText(
              Q(Tr("拒绝失败: ", "Denial failed: ", lang) +
                reply.error.ToString()));
        }
      });
    });
  });

  state->entry->setFocus();
  dialog->open();
}

}  // namespace spark::qt
