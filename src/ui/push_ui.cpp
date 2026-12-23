#include "ui/app.h"

#include <algorithm>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

#include <ftxui/dom/elements.hpp>
#include <ftxui/screen/color.hpp>

#include "i18n.h"
#include "push/distributor.h"
#include "push/payload.h"
#include "push/service.h"
#include "util.h"

namespace spark {
using namespace ftxui;

namespace {

std::string DistributorLabel(const std::string& name) {
  return name.empty() ? std::string{} : UnifiedPushDistributorLabel(name);
}

}  // namespace

void App::MaybePromptUnifiedPush() {
#ifdef __linux__
  if (!LoggedIn()) return;
  if (!cfg_.push.prompted) {
    if (mode_ == Mode::Browse && !help_) {
      push_.promptSelected = 0;
      mode_ = Mode::UnifiedPushPrompt;
    }
    return;
  }
  if (cfg_.push.enabled && !push_auth_active_) {
    push_auth_active_ = true;
    StartUnifiedPushRegister(true);
  }
#endif
}

void App::RespondUnifiedPushPrompt(bool enable) {
  push_.promptSelected = 0;
  cfg_.push.prompted = true;
  cfg_.push.enabled = enable;
  SaveConfig();
  mode_ = Mode::Browse;
  if (enable) {
    push_auth_active_ = true;
    BeginUnifiedPushEnable();
  } else {
    push_auth_active_ = false;
  }
}

Element App::UnifiedPushPromptView() {
  Elements lines;
  lines.push_back(text(T("开启桌面推送？", "Enable desktop push?")) | bold);
  lines.push_back(separator());
  const auto wrapped = WrapText(
      T("在 Linux 上通过 UnifiedPush 分发器接收新通知、公告和登录审批，"
        "应用关闭时也能收到。需要安装支持 UnifiedPush 的分发器。",
        "Receive new notices, announcements and sign-in approvals through "
        "a UnifiedPush distributor on Linux, even while Spark ORG is "
        "closed. A UnifiedPush distributor must be installed."),
      static_cast<std::size_t>(
          std::max(20, std::min(screen_.dimx(), screen_.dimy() * 2) - 8)));
  for (const std::string& line : wrapped) {
    lines.push_back(text(line) | dim);
  }
  lines.push_back(text(""));
  const auto prompt_row = [&](int index, const char* zh, const char* en) {
    const bool selected = push_.promptSelected == index;
    return hbox({
        text(selected ? "▶ " : "  ") |
            color(selected ? Color::Cyan : Color::GrayDark),
        text(T(zh, en)) | (selected ? bold : nothing),
    });
  };
  lines.push_back(prompt_row(0, "启用", "Enable"));
  lines.push_back(prompt_row(1, "暂不启用", "Not now"));
  lines.push_back(separator());
  lines.push_back(text(T("↑↓ 选择   Enter 确认   Esc 暂不启用",
                         "↑↓ select   Enter confirm   Esc not now")) |
                  dim);
  return vbox(std::move(lines)) | border;
}

bool App::HandleUnifiedPushPromptKey(Event event) {
  if (event == Event::Escape || event == Event::Character('q')) {
    RespondUnifiedPushPrompt(false);
    return true;
  }
  if (event == Event::ArrowUp || event == Event::Character('k') ||
      event == Event::TabReverse) {
    push_.promptSelected = (push_.promptSelected + 1) % 2;
    return true;
  }
  if (event == Event::ArrowDown || event == Event::Character('j') ||
      event == Event::Tab || event == Event::Character('l') ||
      event == Event::ArrowRight) {
    push_.promptSelected = (push_.promptSelected + 1) % 2;
    return true;
  }
  if (event == Event::ArrowLeft || event == Event::Character('h')) {
    push_.promptSelected = (push_.promptSelected + 1) % 2;
    return true;
  }
  if (event == Event::Return || event == Event::Character(' ')) {
    RespondUnifiedPushPrompt(push_.promptSelected == 0);
    return true;
  }
  if (event == Event::Character('y') || event == Event::Character('Y')) {
    RespondUnifiedPushPrompt(true);
    return true;
  }
  if (event == Event::Character('n') || event == Event::Character('N')) {
    RespondUnifiedPushPrompt(false);
    return true;
  }
  return true;
}

void App::BeginUnifiedPushEnable() {
#ifdef __linux__
  if (push_.busy) return;
  push_.busy = true;
  const int generation = ++push_.generation;
  const std::string lang = lang_;
  push_.message = T("正在检测分发器…", "Looking for distributors…");
  worker_.Submit([this, generation, lang] {
    const std::vector<std::string> available = ListUnifiedPushDistributors();
    worker_.Post([this, available, generation, lang] {
      if (generation != push_.generation) return;
      push_.busy = false;
      push_.distributors = available;
      const auto has = [&](const std::string& name) {
        return !name.empty() &&
               std::find(available.begin(), available.end(), name) !=
                   available.end();
      };
      std::string chosen;
      if (const char* env = std::getenv("UNIFIEDPUSH_DISTRIBUTOR");
          env != nullptr && has(env)) {
        chosen = env;
      }
      if (chosen.empty() && has(cfg_.push.distributor)) {
        chosen = cfg_.push.distributor;
      }
      if (available.empty()) {
        push_.message.clear();
        StartUnifiedPushRegister(true);
        return;
      }
      if (chosen.empty() && available.size() > 1) {
        push_.selected = 1;
        push_.message = T(
            "检测到多个分发器，请选择后按 Enter 重新注册",
            "Several distributors were found; choose one and press Enter "
            "to register again");
        mode_ = Mode::UnifiedPushSettings;
        return;
      }
      if (chosen.empty()) chosen = available.front();
      if (cfg_.push.distributor != chosen) {
        cfg_.push.distributor = chosen;
        SaveConfig();
      }
      push_.message.clear();
      StartUnifiedPushRegister(true);
      (void)lang;
    });
  });
#endif
}

void App::StartUnifiedPushRegister(bool enable) {
#ifdef __linux__
  if (!enable) {
    StartUnifiedPushUnregister();
    return;
  }
  if (push_.busy) return;
  push_.busy = true;
  const int generation = ++push_.generation;
  const Config base = cfg_;
  const std::string lang = lang_;
  push_.message = T("正在注册 UnifiedPush…", "Registering UnifiedPush…");
  worker_.Submit([this, base, generation, lang] {
    PushRegisterResult result = RegisterUnifiedPush(base, 15000);
    worker_.Post([this, result, generation, lang] {
      if (generation != push_.generation) return;
      push_.busy = false;
      cfg_.push = result.push;
      if (result.ok && result.error.empty()) {
        push_.message =
            T("UnifiedPush 已注册", "UnifiedPush registered");
      } else if (result.error == "endpoint_pending") {
        push_.message = T("UnifiedPush 已注册，等待端点",
                          "UnifiedPush registered; waiting for endpoint");
      } else {
        push_.message = T("UnifiedPush 注册失败: ",
                          "UnifiedPush registration failed: ") +
                        PushRegistrationErrorText(result.error, lang);
      }
      SetStatus(push_.message);
    });
  });
#endif
}

void App::StartUnifiedPushUnregister() {
#ifdef __linux__
  if (push_.busy) return;
  push_.busy = true;
  push_auth_active_ = false;
  const int generation = ++push_.generation;
  const Config base = cfg_;
  push_.message = T("正在关闭 UnifiedPush…", "Disabling UnifiedPush…");
  worker_.Submit([this, base, generation] {
    PushUnregisterResult result = UnregisterUnifiedPush(base);
    worker_.Post([this, result, generation] {
      if (generation != push_.generation) return;
      push_.busy = false;
      cfg_.push = result.push;
      push_.message =
          result.ok ? T("已关闭 UnifiedPush", "UnifiedPush disabled")
                    : T("已关闭 UnifiedPush（分发器未响应）",
                        "UnifiedPush disabled (the distributor did not "
                        "respond)");
      SetStatus(push_.message);
    });
  });
#endif
}

void App::StartUnifiedPushDistributorChange(
    const std::string& old_distributor) {
#ifdef __linux__
  if (push_.busy) return;
  push_.busy = true;
  const int generation = ++push_.generation;
  const Config base = cfg_;
  const std::string lang = lang_;
  push_.message = T("正在切换分发器…", "Switching distributor…");
  worker_.Submit([this, base, old_distributor, generation, lang] {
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
    worker_.Post([this, result, generation, lang] {
      if (generation != push_.generation) return;
      push_.busy = false;
      cfg_.push = result.push;
      if (result.ok && result.error.empty()) {
        push_.message = T("已切换分发器并完成注册",
                          "Distributor switched and registered");
      } else {
        push_.message = T("UnifiedPush 注册失败: ",
                          "UnifiedPush registration failed: ") +
                        PushRegistrationErrorText(result.error, lang);
      }
      SetStatus(push_.message);
    });
  });
#endif
}

void App::RefreshUnifiedPushDistributors() {
#ifdef __linux__
  if (push_.busy) return;
  const int generation = ++push_.generation;
  push_.message = T("正在检测分发器…", "Looking for distributors…");
  worker_.Submit([this, generation] {
    const std::vector<std::string> available = ListUnifiedPushDistributors();
    worker_.Post([this, available, generation] {
      if (generation != push_.generation) return;
      push_.distributors = available;
      if (available.empty()) {
        push_.message =
            T("未找到 UnifiedPush 分发器，请先安装一个分发器应用。",
              "No UnifiedPush distributor was found; install one first.");
      } else {
        push_.message = T("找到 ", "Found ") +
                        std::to_string(available.size()) +
                        T(" 个分发器", " distributor(s)");
      }
    });
  });
#endif
}

void App::OpenUnifiedPushSettings() {
  push_.selected = 0;
  push_.message.clear();
  mode_ = Mode::UnifiedPushSettings;
  status_.clear();
  RefreshUnifiedPushDistributors();
}

Element App::UnifiedPushSettingsView() {
  Elements lines;
  lines.push_back(text(T("UnifiedPush 推送", "UnifiedPush notifications")) |
                  bold);
  lines.push_back(text(T("仅 Linux 支持；通过 D-Bus 分发器接收通知和审批。",
                         "Linux only; receives notifications and approval "
                         "requests through a D-Bus distributor.")) |
                  dim);
  lines.push_back(separator());
  const auto row = [&](int index, const std::string& label,
                       const std::string& value) {
    const bool selected = push_.selected == index;
    return hbox({
        text(selected ? "▶ " : "  ") |
            color(selected ? Color::Cyan : Color::GrayDark),
        text(label) | (selected ? bold : nothing),
        filler(),
        text(value) | dim,
    });
  };

  std::string distributor = "—";
  if (!cfg_.push.distributor.empty()) {
    distributor = DistributorLabel(cfg_.push.distributor);
  } else if (!push_.distributors.empty()) {
    distributor = T("未选择", "Not selected");
  } else {
    distributor = T("未找到", "Not found");
  }
  std::string status;
  if (push_.busy) {
    status = T("正在处理…", "Working…");
  } else if (!cfg_.push.enabled) {
    status = T("已关闭", "Disabled");
  } else if (!cfg_.push.lastError.empty() &&
             cfg_.push.lastError != "endpoint_pending") {
    status = PushRegistrationErrorText(cfg_.push.lastError, lang_);
    if (!cfg_.push.endpoint.empty()) {
      status = cfg_.push.endpoint + "  " + status;
    }
  } else if (!cfg_.push.endpoint.empty()) {
    status = cfg_.push.endpoint;
  } else {
    status = T("尚未注册", "Not registered");
  }

  lines.push_back(row(0, T("启用 UnifiedPush 推送", "Enable UnifiedPush"),
                      cfg_.push.enabled ? T("开", "On") : T("关", "Off")));
  lines.push_back(row(1, T("分发器", "Distributor"), distributor));
  lines.push_back(row(2, T("状态", "Status"), status));
  lines.push_back(row(3, T("重新注册", "Register again"),
                      T("Enter 执行", "Enter to run")));
  lines.push_back(row(4, T("刷新分发器列表", "Refresh distributors"),
                      T("Enter 执行", "Enter to run")));
  lines.push_back(separator());
  if (!push_.message.empty()) {
    lines.push_back(text(push_.message) | color(Color::Yellow));
  }
  lines.push_back(text(T("↑↓ 选择   Enter 切换 / 执行   ←→ 切换分发器   "
                         "Esc 返回设置",
                         "↑↓ select   Enter toggle / run   ←→ change "
                         "distributor   Esc back")) |
                  dim);
  return vbox(std::move(lines)) | border;
}

bool App::HandleUnifiedPushSettingsKey(Event event) {
  if (event == Event::Escape || event == Event::Character('q')) {
    mode_ = Mode::Settings;
    status_.clear();
    return true;
  }
  if (event == Event::ArrowUp || event == Event::Character('k')) {
    push_.selected = (push_.selected + 4) % 5;
    return true;
  }
  if (event == Event::ArrowDown || event == Event::Character('j')) {
    push_.selected = (push_.selected + 1) % 5;
    return true;
  }
  const auto cycle_distributor = [&](int delta) {
    if (push_.distributors.empty()) {
      push_.message =
          T("未找到 UnifiedPush 分发器，请先安装一个分发器应用。",
            "No UnifiedPush distributor was found; install one first.");
      return;
    }
    const int count = static_cast<int>(push_.distributors.size());
    int current = 0;
    for (int i = 0; i < count; ++i) {
      if (push_.distributors[static_cast<std::size_t>(i)] ==
          cfg_.push.distributor) {
        current = i;
        break;
      }
    }
    int next = 0;
    if (cfg_.push.distributor.empty()) {
      next = delta >= 0 ? 0 : count - 1;
    } else {
      next = (current + delta + count) % count;
    }
    const std::string name =
        push_.distributors[static_cast<std::size_t>(next)];
    if (name == cfg_.push.distributor) return;
    const std::string old = cfg_.push.distributor;
    cfg_.push.distributor = name;
    SaveConfig();
    push_.message = T("分发器: ", "Distributor: ") + DistributorLabel(name);
    if (cfg_.push.enabled) {
      StartUnifiedPushDistributorChange(old);
    }
  };

  if (push_.selected == 1 && event == Event::ArrowLeft) {
    cycle_distributor(-1);
    return true;
  }
  if (push_.selected == 1 && event == Event::ArrowRight) {
    cycle_distributor(1);
    return true;
  }
  if (event == Event::Return || event == Event::Character(' ')) {
    if (push_.selected == 0) {
      if (push_.busy) {
        push_.message = T("推送正在处理中，请稍候",
                          "A push operation is already running");
        return true;
      }
      cfg_.push.prompted = true;
      if (cfg_.push.enabled) {
        cfg_.push.enabled = false;
        SaveConfig();
        StartUnifiedPushUnregister();
      } else {
        cfg_.push.enabled = true;
        SaveConfig();
        push_auth_active_ = true;
        BeginUnifiedPushEnable();
      }
    } else if (push_.selected == 1) {
      cycle_distributor(1);
    } else if (push_.selected == 3) {
      if (!cfg_.push.enabled) {
        push_.message = T("请先开启 UnifiedPush 推送",
                          "Enable UnifiedPush notifications first");
      } else {
        StartUnifiedPushRegister(true);
      }
    } else if (push_.selected == 4) {
      RefreshUnifiedPushDistributors();
    }
    return true;
  }
  return true;
}

void App::OpenUnifiedPushDescriptor(const std::string& json) {
  const auto payload = PushPayloadFromJson(json);
  if (!payload) return;
  if (payload->approval) {
    const PushApproval& approval = *payload->approval;
    std::string message =
        T("收到登录审批请求: ", "Approval request: ") + approval.detail;
    if (!approval.ip.empty()) message += " (" + approval.ip + ")";
    message += T("。请在图形客户端中批准或拒绝。",
                 " Approve or deny it in the desktop app.");
    SetStatus(message);
    return;
  }
  const std::string notice_item = PushNoticeItemId(*payload);
  if (!notice_item.empty()) {
    SwitchTab(Tab::Extensions);
    extensions_.OpenPage("home", "my-notices", notice_item);
    const std::string title =
        payload->title.empty() ? "Spark ORG" : payload->title;
    SetStatus(T("通知: ", "Notice: ") + title);
    return;
  }
  if (!payload->link.empty()) {
    SetStatus(OpenUrl(payload->link)
                  ? T("已在浏览器打开: ", "Opened in browser: ") +
                        payload->link
                  : T("无法启动 xdg-open", "Could not start xdg-open"));
    return;
  }
  if (payload->event == "notice.publish") {
    SwitchTab(Tab::Extensions);
    extensions_.OpenPage("home", "my-notices", {});
    const std::string title =
        payload->title.empty() ? "Spark ORG" : payload->title;
    SetStatus(T("通知: ", "Notice: ") + title);
    return;
  }
  SetStatus(payload->title + ": " + payload->body);
}

}  // namespace spark
