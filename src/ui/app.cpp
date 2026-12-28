#include "ui/app.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <map>
#include <string>
#include <thread>
#include <utility>

#include <ftxui/component/component.hpp>

#include "instance_sync.h"
#include "service_source.h"
#include "plugin/store.h"
#include "shortcut.h"
#include "i18n.h"
#include "ui/render_detail.h"
#include "util.h"

namespace spark {

using namespace ftxui;

namespace {

constexpr int kPageSize = 20;

bool Contains(const std::vector<std::string>& values, const std::string& value) {
  return std::find(values.begin(), values.end(), value) != values.end();
}

std::string MaskPassword(const std::string& password) {
  std::string masked;
  for (std::size_t i = 0; i < password.size();) {
    char32_t cp = 0;
    const std::size_t consumed = Utf8Decode(password, i, cp);
    if (consumed == 0) break;
    masked.push_back('*');
    i += consumed;
  }
  return masked;
}

// Picks a label from a plugin-provided {"zh-cn":"..","en-us":".."} object.
std::string LocalizedPluginLabel(const nlohmann::json& label,
                                 const std::string& lang) {
  if (label.is_string()) return label.get<std::string>();
  if (!label.is_object() || label.empty()) return {};
  const std::string tag = ToLower(Trim(lang));
  const std::string base = tag.substr(0, tag.find('-'));
  for (const std::string& key : {tag, base}) {
    if (!key.empty() && label.contains(key) && label.at(key).is_string()) {
      return label.at(key).get<std::string>();
    }
  }
  for (const auto& [key, value] : label.items()) {
    (void)key;
    if (value.is_string()) return value.get<std::string>();
  }
  return {};
}

std::vector<std::string> UiLanguageTags(const SiteInfo& site) {
  std::vector<std::string> tags = site.languages;
  for (const std::string& tag : AvailableLanguageTags()) {
    if (std::find(tags.begin(), tags.end(), tag) == tags.end()) {
      tags.push_back(tag);
    }
  }
  return tags;
}

Element ScrollLines(const std::vector<std::string>& lines, int& scroll,
                    int height) {
  const int max_scroll =
      std::max(0, static_cast<int>(lines.size()) - std::max(1, height));
  scroll = std::clamp(scroll, 0, max_scroll);

  Elements view;
  for (int i = 0; i < height && scroll + i < static_cast<int>(lines.size());
       ++i) {
    view.push_back(text(lines[static_cast<std::size_t>(scroll + i)]));
  }
  if (view.empty()) view.push_back(text("—"));
  return vbox(std::move(view));
}

// Global shortcuts are limited to Ctrl+letter and F1-F12: unambiguous and
// safe to match without stealing ordinary typing.
std::optional<std::string> ShortcutKeyFromEvent(const Event& event) {
  if (event == Event::F1) return "f1";
  if (event == Event::F2) return "f2";
  if (event == Event::F3) return "f3";
  if (event == Event::F4) return "f4";
  if (event == Event::F5) return "f5";
  if (event == Event::F6) return "f6";
  if (event == Event::F7) return "f7";
  if (event == Event::F8) return "f8";
  if (event == Event::F9) return "f9";
  if (event == Event::F10) return "f10";
  if (event == Event::F11) return "f11";
  if (event == Event::F12) return "f12";
  const std::string& input = event.input();
  if (input.size() == 1) {
    const unsigned char c = static_cast<unsigned char>(input[0]);
    if (c >= 1 && c <= 26) {
      return "ctrl-" + std::string(1, static_cast<char>('a' + c - 1));
    }
  }
  return std::nullopt;
}

}  // namespace

App::App(Options opts, Config cfg)
    : opts_(std::move(opts)),
      cfg_(std::move(cfg)),
      api_(cfg_.EffectiveMain(), cfg_.insecure, cfg_.token.plaintext),
      plugins_(&api_, &cfg_),
      worker_([this] { screen_.PostEvent(Event::Custom); }, 4),
      extensions_(
          plugins_, worker_,
          [this](std::string message) { SetStatus(std::move(message)); },
          [this](const std::string& initial, const std::string& prefix,
                 std::string& error) {
            return EditTextDocument(initial, prefix, error);
          },
          [this](const std::string& url) {
            std::string target = url;
            if (target.rfind("http", 0) != 0) target = api_.Origin() + target;
            SetStatus(OpenUrl(target)
                          ? T("已在浏览器打开: ", "Opened in browser: ") + target
                          : T("无法启动 xdg-open",
                              "Could not start xdg-open"));
          },
          [](const std::string& key) { return ImportPgpKey(key); }) {
  // Service-source bridge for extensions. The host records the UI thread in
  // SetInstanceBridge, so this must run on the thread that owns the event
  // loop; Worker::Post hands queued calls back through Event::Custom.
  api_.SetSession(cfg_.session.cookie);
  plugins_.SetInstanceBridge(
      PluginInstanceBridge{
          [this] { return PluginInstanceInfo(); },
          [this](const nlohmann::json& overrides, std::string& error) {
            return ApplyPluginInstanceSettings(overrides, error);
          },
          [this](std::string& error) { return SyncServiceSource(error); },
      },
      [this](std::function<void()> fn) { worker_.Post(std::move(fn)); });
}

int App::Run() {
  LoadSiteAsync();

  lang_ = ResolveLanguageTag(cfg_.language, UiLanguageTags(site_),
                             site_.defaultLanguage);
  if (lang_.empty()) lang_ = "zh-cn";
  SetTranslationLanguage(lang_);

  // The header shows "signed in" immediately; the display name arrives once
  // /me.json has loaded in the background.
  if (LoggedIn()) LoadMe();

  // Optional plugins are loaded before the UI starts. Missing or broken
  // modules are skipped by the host, so this never blocks startup.
  plugins_.LoadAll();
  pluginActions_ = plugins_.Actions();
  RefreshVisiblePluginActions();

  // Content pages are extensions now; the shell starts on their hub.
  tab_ = Tab::Extensions;
  RebuildTopBar();
  EnsureVisibleTab();
  extensions_.SetLanguage(lang_);
  extensions_.Activate();

  auto renderer = Renderer([this] { return Render(); });
  auto root = CatchEvent(renderer, [this](Event event) {
    return HandleEvent(std::move(event));
  });

  if (!opts_.unifiedPushOpen.empty()) {
    OpenUnifiedPushDescriptor(opts_.unifiedPushOpen);
  }
  MaybePromptUnifiedPush();
  StartStartupSync();

  screen_.Loop(root);
  worker_.Stop();
  return 0;
}

// ---------------------------------------------------------------------------
// Data loading
// ---------------------------------------------------------------------------

// Site metadata decides the language list, but it must never block the event
// loop: a slow or unreachable main server would otherwise freeze startup and
// the window for as long as the HTTP timeouts allow.
void App::LoadSiteAsync() {
  if (siteLoading_) return;
  siteLoading_ = true;
  worker_.Submit([this] {
    auto result = api_.Site();
    worker_.Post([this, result = std::move(result)] {
      siteLoading_ = false;
      if (!result.ok) {
        SetStatus(T("无法加载站点: ", "Could not load site: ") +
                  result.error.ToString());
        if (site_.languages.empty()) {
          site_.name = "Spark ORG";
          site_.defaultLanguage = "zh-cn";
          site_.languages = {"zh-cn", "en-us"};
        }
      } else {
        site_ = result.value;
        if (site_.languages.empty()) {
          site_.languages.push_back(site_.defaultLanguage);
        }
      }
      ApplySiteInfo();
    });
  });
}

// Applies a newly fetched site record: the UI may have started with a
// provisional language tag while the request was in flight.
void App::ApplySiteInfo() {
  const std::string lang =
      ResolveLanguageTag(cfg_.language, UiLanguageTags(site_),
                         site_.defaultLanguage);
  if (lang.empty() || lang == lang_) return;
  lang_ = lang;
  SetTranslationLanguage(lang_);
  extensions_.SetLanguage(lang_);
  RebuildTopBar();
  if (tab_ == Tab::Extensions) extensions_.Reload();
}

void App::LoadMe() {
  if (!LoggedIn()) {
    me_ = nlohmann::json::object();
    return;
  }
  meLoading_ = true;
  worker_.Submit([this] {
    auto result = api_.Me();
    worker_.Post([this, result] {
      meLoading_ = false;
      bool session_expired = false;
      if (api_.ConsumeSessionExpired()) {
        session_expired = true;
        cfg_.session = {};
        SaveConfig();
        if (!cfg_.token.Empty()) {
          SetStatus(T("会话已过期，已改用保存的个人令牌",
                      "The session expired; using the saved personal token"));
        }
      }
      if (!result.ok) {
        const bool token_rejected = api_.ConsumeTokenRejected();
        if (result.error.status == 401 && token_rejected &&
            !cfg_.token.Empty()) {
          api_.SetToken("");
          cfg_.token = {};
          SaveConfig();
          RefreshAuthUi();
        }
        if (result.error.status == 401 && !cfg_.HasCredentials()) {
          me_ = nlohmann::json::object();
          RefreshAuthUi();
          SetStatus(T("登录凭据已失效，请重新登录",
                      "The stored credentials are no longer valid; sign in "
                      "again"));
        } else {
          SetStatus(T("读取账号失败: ", "Could not load account: ") +
                    result.error.ToString());
        }
        (void)session_expired;
        return;
      }
      me_ = result.value;
      const nlohmann::json* user = &me_;
      if (me_.is_object() && me_.contains("user") &&
          me_.at("user").is_object()) {
        user = &me_.at("user");
      }
      if (user->is_object() && user->contains("username") &&
          user->at("username").is_string()) {
        cfg_.token.username = user->at("username").get<std::string>();
        cfg_.session.username = cfg_.token.username;
        SaveConfig();
      }
    });
  });
}

std::optional<std::string> App::EditTextDocument(
    const std::string& initial, const std::string& prefix,
    std::string& error) {
  error.clear();
  const auto path = WriteTempFile(prefix, initial);
  if (!path) {
    error = T("无法创建临时文件", "Could not create a temporary file");
    return std::nullopt;
  }

  bool edited = false;
  screen_.WithRestoredIO([&] { edited = EditFile(*path); })();
  std::string content = ReadTextFile(*path);
  std::remove(path->c_str());
  if (!edited) return std::nullopt;
  content = Trim(content);
  if (content.empty()) {
    error = T("内容为空，已取消", "Empty content; cancelled");
    return std::nullopt;
  }
  return content;
}

void App::StartLogin() {
  const int generation = ++loginGeneration_;
  login_ = LoginState{};
  login_.active = true;
  login_.status = T("正在申请设备码…", "Requesting device code…");
  mode_ = Mode::Login;
  status_.clear();

  worker_.Submit([this, generation] {
    auto result = api_.StartDeviceCode();
    worker_.Post([this, generation, result] {
      if (generation != loginGeneration_.load()) return;
      if (!result.ok) {
        login_.active = false;
        login_.status = T("申请失败: ", "Request failed: ") +
                        result.error.ToString();
        return;
      }
      login_.code = result.value;
      login_.status = T("等待浏览器确认…", "Waiting for browser approval…");
      PollLogin(result.value, generation);
    });
  });
}

void App::PollLogin(DeviceCode code, int generation) {
  worker_.Submit([this, code, generation] {
    using namespace std::chrono;
    const auto deadline = steady_clock::now() + seconds(code.expiresIn);
    int interval = std::max(1, code.interval);

    while (!worker_.Stopping() && generation == loginGeneration_.load() &&
           steady_clock::now() < deadline) {
      for (int i = 0; i < interval * 4; ++i) {
        if (worker_.Stopping() || generation != loginGeneration_.load()) return;
        std::this_thread::sleep_for(milliseconds(250));
      }

      auto result = api_.PollDeviceToken(code.deviceCode);
      if (generation != loginGeneration_.load()) return;

      if (result.ok) {
        worker_.Post([this, generation, result] {
          if (generation == loginGeneration_.load()) {
            OnLoginSuccess(result.value);
          }
        });
        return;
      }

      if (result.error.code == "authorization_pending") {
        worker_.Post([this, generation] {
          if (generation == loginGeneration_.load()) {
            login_.status = T("等待浏览器确认…", "Waiting for browser approval…");
          }
        });
        continue;
      }

      if (result.error.code == "slow_down") {
        interval += 5;
        continue;
      }

      // A flaky link must not end the device-code flow: the browser approval
      // may still arrive, so keep polling (with a mild backoff) until the
      // code expires instead of dropping the user back to the sign-in menu.
      if (result.error.status == 0 || result.error.status >= 500) {
        worker_.Post([this, generation] {
          if (generation == loginGeneration_.load()) {
            login_.status = T("网络不稳定，正在重试…",
                              "Network is unstable; retrying…");
          }
        });
        interval = std::min(interval + 2, 30);
        continue;
      }

      worker_.Post([this, generation, result] {
        if (generation == loginGeneration_.load()) {
          login_.active = false;
          login_.status = T("登录失败: ", "Sign-in failed: ") +
                          result.error.ToString();
        }
      });
      return;
    }

    if (generation == loginGeneration_.load()) {
      worker_.Post([this, generation] {
        if (generation == loginGeneration_.load()) {
          login_.active = false;
          login_.status =
              T("设备码已过期，请按 Esc 后重试",
                "The device code expired; press Esc and try again");
        }
      });
    }
  });
}

void App::OnLoginSuccess(const DeviceToken& token) {
  api_.SetToken(token.plaintext);
  const bool from_password_session = mode_ == Mode::PasswordLogin;
  if (!from_password_session) {
    // A fresh device-code sign-in replaces every old credential of the
    // previous account instead of leaving a stale session or token metadata.
    api_.SetSession("");
    cfg_.session = StoredSession{};
  }
  StoredToken fresh;
  fresh.plaintext = token.plaintext;
  fresh.username = from_password_session ? cfg_.session.username
                                         : cfg_.session.username;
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
  cfg_.token = std::move(fresh);

  SaveConfig();
  passwordLogin_ = PasswordLoginState{};
  login_.active = false;
  login_.status = T("已登录", "Signed in");
  mode_ = Mode::Browse;
  SetStatus(T("已登录", "Signed in"));
  LoadMe();
  RefreshAuthUi();
  MaybePromptUnifiedPush();
}

void App::CancelLogin() {
  ++loginGeneration_;
  login_ = LoginState{};
  mode_ = Mode::Browse;
}

void App::OpenPasswordLogin() {
  ++passwordLoginGeneration_;
  passwordLogin_ = PasswordLoginState{};
  passwordLogin_.username = cfg_.session.username.empty()
                                ? cfg_.token.username
                                : cfg_.session.username;
  passwordLogin_.cursors[0] = passwordLogin_.username.size();
  mode_ = Mode::PasswordLogin;
  status_.clear();
}

void App::CancelPasswordLogin() {
  ++passwordLoginGeneration_;
  passwordLogin_.password.clear();
  passwordLogin_.code.clear();
  passwordLogin_.cookie.clear();
  passwordLogin_.sudo_code.clear();
  passwordLogin_.sudo_password.clear();
  passwordLogin_.busy = false;
  passwordLogin_.status.clear();
  mode_ = Mode::LoginMenu;
}

void App::SubmitPasswordLogin() {
  if (passwordLogin_.busy) return;

  if (passwordLogin_.step == PasswordLoginState::Step::AskToken) {
    // "y" is handled in the key handler; Enter means "just the session".
    FinishPasswordLogin();
    return;
  }
  if (passwordLogin_.step == PasswordLoginState::Step::Sudo) {
    SubmitSudoForToken();
    return;
  }

  const int generation = ++passwordLoginGeneration_;
  if (passwordLogin_.step == PasswordLoginState::Step::Credentials) {
    const std::string username = Trim(passwordLogin_.username);
    const std::string password = passwordLogin_.password;
    if (username.empty()) {
      passwordLogin_.status = T("请输入用户名", "Enter your username");
      passwordLogin_.field = 0;
      passwordLogin_.cursors[0] = passwordLogin_.username.size();
      return;
    }
    if (password.empty()) {
      passwordLogin_.status = T("请输入密码", "Enter your password");
      passwordLogin_.field = 1;
      passwordLogin_.cursors[1] = passwordLogin_.password.size();
      return;
    }

    passwordLogin_.busy = true;
    passwordLogin_.status = T("正在登录…", "Signing in…");
    worker_.Submit([this, username, password, generation] {
      std::string cookie;
      auto reply = api_.LoginWithPassword(username, password, &cookie);
      worker_.Post([this, reply, cookie, username, password, generation] {
        if (generation != passwordLoginGeneration_.load()) return;
        if (!reply.ok) {
          passwordLogin_.busy = false;
          const ApiError& error = reply.error;
          if (error.code == "invalid_credentials") {
            passwordLogin_.status =
                T("用户名或密码错误", "Incorrect username or password");
          } else if (error.code == "login_locked") {
            passwordLogin_.status = T(
                "尝试次数过多，账号已临时锁定，请稍后再试",
                "Too many attempts; the account is temporarily locked");
          } else {
            passwordLogin_.status =
                T("登录失败: ", "Sign-in failed: ") + error.ToString();
          }
          return;
        }
        if (reply.value.value("twofaRequired", false)) {
          if (cookie.empty()) {
            passwordLogin_.busy = false;
            passwordLogin_.status =
                T("服务器没有返回会话，无法完成两步验证",
                  "The server returned no session for the second step");
            return;
          }
          passwordLogin_.step = PasswordLoginState::Step::TwoFactor;
          passwordLogin_.field = 2;
          passwordLogin_.cookie = cookie;
          passwordLogin_.saved_password = password;
          // The pending session carries the password from here on.
          passwordLogin_.password.clear();
          passwordLogin_.cursors[1] = 0;
          passwordLogin_.cursors[2] = 0;
          passwordLogin_.busy = false;
          passwordLogin_.status =
              T("请输入验证器 6 位代码或一次性恢复码",
                "Enter the 6-digit authenticator code or a recovery code");
          return;
        }
        passwordLogin_.username = username;
        passwordLogin_.saved_password = password;
        AdoptSession(cookie, username, generation);
      });
    });
    return;
  }

  // Second factor.
  const std::string code = Trim(passwordLogin_.code);
  if (code.empty()) {
    passwordLogin_.status = T("请输入验证码", "Enter the code");
    passwordLogin_.field = 2;
    passwordLogin_.cursors[2] = passwordLogin_.code.size();
    return;
  }
  if (passwordLogin_.cookie.empty()) {
    passwordLogin_.step = PasswordLoginState::Step::Credentials;
    passwordLogin_.field = 1;
    passwordLogin_.status =
        T("两步验证会话已过期，请重新输入密码",
          "The second-step session expired; enter the password again");
    return;
  }

  passwordLogin_.busy = true;
  passwordLogin_.status = T("正在验证…", "Verifying…");
  const std::string cookie = passwordLogin_.cookie;
  const std::string username = passwordLogin_.username;
  worker_.Submit([this, cookie, code, username, generation] {
    std::string rotated = cookie;
    auto reply = api_.LoginWithTwoFactor(cookie, code, &rotated);
    worker_.Post([this, reply, rotated, username, generation] {
      if (generation != passwordLoginGeneration_.load()) return;
      if (!reply.ok) {
        passwordLogin_.busy = false;
        const ApiError& error = reply.error;
        if (error.code == "invalid_code") {
          passwordLogin_.status = T("验证码无效或已使用",
                                    "The code is invalid or already used");
        } else if (error.code == "too_many_attempts") {
          passwordLogin_.status =
              T("验证码错误次数过多，请重新输入密码",
                "Too many wrong codes; enter the password again");
          passwordLogin_.step = PasswordLoginState::Step::Credentials;
          passwordLogin_.field = 1;
          passwordLogin_.cookie.clear();
          passwordLogin_.code.clear();
          passwordLogin_.cursors[2] = 0;
        } else if (error.code == "twofa_expired") {
          passwordLogin_.step = PasswordLoginState::Step::Credentials;
          passwordLogin_.field = 1;
          passwordLogin_.cookie.clear();
          passwordLogin_.code.clear();
          passwordLogin_.cursors[2] = 0;
          passwordLogin_.status =
              T("两步验证会话已过期，请重新输入密码",
                "The second-step session expired; enter the password again");
        } else if (error.code == "twofa_locked") {
          passwordLogin_.status = T(
              "两步验证已被锁定，请用恢复码或联系管理员",
              "Two-factor is locked; use a recovery code or contact an admin");
        } else {
          passwordLogin_.status =
              T("验证失败: ", "Verification failed: ") + error.ToString();
        }
        return;
      }
      passwordLogin_.cookie = rotated;
      AdoptSession(rotated, username, generation);
    });
  });
}

// The password sign-in produced a live browser session. It becomes the default
// credential; the token is optional and only used to survive its expiry.
void App::AdoptSession(const std::string& cookie, const std::string& username,
                       int generation) {
  if (generation != passwordLoginGeneration_.load()) return;
  passwordLogin_.busy = false;
  if (cookie.empty()) {
    passwordLogin_.status =
        T("服务器没有返回会话，无法登录",
          "The server returned no session; cannot sign in");
    return;
  }

  api_.SetSession(cookie);
  api_.SetToken("");
  cfg_.token = StoredToken{};
  cfg_.session = StoredSession{};
  cfg_.session.cookie = cookie;
  cfg_.session.username = username;
  SaveConfig();
  RefreshAuthUi();
  LoadMe();

  if (!passwordLogin_.save_token) {
    FinishPasswordLogin();
    return;
  }
  passwordLogin_.cookie = cookie;
  StartSudoForToken(generation);
}

void App::StartSudoForToken(int generation) {
  passwordLogin_.status =
      T("正在检查身份验证方式…", "Checking how to verify identity…");
  passwordLogin_.busy = true;
  worker_.Submit([this, generation] {
    auto status = api_.SudoStatus(1);
    worker_.Post([this, status, generation] {
      if (generation != passwordLoginGeneration_.load()) return;
      passwordLogin_.busy = false;
      CheckSudoForToken(generation, status.ok ? status.value
                                               : nlohmann::json::object(),
                        false);
      if (!status.ok) {
        passwordLogin_.status =
            T("无法读取身份验证方式，已只保留会话（令牌未保存）。按 Enter 完成。",
              "Could not read the verification methods; the session is kept "
              "and no token was saved. Press Enter to finish.");
        passwordLogin_.step = PasswordLoginState::Step::AskToken;
      }
    });
  });
}

void App::CheckSudoForToken(int generation, const nlohmann::json& status,
                            bool after_verify) {
  if (generation != passwordLoginGeneration_.load()) return;
  passwordLogin_.busy = false;
  if (!status.is_object() || status.empty()) {
    passwordLogin_.status =
        T("无法读取身份验证方式，已只保留会话（令牌未保存）。按 Enter 完成。",
          "Could not read the verification methods; the session is kept and "
          "no token was saved. Press Enter to finish.");
    passwordLogin_.step = PasswordLoginState::Step::AskToken;
    return;
  }
  if (!status.value("required", true)) {
    const std::string cookie = passwordLogin_.cookie.empty()
                                   ? api_.Session()
                                   : passwordLogin_.cookie;
    MintTokenFromSession(cookie, generation);
    return;
  }
  const std::string cookie = passwordLogin_.cookie.empty()
                                 ? api_.Session()
                                 : passwordLogin_.cookie;
  if (cookie.empty()) {
    passwordLogin_.status =
        T("会话已失效，令牌未保存。按 Enter 完成。",
          "The session is gone; no token was saved. Press Enter to finish.");
    passwordLogin_.step = PasswordLoginState::Step::AskToken;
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

  // Use the password from this sign-in once when it is an offered factor;
  // an account without second factors may need password + email to reach the
  // server's required point total.
  if (has_password && !passwordLogin_.sudo_tried_password &&
      !passwordLogin_.saved_password.empty()) {
    passwordLogin_.sudo_tried_password = true;
    passwordLogin_.sudo_use_password = true;
    passwordLogin_.sudo_password = passwordLogin_.saved_password;
    SubmitSudoForToken();
    return;
  }

  // A second factor is still required after one verification: use the email
  // code next when the account has a verified mailbox.
  const bool use_email = has_email && (!has_totp || after_verify);
  if (use_email) {
    passwordLogin_.sudo_use_password = false;
    passwordLogin_.sudo_email_code = true;
    passwordLogin_.field = 3;
    passwordLogin_.step = PasswordLoginState::Step::Sudo;
    if (!passwordLogin_.sudo_email_sent) {
      passwordLogin_.busy = true;
      passwordLogin_.status =
          T("正在发送邮箱验证码…", "Sending the email code…");
      worker_.Submit([this, generation, need, points] {
        auto sent = api_.SudoSendCode();
        worker_.Post([this, sent, generation, need, points] {
          if (generation != passwordLoginGeneration_.load()) return;
          passwordLogin_.busy = false;
          passwordLogin_.sudo_email_sent = sent.ok;
          if (!sent.ok) {
            passwordLogin_.status =
                T("无法发送邮箱验证码，令牌未保存；按 Esc 只保留会话。",
                  "Could not send the email code; no token was saved. Press "
                  "Esc to keep the session only.") +
                std::string(" ") + sent.error.ToString();
            return;
          }
          passwordLogin_.status =
              T("验证码已发送到账号邮箱，请输入邮件里的验证码（用于保存令牌）",
                "A code was emailed to the account address; enter it to save a "
                "token") +
              T("（当前 ", " (current ") + std::to_string(points) + "/" +
              std::to_string(need) + T(" 点）", " points)");
        });
      });
      return;
    }
    passwordLogin_.status =
        T("请继续输入邮箱验证码（用于保存令牌）",
          "Enter the emailed code to continue saving the token") +
        T("（当前 ", " (current ") + std::to_string(points) + "/" +
        std::to_string(need) + T(" 点）", " points)");
    return;
  }

  if (has_totp || (has_email && !has_totp)) {
    passwordLogin_.sudo_use_password = false;
    passwordLogin_.sudo_email_code = !has_totp;
    passwordLogin_.step = PasswordLoginState::Step::Sudo;
    passwordLogin_.field = 3;
    passwordLogin_.sudo_code.clear();
    passwordLogin_.cursors[3] = 0;
    if (passwordLogin_.status.empty() || after_verify) {
      passwordLogin_.status =
          T("为了保存令牌，请继续输入验证器代码或恢复码。",
            "To save a token, enter another authenticator or recovery code.");
    }
    if (after_verify) {
      passwordLogin_.status += T("（当前 ", " (current ") +
                              std::to_string(points) + "/" +
                              std::to_string(need) + T(" 点）", " points)");
    }
    return;
  }

  if (has_password) {
    passwordLogin_.sudo_use_password = true;
    passwordLogin_.step = PasswordLoginState::Step::Sudo;
    passwordLogin_.field = 3;
    passwordLogin_.sudo_password.clear();
    passwordLogin_.cursors[3] = 0;
    passwordLogin_.status =
        T("请输入当前密码确认身份（用于保存令牌）",
          "Enter your current password to confirm (for saving a token)");
    return;
  }

  passwordLogin_.status = T(
      "该账号的提权方式（通行密钥 / GPG / 第三方登录 / 手机批准）在桌面端暂"
      "不支持，已只保留会话。按 Enter 完成。",
      "This account elevates with a passkey, GPG, a linked provider or phone "
      "approval, which the desktop client does not support here yet; the "
      "session is kept. Press Enter to finish.");
  (void)has_app;
  passwordLogin_.step = PasswordLoginState::Step::AskToken;
  passwordLogin_.step = PasswordLoginState::Step::AskToken;
}

void App::SubmitSudoForToken() {
  if (passwordLogin_.busy) return;
  const int generation = ++passwordLoginGeneration_;

  const std::string factor =
      passwordLogin_.sudo_use_password ? Trim(passwordLogin_.sudo_password)
                                       : Trim(passwordLogin_.sudo_code);
  if (factor.empty()) {
    passwordLogin_.status =
        passwordLogin_.sudo_use_password
            ? T("请输入当前密码", "Enter your current password")
            : T("请输入验证码或恢复码",
                "Enter the code or recovery code");
    passwordLogin_.field = 3;
    return;
  }

  nlohmann::json body = nlohmann::json::object();
  if (passwordLogin_.sudo_use_password) {
    body["password"] = factor;
  } else {
    body["code"] = factor;
    if (passwordLogin_.sudo_email_code) body["method"] = "email";
  }

  passwordLogin_.busy = true;
  passwordLogin_.status = T("正在确认身份…", "Verifying identity…");
  worker_.Submit([this, body, generation] {
    auto reply = api_.SudoVerify(body);
    if (!reply.ok) {
      worker_.Post([this, reply, generation] {
        if (generation != passwordLoginGeneration_.load()) return;
        passwordLogin_.busy = false;
        const ApiError& error = reply.error;
        if (error.code == "invalid_code" || error.code == "invalid_password") {
          passwordLogin_.status =
              T("验证码或密码不正确；令牌未保存，会话仍然有效。可再试一次，"
                "或按 Esc 只保留会话。",
                "The code or password is wrong; no token was saved and the "
                "session is still valid. Try again, or press Esc to keep the "
                "session only.");
        } else if (error.code == "sudo_locked") {
          passwordLogin_.status = T(
              "验证失败次数过多，请稍后再试。按 Esc 只保留会话。",
              "Too many failed verifications; try again later. Press Esc to "
              "keep the session only.");
        } else {
          passwordLogin_.status =
              T("身份确认失败: ", "Identity check failed: ") + error.ToString();
        }
      });
      return;
    }
    // A single factor may not reach the server's point threshold (for example
    // password + email); re-read the live requirement before minting.
    auto after = api_.SudoStatus(1);
    worker_.Post([this, after, generation] {
      if (generation != passwordLoginGeneration_.load()) return;
      if (!after.ok) {
        passwordLogin_.busy = false;
        passwordLogin_.status =
            T("无法确认提权状态，令牌未保存；按 Esc 只保留会话。",
              "Could not read the elevation state; no token was saved. Press "
              "Esc to keep the session only.");
        return;
      }
      passwordLogin_.sudo_code.clear();
      passwordLogin_.sudo_password.clear();
      // The password factor was already consumed; the next step may need a
      // code or a second channel.
      passwordLogin_.sudo_tried_password = true;
      CheckSudoForToken(generation, after.value, true);
    });
  });
}

void App::FinishPasswordLogin() {
  ++passwordLoginGeneration_;
  passwordLogin_ = PasswordLoginState{};
  mode_ = Mode::Browse;
  SetStatus(T("登录成功（会话）", "Signed in (session)"));
  RefreshAuthUi();
  MaybePromptUnifiedPush();
}

void App::MintTokenFromSession(const std::string& cookie, int generation) {
  if (cookie.empty()) {
    passwordLogin_.busy = false;
    passwordLogin_.status =
        T("会话已失效，令牌未保存。按 Enter 完成。",
          "The session is gone; no token was saved. Press Enter to finish.");
    passwordLogin_.step = PasswordLoginState::Step::AskToken;
    return;
  }
  passwordLogin_.busy = true;
  passwordLogin_.status =
      T("正在保存个人令牌…", "Saving a personal token…");
  const std::string label = T("Spark 桌面客户端", "Spark desktop client");
  worker_.Submit([this, cookie, label, generation] {
    auto token = api_.CreateTokenFromSession(cookie, label);
    worker_.Post([this, token, generation] {
      if (generation != passwordLoginGeneration_.load()) return;
      passwordLogin_.busy = false;
      if (!token.ok || token.value.plaintext.empty()) {
        const std::string message =
            token.ok ? T("服务器没有返回令牌明文", "No plaintext was returned")
                     : token.error.ToString();
        passwordLogin_.status =
            T("登录成功，但令牌没有保存（", "Signed in, but the token was not "
              "saved (") +
            message +
            T("）。会话仍然有效，按 Enter 完成。",
              "). The session is still valid; press Enter to finish.");
        passwordLogin_.step = PasswordLoginState::Step::AskToken;
        return;
      }
      OnLoginSuccess(token.value);
    });
  });
}

void App::OpenLoginMenu() {
  loginMenu_.selected = 0;
  mode_ = Mode::LoginMenu;
  status_.clear();
}

void App::OpenForumLogin() {
  ++forumLoginGeneration_;
  forumLogin_ = ForumLoginState{};
  forumLogin_.username = cfg_.forum.username;
  forumLogin_.cursor = forumLogin_.username.size();
  mode_ = Mode::ForumLogin;
  status_.clear();
}

void App::CancelForumLogin() {
  ++forumLoginGeneration_;
  forumLogin_.password.clear();
  forumLogin_.status.clear();
  forumLogin_.busy = false;
  mode_ = Mode::LoginMenu;
}

void App::SubmitForumLogin() {
  if (forumLogin_.busy) return;

  const std::string username = Trim(forumLogin_.username);
  const std::string password = forumLogin_.password;
  if (username.empty()) {
    forumLogin_.status = T("请输入用户名或邮箱", "Enter a username or email");
    forumLogin_.field = 0;
    forumLogin_.cursor = forumLogin_.username.size();
    return;
  }
  if (password.empty()) {
    forumLogin_.status = T("请输入密码", "Enter your password");
    forumLogin_.field = 1;
    forumLogin_.cursor = forumLogin_.password.size();
    return;
  }

  forumLogin_.busy = true;
  forumLogin_.status = T("正在登录论坛…", "Signing in to the forum…");
  const int generation = ++forumLoginGeneration_;

  // cfg_ belongs to the UI thread, so resolve the address before handing the
  // job to the worker pool.
  const std::string forumUrl = cfg_.EffectiveForum();
  const bool insecure = cfg_.insecure;
  worker_.Submit([this, forumUrl, insecure, username, password, generation] {
    auto auth = ForumSignIn(forumUrl, insecure, username, password);
    if (auth.ok && !auth.value.userId.empty()) {
      auto who =
          ForumWhoAmI(forumUrl, insecure, auth.value.token, auth.value.userId);
      if (who.ok) {
        if (!who.value.username.empty()) {
          auth.value.username = who.value.username;
        }
        if (!who.value.displayName.empty()) {
          auth.value.displayName = who.value.displayName;
        }
      }
    }
    worker_.Post([this, auth, username, generation] {
      if (generation != forumLoginGeneration_.load()) return;
      if (!auth.ok) {
        forumLogin_.busy = false;
        forumLogin_.status =
            T("论坛登录失败: ", "Forum sign-in failed: ") +
            auth.error.ToString();
        return;
      }
      if (auth.value.token.empty()) {
        forumLogin_.busy = false;
        forumLogin_.status =
            T("论坛没有返回令牌", "The forum did not return a token");
        return;
      }
      OnForumLoginSuccess(auth.value, username);
    });
  });
}

void App::OnForumLoginSuccess(const ForumSession& session,
                              const std::string& submitted_username) {
  cfg_.forum.token = session.token;
  cfg_.forum.userId = session.userId;
  cfg_.forum.username =
      session.username.empty() ? submitted_username : session.username;
  cfg_.forum.displayName = session.displayName;
  if (cfg_.forum.displayName.empty()) {
    cfg_.forum.displayName = cfg_.forum.username;
  }

  SaveConfig();

  forumLogin_ = ForumLoginState{};
  mode_ = Mode::Browse;
  SetStatus(T("论坛登录成功", "Signed in to the forum"));
  extensions_.Reload();
}

void App::LogoutForum() {
  cfg_.forum = {};
  SaveConfig();

  if (mode_ == Mode::ForumLogin) mode_ = Mode::Browse;
  extensions_.Reload();
  SetStatus(T("已退出论坛登录", "Signed out of the forum"));
}

void App::Logout() {
  const std::string token = api_.Token();
  const std::string id = cfg_.token.id;
  const std::string cookie = api_.Session();

  api_.SetToken("");
  api_.SetSession("");
  cfg_.token = {};
  cfg_.session = {};
  me_ = nlohmann::json::object();
  SaveConfig();
  RefreshAuthUi();
  push_auth_active_ = false;
  if (mode_ == Mode::UnifiedPushPrompt ||
      mode_ == Mode::UnifiedPushSettings) {
    mode_ = Mode::Browse;
  }
  SetStatus(T("已登出", "Signed out"));

  if (!cookie.empty()) {
    // Like Android, an explicit sign-out revokes only the active credential:
    // the session when present, otherwise the personal token. The fallback
    // token is dropped locally either way.
    worker_.Submit([this, cookie] {
      ApiClient temp(api_.BaseUrl(), api_.Insecure());
      temp.LogoutSession(cookie);
    });
  } else if (!id.empty() && !token.empty()) {
    worker_.Submit([this, id, token] {
      ApiClient temp(api_.BaseUrl(), api_.Insecure(), token);
      temp.RevokeToken(id);
    });
  }
}

void App::SwitchTab(Tab tab) {
  if (tab_ == tab) return;
  tab_ = tab;
  mode_ = Mode::Browse;
  topBarFocused_ = false;
  for (int i = 0; i < static_cast<int>(topBar_.size()); ++i) {
    if (topBar_[i].kind == TopBarEntry::Kind::Page &&
        topBar_[i].page == tab) {
      topBarSelected_ = i;
      if (topBar_[i].visible && topBar_[i].collapsed) {
        topBarCollapsedId_ = topBar_[i].id;
      }
      break;
    }
  }
  status_.clear();

  if (tab == Tab::Me) {
    meRaw_ = cfg_.showRawDetails;
    meScroll_ = 0;
    if (LoggedIn() && me_.empty()) LoadMe();
    return;
  }
  if (tab == Tab::Extensions) {
    extensions_.SetLanguage(lang_);
    extensions_.Activate();
  }
}

void App::CycleLanguage() {
  std::vector<std::string> choices = site_.languages;
  for (const std::string& tag : AvailableLanguageTags()) {
    if (std::find(choices.begin(), choices.end(), tag) == choices.end()) {
      choices.push_back(tag);
    }
  }
  if (choices.empty()) return;

  auto it = std::find(choices.begin(), choices.end(), lang_);
  if (it == choices.end()) {
    it = choices.begin();
  } else {
    ++it;
    if (it == choices.end()) it = choices.begin();
  }
  lang_ = *it;
  SetTranslationLanguage(lang_);

  extensions_.SetLanguage(lang_);
  extensions_.ResetPages();
  SetStatus(T("语言: ", "Language: ") + lang_);
}

void App::CycleUiLanguage() {
  std::vector<std::string> preferences;
  preferences.push_back("system");
  for (const auto& language : site_.languages) {
    if (!Contains(preferences, language)) preferences.push_back(language);
  }
  for (const std::string& tag : AvailableLanguageTags()) {
    if (!Contains(preferences, tag)) preferences.push_back(tag);
  }
  if (preferences.size() == 1) {
    preferences.push_back("zh-cn");
    preferences.push_back("en-us");
  }

  const std::string current = UiLanguagePreference();
  auto it = std::find(preferences.begin(), preferences.end(), current);
  if (it == preferences.end()) {
    it = preferences.begin();
  } else {
    ++it;
    if (it == preferences.end()) it = preferences.begin();
  }

  cfg_.language = *it;
  SaveConfig();
  lang_ = ResolveLanguageTag(cfg_.language, UiLanguageTags(site_),
                             site_.defaultLanguage);
  if (lang_.empty()) lang_ = "zh-cn";
  SetTranslationLanguage(lang_);

  extensions_.SetLanguage(lang_);
  extensions_.ResetPages();
  settings_.message =
      T("界面语言: ", "Interface language: ") + UiLanguageDisplay();
}

void App::RefreshCurrent() {
  if (site_.name.empty()) {
    LoadSiteAsync();
    lang_ = ResolveLanguageTag(cfg_.language, UiLanguageTags(site_),
                               site_.defaultLanguage);
    if (lang_.empty()) lang_ = "zh-cn";
  }
  SetTranslationLanguage(lang_);
  if (tab_ == Tab::Me) {
    LoadMe();
    return;
  }
  if (tab_ == Tab::Extensions) {
    extensions_.SetLanguage(lang_);
    extensions_.Reload();
  }
}

// ---------------------------------------------------------------------------
// Service sources / instance settings
// ---------------------------------------------------------------------------

void App::StartStartupSync() {
  if (!cfg_.syncOnStart || opts_.noSync) return;
  // A slow link can keep the startup sync in flight for a while; remember it
  // so a manual sync cannot run concurrently and race on the config.
  if (syncing_ || settings_.syncing) return;

  syncing_ = true;
  const int generation = instanceGeneration_;
  const std::string oldMain = cfg_.EffectiveMain();
  SetStatus(T("正在同步服务源…", "Syncing service source…"));
  StartInstanceSync(
      cfg_, worker_,
      [this, oldMain](const InstanceSyncApply& applied) {
        syncing_ = false;
        // A newer user action owns the UI now; only clear our flag.
        if (applied.stale) return;
        if (!applied.ok) {
          SetStatus(T("服务源同步失败: ", "Service source sync failed: ") +
                    applied.error);
          return;
        }
        if (applied.mainChanged) {
          ApplyInstanceChange();
          if (applied.mainSignedOut) {
            SetStatus(T("主服务器已更新并已退出登录，请重新登录: ",
                        "Main server updated; signed out, sign in again: ") +
                      applied.mainUrl);
          } else {
            SetStatus(T("主服务器已更新: ", "Main server updated: ") +
                      applied.mainUrl);
          }
        } else if (applied.mainHeld) {
          SetStatus(T("服务源已同步；新主服务器不可达，保留 ",
                      "Service source synced; new main server unreachable, "
                      "kept ") +
                    oldMain);
        } else if (applied.forumChanged) {
          extensions_.Reload();
          if (applied.forumSignedOut) {
            SetStatus(T("论坛地址已更新，请重新登录论坛: ",
                        "Forum address updated; sign in again: ") +
                      applied.forumUrl);
          } else {
            SetStatus(T("论坛地址已更新: ", "Forum address updated: ") +
                      applied.forumUrl);
          }
        } else {
          status_.clear();
        }
      },
      [this, generation] { return generation == instanceGeneration_; });
}

void App::OpenSettings() {
  settings_.selected = 0;
  settings_.message.clear();
  mode_ = Mode::Settings;
  status_.clear();
}

void App::OpenInstanceSettings() {
  settings_.field = 0;
  settings_.sync = cfg_.instance.syncUrl;
  settings_.main = cfg_.instance.mainOverride.value_or("");
  settings_.status = cfg_.instance.statusOverride.value_or("");
  settings_.forum = cfg_.instance.forumOverride.value_or("");
  settings_.cursor = settings_.sync.size();
  settings_.message.clear();
  mode_ = Mode::InstanceSettings;
  status_.clear();
}

bool App::SaveSettings() {
  if (settings_.syncing) {
    settings_.message = T("同步进行中，请稍候", "A sync is already running");
    return false;
  }

  const auto sync = NormalizeUrl(settings_.sync);
  if (!sync) {
    settings_.message = T("同步源地址无效", "Invalid sync source URL");
    return false;
  }

  std::optional<std::string> main;
  std::optional<std::string> status;
  std::optional<std::string> forum;
  if (!Trim(settings_.main).empty()) {
    main = NormalizeUrl(settings_.main);
    if (!main) {
      settings_.message = T("主服务器地址无效", "Invalid main server URL");
      return false;
    }
  }
  if (!Trim(settings_.status).empty()) {
    status = NormalizeUrl(settings_.status);
    if (!status) {
      settings_.message = T("状态服务器地址无效", "Invalid status server URL");
      return false;
    }
  }
  if (!Trim(settings_.forum).empty()) {
    forum = NormalizeUrl(settings_.forum);
    if (!forum) {
      settings_.message = T("论坛服务器地址无效", "Invalid forum server URL");
      return false;
    }
  }

  Config pending = cfg_;
  pending.instance.syncUrl = *sync;
  pending.instance.mainOverride = main;
  pending.instance.statusOverride = status;
  pending.instance.forumOverride = forum;

  std::vector<std::string> changes;
  auto add_change = [&](const std::string& label, const std::string& from,
                        const std::string& to) {
    changes.push_back(label + ": " + from + " -> " + to);
  };
  if (pending.instance.syncUrl != cfg_.instance.syncUrl) {
    add_change(T("同步源", "Sync source"), cfg_.instance.syncUrl,
               pending.instance.syncUrl);
  }
  if (pending.EffectiveMain() != cfg_.EffectiveMain()) {
    add_change(T("主服务器", "Main server"), cfg_.EffectiveMain(),
               pending.EffectiveMain());
  }
  if (pending.EffectiveStatus() != cfg_.EffectiveStatus()) {
    add_change(T("状态服务器", "Status server"), cfg_.EffectiveStatus(),
               pending.EffectiveStatus());
  }
  if (pending.EffectiveForum() != cfg_.EffectiveForum()) {
    add_change(T("论坛服务器", "Forum server"), cfg_.EffectiveForum(),
               pending.EffectiveForum());
  }

  settings_.sync = *sync;
  settings_.main = main.value_or("");
  settings_.status = status.value_or("");
  settings_.forum = forum.value_or("");
  settings_.cursor = SettingsField().size();

  if (changes.empty()) {
    settings_.message = T("没有变更", "No changes");
    return true;
  }

  StartSourceReview(std::move(pending), std::move(changes));
  return true;
}

nlohmann::json App::PluginInstanceInfo() const {
  // Addresses only; tokens never leave the frontend's config.
  return {
      {"can_manage", true},
      {"main", cfg_.EffectiveMain()},
      {"status", cfg_.EffectiveStatus()},
      {"forum", cfg_.EffectiveForum()},
      {"sync", cfg_.instance.syncUrl},
      {"overrides",
       {{"main", cfg_.instance.mainOverride.value_or("")},
        {"status", cfg_.instance.statusOverride.value_or("")},
        {"forum", cfg_.instance.forumOverride.value_or("")}}},
  };
}

bool App::ApplyPluginInstanceSettings(const nlohmann::json& overrides,
                                      std::string& error) {
  Config pending = cfg_;
  auto read = [&overrides](const char* key) -> const nlohmann::json* {
    const auto it = overrides.find(key);
    return it == overrides.end() ? nullptr : &*it;
  };
  auto assign = [](const nlohmann::json* value,
                   std::optional<std::string>& out) {
    if (value == nullptr || !value->is_string()) return;
    const std::string text = value->get<std::string>();
    out = text.empty() ? std::nullopt : std::optional<std::string>(text);
  };
  if (const nlohmann::json* value = read("sync")) {
    if (value->is_string()) {
      const std::string text = value->get<std::string>();
      pending.instance.syncUrl =
          text.empty() ? std::string(kDefaultSyncUrl) : text;
    }
  }
  assign(read("main"), pending.instance.mainOverride);
  assign(read("status"), pending.instance.statusOverride);
  assign(read("forum"), pending.instance.forumOverride);

  const bool all_main_changed =
      pending.EffectiveMain() != cfg_.EffectiveMain();
  const bool all_forum_changed =
      pending.EffectiveForum() != cfg_.EffectiveForum();
  const bool status_changed =
      pending.EffectiveStatus() != cfg_.EffectiveStatus();
  const bool sync_changed =
      pending.instance.syncUrl != cfg_.instance.syncUrl;
  const bool main_conflict = all_main_changed && cfg_.HasCredentials();
  if (main_conflict) pending.instance.mainOverride = cfg_.instance.mainOverride;
  const bool main_changed =
      pending.EffectiveMain() != cfg_.EffectiveMain();
  const bool forum_signed_out = all_forum_changed && !cfg_.forum.Empty();
  if (all_forum_changed) pending.forum = ForumAccount{};

  if (!main_changed && !status_changed && !all_forum_changed && !sync_changed) {
    if (main_conflict) {
      error = T("主服务器地址与当前登录冲突，未保存主服务器；请退出登录后再保存",
                "The main server conflicts with the signed-in account; sign "
                "out before saving it");
      SetStatus(error);
      return false;
    }
    return true;
  }

  const Config previous = cfg_;
  cfg_.instance = pending.instance;
  if (all_forum_changed) cfg_.forum = pending.forum;
  ++instanceGeneration_;
  if (!cfg_.Save()) {
    cfg_ = previous;
    error = T("无法保存配置", "Could not save the configuration");
    SetStatus(error);
    return false;
  }
  if (main_changed) {
    ApplyInstanceChange();
  } else if (all_forum_changed) {
    extensions_.Reload();
  }
  if (main_conflict) {
    error = T("主服务器地址与当前登录冲突，未保存主服务器；其他变更已保存。"
              "请退出登录后重新保存主服务器地址",
              "The main server conflicts with the signed-in account, so it "
              "was not saved; other changes were saved. Sign out, then save "
              "the main server again");
    SetStatus(error);
    return false;
  }
  if (forum_signed_out) {
    SetStatus(T("地址已保存；论坛地址已更改，请重新登录论坛",
                "Addresses saved; the forum address changed, sign in to the "
                "forum again"));
  } else {
    SetStatus(T("地址已保存", "Addresses saved"));
  }
  return true;
}

void App::StartSourceReview(Config pending,
                            std::vector<std::string> changes) {
  sourceReview_ = SourceReviewState{};
  sourceReview_.pending = std::move(pending);
  sourceReview_.changes = std::move(changes);
  sourceReview_.base_generation = instanceGeneration_;
  mode_ = Mode::SourceReview;
  status_.clear();
  ProbeSourceReview();
}

void App::ProbeSourceReview() {
  if (sourceReview_.busy) return;
  ++sourceReview_.generation;
  const bool main_conflict =
      sourceReview_.pending.EffectiveMain() != cfg_.EffectiveMain() &&
      cfg_.HasCredentials();
  sourceReview_.spark_probe = main_conflict ? 0 : 2;
  sourceReview_.forum_probe = 2;
  sourceReview_.logged_out_spark = false;
  sourceReview_.logged_out_forum = false;
  sourceReview_.message.clear();
  sourceReview_.busy = false;
}

bool App::SourceReviewBlocked() const { return sourceReview_.busy; }

void App::ApplySourceReview() {
  if (sourceReview_.busy) return;
  if (sourceReview_.base_generation != instanceGeneration_) {
    sourceReview_.message =
        T("服务源已在后台更新，请取消后重新编辑",
          "The service source changed in the background; cancel and retry");
    return;
  }

  const bool all_main_changed =
      sourceReview_.pending.EffectiveMain() != cfg_.EffectiveMain();
  const bool main_conflict = all_main_changed && cfg_.HasCredentials();
  const bool all_forum_changed =
      sourceReview_.pending.EffectiveForum() != cfg_.EffectiveForum();
  const bool forum_signed_out = all_forum_changed && !cfg_.forum.Empty();

  Config next = sourceReview_.pending;
  if (main_conflict) next.instance.mainOverride = cfg_.instance.mainOverride;
  if (all_forum_changed) next.forum = ForumAccount{};
  const Config previous = cfg_;
  cfg_ = next;
  ++instanceGeneration_;
  if (!cfg_.Save()) {
    cfg_ = previous;
    sourceReview_.message = T("无法保存配置", "Could not save the configuration");
    return;
  }
  ApplyInstanceChange();

  const std::string desired_main =
      main_conflict ? sourceReview_.pending.instance.mainOverride.value_or("")
                    : cfg_.instance.mainOverride.value_or("");
  settings_.sync = cfg_.instance.syncUrl;
  settings_.main = desired_main;
  settings_.status = cfg_.instance.statusOverride.value_or("");
  settings_.forum = cfg_.instance.forumOverride.value_or("");
  mode_ = Mode::InstanceSettings;

  if (main_conflict) {
    settings_.message = T(
        "主服务器地址与当前登录冲突，未保存主服务器；其他变更已保存。"
        "请退出登录后重新保存主服务器地址",
        "The main server conflicts with the signed-in account, so it was not "
        "saved; other changes were saved. Sign out, then save the main "
        "server again");
  } else if (forum_signed_out) {
    settings_.message = T("已保存变更；论坛地址已更改，请重新登录论坛",
                          "Changes saved; the forum address changed, sign in "
                          "to the forum again");
  } else {
    settings_.message = T("已保存变更", "Changes saved");
  }
  sourceReview_ = SourceReviewState{};
}

void App::SyncNow() {
  if (settings_.syncing) return;

  const auto sync = NormalizeUrl(settings_.sync);
  if (!sync) {
    settings_.message = T("同步源地址无效", "Invalid sync source URL");
    return;
  }

  cfg_.instance.syncUrl = *sync;
  settings_.sync = *sync;
  ++instanceGeneration_;
  SaveConfig();

  std::string error;
  if (!SyncServiceSource(error)) settings_.message = error;
}

bool App::SyncServiceSource(std::string& error) {
  if (syncing_ || settings_.syncing) {
    error = T("同步进行中，请稍候", "A sync is already running");
    return false;
  }
  if (mode_ == Mode::SourceReview || sourceReview_.busy) {
    error = T("正在确认服务源变更，请稍候",
              "A service-source review is already in progress");
    return false;
  }

  syncing_ = true;
  settings_.syncing = true;
  const std::string message = T("正在同步服务源…", "Syncing service source…");
  SetStatus(message);
  settings_.message = message;

  StartInstanceSync(
      cfg_, worker_,
      [this](const InstanceSyncApply& applied) {
        syncing_ = false;
        settings_.syncing = false;
        if (applied.stale) return;

        std::string outcome;
        if (!applied.ok) {
          outcome = T("同步失败: ", "Sync failed: ") + applied.error;
        } else {
          settings_.main = cfg_.instance.mainOverride.value_or("");
          settings_.status = cfg_.instance.statusOverride.value_or("");
          settings_.forum = cfg_.instance.forumOverride.value_or("");

          if (applied.mainChanged) {
            ApplyInstanceChange();
            if (applied.mainSignedOut) {
              outcome = T("已同步；主服务器已切换并已退出登录，请重新登录: ",
                          "Synced; main server switched and signed out; sign "
                          "in again: ") +
                        applied.mainUrl;
            } else {
              outcome = T("已同步；主服务器: ", "Synced; main server: ") +
                        applied.mainUrl;
            }
          } else if (applied.mainHeld) {
            outcome = T("已同步；新主服务器不可达，保留原地址",
                        "Synced; new main server unreachable, kept the old "
                        "address");
          } else if (applied.forumChanged) {
            extensions_.Reload();
            if (applied.forumSignedOut) {
              outcome = T("已同步；论坛地址已更新，请重新登录论坛: ",
                          "Synced; forum address updated, sign in again: ") +
                        applied.forumUrl;
            } else {
              outcome =
                  T("已同步；论坛: ", "Synced; forum: ") + applied.forumUrl;
            }
          } else if (applied.statusChanged) {
            outcome = T("已同步；状态服务器: ", "Synced; status server: ") +
                      applied.statusUrl;
          } else {
            outcome = T("服务源已同步", "Service source synced");
          }
        }
        SetStatus(outcome);
        settings_.message = outcome;
      });
  return true;
}

void App::ApplyInstanceChange() {
  if (mode_ == Mode::Login) CancelLogin();
  if (mode_ == Mode::PasswordLogin) CancelPasswordLogin();

  api_.SetBaseUrl(cfg_.EffectiveMain());
  ResetContent();
  // The new server may expose a different language list; refresh it in the
  // background instead of stalling the sync callback on an HTTP request.
  site_ = SiteInfo{};
  LoadSiteAsync();

  lang_ = ResolveLanguageTag(cfg_.language, UiLanguageTags(site_),
                             site_.defaultLanguage);
  if (lang_.empty()) lang_ = "zh-cn";
  SetTranslationLanguage(lang_);

  if (tab_ == Tab::Me) {
    if (LoggedIn()) LoadMe();
  } else if (tab_ == Tab::Extensions) {
    extensions_.SetLanguage(lang_);
    extensions_.Activate();
  }
}

void App::ResetContent() {
  extensions_.ResetPages();
  me_ = nlohmann::json::object();
  meRaw_ = false;
  meLoading_ = false;
  meScroll_ = 0;
}

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

bool App::LoggedIn() const {
  return !api_.Token().empty() || !api_.Session().empty();
}

std::string App::ForumAccountLabel() const {
  if (!cfg_.forum.displayName.empty()) return cfg_.forum.displayName;
  if (!cfg_.forum.username.empty()) return cfg_.forum.username;
  return T("已登录", "Signed in");
}

std::string App::T(const std::string& zh, const std::string& en) const {
  return Tr(zh, en, lang_);
}

std::string App::UiLanguagePreference() const {
  const std::string preference = ToLower(Trim(cfg_.language));
  if (preference.empty() || preference == "system" || preference == "auto" ||
      preference == "follow") {
    return "system";
  }
  return preference;
}

std::string App::UiLanguageDisplay() const {
  return LanguageDisplayName(UiLanguagePreference(), lang_);
}

void App::SaveConfig() {
  cfg_.insecure = api_.Insecure();
  // cfg_.language is the *preference* (system / en-us / zh-cn). The temporary
  // `l` switch only changes lang_ and must not be persisted here.
  cfg_.Save();
}

void App::SetStatus(std::string status) { status_ = std::move(status); }

std::string App::Hints() const { return T("? 帮助", "? Help"); }

// ---------------------------------------------------------------------------
// Rendering
// ---------------------------------------------------------------------------

Element App::Render() {
  // Extensions may notify from worker threads; the host queues the messages
  // and the status line shows them one frame later.
  for (const PluginNotification& notification : plugins_.DrainNotifications()) {
    if (!notification.message.empty()) status_ = notification.message;
  }
  extensions_.SetLanguage(lang_);
  extensions_.SetSize(screen_.dimx(), screen_.dimy());
  Element body = help_ ? HelpView() : Content();

  const bool status_is_error =
      status_.find("失败") != std::string::npos ||
      status_.find("错误") != std::string::npos ||
      status_.find("无法") != std::string::npos ||
      status_.find("无效") != std::string::npos ||
      status_.find("不接受") != std::string::npos ||
      status_.find("fail") != std::string::npos ||
      status_.find("Fail") != std::string::npos ||
      status_.find("error") != std::string::npos ||
      status_.find("Error") != std::string::npos ||
      status_.find("invalid") != std::string::npos ||
      status_.find("Invalid") != std::string::npos ||
      status_.find("cannot") != std::string::npos ||
      status_.find("Could not") != std::string::npos;

  Element footer = hbox({
      text(Hints()) | dim,
      filler(),
      status_.empty()
          ? text("")
          : (text(status_) | color(status_is_error ? Color::Red
                                                   : Color::Yellow)),
  });

  Elements layout_items;
  layout_items.push_back(Header());
  if (topBarStripOpen_) layout_items.push_back(TopBarStrip());
  layout_items.push_back(separator());
  layout_items.push_back(body | flex);
  layout_items.push_back(separator());
  layout_items.push_back(footer);
  Element layout = vbox(std::move(layout_items)) | border;

  if (quitConfirm_) {
    Element dialog =
        vbox({
            text(T("确定退出？", "Quit?")) | bold,
            separator(),
            text(T("y 退出    n / Esc 取消    Enter 确认",
                   "y quit    n / Esc cancel    Enter confirm")) | dim,
        }) |
        border | bgcolor(Color::Black) | clear_under;
    layout = dbox({layout, dialog | center});
  }

  return layout;
}

Element App::Header() {
  std::string who;
  if (LoggedIn()) {
    who = T("已登录", "Signed in");
    if (me_.is_object()) {
      const nlohmann::json* user = &me_;
      if (me_.contains("user") && me_.at("user").is_object()) {
        user = &me_.at("user");
      }
      if (user->is_object()) {
        std::string full_name = user->value("fullName", std::string{});
        if (full_name.empty()) {
          full_name = user->value("display_name", std::string{});
        }
        if (full_name.empty()) {
          full_name = user->value("displayName", std::string{});
        }
        const std::string username = user->value("username", std::string{});
        if (!full_name.empty()) {
          who = full_name;
        } else if (!username.empty()) {
          who = username;
        }
      }
    }
  }

  const Decorator who_style =
      LoggedIn() ? color(Color::Green) : Decorator(dim);

  return hbox({
      text(site_.name.empty() ? "Spark ORG" : site_.name) | bold |
          color(Color::Cyan) | xflex_shrink,
      filler(),
      TabBar(),
      filler(),
      text(who) | who_style | xflex_shrink,
  });
}

Element App::TabBar() {
  const std::vector<int> items = TopBarBarItems();
  if (items.empty()) return text(T("顶栏为空", "Top bar empty")) | dim;

  Elements tabs;
  for (std::size_t i = 0; i < items.size(); ++i) {
    const int index = items[i];
    std::string label;
    if (index == -1) {
      label = TopBarCollapseLabel() + " ▾";
    } else {
      label = topBar_[static_cast<std::size_t>(index)].title;
      if (!topBar_[static_cast<std::size_t>(index)].visible) continue;
    }

    bool selected = false;
    if (topBarFocused_) {
      selected = index == topBarSelected_;
    } else if (index >= 0) {
      const TopBarEntry& entry = topBar_[static_cast<std::size_t>(index)];
      selected = entry.kind == TopBarEntry::Kind::Page && entry.page == tab_;
    } else {
      for (const TopBarEntry& entry : topBar_) {
        if (entry.kind == TopBarEntry::Kind::Page && entry.page == tab_ &&
            entry.visible && entry.collapsed) {
          selected = true;
          break;
        }
      }
    }

    Element item = text(label);
    if (selected) item = item | inverted | bold;
    tabs.push_back(item);
    if (i + 1 < items.size()) tabs.push_back(text(" "));
  }
  return hbox(std::move(tabs));
}

Element App::Content() {
  if (mode_ == Mode::LoginMenu) return LoginMenuView();
  if (mode_ == Mode::Login) return LoginView();
  if (mode_ == Mode::PasswordLogin) return PasswordLoginView();
  if (mode_ == Mode::ForumLogin) return ForumLoginView();
  if (mode_ == Mode::Settings) return SettingsMenuView();
  if (mode_ == Mode::InstanceSettings) return InstanceSettingsView();
  if (mode_ == Mode::PluginMenu) return PluginMenuView();
  if (mode_ == Mode::PluginForm) return PluginFormView();
  if (mode_ == Mode::PluginManager) return PluginManagerView();
  if (mode_ == Mode::ExtensionSettings) return ExtensionSettingsView();
  if (mode_ == Mode::ExtensionLogin) return ExtensionLoginView();
  if (mode_ == Mode::ShortcutSettings) return ShortcutSettingsView();
  if (mode_ == Mode::Notifications) return NotificationsView();
  if (mode_ == Mode::TopBarSettings) return TopBarSettingsView();
  if (mode_ == Mode::UnifiedPushPrompt) return UnifiedPushPromptView();
  if (mode_ == Mode::UnifiedPushSettings) return UnifiedPushSettingsView();
  if (mode_ == Mode::SourceReview) return SourceReviewView();
  if (tab_ == Tab::Me) return MeView();
  return extensions_.Render();
}

Element App::SourceReviewView() {
  Elements lines;
  lines.push_back(text(T("确认服务源变更", "Review source changes")) | bold);
  lines.push_back(separator());

  const int width = std::max(20, screen_.dimx() - 6);
  for (const auto& change : sourceReview_.changes) {
    const auto wrapped = WrapText(
        change, static_cast<std::size_t>(std::max(10, width - 4)));
    lines.push_back(text("  - " + (wrapped.empty() ? "" : wrapped.front())));
    for (std::size_t i = 1; i < wrapped.size(); ++i) {
      lines.push_back(text("    " + wrapped[i]));
    }
  }

  lines.push_back(separator());
  if (sourceReview_.busy) {
    lines.push_back(text(T("正在验证登录凭据…", "Checking credentials…")) |
                    color(Color::Yellow));
  }

  auto probe_line = [&](const std::string& label, int probe) {
    if (probe == 2) return;
    std::string text_value;
    Color tone = Color::Green;
    if (probe == -2) {
      text_value = T("检查中…", "checking…");
      tone = Color::Yellow;
    } else if (probe == 1) {
      text_value = T("可用", "accepted");
    } else if (probe == 0) {
      text_value = T("与当前登录冲突，本次将跳过主服务器变更",
                     "conflicts with the signed-in account; the main server "
                     "change will be skipped");
      tone = Color::Yellow;
    } else {
      text_value = T("无法连接，暂时不能切换（r 重试）",
                     "unreachable; cannot switch yet (r to retry)");
      tone = Color::Yellow;
    }
    lines.push_back(hbox({
        text(label + ": ") | bold,
        text(text_value) | color(tone),
    }));
  };
  probe_line(T("Spark ORG 凭据", "Spark ORG credential"),
             sourceReview_.spark_probe);
  probe_line(T("论坛令牌", "Forum token"), sourceReview_.forum_probe);

  if (sourceReview_.pending.EffectiveForum() != cfg_.EffectiveForum() &&
      !cfg_.forum.Empty()) {
    lines.push_back(text(T("论坛地址已更改：保存后将退出论坛登录，需要重新登录",
                           "The forum address changed: saving signs out of the "
                           "forum, sign in again afterwards")) |
                    dim);
  }
  if (!sourceReview_.message.empty()) {
    lines.push_back(text(sourceReview_.message) | color(Color::Yellow));
  }
  lines.push_back(separator());
  lines.push_back(text(T("Enter 应用   Esc 取消",
                         "Enter apply   Esc cancel")) |
                  dim);
  return vbox(std::move(lines)) | border;
}

Element App::MeView() {
  if (!LoggedIn()) {
    return vbox({
               text(T("未登录", "Not signed in")) | bold,
               text(""),
               text(T("按 L 打开登录菜单（设备码 / 用户名密码 / 论坛账号）",
                      "Press L for the sign-in menu "
                      "(device code / password / forum account)")) |
                   dim,
           }) |
           center;
  }
  if (meLoading_ && me_.empty()) {
    return text(T("加载中…", "Loading…")) | center;
  }

  const int width = std::max(20, screen_.dimx() - 6);
  const int height = std::max(3, screen_.dimy() - 8);
  const auto lines = RenderMeLines(me_, width, meRaw_, lang_);

  return vbox({
      hbox({
          text(T("账号信息", "Account info")) | bold,
          text(meRaw_ ? T("  [底层数据]", "  [Raw data]") : "") | dim,
          filler(),
      }),
      separator(),
      ScrollLines(lines, meScroll_, height),
  });
}

Element App::LoginMenuView() {
  auto row = [&](int index, const std::string& label,
                 const std::string& value) -> Element {
    const bool selected = loginMenu_.selected == index;
    const Decorator label_style =
        selected ? Decorator(bold) : Decorator(nothing);
    Element line = hbox({
        text(selected ? "▶ " : "  ") |
            color(selected ? Color::Cyan : Color::GrayDark),
        text(label) | label_style,
        filler(),
        text(value) | dim,
    });
    if (selected) line = line | inverted;
    return line;
  };

  Elements lines;
  lines.push_back(text(T("登录", "Sign in")) | bold);
  lines.push_back(separator());
  lines.push_back(row(0, T("Spark ORG 账号", "Spark ORG account"),
                      LoggedIn() ? T("已登录", "Signed in")
                                 : T("未登录", "Not signed in")));
  lines.push_back(row(1, T("论坛账号", "Forum account"),
                      ForumLoggedIn() ? ForumAccountLabel()
                                      : T("未登录", "Not signed in")));
  lines.push_back(row(2, T("用户名密码登录", "Username and password"),
                      T("支持两步验证", "Two-factor supported")));
  lines.push_back(separator());
  if (!status_.empty()) {
    lines.push_back(text(status_) | color(Color::Yellow));
  }
  const std::string hint =
      ForumLoggedIn()
          ? T("↑↓ 选择   Enter 登录   O 退出论坛   Esc 关闭",
              "↑↓ select   Enter sign in   O sign out forum   Esc close")
      : LoggedIn()
          ? T("↑↓ 选择   Enter 登录   O 退出 Spark ORG   Esc 关闭",
              "↑↓ select   Enter sign in   O sign out Spark ORG   Esc close")
          : T("↑↓ 选择   Enter 登录   Esc 关闭",
              "↑↓ select   Enter sign in   Esc close");
  lines.push_back(text(hint) | dim);
  return vbox(std::move(lines)) | border;
}

Element App::PasswordLoginView() {
  auto field = [&](int index, const std::string& label,
                   const std::string& value, bool masked,
                   bool edit) -> Element {
    const bool active = passwordLogin_.field == index;
    const std::size_t cursor =
        std::min(passwordLogin_.cursors[static_cast<std::size_t>(index)],
                 value.size());
    const std::string shown = masked ? MaskPassword(value) : value;
    const std::string before =
        masked ? MaskPassword(value.substr(0, cursor))
               : value.substr(0, cursor);
    const std::string after = masked ? MaskPassword(value.substr(cursor))
                                     : value.substr(cursor);

    Elements row;
    row.push_back(text(active ? "▶ " : "  ") |
                  color(active ? Color::Cyan : Color::GrayDark));
    row.push_back(text(label) | bold);
    row.push_back(text("  "));
    if (active && edit) {
      row.push_back(text(before));
      row.push_back(text("▏") | bold | color(Color::Cyan));
      row.push_back(text(after));
    } else {
      row.push_back(text(shown.empty() ? "—" : shown) | dim);
    }
    row.push_back(filler());
    return hbox(std::move(row));
  };

  const auto step = passwordLogin_.step;
  Elements lines;
  lines.push_back(text(T("Spark ORG 密码登录", "Spark ORG password sign-in")) |
                  bold);
  lines.push_back(separator());

  if (step == PasswordLoginState::Step::AskToken) {
    lines.push_back(text(T("已登录", "Signed in")) | bold |
                    color(Color::Green));
    lines.push_back(text(T(
        "会话已保存（约两周有效）。是否同时保存个人令牌，以便会话过期后自动"
        "续期？",
        "The session is saved (about two weeks). Also save a personal token "
        "so the client keeps working after it expires.")) |
                    dim);
    lines.push_back(text(T("  y  保存个人令牌      Enter  只保留会话",
                          "  y  save a token        Enter  session only")));
  } else if (step == PasswordLoginState::Step::Sudo) {
    lines.push_back(text(T("确认身份以保存令牌", "Confirm identity to save a token")) |
                    bold);
    lines.push_back(
        text(T("令牌会在会话过期后自动续期；不保存则只会话有效。",
               "The token keeps working after the session expires; without "
               "it only the session works.")) |
        dim);
    lines.push_back(separator());
    if (passwordLogin_.sudo_use_password) {
      lines.push_back(field(3, T("当前密码", "Current password"),
                            passwordLogin_.sudo_password, true, true));
    } else {
      lines.push_back(field(3, T("验证码 / 恢复码", "Code / recovery code"),
                            passwordLogin_.sudo_code, false, true));
    }
  } else if (step == PasswordLoginState::Step::TwoFactor) {
    lines.push_back(
        text(T("两步验证", "Two-factor authentication")) | bold);
    lines.push_back(separator());
    lines.push_back(field(0, T("用户名", "Username"),
                          passwordLogin_.username, false, false));
    lines.push_back(field(2, T("验证码 / 恢复码", "Code / recovery code"),
                          passwordLogin_.code, false, true));
    lines.push_back(text(T("验证器 6 位代码或一次性恢复码，10 分钟内有效",
                           "6-digit authenticator code or a one-time "
                           "recovery code; valid for 10 minutes")) |
                    dim);
  } else {
    lines.push_back(
        text(T("用账号密码登录，默认保存浏览器会话；也可以额外保存个人令牌。",
               "Sign in with the account password. The browser session is "
               "stored by default; a personal token is optional.")) |
        dim);
    lines.push_back(separator());
    lines.push_back(field(0, T("用户名", "Username"),
                          passwordLogin_.username, false, true));
    lines.push_back(field(1, T("密码", "Password"), passwordLogin_.password,
                          true, true));
    const bool token_focus = passwordLogin_.field == 4;
    lines.push_back(hbox({
        text(token_focus ? "▶ " : "  ") |
            color(token_focus ? Color::Cyan : Color::GrayDark),
        text(passwordLogin_.save_token ? "[x] " : "[ ] ") |
            color(passwordLogin_.save_token ? Color::Green : Color::GrayDark),
        text(T("同时保存个人令牌（会话过期后自动续期）",
               "Also save a personal token (keeps working after the session "
               "expires)")),
    }));
  }

  lines.push_back(separator());
  if (!passwordLogin_.status.empty()) {
    const bool error = passwordLogin_.status.find("失败") != std::string::npos ||
                       passwordLogin_.status.find("错误") != std::string::npos ||
                       passwordLogin_.status.find("不正确") != std::string::npos ||
                       passwordLogin_.status.find("failed") != std::string::npos ||
                       passwordLogin_.status.find("invalid") != std::string::npos ||
                       passwordLogin_.status.find("wrong") != std::string::npos;
    lines.push_back(text(passwordLogin_.status) |
                    color(error ? Color::Red : Color::Yellow));
  }
  if (step == PasswordLoginState::Step::AskToken) {
    lines.push_back(text(T("y 保存令牌   Enter 只保留会话   Esc 只保留会话",
                          "y save token   Enter session only   Esc session only")) |
                    dim);
  } else if (step == PasswordLoginState::Step::Sudo) {
    lines.push_back(text(T("Enter 确认   Esc 只保留会话",
                          "Enter confirm   Esc keep the session only")) |
                    dim);
  } else if (step == PasswordLoginState::Step::TwoFactor) {
    lines.push_back(text(T("Enter 验证   Esc 取消登录",
                          "Enter verify   Esc cancel")) |
                    dim);
  } else {
    lines.push_back(
        text(T("Tab / ↑↓ 切换   Space 勾选保存令牌   Enter 登录   Esc 返回",
               "Tab / ↑↓ switch   Space toggles the token option   Enter sign "
               "in   Esc back")) |
        dim);
  }
  return vbox(std::move(lines)) | border;
}

Element App::ForumLoginView() {
  auto field = [&](int index, const std::string& label,
                   const std::string& value, bool masked) -> Element {
    const bool active = forumLogin_.field == index;
    const std::string shown = masked ? MaskPassword(value) : value;
    const std::size_t cursor = std::min(forumLogin_.cursor, value.size());
    const std::string before = masked ? MaskPassword(value.substr(0, cursor))
                                      : value.substr(0, cursor);
    const std::string after = masked ? MaskPassword(value.substr(cursor))
                                     : value.substr(cursor);

    Elements row;
    row.push_back(text(active ? "▶ " : "  ") |
                  color(active ? Color::Cyan : Color::GrayDark));
    row.push_back(text(label) | bold);
    row.push_back(text("  "));
    if (active) {
      row.push_back(text(before));
      row.push_back(text("▏") | bold | color(Color::Cyan));
      row.push_back(text(after));
    } else {
      row.push_back(text(shown.empty() ? "—" : shown) | dim);
    }
    row.push_back(filler());
    return hbox(std::move(row));
  };

  Elements lines;
  lines.push_back(text(T("论坛登录", "Forum sign-in")) | bold);
  lines.push_back(text(T("使用 Flarum 账号登录；密码只用于本次登录，不会保存",
                         "Use your Flarum account. The password is used once and never saved")) |
                  dim);
  lines.push_back(separator());
  lines.push_back(field(0, T("用户名 / 邮箱", "Username / email"),
                        forumLogin_.username, false));
  lines.push_back(field(1, T("密码", "Password"), forumLogin_.password, true));
  lines.push_back(separator());
  if (!forumLogin_.status.empty()) {
    const bool error = forumLogin_.status.find("失败") != std::string::npos ||
                       forumLogin_.status.find("failed") != std::string::npos;
    lines.push_back(text(forumLogin_.status) |
                    color(error ? Color::Red : Color::Yellow));
  }
  lines.push_back(text(T("Tab / ↑↓ 切换   Enter 登录   Esc 返回",
                         "Tab / ↑↓ switch   Enter sign in   Esc back")) |
                  dim);
  return vbox(std::move(lines)) | border;
}

Element App::LoginView() {
  Elements lines;
  lines.push_back(text(T("设备码登录", "Device-code sign-in")) | bold);
  lines.push_back(text(""));

  if (login_.code.userCode.empty()) {
    lines.push_back(text(login_.status.empty()
                             ? T("正在申请设备码…", "Requesting device code…")
                             : login_.status) |
                    dim);
  } else {
    lines.push_back(text(T("1. 在浏览器打开：", "1. Open in your browser:")));
    lines.push_back(text("   " + login_.code.verificationUriComplete) |
                    color(Color::Cyan));
    lines.push_back(text(""));
    lines.push_back(text(T("2. 输入代码：", "2. Enter the code:")));
    lines.push_back(text("   " + login_.code.userCode) | bold |
                    color(Color::Green));
    lines.push_back(text(""));
    lines.push_back(text(login_.status) | dim);
    lines.push_back(
        text(T("有效期 ", "Valid for ") + std::to_string(login_.code.expiresIn) +
             T(" 秒，每 ", " seconds, checking every ") +
             std::to_string(login_.code.interval) + T(" 秒检查一次", " seconds")) |
        dim);
  }

  lines.push_back(text(""));
  lines.push_back(text(T("Esc 取消", "Esc cancel")) | dim);
  return vbox(std::move(lines)) | center | border;
}

Element App::SettingsMenuView() {
  Elements rows;
#ifdef __linux__
  constexpr int kSettingsItems = 8;
#else
  constexpr int kSettingsItems = 7;
#endif
  for (int i = 0; i < kSettingsItems; ++i) {
    const bool selected = settings_.selected == i;
    const Decorator style = selected ? Decorator(bold) : Decorator(nothing);
    std::string label;
    std::string value;
    if (i == 0) {
      label = T("服务源与实例地址", "Service source & instance addresses");
      value = cfg_.instance.MainIsManual() ? T("手动", "Manual")
                                           : T("自动", "Automatic");
    } else if (i == 1) {
      label = T("详情显示底层数据", "Show raw data in details");
      value = cfg_.showRawDetails ? T("开", "On") : T("关", "Off");
    } else if (i == 2) {
      label = T("界面语言", "Interface language");
      value = UiLanguageDisplay();
    } else if (i == 3) {
      label = T("顶栏元素", "Top bar entries");
      int visible = 0;
      for (const TopBarEntry& entry : topBar_) {
        if (entry.visible) ++visible;
      }
      value = std::to_string(visible) + "/" + std::to_string(topBar_.size());
    } else if (i == 4) {
      label = T("扩展管理", "Extension manager");
      int enabled = 0;
      const std::vector<PluginEntry> entries = plugins_.Entries();
      for (const PluginEntry& entry : entries) {
        if (entry.enabled) ++enabled;
      }
      value = std::to_string(enabled) + "/" + std::to_string(entries.size());
    } else if (i == 5) {
      label = T("通知", "Notifications");
      value = std::to_string(plugins_.Notifications().size());
    } else if (i == 6) {
      label = T("快捷键", "Shortcuts");
      const std::vector<PluginShortcut> shortcuts = plugins_.Shortcuts();
      int bound = 0;
      for (const PluginShortcut& shortcut : shortcuts) {
        for (const ShortcutBinding& binding : cfg_.shortcuts) {
          if (binding.id == shortcut.id) {
            ++bound;
            break;
          }
        }
      }
      value = std::to_string(bound) + "/" + std::to_string(shortcuts.size());
    } else {
      label = T("UnifiedPush 推送", "UnifiedPush notifications");
      if (push_.busy) {
        value = T("正在处理…", "Working…");
      } else if (cfg_.push.enabled) {
        value = T("开", "On");
      } else {
        value = T("关", "Off");
      }
    }
    rows.push_back(hbox({
        text(selected ? "▶ " : "  ") |
            color(selected ? Color::Cyan : Color::GrayDark),
        text(label) | style,
        filler(),
        text(value) | dim,
    }));
  }

  Elements lines;
  lines.push_back(text(T("设置", "Settings")) | bold);
  lines.push_back(separator());
  lines.insert(lines.end(), rows.begin(), rows.end());
  lines.push_back(separator());
  lines.push_back(hbox({
      text(T("生效主服务器: ", "Effective main server: ")) | dim,
      text(cfg_.instance.EffectiveMain()) | dim,
  }));
  lines.push_back(hbox({
      text(T("生效论坛服务器: ", "Effective forum server: ")) | dim,
      text(cfg_.instance.EffectiveForum()) | dim,
  }));
  lines.push_back(hbox({
      text(T("配置文件: ", "Config file: ")) | dim,
      text(cfg_.configPath) | dim,
  }));
  lines.push_back(text(T("版本 ", "Version ") + std::string(SPARK_TUI_VERSION)) |
                  dim);
  lines.push_back(separator());
  if (!settings_.message.empty()) {
    lines.push_back(text(settings_.message) | color(Color::Yellow));
  }
  if (settings_.syncing) {
    lines.push_back(text(T("正在同步服务源…", "Syncing service source…")) |
                    color(Color::Yellow));
  }
  lines.push_back(text(T("↑↓ 选择   Enter 进入 / 切换   Esc / q 返回",
                         "↑↓ select   Enter open / toggle   Esc / q back")) |
                  dim);
  return vbox(std::move(lines)) | border;
}

Element App::InstanceSettingsView() {
  auto fieldRow = [&](int index, const std::string& label,
                      const std::string& value,
                      const std::string& placeholder) -> Element {
    const bool active = settings_.field == index;
    Elements row;
    row.push_back(text(active ? "▶ " : "  ") |
                  color(active ? Color::Cyan : Color::GrayDark));
    row.push_back(text(label) | bold);
    row.push_back(text("  "));
    if (active) {
      const std::size_t cursor = std::min(settings_.cursor, value.size());
      row.push_back(text(value.substr(0, cursor)));
      row.push_back(text("▏") | bold | color(Color::Cyan));
      row.push_back(text(value.substr(cursor)));
    } else if (value.empty()) {
      row.push_back(text(placeholder) | dim);
    } else {
      row.push_back(text(value));
    }
    row.push_back(filler());
    return hbox(std::move(row));
  };

  Elements lines;
  lines.push_back(text(T("服务源与实例地址", "Service source & instance addresses")) |
                  bold);
  lines.push_back(text(T("优先级: 手动覆盖 > 上次同步值 > 内置默认",
                         "Priority: manual override > last sync > built-in")) |
                  dim);
  lines.push_back(separator());
  lines.push_back(fieldRow(0, T("同步源", "Sync source"), settings_.sync, ""));
  lines.push_back(fieldRow(1, T("主服务器", "Main server"), settings_.main,
                           T("留空 = 自动", "blank = automatic")));
  lines.push_back(fieldRow(2, T("状态服务器", "Status server"), settings_.status,
                           T("留空 = 自动", "blank = automatic")));
  lines.push_back(fieldRow(3, T("论坛服务器", "Forum server"), settings_.forum,
                           T("留空 = 自动", "blank = automatic")));
  lines.push_back(separator());
  lines.push_back(hbox({
      text(T("生效主服务器: ", "Effective main server: ")) | bold,
      text(cfg_.instance.EffectiveMain()) | color(Color::Green),
  }));
  lines.push_back(hbox({
      text(T("生效状态服务器: ", "Effective status server: ")) | bold,
      text(cfg_.instance.EffectiveStatus()) | color(Color::Green),
  }));
  lines.push_back(hbox({
      text(T("生效论坛服务器: ", "Effective forum server: ")) | bold,
      text(cfg_.instance.EffectiveForum()) | color(Color::Green),
  }));
  lines.push_back(hbox({
      text(T("上次同步: 主 ", "Last sync: main ")) | dim,
      text(cfg_.instance.autoMain.value_or(T("(无)", "(none)"))) | dim,
      text(T("   状态 ", "   status ")) | dim,
      text(cfg_.instance.autoStatus.value_or(T("(无)", "(none)"))) | dim,
  }));
  lines.push_back(hbox({
      text(T("上次同步论坛: ", "Last synced forum: ")) | dim,
      text(cfg_.instance.autoForum.value_or(T("(无)", "(none)"))) | dim,
  }));
  lines.push_back(hbox({
      text(T("启动时自动同步: ", "Sync on startup: ")) | dim,
      text(cfg_.syncOnStart ? T("开", "On") : T("关", "Off")) | dim,
  }));
  lines.push_back(separator());
  lines.push_back(text(settings_.message.empty()
                           ? T("Enter 保存   F5 立即同步   Esc 返回设置",
                               "Enter save   F5 sync now   Esc back to settings")
                           : settings_.message) |
                  (settings_.message.empty() ? dim : color(Color::Yellow)));
  if (settings_.syncing) {
    lines.push_back(text(T("同步中…", "Syncing…")) | color(Color::Yellow));
  }
  return vbox(std::move(lines)) | border;
}


Element App::PluginMenuView() {
  const int width = std::max(20, screen_.dimx() - 6);
  Elements lines;
  lines.push_back(hbox({
      text(T("插件动作", "Plugin actions")) | bold,
      filler(),
      text(std::to_string(visiblePluginActions_.size()) +
           T(" 个动作", " actions")) |
          dim,
  }));
  lines.push_back(separator());

  if (visiblePluginActions_.empty()) {
    if (pluginActions_.empty()) {
      lines.push_back(text(T("没有安装插件。",
                             "No plugins are installed.")) |
                      dim);
      lines.push_back(
          text(T("插件是可选包，安装后会自动出现在这里；不装不影响 TUI / GUI。",
                 "Plugins are optional packages and appear here once installed; "
                 "the TUI/GUI works without them.")) |
          dim);
      lines.push_back(text(""));
      lines.push_back(text(T("扫描目录：", "Search paths:")) | dim);
      for (const std::string& path : PluginSearchPaths()) {
        lines.push_back(text("  " + Ellipsize(path, width)) | dim);
      }
    } else {
      lines.push_back(
          text(T("当前令牌没有可用的插件动作（缺少对应 scopes）。",
                 "The current token has no matching plugin actions "
                 "(missing scopes).")) |
          color(Color::Yellow));
      lines.push_back(
          text(T("重新登录获取完整权限，或在服务端给账号授权。",
                 "Sign in again for full permissions, or grant them on the "
                 "server.")) |
          dim);
    }
    lines.push_back(text(""));
    lines.push_back(text(T("Esc / q 返回", "Esc / q back")) | dim);
    return vbox(std::move(lines)) | border;
  }

  for (int i = 0; i < static_cast<int>(visiblePluginActions_.size()); ++i) {
    const PluginAction& action = pluginActions_[visiblePluginActions_[i]];
    const bool selected = pluginMenu_.selected == i;
    const Decorator style = selected ? Decorator(bold) : Decorator(nothing);

    std::string pluginName = action.pluginId;
    for (const PluginInfo& info : plugins_.Plugins()) {
      if (info.id == action.pluginId) {
        pluginName = info.name;
        break;
      }
    }

    Element line = hbox({
        text(selected ? "▶ " : "  ") |
            color(selected ? Color::Cyan : Color::GrayDark),
        text(Ellipsize(action.title, std::max(10, width - 24))) | style,
        filler(),
        text(pluginName) | dim,
    });
    if (selected) line = line | inverted;
    lines.push_back(line);
    if (!action.description.empty()) {
      lines.push_back(text("    " + Ellipsize(action.description,
                                              std::max(10, width - 6))) |
                      dim);
    }
  }

  lines.push_back(separator());
  lines.push_back(text(T("↑↓ 选择   Enter 打开   Esc / q 返回",
                         "↑↓ select   Enter open   Esc / q back")) |
                  dim);
  return vbox(std::move(lines)) | border;
}

Element App::PluginFormView() {
  if (pluginForm_.action < 0 ||
      pluginForm_.action >= static_cast<int>(pluginActions_.size())) {
    return PluginMenuView();
  }
  const PluginAction& action = pluginActions_[pluginForm_.action];
  const int width = std::max(20, screen_.dimx() - 6);

  std::string pluginName = action.pluginId;
  for (const PluginInfo& info : plugins_.Plugins()) {
    if (info.id == action.pluginId) {
      pluginName = info.name;
      break;
    }
  }

  auto fieldRow = [&](int index) -> Element {
    const PluginField& field = action.fields[index];
    const bool active = !pluginForm_.busy && pluginForm_.field == index;
    std::string& value = pluginForm_.values[index];
    std::size_t cursor = std::min(pluginForm_.cursors[index], value.size());

    Elements row;
    row.push_back(text(active ? "▶ " : "  ") |
                  color(active ? Color::Cyan : Color::GrayDark));
    row.push_back(text(field.label + (field.required ? " *" : "")) | bold);
    row.push_back(text("  "));
    if (active) {
      const std::size_t window =
          static_cast<std::size_t>(std::max(12, width - 8));
      std::size_t start = cursor > window ? cursor - window : 0;
      while (start > 0 &&
             (static_cast<unsigned char>(value[start]) & 0xC0) == 0x80) {
        --start;
      }
      std::string before = value.substr(start, cursor - start);
      std::string after = value.substr(cursor, window);
      if (start > 0) before = "…" + before;
      row.push_back(text(before));
      row.push_back(text("▏") | bold | color(Color::Cyan));
      row.push_back(text(after));
    } else if (value.empty()) {
      row.push_back(text("—") | dim);
    } else {
      row.push_back(text(Ellipsize(value, std::max(10, width - 8))) | dim);
    }
    row.push_back(filler());
    if (field.type == "multiline") {
      row.push_back(text(T(" 多行", " multi-line")) | dim);
    }
    return hbox(std::move(row));
  };

  Elements lines;
  lines.push_back(text(action.title) | bold);
  lines.push_back(hbox({
      text(pluginName) | dim,
      text("  ") | dim,
      text(Ellipsize(action.description,
                     std::max(10, width - static_cast<int>(pluginName.size()) -
                                      4))) |
          dim,
  }));
  lines.push_back(separator());
  if (action.fields.empty()) {
    lines.push_back(text(T("这个动作不需要参数。", "This action needs no input.")) |
                    dim);
  } else {
    for (int i = 0; i < static_cast<int>(action.fields.size()); ++i) {
      lines.push_back(fieldRow(i));
    }
  }
  lines.push_back(separator());
  if (!pluginForm_.message.empty()) {
    lines.push_back(text(pluginForm_.message) | color(Color::Yellow));
  }
  if (pluginForm_.busy) {
    lines.push_back(text(T("正在执行…", "Running…")) | color(Color::Yellow));
  }
  lines.push_back(
      text(T("Tab / ↑↓ 切换字段   Enter 下一字段（最后一项执行；多行字段"
             "打开编辑器）   Ctrl-R 执行   Esc 返回",
             "Tab / ↑↓ switch field   Enter next field (run on the last one; "
             "multi-line opens an editor)   Ctrl-R run   Esc back")) |
      dim);
  return vbox(std::move(lines)) | border;
}

Element App::TopBarStrip() {
  std::vector<int> collapsed;
  for (int i = 0; i < static_cast<int>(topBar_.size()); ++i) {
    const TopBarEntry& entry = topBar_[static_cast<std::size_t>(i)];
    if (entry.visible && entry.collapsed) collapsed.push_back(i);
  }
  if (collapsed.empty()) return text("");

  const int count = static_cast<int>(collapsed.size());
  topBarStripSelected_ = std::clamp(topBarStripSelected_, 0, count - 1);
  const int screen_width = std::max(20, screen_.dimx() - 4);
  const int budget = std::max(12, screen_width - 8);

  std::vector<std::string> labels;
  std::vector<int> widths;
  for (int index : collapsed) {
    labels.push_back(topBar_[static_cast<std::size_t>(index)].title);
    widths.push_back(std::max(2, DisplayWidth(labels.back())));
  }

  int lo = topBarStripSelected_;
  int hi = topBarStripSelected_;
  int total = widths[static_cast<std::size_t>(lo)];
  bool take_left = true;
  while (true) {
    bool grew = false;
    if (take_left) {
      if (lo > 0 && total + widths[static_cast<std::size_t>(lo - 1)] + 2 <=
                        budget) {
        --lo;
        total += widths[static_cast<std::size_t>(lo)] + 2;
        grew = true;
      } else if (hi + 1 < count &&
                 total + widths[static_cast<std::size_t>(hi + 1)] + 2 <=
                     budget) {
        ++hi;
        total += widths[static_cast<std::size_t>(hi)] + 2;
        grew = true;
      }
    } else {
      if (hi + 1 < count &&
          total + widths[static_cast<std::size_t>(hi + 1)] + 2 <= budget) {
        ++hi;
        total += widths[static_cast<std::size_t>(hi)] + 2;
        grew = true;
      } else if (lo > 0 &&
                 total + widths[static_cast<std::size_t>(lo - 1)] + 2 <=
                     budget) {
        --lo;
        total += widths[static_cast<std::size_t>(lo)] + 2;
        grew = true;
      }
    }
    take_left = !take_left;
    if (!grew) break;
  }

  int before = 0;
  for (int i = lo; i < topBarStripSelected_; ++i) {
    before += widths[static_cast<std::size_t>(i)] + 2;
  }
  int left_pad =
      std::max(0, screen_width / 2 -
                       (before + widths[static_cast<std::size_t>(
                                       topBarStripSelected_)] /
                                       2));
  if (lo > 0) left_pad = std::max(0, left_pad - 2);
  if (hi + 1 < count) left_pad = std::max(0, left_pad - 2);

  Elements row;
  if (lo > 0) row.push_back(text("‹ ") | dim);
  if (left_pad > 0) {
    row.push_back(text("") | size(WIDTH, EQUAL, left_pad));
  }
  for (int i = lo; i <= hi; ++i) {
    Element item = text(labels[static_cast<std::size_t>(i)]);
    if (i == topBarStripSelected_) item = item | inverted | bold;
    row.push_back(item);
    if (i < hi) row.push_back(text("  "));
  }
  if (hi + 1 < count) row.push_back(text(" ›") | dim);
  row.push_back(filler());
  return hbox(std::move(row));
}

Element App::TopBarSettingsView() {
  Elements lines;
  lines.push_back(text(T("顶栏设置", "Top bar settings")) | bold);
  lines.push_back(
      text(T("调整顺序、是否显示，以及是否收进“已折叠”。",
             "Change order, visibility, and whether an entry goes into the "
             "collapsed group.")) |
      dim);
  lines.push_back(separator());

  if (topBar_.empty()) {
    lines.push_back(text(T("没有顶栏元素。", "No top bar entries.")) | dim);
  }
  const int total = static_cast<int>(topBar_.size());
  const int height = std::max(3, screen_.dimy() - 9);
  const int start =
      std::clamp(topBarSettings_.selected - height / 2, 0,
                 std::max(0, total - height));
  const int end = std::min(total, start + height);
  for (int i = start; i < end; ++i) {
    const TopBarEntry& entry = topBar_[static_cast<std::size_t>(i)];
    const bool selected = topBarSettings_.selected == i;
    const Decorator style = selected ? Decorator(bold) : Decorator(nothing);

    std::string kind = entry.subtitle.empty()
                           ? T("页面", "Page")
                           : (T("插件", "Plugin") + " · " + entry.subtitle);
    if (entry.kind == TopBarEntry::Kind::Page) {
      kind = T("页面", "Page");
    }

    Element line = hbox({
        text(selected ? "▶ " : "  ") |
            color(selected ? Color::Cyan : Color::GrayDark),
        text(std::to_string(i + 1) + " ") | dim,
        text(Ellipsize(entry.title, std::max(8, screen_.dimx() - 42))) |
            style,
        filler(),
        text(kind) | dim,
        text("  "),
        text(entry.visible ? T("显示: 开", "Shown: on")
                           : T("显示: 关", "Shown: off")) |
            (entry.visible ? dim : color(Color::Red)),
        text("  "),
        text(entry.collapsed ? T("折叠: 是", "Collapsed: yes")
                             : T("折叠: 否", "Collapsed: no")) |
            (entry.collapsed ? dim : color(Color::GrayDark)),
    });
    if (selected) line = line | inverted;
    lines.push_back(line);
  }

  lines.push_back(separator());
  if (total > height) {
    lines.push_back(text(std::to_string(topBarSettings_.selected + 1) + "/" +
                         std::to_string(total)) |
                    dim);
  }
  if (!topBarSettings_.message.empty()) {
    lines.push_back(text(topBarSettings_.message) | color(Color::Yellow));
  }
  lines.push_back(
      text(T("↑↓ 选择   Space 显示/隐藏   c 折叠   J/K 下移/上移   "
             "Esc 返回",
             "↑↓ select   Space show/hide   c collapse   J/K move down/up   "
             "Esc back")) |
      dim);
  return vbox(std::move(lines)) | border;
}

Element App::HelpView() {
  std::vector<std::string> rows;
  auto add = [&](const std::string& line) { rows.push_back(line); };

  add(T("[全局]", "[Global]"));
  add(T("  1                扩展页面", "  1                Extensions"));
  add(T("  2                我的", "  2                Me"));
  add(T("  Tab / Shift-Tab  切换标签", "  Tab / Shift-Tab  switch tabs"));
  add(T("  ← / →            选择顶栏元素（Enter 打开）",
        "  ← / →            select a top bar entry (Enter opens)"));
  add(T("  ?                打开 / 关闭帮助",
        "  ?                open / close help"));
  add(T("  s                设置", "  s                settings"));
  add(T("  P                插件动作", "  P                plugin actions"));
  add(T("  l                临时切换语言（不保存）",
        "  l                switch language temporarily (not saved)"));
  add(T("  r                刷新当前页面", "  r                refresh current page"));
  add(T("  L                登录菜单（Spark ORG / 论坛）",
        "  L                sign-in menu (Spark ORG / forum)"));
  add(T("  O                登出", "  O                sign out"));
  add(T("  q                退出（会先确认）", "  q                quit (asks first)"));
  add(T("  Ctrl-C           立即退出", "  Ctrl-C           quit immediately"));

  auto section = [&](const std::string& title) {
    rows.emplace_back();
    add(title);
  };

  if (mode_ == Mode::SourceReview) {
    section(T("[确认服务源变更]", "[Review source changes]"));
    add(T("  Enter / y        应用变更", "  Enter / y        apply changes"));
    add(T("  O                退出失效的登录",
          "  O                sign out invalid session"));
    add(T("  r                重新检查令牌", "  r                retry token checks"));
    add(T("  Esc / q          取消变更", "  Esc / q          cancel changes"));
  } else if (mode_ == Mode::Settings) {
    section(T("[设置]", "[Settings]"));
    add(T("  ↑↓ / j k         选择条目", "  ↑↓ / j k         select entry"));
    add(T("  Enter            进入 / 切换", "  Enter            open / toggle"));
    add(T("  Esc / q          关闭设置", "  Esc / q          close settings"));
  } else if (mode_ == Mode::InstanceSettings) {
    section(T("[服务源与实例地址]", "[Service source & instance addresses]"));
    add(T("  Tab / ↑↓         切换字段", "  Tab / ↑↓         switch field"));
    add(T("  Enter / Ctrl-S   保存", "  Enter / Ctrl-S   save"));
    add(T("  F5 / Ctrl-R      立即同步服务源",
          "  F5 / Ctrl-R      sync service source now"));
    add(T("  Esc              返回设置", "  Esc              back to settings"));
  } else if (mode_ == Mode::PluginMenu) {
    section(T("[插件动作]", "[Plugin actions]"));
    add(T("  ↑↓ / j k         选择动作", "  ↑↓ / j k         select an action"));
    add(T("  Enter            打开", "  Enter            open"));
    add(T("  Esc / q          返回", "  Esc / q          back"));
  } else if (mode_ == Mode::PluginForm) {
    section(T("[插件表单]", "[Plugin form]"));
    add(T("  Tab / ↑↓         切换字段", "  Tab / ↑↓         switch field"));
    add(T("  Enter            下一字段 / 最后一项执行（多行打开编辑器）",
          "  Enter            next field / run on the last (multi-line opens "
          "an editor)"));
    add(T("  F5 / Ctrl-R      执行", "  F5 / Ctrl-R      run"));
    add(T("  Esc              返回动作列表",
          "  Esc              back to the action list"));
  } else if (mode_ == Mode::PluginManager) {
    section(T("[扩展管理]", "[Extension manager]"));
    add(T("  ↑↓ / j k         选择模块", "  ↑↓ / j k         select a module"));
    add(T("  Space            启用 / 停用", "  Space            enable / disable"));
    add(T("  Enter            扩展设置", "  Enter            extension settings"));
    add(T("  l                扩展登录", "  l                extension sign-in"));
    add(T("  e                用编辑器改配置", "  e                edit config in $EDITOR"));
    add(T("  c / b / i        清空 / 备份 / 导入数据",
          "  c / b / i        clear / backup / import data"));
    add(T("  Esc              返回设置", "  Esc              back to settings"));
  } else if (mode_ == Mode::ExtensionSettings) {
    section(T("[扩展设置]", "[Extension settings]"));
    add(T("  ↑↓ / Tab         切换字段", "  ↑↓ / Tab         switch field"));
    add(T("  Enter            下一项 / 保存",
          "  Enter            next field / save"));
    add(T("  空格             切换开关 / 选项", "  Space            toggle / cycle"));
    add(T("  Ctrl-S           保存", "  Ctrl-S           save"));
    add(T("  Esc              返回扩展管理", "  Esc              back to extensions"));
  } else if (mode_ == Mode::ExtensionLogin) {
    section(T("[扩展登录]", "[Extension sign-in]"));
    add(T("  Tab / ↑↓         切换用户名 / 密码",
          "  Tab / ↑↓         switch username / password"));
    add(T("  Enter            登录", "  Enter            sign in"));
    add(T("  Esc              返回扩展管理", "  Esc              back to extensions"));
  } else if (mode_ == Mode::Notifications) {
    section(T("[通知]", "[Notifications]"));
    add(T("  ↑↓ / j k         滚动", "  ↑↓ / j k         scroll"));
    add(T("  c                清空", "  c                clear"));
    add(T("  Esc / q          返回设置", "  Esc / q          back to settings"));
  } else if (mode_ == Mode::TopBarSettings) {
    section(T("[顶栏设置]", "[Top bar settings]"));
    add(T("  ↑↓ / j k         选择元素", "  ↑↓ / j k         select an entry"));
    add(T("  Space / v        显示 / 隐藏", "  Space / v        show / hide"));
    add(T("  c                收进 / 移出已折叠",
          "  c                collapse / expand"));
    add(T("  J / K            下移 / 上移", "  J / K            move down / up"));
    add(T("  Esc              返回设置", "  Esc              back to settings"));
  } else if (mode_ == Mode::LoginMenu) {
    section(T("[登录]", "[Sign-in]"));
    add(T("  ↑↓ / j k         选择账号", "  ↑↓ / j k         select account"));
    add(T("  Enter            登录 / 查看状态",
          "  Enter            sign in / show status"));
    add(T("  O                退出论坛登录",
          "  O                sign out of the forum"));
    add(T("  Esc / q          关闭", "  Esc / q          close"));
  } else if (mode_ == Mode::Login) {
    section(T("[设备码登录]", "[Device-code sign-in]"));
    add(T("  Esc              取消登录", "  Esc              cancel sign-in"));
  } else if (mode_ == Mode::PasswordLogin) {
    section(T("[密码登录]", "[Password sign-in]"));
    add(T("  Tab / ↑↓         切换用户名 / 密码 / 保存令牌",
          "  Tab / ↑↓         switch username / password / save token"));
    add(T("  Space / Enter    勾选“保存个人令牌”",
          "  Space / Enter    toggle \"save personal token\""));
    add(T("  Enter            登录 / 提交验证码 / 确认身份",
          "  Enter            sign in / submit code / confirm"));
    add(T("  y                会话过期后自动续期（保存令牌）",
          "  y                save a token to outlive the session"));
    add(T("  输入             编辑", "  type             edit"));
    add(T("  Esc              返回登录菜单 / 只保留会话",
          "  Esc              back / keep the session only"));
  } else if (mode_ == Mode::ForumLogin) {
    section(T("[论坛登录]", "[Forum sign-in]"));
    add(T("  Tab / ↑↓         切换用户名 / 密码",
          "  Tab / ↑↓         switch username / password"));
    add(T("  Enter            登录", "  Enter            sign in"));
    add(T("  输入             编辑", "  type             edit"));
    add(T("  Esc              返回登录菜单", "  Esc              back to sign-in"));
  } else if (tab_ == Tab::Extensions) {
    section(T("[扩展页面]", "[Extension pages]"));
    add(T("  ↑↓ / j k         选择 / 滚动",
          "  ↑↓ / j k         select / scroll"));
    add(T("  Enter            打开页面或条目",
          "  Enter            open a page or item"));
    add(T("  e / n            填写扩展提供的表单",
          "  e / n            fill in the extension's form"));
    add(T("  m                加载下一页", "  m                load the next page"));
    add(T("  /                输入搜索词（页面有输入框时）",
          "  /                edit the query (when the page has an input)"));
    add(T("  o                在浏览器打开链接",
          "  o                open the link in a browser"));
    add(T("  i                导入联系人的 PGP 公钥",
          "  i                import a contact's PGP key"));
    add(T("  r                刷新", "  r                refresh"));
    add(T("  Esc / q          返回上一级", "  Esc / q          go back"));
    add(T("  L / O            登录 / 退出论坛账号",
          "  L / O            sign in / out of the forum"));
  } else if (tab_ == Tab::Me) {
    section(T("[我的]", "[Me]"));
    add(T("  ↑↓ / j k         滚动", "  ↑↓ / j k         scroll"));
    add(T("  PgUp / PgDn      翻页", "  PgUp / PgDn      page"));
    add(T("  x                渲染 / 底层数据",
          "  x                rendered / raw data"));
    add(T("  r                刷新", "  r                refresh"));
    add(T("  L                登录", "  L                sign in"));
    add(T("  O                登出", "  O                sign out"));
    add(T("  s                设置", "  s                settings"));
  }

  section(T("[帮助]", "[Help]"));
  add(T("  ↑↓ / j k         滚动", "  ↑↓ / j k         scroll"));
  add(T("  PgUp / PgDn      翻页", "  PgUp / PgDn      page"));
  add(T("  Home / End       顶部 / 底部", "  Home / End       top / bottom"));
  add(T("  ? / Esc / q      关闭帮助", "  ? / Esc / q      close help"));

  const int height = std::max(3, screen_.dimy() - 8);
  return vbox({
             hbox({
                 text(T("快捷键", "Shortcuts")) | bold,
                 filler(),
                 text(T("↑↓ 滚动   ? / Esc 关闭",
                        "↑↓ scroll   ? / Esc close")) |
                     dim,
             }),
             separator(),
             ScrollLines(rows, helpScroll_, height),
         }) |
         border;
}

// ---------------------------------------------------------------------------
// Events
// ---------------------------------------------------------------------------

bool App::HandleEvent(Event event) {
  if (event == Event::Custom) {
    worker_.Drain();
    return true;
  }

  // Ctrl-C always quits, even while typing.
  if (event.input() == std::string(1, '\x03')) {
    screen_.Exit();
    return true;
  }

  if (quitConfirm_) {
    if (event == Event::Character('y') || event == Event::Character('Y') ||
        event == Event::Return) {
      screen_.Exit();
      return true;
    }
    if (event == Event::Character('n') || event == Event::Character('N') ||
        event == Event::Escape) {
      quitConfirm_ = false;
      return true;
    }
    return true;
  }

  if (topBarStripOpen_) {
    std::vector<int> collapsed;
    for (int i = 0; i < static_cast<int>(topBar_.size()); ++i) {
      const TopBarEntry& entry = topBar_[static_cast<std::size_t>(i)];
      if (entry.visible && entry.collapsed) collapsed.push_back(i);
    }
    if (collapsed.empty()) {
      topBarStripOpen_ = false;
      return true;
    }
    const int count = static_cast<int>(collapsed.size());
    topBarStripSelected_ = std::clamp(topBarStripSelected_, 0, count - 1);
    if (event == Event::Escape) {
      topBarStripOpen_ = false;
      return true;
    }
    if (event == Event::ArrowLeft || event == Event::Character('h')) {
      topBarStripSelected_ = (topBarStripSelected_ + count - 1) % count;
      return true;
    }
    if (event == Event::ArrowRight || event == Event::Character('l')) {
      topBarStripSelected_ = (topBarStripSelected_ + 1) % count;
      return true;
    }
    if (event == Event::Home) {
      topBarStripSelected_ = 0;
      return true;
    }
    if (event == Event::End) {
      topBarStripSelected_ = count - 1;
      return true;
    }
    if (event == Event::Return || event == Event::Character(' ')) {
      const int index = collapsed[static_cast<std::size_t>(topBarStripSelected_)];
      topBarCollapsedId_ = topBar_[static_cast<std::size_t>(index)].id;
      topBarStripOpen_ = false;
      topBarSelected_ = -1;
      ActivateTopBarItem(index);
      topBarSelected_ = -1;
      return true;
    }
    return true;
  }

  if (mode_ == Mode::SourceReview) {
    return HandleSourceReviewKey(std::move(event));
  }
  if (mode_ == Mode::LoginMenu) {
    return HandleLoginMenuKey(std::move(event));
  }
  if (mode_ == Mode::ForumLogin) {
    return HandleForumLoginKey(std::move(event));
  }
  if (mode_ == Mode::PasswordLogin) {
    return HandlePasswordLoginKey(std::move(event));
  }
  if (mode_ == Mode::Login) {
    if (event == Event::Escape) {
      CancelLogin();
    }
    return true;
  }

  if (mode_ == Mode::Settings) {
    return HandleSettingsMenuKey(std::move(event));
  }
  if (mode_ == Mode::InstanceSettings) {
    return HandleInstanceSettingsKey(std::move(event));
  }
  if (mode_ == Mode::PluginMenu) {
    return HandlePluginMenuKey(std::move(event));
  }
  if (mode_ == Mode::PluginForm) {
    return HandlePluginFormKey(std::move(event));
  }
  if (mode_ == Mode::PluginManager) {
    return HandlePluginManagerKey(std::move(event));
  }
  if (mode_ == Mode::ExtensionSettings) {
    return HandleExtensionSettingsKey(std::move(event));
  }
  if (mode_ == Mode::ExtensionLogin) {
    return HandleExtensionLoginKey(std::move(event));
  }
  if (mode_ == Mode::ShortcutSettings) {
    return HandleShortcutSettingsKey(std::move(event));
  }
  if (mode_ == Mode::Notifications) {
    return HandleNotificationsKey(std::move(event));
  }
  if (mode_ == Mode::TopBarSettings) {
    return HandleTopBarSettingsKey(std::move(event));
  }
  if (mode_ == Mode::UnifiedPushPrompt) {
    return HandleUnifiedPushPromptKey(std::move(event));
  }
  if (mode_ == Mode::UnifiedPushSettings) {
    return HandleUnifiedPushSettingsKey(std::move(event));
  }

  if (help_) {
    if (event == Event::Escape || event == Event::Character('?')) {
      help_ = false;
    } else if (event == Event::Character('q')) {
      help_ = false;
    } else if (event == Event::ArrowUp || event == Event::Character('k')) {
      if (helpScroll_ > 0) --helpScroll_;
    } else if (event == Event::ArrowDown || event == Event::Character('j')) {
      ++helpScroll_;
    } else if (event == Event::PageUp) {
      helpScroll_ = std::max(0, helpScroll_ - 10);
    } else if (event == Event::PageDown) {
      helpScroll_ += 10;
    } else if (event == Event::Home) {
      helpScroll_ = 0;
    } else if (event == Event::End) {
      helpScroll_ = 1 << 30;
    }
    return true;
  }

  // User-bound global shortcuts. Ctrl+letter / F-keys do not collide with
  // ordinary typing; anything the extension claims first is left alone.
  if (const auto key = ShortcutKeyFromEvent(event)) {
    for (const ShortcutBinding& binding : cfg_.shortcuts) {
      if (binding.key != *key) continue;
      RunGlobalShortcut(binding.id);
      return true;
    }
  }

  // Tab / Shift-Tab change the top bar page directly. The top bar is the only
  // navigation level, so there is no separate focus step. An open extension
  // form keeps Tab for moving between its fields.
  if (event == Event::Tab || event == Event::TabReverse) {
    const bool form_owns_tab =
        tab_ == Tab::Extensions && extensions_.HasActiveForm();
    if (!form_owns_tab &&
        CycleTopBarPage(event == Event::TabReverse ? -1 : 1)) {
      return true;
    }
  }

  // Extensions own their keys first: typing in a search box must not trigger
  // the global shortcuts. Unhandled keys fall through to the shell.
  if (tab_ == Tab::Extensions) {
    if (extensions_.HandleEvent(event)) return true;
  }

  // Global keys.
  if (event == Event::Character('q')) {
    quitConfirm_ = true;
    return true;
  }
  if (event == Event::Character('?')) {
    help_ = true;
    helpScroll_ = 0;
    return true;
  }
  if (event == Event::Character('l')) {
    CycleLanguage();
    return true;
  }
  if (event == Event::Character('r')) {
    RefreshCurrent();
    return true;
  }
  if (event == Event::Character('s')) {
    OpenSettings();
    return true;
  }
  if (event == Event::Character('P')) {
    OpenPlugins();
    return true;
  }
  if (event == Event::Character('L')) {
    OpenLoginMenu();
    return true;
  }
  if (event == Event::Character('O')) {
    if (LoggedIn()) {
      Logout();
    } else if (ForumLoggedIn()) {
      LogoutForum();
    } else {
      SetStatus(T("未登录", "Not signed in"));
    }
    return true;
  }
  if (event == Event::Character('1')) {
    SwitchTab(Tab::Extensions);
    return true;
  }
  if (event == Event::Character('2')) {
    SwitchTab(Tab::Me);
    return true;
  }

  if (mode_ == Mode::Browse) {
    if (event == Event::ArrowLeft) {
      topBarFocused_ = true;
      MoveTopBarSelection(-1);
      return true;
    }
    if (event == Event::ArrowRight) {
      topBarFocused_ = true;
      MoveTopBarSelection(1);
      return true;
    }
    if (topBarFocused_) {
      if (event == Event::Return || event == Event::Character(' ')) {
        ActivateTopBarItem(topBarSelected_);
        return true;
      }
      if (event == Event::Escape) {
        topBarFocused_ = false;
        return true;
      }
      // Any other key returns focus to the content; otherwise Enter would
      // keep activating a top bar entry the user is no longer looking at.
      topBarFocused_ = false;
    }
  }

  if (tab_ == Tab::Me) {
    if (event == Event::ArrowUp || event == Event::Character('k')) {
      if (meScroll_ > 0) --meScroll_;
      return true;
    }
    if (event == Event::ArrowDown || event == Event::Character('j')) {
      ++meScroll_;
      return true;
    }
    if (event == Event::PageUp) {
      meScroll_ = std::max(0, meScroll_ - 10);
      return true;
    }
    if (event == Event::PageDown) {
      meScroll_ += 10;
      return true;
    }
    if (event == Event::Character('x')) {
      meRaw_ = !meRaw_;
      meScroll_ = 0;
      SetStatus(meRaw_ ? T("底层数据: 开", "Raw data: on")
                       : T("底层数据: 关", "Raw data: off"));
      return true;
    }
    return true;
  }

  return false;
}

std::string& App::SettingsField() {
  switch (settings_.field) {
    case 1:
      return settings_.main;
    case 2:
      return settings_.status;
    case 3:
      return settings_.forum;
    default:
      return settings_.sync;
  }
}

bool App::HandleSettingsMenuKey(Event event) {
  if (event == Event::Escape || event == Event::Character('q')) {
    mode_ = Mode::Browse;
    status_.clear();
    EnsureVisibleTab();
    return true;
  }
  if (event == Event::ArrowUp || event == Event::Character('k') ||
      event == Event::ArrowDown || event == Event::Character('j')) {
#ifdef __linux__
    constexpr int kSettingsItems = 8;
#else
    constexpr int kSettingsItems = 7;
#endif
    settings_.selected = (settings_.selected + 1) % kSettingsItems;
    return true;
  }
  if (event == Event::Return || event == Event::Character(' ')) {
    if (settings_.selected == 0) {
      OpenInstanceSettings();
    } else if (settings_.selected == 1) {
      cfg_.showRawDetails = !cfg_.showRawDetails;
      SaveConfig();
      settings_.message =
          T("详情显示底层数据: ", "Show raw data in details: ") +
          (cfg_.showRawDetails ? T("开", "On") : T("关", "Off"));
    } else if (settings_.selected == 2) {
      CycleUiLanguage();
    } else if (settings_.selected == 3) {
      OpenTopBarSettings();
    } else if (settings_.selected == 4) {
      OpenPluginManager();
    } else if (settings_.selected == 5) {
      OpenNotifications();
    } else if (settings_.selected == 6) {
      OpenShortcutSettings();
#ifdef __linux__
    } else if (settings_.selected == 7) {
      OpenUnifiedPushSettings();
#endif
    }
    return true;
  }
  return true;
}

bool App::HandleInstanceSettingsKey(Event event) {
  if (event == Event::Escape) {
    mode_ = Mode::Settings;
    return true;
  }

  if (event == Event::Tab || event == Event::ArrowDown) {
    settings_.field = (settings_.field + 1) % 4;
    settings_.cursor = SettingsField().size();
    return true;
  }
  if (event == Event::TabReverse || event == Event::ArrowUp) {
    settings_.field = (settings_.field + 3) % 4;
    settings_.cursor = SettingsField().size();
    return true;
  }

  std::string& field = SettingsField();

  if (event == Event::Home) {
    settings_.cursor = 0;
    return true;
  }
  if (event == Event::End) {
    settings_.cursor = field.size();
    return true;
  }
  if (event == Event::ArrowLeft) {
    settings_.cursor = Utf8Prev(field, settings_.cursor);
    return true;
  }
  if (event == Event::ArrowRight) {
    settings_.cursor = Utf8Next(field, settings_.cursor);
    return true;
  }
  if (event == Event::Backspace) {
    if (settings_.cursor > 0) {
      const std::size_t previous = Utf8Prev(field, settings_.cursor);
      field.erase(previous, settings_.cursor - previous);
      settings_.cursor = previous;
    }
    return true;
  }
  if (event == Event::Delete) {
    if (settings_.cursor < field.size()) {
      const std::size_t next = Utf8Next(field, settings_.cursor);
      field.erase(settings_.cursor, next - settings_.cursor);
    }
    return true;
  }

  if (event == Event::Return || event.input() == std::string(1, '\x13')) {
    SaveSettings();
    return true;
  }
  if (event == Event::F5 || event.input() == std::string(1, '\x12')) {
    SyncNow();
    return true;
  }

  if (event.is_character()) {
    const std::string character = event.character();
    if (character.size() == 1 &&
        static_cast<unsigned char>(character[0]) >= 32 &&
        character[0] != 127) {
      field.insert(settings_.cursor, character);
      settings_.cursor += character.size();
      return true;
    }
  }
  return true;
}


void App::RebuildTopBar() {
  std::string selected_id;
  const bool was_collapse = topBarSelected_ == -1;
  if (topBarSelected_ >= 0 &&
      topBarSelected_ < static_cast<int>(topBar_.size())) {
    selected_id = topBar_[topBarSelected_].id;
  }

  struct PageDef {
    const char* id;
    Tab tab;
  };
  static const PageDef kPages[] = {
      {"extensions", Tab::Extensions},
      {"me", Tab::Me},
  };

  std::vector<TopBarSpec> specs;
  std::vector<TopBarEntry> entries;
  auto add = [&](TopBarEntry entry, bool default_visible,
                 bool default_collapsed) {
    specs.push_back({entry.id, default_visible, default_collapsed});
    entries.push_back(std::move(entry));
  };

  for (const PageDef& def : kPages) {
    TopBarEntry entry;
    entry.id = std::string("page:") + def.id;
    entry.title = def.tab == Tab::Extensions ? T("扩展", "Extensions")
                                             : T("我的", "Me");
    entry.kind = TopBarEntry::Kind::Page;
    entry.page = def.tab;
    add(std::move(entry), true, false);
  }

  for (int i = 0; i < static_cast<int>(pluginActions_.size()); ++i) {
    const PluginAction& action = pluginActions_[static_cast<std::size_t>(i)];
    if (!PluginScopesAllow(action, cfg_.token.scopes)) continue;
    TopBarEntry entry;
    entry.id = "plugin:" + action.pluginId + ":" + action.id;
    entry.title = action.title.empty() ? action.id : action.title;
    entry.subtitle = action.pluginId;
    for (const PluginInfo& info : plugins_.Plugins()) {
      if (info.id == action.pluginId) {
        entry.subtitle = info.name;
        break;
      }
    }
    entry.kind = TopBarEntry::Kind::PluginAction;
    entry.action = i;
    // Plugin actions stay out of the way until the user pins them.
    add(std::move(entry), false, true);
  }

  // Shortcuts declared by extensions through topbar_json(). A "page" entry
  // opens one of the extension tabs; an "action" entry runs a one-shot
  // action, exactly like the entries above.
  for (const PluginTopbarEntry& shortcut : plugins_.Topbar()) {
    TopBarEntry entry;
    entry.id = shortcut.id;
    entry.title = LocalizedPluginLabel(shortcut.title, lang_);
    if (entry.title.empty()) entry.title = shortcut.id;
    entry.subtitle = shortcut.pluginId;
    for (const PluginInfo& info : plugins_.Plugins()) {
      if (info.id == shortcut.pluginId) {
        entry.subtitle = info.name;
        break;
      }
    }
    if (shortcut.kind == "page") {
      entry.kind = TopBarEntry::Kind::PluginPage;
      entry.extensionPlugin = shortcut.pluginId;
      entry.extensionPage = shortcut.target;
      add(std::move(entry), shortcut.visible, shortcut.collapsed);
      continue;
    }
    const auto it = std::find_if(
        pluginActions_.begin(), pluginActions_.end(),
        [&](const PluginAction& action) {
          return action.pluginId == shortcut.pluginId &&
                 action.id == shortcut.target;
        });
    if (it == pluginActions_.end()) continue;
    if (!PluginScopesAllow(*it, cfg_.token.scopes)) continue;
    entry.kind = TopBarEntry::Kind::PluginAction;
    entry.action = static_cast<int>(std::distance(pluginActions_.begin(), it));
    add(std::move(entry), shortcut.visible, shortcut.collapsed);
  }

  const std::vector<TopBarState> states =
      MergeTopBarStates(specs, cfg_.topBar);
  topBar_.clear();
  for (const TopBarState& state : states) {
    const auto it = std::find_if(
        entries.begin(), entries.end(),
        [&](const TopBarEntry& entry) { return entry.id == state.id; });
    if (it == entries.end()) continue;
    TopBarEntry entry = *it;
    entry.visible = state.visible;
    entry.collapsed = state.collapsed;
    topBar_.push_back(std::move(entry));
  }

  int selection = -1;
  if (!selected_id.empty()) {
    for (int i = 0; i < static_cast<int>(topBar_.size()); ++i) {
      if (topBar_[i].id == selected_id) {
        selection = i;
        break;
      }
    }
  }

  const std::vector<int> bar = TopBarBarItems();
  const bool has_collapsed =
      std::find(bar.begin(), bar.end(), -1) != bar.end();
  if (selection < 0 && !(was_collapse && has_collapsed)) {
    for (int i = 0; i < static_cast<int>(topBar_.size()); ++i) {
      if (topBar_[i].kind == TopBarEntry::Kind::Page &&
          topBar_[i].page == tab_) {
        selection = i;
        break;
      }
    }
  }
  if (selection < 0 && !(was_collapse && has_collapsed)) {
    selection = bar.empty() ? 0 : bar.front();
  }
  topBarSelected_ = (was_collapse && has_collapsed) ? -1 : selection;

  bool collapse_id_valid = false;
  for (const TopBarEntry& entry : topBar_) {
    if (entry.id == topBarCollapsedId_ && entry.visible &&
        entry.collapsed) {
      collapse_id_valid = true;
      break;
    }
  }
  if (!collapse_id_valid) topBarCollapsedId_.clear();
  if (topBarCollapsedId_.empty()) {
    for (const TopBarEntry& entry : topBar_) {
      if (entry.kind == TopBarEntry::Kind::Page && entry.page == tab_ &&
          entry.visible && entry.collapsed) {
        topBarCollapsedId_ = entry.id;
        break;
      }
    }
  }

  int collapsed_count = 0;
  for (const TopBarEntry& entry : topBar_) {
    if (entry.visible && entry.collapsed) ++collapsed_count;
  }
  if (collapsed_count == 0) {
    topBarStripOpen_ = false;
    topBarStripSelected_ = 0;
  } else {
    topBarStripSelected_ =
        std::clamp(topBarStripSelected_, 0, collapsed_count - 1);
  }
}

std::vector<int> App::TopBarBarItems() const {
  std::vector<int> items;
  bool has_collapsed = false;
  for (int i = 0; i < static_cast<int>(topBar_.size()); ++i) {
    const TopBarEntry& entry = topBar_[static_cast<std::size_t>(i)];
    if (!entry.visible) continue;
    if (entry.collapsed) {
      has_collapsed = true;
    } else {
      items.push_back(i);
    }
  }
  if (has_collapsed) items.push_back(-1);
  return items;
}

std::string App::TopBarCollapseLabel() const {
  for (const TopBarEntry& entry : topBar_) {
    if (entry.id == topBarCollapsedId_ && entry.visible &&
        entry.collapsed) {
      return entry.title;
    }
  }
  return T("已折叠", "Collapsed");
}

void App::MoveTopBarSelection(int delta) {
  const std::vector<int> items = TopBarBarItems();
  if (items.empty()) return;
  const auto it = std::find(items.begin(), items.end(), topBarSelected_);
  int position = it == items.end()
                     ? 0
                     : static_cast<int>(std::distance(items.begin(), it));
  const int count = static_cast<int>(items.size());
  position = (position + delta + count) % count;
  topBarSelected_ = items[static_cast<std::size_t>(position)];
}

bool App::CycleTopBarPage(int delta) {
  std::vector<int> pages;
  for (int i = 0; i < static_cast<int>(topBar_.size()); ++i) {
    const TopBarEntry& entry = topBar_[static_cast<std::size_t>(i)];
    if (!entry.visible) continue;
    if (entry.kind == TopBarEntry::Kind::Page ||
        entry.kind == TopBarEntry::Kind::PluginPage) {
      pages.push_back(i);
    }
  }
  if (pages.empty()) return false;

  // Start from the focused selection when it is a page. Otherwise (the focus
  // is on an action or nothing is focused) fall back to the built-in page
  // currently shown.
  auto position = std::find(pages.begin(), pages.end(), topBarSelected_);
  if (position == pages.end()) {
    for (const int index : pages) {
      const TopBarEntry& entry = topBar_[static_cast<std::size_t>(index)];
      if (entry.kind == TopBarEntry::Kind::Page && entry.page == tab_) {
        position = std::find(pages.begin(), pages.end(), index);
        break;
      }
    }
  }

  const int count = static_cast<int>(pages.size());
  int pos = position == pages.end()
                ? (delta > 0 ? -1 : 0)
                : static_cast<int>(std::distance(pages.begin(), position));
  pos = (pos + delta + count) % count;
  const int index = pages[static_cast<std::size_t>(pos)];
  topBarSelected_ = index;
  ActivateTopBarItem(index);
  return true;
}

void App::ActivateTopBarItem(int index) {
  topBarFocused_ = false;
  if (index == -1) {
    int collapsed_count = 0;
    int selected = 0;
    for (int i = 0; i < static_cast<int>(topBar_.size()); ++i) {
      const TopBarEntry& entry = topBar_[static_cast<std::size_t>(i)];
      if (!entry.visible || !entry.collapsed) continue;
      if (entry.id == topBarCollapsedId_) selected = collapsed_count;
      ++collapsed_count;
    }
    if (collapsed_count == 0) return;
    topBarStripSelected_ = selected;
    topBarStripOpen_ = true;
    return;
  }
  if (index < 0 || index >= static_cast<int>(topBar_.size())) return;
  TopBarEntry& entry = topBar_[static_cast<std::size_t>(index)];
  if (entry.kind == TopBarEntry::Kind::Page) {
    SwitchTab(entry.page);
    topBarSelected_ = index;
    return;
  }
  if (entry.kind == TopBarEntry::Kind::PluginPage) {
    SwitchTab(Tab::Extensions);
    extensions_.OpenPage(entry.extensionPlugin, entry.extensionPage);
    topBarSelected_ = index;
    return;
  }
  if (entry.action >= 0 &&
      entry.action < static_cast<int>(pluginActions_.size())) {
    OpenPluginActionFromTopBar(entry.action);
  }
}

void App::OpenPluginActionFromTopBar(int index) {
  OpenPluginAction(index);
  pluginForm_.from_topbar = true;
}

void App::SaveTopBarPrefs() {
  std::vector<TopBarState> states;
  states.reserve(topBar_.size());
  for (const TopBarEntry& entry : topBar_) {
    states.push_back({entry.id, entry.visible, entry.collapsed});
  }
  cfg_.topBar = TopBarPrefsFromStates(states);
  SaveConfig();
}

void App::EnsureVisibleTab() {
  bool hidden = false;
  for (const TopBarEntry& entry : topBar_) {
    if (entry.kind == TopBarEntry::Kind::Page && entry.page == tab_) {
      hidden = !entry.visible;
      break;
    }
  }
  if (!hidden) return;
  for (const TopBarEntry& entry : topBar_) {
    if (entry.kind == TopBarEntry::Kind::Page && entry.visible) {
      SwitchTab(entry.page);
      return;
    }
  }
}

void App::OpenTopBarSettings() {
  RebuildTopBar();
  topBarSettings_ = TopBarSettingsState{};
  if (!topBar_.empty()) {
    int selected = 0;
    for (int i = 0; i < static_cast<int>(topBar_.size()); ++i) {
      if (topBar_[i].kind == TopBarEntry::Kind::Page &&
          topBar_[i].page == tab_) {
        selected = i;
        break;
      }
    }
    topBarSettings_.selected = selected;
  }
  mode_ = Mode::TopBarSettings;
  status_.clear();
}

void App::OpenPlugins() {
  RefreshVisiblePluginActions();
  pluginMenu_ = PluginMenuState{};
  mode_ = Mode::PluginMenu;
  status_.clear();
}

void App::OpenPluginManager() {
  pluginManager_ = PluginManagerState{};
  mode_ = Mode::PluginManager;
  status_.clear();
}

void App::OpenShortcutSettings() {
  shortcutSettings_ = ShortcutSettingsState{};
  mode_ = Mode::ShortcutSettings;
  status_.clear();
}

void App::RunGlobalShortcut(const std::string& shortcutId) {
  SetStatus(T("执行快捷键…", "Running shortcut…"));
  worker_.Submit([this, shortcutId] {
    nlohmann::json result;
    std::string error;
    const bool ok = plugins_.RunShortcut(shortcutId, nlohmann::json::object(),
                                         result, error);
    worker_.Post([this, ok, shortcutId, result, error] {
      if (!ok) {
        SetStatus(error);
        return;
      }
      const std::string page = result.value("page", std::string{});
      const std::string item = result.value("item", std::string{});
      if (!page.empty()) {
        const std::string prefix = "shortcut:";
        std::string rest = shortcutId.rfind(prefix, 0) == 0
                               ? shortcutId.substr(prefix.size())
                               : std::string{};
        const std::size_t colon = rest.find(':');
        const std::string pluginId =
            colon == std::string::npos ? std::string{} : rest.substr(0, colon);
        SwitchTab(Tab::Extensions);
        extensions_.OpenPage(pluginId, page, item);
      }
      const std::string message = result.value("message", std::string{});
      if (!message.empty()) {
        SetStatus(message);
      } else if (page.empty()) {
        SetStatus(T("完成", "Done"));
      }
    });
  });
}

void App::OpenExtensionSettings(const std::string& pluginId) {
  const PluginSettingsSchema* schema = nullptr;
  for (const PluginSettingsSchema& candidate : plugins_.SettingSchemas()) {
    if (candidate.pluginId == pluginId) {
      schema = &candidate;
      break;
    }
  }
  if (schema == nullptr || schema->fields.empty()) {
    pluginManager_.message =
        T("这个扩展没有设置项", "This extension has no settings");
    return;
  }
  extensionSettings_ = ExtensionSettingsState{};
  extensionSettings_.pluginId = pluginId;
  extensionSettings_.fields = schema->fields;
  const nlohmann::json stored = plugins_.Settings(pluginId);
  const nlohmann::json values =
      stored.contains("values") && stored.at("values").is_object()
          ? stored.at("values")
          : nlohmann::json::object();
  for (const PluginSettingField& field : schema->fields) {
    std::string value = field.default_value;
    if (values.contains(field.key)) {
      const nlohmann::json& raw = values.at(field.key);
      if (raw.is_string()) {
        value = raw.get<std::string>();
      } else if (raw.is_boolean()) {
        value = raw.get<bool>() ? "true" : "false";
      } else if (raw.is_number_integer()) {
        value = std::to_string(raw.get<long long>());
      } else if (raw.is_number()) {
        value = std::to_string(raw.get<double>());
      }
    }
    extensionSettings_.values.push_back(value);
    extensionSettings_.cursors.push_back(value.size());
  }
  mode_ = Mode::ExtensionSettings;
  status_.clear();
}

void App::SaveExtensionSettings() {
  nlohmann::json values = nlohmann::json::object();
  for (std::size_t i = 0; i < extensionSettings_.fields.size(); ++i) {
    const PluginSettingField& field = extensionSettings_.fields[i];
    const std::string& raw = extensionSettings_.values[i];
    if (field.type == "bool") {
      values[field.key] = raw == "true";
    } else if (field.type == "number") {
      try {
        values[field.key] = std::stoll(raw);
      } catch (const std::exception&) {
        values[field.key] = raw;
      }
    } else {
      values[field.key] = raw;
    }
  }
  extensionSettings_.busy = true;
  extensionSettings_.message.clear();
  const std::string pluginId = extensionSettings_.pluginId;
  const int generation = ++extensionSettings_.generation;
  worker_.Submit([this, pluginId, values, generation] {
    std::string error;
    const bool ok = plugins_.SaveSettings(pluginId, values, error);
    worker_.Post([this, ok, error, generation] {
      if (generation != extensionSettings_.generation) return;
      extensionSettings_.busy = false;
      extensionSettings_.message =
          ok ? T("设置已保存", "Settings saved") : error;
      if (ok) {
        extensions_.ResetPages();
        if (tab_ == Tab::Extensions) extensions_.Activate();
      }
    });
  });
}

void App::OpenExtensionLogin(const std::string& pluginId) {
  const nlohmann::json status = plugins_.AuthStatus(pluginId);
  const std::string service = status.value("service", std::string{});
  if (service.empty() || service == "none") {
    pluginManager_.message =
        T("这个扩展不使用登录", "This extension does not use sign-in");
    return;
  }
  extensionLogin_ = ExtensionLoginState{};
  extensionLogin_.pluginId = pluginId;
  mode_ = Mode::ExtensionLogin;
  status_.clear();
}

void App::SubmitExtensionLogin() {
  if (extensionLogin_.busy) return;
  extensionLogin_.busy = true;
  extensionLogin_.message = T("正在登录…", "Signing in…");
  const std::string pluginId = extensionLogin_.pluginId;
  const nlohmann::json credentials = {
      {"username", extensionLogin_.username},
      {"password", extensionLogin_.password},
  };
  const int generation = ++extensionLogin_.generation;
  worker_.Submit([this, pluginId, credentials, generation] {
    const nlohmann::json result = plugins_.AuthLogin(pluginId, credentials);
    worker_.Post([this, result, generation] {
      if (generation != extensionLogin_.generation) return;
      extensionLogin_.busy = false;
      if (result.value("ok", false)) {
        ApplyPluginForumLogin(result);
        pluginManager_.message = T("已登录", "Signed in");
        mode_ = Mode::PluginManager;
        return;
      }
      const nlohmann::json error =
          result.contains("error") && result.at("error").is_object()
              ? result.at("error")
              : nlohmann::json::object();
      extensionLogin_.message =
          error.value("message", T("登录失败", "Sign-in failed"));
    });
  });
}

Element App::ExtensionSettingsView() {
  std::string name = extensionSettings_.pluginId;
  for (const PluginInfo& info : plugins_.Plugins()) {
    if (info.id == extensionSettings_.pluginId) {
      name = info.name.empty() ? info.id : info.name;
      break;
    }
  }
  Elements lines;
  lines.push_back(text(T("扩展设置: ", "Extension settings: ") + name) | bold);
  lines.push_back(separator());

  for (int i = 0; i < static_cast<int>(extensionSettings_.fields.size()); ++i) {
    const PluginSettingField& field =
        extensionSettings_.fields[static_cast<std::size_t>(i)];
    const bool active = extensionSettings_.field == i && !extensionSettings_.busy;
    std::string label = LocalizedPluginLabel(field.label, lang_);
    if (label.empty()) label = field.key;
    const std::string& value =
        extensionSettings_.values[static_cast<std::size_t>(i)];

    Elements row;
    row.push_back(text(active ? "▶ " : "  ") |
                  color(active ? Color::Cyan : Color::GrayDark));
    row.push_back(text(label + (field.required ? " *" : "")) | bold);
    row.push_back(text("  "));
    if (field.type == "bool") {
      row.push_back(text(value == "true" ? T("开", "On") : T("关", "Off")));
    } else if (field.type == "password") {
      std::string masked;
      for (std::size_t k = 0; k < value.size();) {
        char32_t cp = 0;
        const std::size_t n = Utf8Decode(value, k, cp);
        if (n == 0) break;
        masked.push_back('*');
        k += n;
      }
      row.push_back(text(masked));
    } else if (active) {
      const std::size_t cursor =
          std::min(extensionSettings_.cursors[static_cast<std::size_t>(i)],
                   value.size());
      row.push_back(text(value.substr(0, cursor)));
      row.push_back(text("▏") | color(Color::Cyan));
      row.push_back(text(value.substr(cursor)));
    } else {
      row.push_back(text(value.empty() ? T("(空)", "(empty)") : value) |
                    (value.empty() ? dim : nothing));
    }
    if (field.type == "choice" && !field.choices.empty()) {
      row.push_back(text("  [" + std::to_string(field.choices.size()) +
                         "]" ) | dim);
    }
    lines.push_back(hbox(std::move(row)));
  }

  lines.push_back(separator());
  if (!extensionSettings_.message.empty()) {
    lines.push_back(text(extensionSettings_.message) | color(Color::Yellow));
  }
  lines.push_back(
      text(T("↑↓ / Tab 切换   Enter 下一项 / 保存   空格 切换开关 / 选项   "
             "Esc 返回",
             "↑↓ / Tab switch   Enter next / save   Space toggle / cycle   "
             "Esc back")) |
      dim);
  return vbox(std::move(lines)) | border;
}

Element App::ExtensionLoginView() {
  std::string name = extensionLogin_.pluginId;
  for (const PluginInfo& info : plugins_.Plugins()) {
    if (info.id == extensionLogin_.pluginId) {
      name = info.name.empty() ? info.id : info.name;
      break;
    }
  }
  Elements lines;
  lines.push_back(text(T("登录: ", "Sign in: ") + name) | bold);
  lines.push_back(
      text(T("凭据只用于换取令牌，密码不会保存。",
             "The password is used once to obtain a token and is not saved.")) |
      dim);
  lines.push_back(separator());

  auto fieldRow = [&](int index, const std::string& label,
                      const std::string& value, bool password) -> Element {
    const bool active = extensionLogin_.field == index && !extensionLogin_.busy;
    Elements row;
    row.push_back(text(active ? "▶ " : "  ") |
                  color(active ? Color::Cyan : Color::GrayDark));
    row.push_back(text(label) | bold);
    row.push_back(text("  "));
    if (password) {
      std::string masked;
      for (std::size_t k = 0; k < value.size();) {
        char32_t cp = 0;
        const std::size_t n = Utf8Decode(value, k, cp);
        if (n == 0) break;
        masked.push_back('*');
        k += n;
      }
      row.push_back(text(masked));
      if (active) row.push_back(text("▏") | color(Color::Cyan));
    } else if (active) {
      const std::size_t cursor =
          std::min(extensionLogin_.cursor, value.size());
      row.push_back(text(value.substr(0, cursor)));
      row.push_back(text("▏") | color(Color::Cyan));
      row.push_back(text(value.substr(cursor)));
    } else {
      row.push_back(text(value));
    }
    return hbox(std::move(row));
  };

  lines.push_back(fieldRow(0, T("用户名 / 邮箱", "Username / email"),
                           extensionLogin_.username, false));
  lines.push_back(fieldRow(1, T("密码", "Password"), extensionLogin_.password,
                           true));
  lines.push_back(separator());
  if (!extensionLogin_.message.empty()) {
    lines.push_back(text(extensionLogin_.message) | color(Color::Yellow));
  }
  lines.push_back(text(T("Tab / ↑↓ 切换   Enter 登录   Esc 返回",
                         "Tab / ↑↓ switch   Enter sign in   Esc back")) |
                  dim);
  return vbox(std::move(lines)) | border;
}

void App::OpenNotifications() {
  notificationScroll_ = 0;
  mode_ = Mode::Notifications;
  status_.clear();
}

Element App::NotificationsView() {
  const std::vector<PluginNotification> notifications =
      plugins_.Notifications();
  Elements lines;
  lines.push_back(text(T("通知", "Notifications")) | bold);
  lines.push_back(
      text(T("最近 100 条来自扩展的通知；c 清空。",
             "The last 100 notifications from extensions; c clears them.")) |
      dim);
  lines.push_back(separator());

  if (notifications.empty()) {
    lines.push_back(text(T("暂无通知", "No notifications")) | dim);
  }

  const int height = std::max(3, screen_.dimy() - 8);
  std::vector<std::string> rows;
  for (auto it = notifications.rbegin(); it != notifications.rend(); ++it) {
    std::string name = it->pluginId;
    for (const PluginInfo& info : plugins_.Plugins()) {
      if (info.id == it->pluginId) {
        name = info.name.empty() ? info.id : info.name;
        break;
      }
    }
    const std::string level = it->level >= 2 ? T("[错误] ", "[error] ")
                               : it->level == 1 ? T("[警告] ", "[warn] ")
                                                : std::string{};
    rows.push_back(level + name + ": " + it->message);
  }
  lines.push_back(vbox(ScrollLines(rows, notificationScroll_, height)) |
                  flex);
  lines.push_back(separator());
  lines.push_back(text(T("↑↓ 滚动   c 清空   Esc 返回",
                         "↑↓ scroll   c clear   Esc back")) |
                  dim);
  return vbox(std::move(lines)) | border;
}

Element App::ShortcutSettingsView() {
  const std::vector<PluginShortcut> shortcuts = plugins_.Shortcuts();
  Elements lines;
  lines.push_back(text(T("扩展快捷键", "Extension shortcuts")) | bold);
  lines.push_back(
      text(T("扩展只声明用途；按键由你在这里设置（Ctrl+字母 或 F1–F12）。",
             "Extensions only declare what they do; you choose the key here "
             "(Ctrl+letter or F1-F12).")) |
      dim);
  lines.push_back(separator());

  if (shortcuts.empty()) {
    lines.push_back(text(T("没有扩展声明全局快捷键。",
                           "No extension declares a global shortcut.")) |
                    dim);
  }

  for (int i = 0; i < static_cast<int>(shortcuts.size()); ++i) {
    const PluginShortcut& shortcut = shortcuts[static_cast<std::size_t>(i)];
    const bool selected = shortcutSettings_.selected == i;
    std::string pluginName = shortcut.pluginId;
    for (const PluginInfo& info : plugins_.Plugins()) {
      if (info.id == shortcut.pluginId) {
        pluginName = info.name.empty() ? info.id : info.name;
        break;
      }
    }
    std::string title = LocalizedPluginLabel(shortcut.title, lang_);
    if (title.empty()) title = shortcut.entryId;
    std::string description = LocalizedPluginLabel(shortcut.description, lang_);

    std::string key;
    for (const ShortcutBinding& binding : cfg_.shortcuts) {
      if (binding.id == shortcut.id) {
        key = binding.key;
        break;
      }
    }

    Elements row;
    row.push_back(text(selected ? "▶ " : "  ") |
                  color(selected ? Color::Cyan : Color::GrayDark));
    row.push_back(text(pluginName + " / " + title) | bold);
    if (!description.empty()) row.push_back(text("  " + description) | dim);
    row.push_back(filler());
    row.push_back(text(key.empty() ? T("未设置", "not set") : key) |
                  (key.empty() ? dim : color(Color::Green)));
    Element line = hbox(std::move(row));
    if (selected) line = line | inverted;
    lines.push_back(line);
  }

  lines.push_back(separator());
  if (shortcutSettings_.editing) {
    lines.push_back(text(T("按下 Ctrl+字母 或 F1–F12，Esc 取消",
                           "Press Ctrl+letter or F1-F12, Esc cancels")) |
                    color(Color::Yellow));
  }
  if (!shortcutSettings_.message.empty()) {
    lines.push_back(text(shortcutSettings_.message) | color(Color::Yellow));
  }
  lines.push_back(
      text(T("↑↓ 选择   Enter 设置   d 清除   Esc 返回",
             "↑↓ select   Enter set   d clear   Esc back")) |
      dim);
  return vbox(std::move(lines)) | border;
}

Element App::PluginManagerView() {
  const std::vector<PluginEntry> entries = plugins_.Entries();
  Elements lines;
  lines.push_back(text(T("扩展管理", "Extension manager")) | bold);
  lines.push_back(
      text(T("Space 启用 / 停用。停用后不再提供页面、动作和顶栏入口，"
             "设置与登录状态仍然保留。",
             "Space toggles a module. A disabled module contributes no pages, "
             "actions or top bar entries; its settings and sign-in stay.")) |
      dim);
  lines.push_back(separator());

  if (entries.empty()) {
    lines.push_back(text(T("没有安装插件或扩展。",
                           "No plugins or extensions installed.")) |
                    dim);
  }

  const int total = static_cast<int>(entries.size());
  const int height = std::max(2, (screen_.dimy() - 8) / 2);
  const int start = std::clamp(pluginManager_.selected / 2 - height / 2, 0,
                               std::max(0, (total + 1) / 2 - height));
  const int end = std::min(total, start + height);
  for (int i = start; i < end; ++i) {
    const PluginEntry& entry = entries[static_cast<std::size_t>(i)];
    const bool selected = pluginManager_.selected == i;
    const Decorator style = selected ? Decorator(bold) : Decorator(nothing);

    Elements row;
    row.push_back(text(selected ? "▶ " : "  ") |
                  color(selected ? Color::Cyan : Color::GrayDark));
    row.push_back(text(entry.info.name.empty() ? entry.info.id
                                               : entry.info.name) |
                  style);
    if (!entry.info.version.empty()) {
      row.push_back(text(" " + entry.info.version) | dim);
    }
    row.push_back(filler());
    row.push_back(text(entry.enabled ? T("已启用", "Enabled")
                                     : T("已停用", "Disabled")) |
                  (entry.enabled ? color(Color::Green)
                                 : color(Color::GrayDark)));
    Element line = hbox(std::move(row));
    if (selected) line = line | inverted;
    lines.push_back(line);

    std::string detail;
    if (entry.serverKind == "host") {
      detail = T("服务器: 复用 ", "Server: shared ") + entry.serverService;
    } else if (entry.serverKind == "custom") {
      detail = T("服务器: ", "Server: ") +
               (entry.serverUrl.empty() ? T("自定义（未配置）",
                                            "custom (not set)")
                                        : entry.serverUrl);
    } else {
      detail = T("服务器: 不使用", "Server: none");
    }
    detail += " · ";
    detail += T("页面 ", "pages ") + std::to_string(entry.pageCount);
    detail += T("，动作 ", ", actions ") + std::to_string(entry.actionCount);
    detail += T("，设置 ", ", settings ") + std::to_string(entry.settingCount);
    lines.push_back(text("    " + Ellipsize(detail,
                                            std::max(20, screen_.dimx() - 8))) |
                    dim);
  }

  lines.push_back(separator());
  if (!pluginManager_.message.empty()) {
    lines.push_back(text(pluginManager_.message) | color(Color::Yellow));
  }
  if (!pluginManager_.prompt.empty()) {
    const std::string label =
        pluginManager_.prompt == "backup"
            ? T("备份目录: ", "Backup directory: ")
            : T("导入目录: ", "Import directory: ");
    const std::string& value = pluginManager_.buffer;
    const std::size_t cursor = std::min(pluginManager_.cursor, value.size());
    lines.push_back(hbox({
        text(label) | bold,
        text(value.substr(0, cursor)),
        text("▏") | color(Color::Cyan),
        text(value.substr(cursor)),
    }));
    lines.push_back(text(T("Enter 执行   Esc 取消",
                           "Enter run   Esc cancel")) |
                    dim);
  } else if (pluginManager_.confirm == 1) {
    lines.push_back(text(T("清除该扩展的数据？y 确认 / n 取消",
                           "Clear this extension's data? y confirm / n "
                           "cancel")) |
                    color(Color::Yellow));
  } else {
    lines.push_back(
        text(T("↑↓ 选择   Space 启停   Enter 设置   l 登录   e 编辑配置   "
               "c 清空数据   b 备份   i 导入   Esc 返回",
               "↑↓ select   Space toggle   Enter settings   l sign in   "
               "e edit config   c clear data   b backup   i import   Esc back")) |
        dim);
  }
  return vbox(std::move(lines)) | border;
}

void App::RefreshAuthUi() {
  pluginActions_ = plugins_.Actions();
  RefreshVisiblePluginActions();
  RebuildTopBar();
}

void App::ApplyPluginForumLogin(const nlohmann::json& result) {
  if (result.contains("forum") && result.at("forum").is_object()) {
    const nlohmann::json& forum = result.at("forum");
    cfg_.forum.token = forum.value("token", std::string{});
    cfg_.forum.userId = forum.value("userId", std::string{});
    cfg_.forum.username = forum.value("username", std::string{});
    cfg_.forum.displayName = forum.value("displayName", std::string{});
    SaveConfig();
  }
  RefreshAuthUi();
  extensions_.ResetPages();
  if (tab_ == Tab::Extensions) extensions_.Activate();
}

void App::RefreshVisiblePluginActions() {
  visiblePluginActions_.clear();
  for (int i = 0; i < static_cast<int>(pluginActions_.size()); ++i) {
    if (PluginActionAllowed(pluginActions_[i])) {
      visiblePluginActions_.push_back(i);
    }
  }
}

bool App::PluginActionAllowed(const PluginAction& action) const {
  return PluginScopesAllow(action, cfg_.token.scopes);
}

void App::OpenPluginAction(int index) {
  if (index < 0 || index >= static_cast<int>(pluginActions_.size())) return;
  pluginForm_ = PluginFormState{};
  pluginForm_.action = index;
  for (const PluginField& field : pluginActions_[index].fields) {
    pluginForm_.values.push_back(field.initial);
    pluginForm_.cursors.push_back(field.initial.size());
  }
  mode_ = Mode::PluginForm;
  status_.clear();
}

void App::RunPluginAction() {
  if (pluginForm_.busy || pluginForm_.action < 0 ||
      pluginForm_.action >= static_cast<int>(pluginActions_.size())) {
    return;
  }
  const PluginAction action = pluginActions_[pluginForm_.action];

  nlohmann::json input = nlohmann::json::object();
  for (std::size_t i = 0; i < action.fields.size(); ++i) {
    const PluginField& field = action.fields[i];
    const std::string& value = pluginForm_.values[i];
    if (field.required && Trim(value).empty()) {
      pluginForm_.field = static_cast<int>(i);
      pluginForm_.message = T("请填写: ", "Required: ") + field.label;
      return;
    }
    input[field.key] = value;
  }

  pluginForm_.busy = true;
  pluginForm_.message = T("正在执行…", "Running…");
  const int generation = ++pluginForm_.generation;
  const std::string pluginId = action.pluginId;
  const std::string actionId = action.id;

  worker_.Submit([this, pluginId, actionId, input, generation] {
    nlohmann::json result;
    std::string error;
    const bool ok = plugins_.Run(pluginId, actionId, input, result, error);
    worker_.Post([this, generation, ok, result, error] {
      if (generation != pluginForm_.generation) return;
      pluginForm_.busy = false;
      if (!ok) {
        pluginForm_.message = T("执行失败: ", "Failed: ") + error;
        return;
      }
      const std::string message = result.value("message", std::string{});
      const std::string refresh = result.value("refresh", std::string{});
      mode_ = pluginForm_.from_topbar ? Mode::Browse : Mode::PluginMenu;
      SetStatus(message.empty() ? T("完成", "Done") : message);
      ApplyPluginRefresh(refresh);
    });
  });
}

void App::ApplyPluginRefresh(const std::string& target) {
  if (target.empty()) return;
  if (target == "me") {
    me_ = nlohmann::json::object();
    meLoading_ = false;
    if (tab_ == Tab::Me) LoadMe();
    return;
  }
  // "news", "forum" and anything else describe an extension page now.
  extensions_.ResetPages();
  if (tab_ == Tab::Extensions) extensions_.Activate();
}

bool App::HandleExtensionSettingsKey(Event event) {
  const int count = static_cast<int>(extensionSettings_.fields.size());
  if (event == Event::Escape) {
    mode_ = Mode::PluginManager;
    return true;
  }
  if (count == 0) return true;
  extensionSettings_.field =
      std::clamp(extensionSettings_.field, 0, count - 1);
  PluginSettingField& field =
      extensionSettings_.fields[static_cast<std::size_t>(
          extensionSettings_.field)];
  std::string& value = extensionSettings_.values[static_cast<std::size_t>(
      extensionSettings_.field)];
  std::size_t& cursor = extensionSettings_.cursors[static_cast<std::size_t>(
      extensionSettings_.field)];

  if (event == Event::Tab || event == Event::ArrowDown) {
    extensionSettings_.field = (extensionSettings_.field + 1) % count;
    return true;
  }
  if (event == Event::TabReverse || event == Event::ArrowUp) {
    extensionSettings_.field = (extensionSettings_.field + count - 1) % count;
    return true;
  }
  if (event == Event::Character(' ')) {
    if (field.type == "bool") {
      value = value == "true" ? "false" : "true";
      return true;
    }
    if (field.type == "choice" && !field.choices.empty()) {
      auto it = std::find(field.choices.begin(), field.choices.end(), value);
      if (it == field.choices.end()) {
        value = field.choices.front();
      } else {
        ++it;
        value = it == field.choices.end() ? field.choices.front() : *it;
      }
      return true;
    }
  }
  if (event == Event::Return) {
    if (field.type == "bool" || field.type == "choice") {
      return HandleExtensionSettingsKey(Event::Character(' '));
    }
    if (extensionSettings_.field + 1 < count) {
      ++extensionSettings_.field;
      return true;
    }
    SaveExtensionSettings();
    return true;
  }
  if (!event.input().empty() &&
      static_cast<unsigned char>(event.input()[0]) == 19) {
    SaveExtensionSettings();
    return true;
  }
  if (field.type == "bool" || field.type == "choice") return true;
  if (event == Event::Backspace) {
    if (cursor > 0) {
      std::size_t start = cursor - 1;
      while (start > 0 &&
             (static_cast<unsigned char>(value[start]) & 0xC0) == 0x80) {
        --start;
      }
      value.erase(start, cursor - start);
      cursor = start;
    }
    return true;
  }
  if (event == Event::ArrowLeft) {
    if (cursor > 0) {
      --cursor;
      while (cursor > 0 &&
             (static_cast<unsigned char>(value[cursor]) & 0xC0) == 0x80) {
        --cursor;
      }
    }
    return true;
  }
  if (event == Event::ArrowRight) {
    if (cursor < value.size()) {
      ++cursor;
      while (cursor < value.size() &&
             (static_cast<unsigned char>(value[cursor]) & 0xC0) == 0x80) {
        ++cursor;
      }
    }
    return true;
  }
  if (event.is_character()) {
    const std::string text = event.character();
    value.insert(cursor, text);
    cursor += text.size();
    return true;
  }
  return true;
}

bool App::HandleExtensionLoginKey(Event event) {
  if (event == Event::Escape) {
    mode_ = Mode::PluginManager;
    return true;
  }
  if (extensionLogin_.busy) return true;
  std::string* field = extensionLogin_.field == 0 ? &extensionLogin_.username
                                                  : &extensionLogin_.password;
  if (event == Event::Tab || event == Event::ArrowDown) {
    extensionLogin_.field = (extensionLogin_.field + 1) % 2;
    extensionLogin_.cursor =
        (extensionLogin_.field == 0 ? extensionLogin_.username
                                    : extensionLogin_.password)
            .size();
    return true;
  }
  if (event == Event::TabReverse || event == Event::ArrowUp) {
    extensionLogin_.field = (extensionLogin_.field + 1) % 2;
    extensionLogin_.cursor =
        (extensionLogin_.field == 0 ? extensionLogin_.username
                                    : extensionLogin_.password)
            .size();
    return true;
  }
  if (event == Event::Return) {
    if (extensionLogin_.field == 0) {
      extensionLogin_.field = 1;
      extensionLogin_.cursor = extensionLogin_.password.size();
      return true;
    }
    if (extensionLogin_.username.empty() || extensionLogin_.password.empty()) {
      extensionLogin_.message =
          T("用户名和密码都不能为空", "Username and password are required");
      return true;
    }
    SubmitExtensionLogin();
    return true;
  }
  if (event == Event::Backspace) {
    if (extensionLogin_.cursor > 0) {
      std::size_t start = extensionLogin_.cursor - 1;
      while (start > 0 &&
             (static_cast<unsigned char>((*field)[start]) & 0xC0) == 0x80) {
        --start;
      }
      field->erase(start, extensionLogin_.cursor - start);
      extensionLogin_.cursor = start;
    }
    return true;
  }
  if (event.is_character()) {
    const std::string text = event.character();
    field->insert(extensionLogin_.cursor, text);
    extensionLogin_.cursor += text.size();
    return true;
  }
  return true;
}

bool App::HandleNotificationsKey(Event event) {
  if (event == Event::Escape || event == Event::Character('q')) {
    mode_ = Mode::Settings;
    return true;
  }
  if (event == Event::ArrowUp || event == Event::Character('k')) {
    if (notificationScroll_ > 0) --notificationScroll_;
    return true;
  }
  if (event == Event::ArrowDown || event == Event::Character('j')) {
    ++notificationScroll_;
    return true;
  }
  if (event == Event::Character('c')) {
    plugins_.ClearNotifications();
    notificationScroll_ = 0;
    return true;
  }
  return true;
}

bool App::HandleShortcutSettingsKey(Event event) {
  const std::vector<PluginShortcut> shortcuts = plugins_.Shortcuts();
  const int count = static_cast<int>(shortcuts.size());
  if (count == 0) {
    if (event == Event::Escape || event == Event::Character('q')) {
      mode_ = Mode::Settings;
    }
    return true;
  }
  shortcutSettings_.selected =
      std::clamp(shortcutSettings_.selected, 0, count - 1);
  const PluginShortcut& selected =
      shortcuts[static_cast<std::size_t>(shortcutSettings_.selected)];

  if (event == Event::Escape) {
    if (shortcutSettings_.editing) {
      shortcutSettings_.editing = false;
      shortcutSettings_.message = T("已取消", "Cancelled");
    } else {
      mode_ = Mode::Settings;
    }
    return true;
  }
  if (shortcutSettings_.editing) {
    const auto key = ShortcutKeyFromEvent(event);
    if (!key) {
      shortcutSettings_.message =
          T("只支持 Ctrl+字母 或 F1–F12", "Only Ctrl+letter or F1-F12");
      return true;
    }
    const auto normalized = NormalizeShortcutKey(*key);
    if (!normalized) {
      shortcutSettings_.message = T("按键无效", "Invalid key");
      return true;
    }
    if (ShortcutKeyTaken(cfg_.shortcuts, *normalized, selected.id)) {
      shortcutSettings_.message =
          T("这个按键已被占用", "That key is already bound");
      return true;
    }
    bool replaced = false;
    for (ShortcutBinding& binding : cfg_.shortcuts) {
      if (binding.id != selected.id) continue;
      binding.key = *normalized;
      replaced = true;
      break;
    }
    if (!replaced) {
      cfg_.shortcuts.push_back(ShortcutBinding{selected.id, *normalized});
    }
    SaveConfig();
    shortcutSettings_.editing = false;
    shortcutSettings_.message =
        T("已绑定: ", "Bound: ") + *normalized;
    return true;
  }

  if (event == Event::ArrowUp || event == Event::Character('k')) {
    shortcutSettings_.selected =
        (shortcutSettings_.selected + count - 1) % count;
    return true;
  }
  if (event == Event::ArrowDown || event == Event::Character('j')) {
    shortcutSettings_.selected = (shortcutSettings_.selected + 1) % count;
    return true;
  }
  if (event == Event::Return || event == Event::Character(' ')) {
    shortcutSettings_.editing = true;
    shortcutSettings_.message.clear();
    return true;
  }
  if (event == Event::Character('d') || event == Event::Delete) {
    const auto before = cfg_.shortcuts.size();
    cfg_.shortcuts.erase(
        std::remove_if(cfg_.shortcuts.begin(), cfg_.shortcuts.end(),
                       [&](const ShortcutBinding& binding) {
                         return binding.id == selected.id;
                       }),
        cfg_.shortcuts.end());
    if (cfg_.shortcuts.size() != before) {
      SaveConfig();
      shortcutSettings_.message = T("已清除绑定", "Binding cleared");
    }
    return true;
  }
  return true;
}

bool App::HandlePluginManagerKey(Event event) {
  if (event == Event::Escape || event == Event::Character('q') ||
      event == Event::Character('P')) {
    mode_ = Mode::Settings;
    return true;
  }

  std::vector<PluginEntry> entries = plugins_.Entries();
  if (entries.empty()) return true;
  const int count = static_cast<int>(entries.size());
  pluginManager_.selected = std::clamp(pluginManager_.selected, 0, count - 1);
  PluginEntry& selected = entries[static_cast<std::size_t>(
      pluginManager_.selected)];

  if (!pluginManager_.prompt.empty()) {
    if (event == Event::Escape) {
      pluginManager_.prompt.clear();
      return true;
    }
    if (event == Event::Return) {
      const std::string directory = pluginManager_.buffer;
      std::string error;
      const bool backup = pluginManager_.prompt == "backup";
      pluginManager_.prompt.clear();
      if (directory.empty()) {
        pluginManager_.message = T("目录不能为空", "Directory is empty");
        return true;
      }
      const bool ok =
          backup ? plugin_store::BackupData(selected.info.id, directory, error)
                 : plugin_store::ImportData(selected.info.id, directory,
                                            error);
      pluginManager_.message =
          ok ? (backup ? T("已备份数据", "Data backed up")
                       : T("已导入数据", "Data imported"))
             : error;
      return true;
    }
    if (event == Event::Backspace) {
      const std::size_t end = pluginManager_.cursor;
      if (end > 0 && end <= pluginManager_.buffer.size()) {
        std::size_t start = end - 1;
        while (start > 0 &&
               (static_cast<unsigned char>(pluginManager_.buffer[start]) &
                0xC0) == 0x80) {
          --start;
        }
        pluginManager_.buffer.erase(start, end - start);
        pluginManager_.cursor = start;
      }
      return true;
    }
    if (event.is_character()) {
      const std::string text = event.character();
      pluginManager_.buffer.insert(pluginManager_.cursor, text);
      pluginManager_.cursor += text.size();
      return true;
    }
    return true;
  }

  if (pluginManager_.confirm == 1) {
    if (event == Event::Character('y')) {
      std::string error;
      pluginManager_.confirm = 0;
      pluginManager_.message =
          plugin_store::ClearData(selected.info.id, error)
              ? T("已清空数据", "Data cleared")
              : error;
    } else if (event == Event::Character('n') || event == Event::Escape) {
      pluginManager_.confirm = 0;
    }
    return true;
  }

  if (event == Event::Character('e')) {
    const std::string pluginId = selected.info.id;
    const auto path = WriteTempFile(
        "spark-extension-" + pluginId, plugin_store::ToToml(
                                           plugin_store::Load(pluginId)));
    if (!path) {
      pluginManager_.message = T("无法创建临时文件",
                                 "Could not create a temporary file");
      return true;
    }
    bool edited = false;
    screen_.WithRestoredIO([&] { edited = EditFile(*path); })();
    std::string error;
    const bool ok = edited && plugin_store::ImportToml(pluginId, *path, error);
    std::string message =
        ok ? T("配置已更新", "Configuration updated")
           : (edited ? error : T("已取消", "Cancelled"));
    std::remove(path->c_str());
    pluginManager_.message = message;
    return true;
  }
  if (event == Event::Character('c')) {
    pluginManager_.confirm = 1;
    return true;
  }
  if (event == Event::Character('b') || event == Event::Character('i')) {
    pluginManager_.prompt =
        event == Event::Character('b') ? "backup" : "import";
    pluginManager_.buffer = HomeDir();
    pluginManager_.cursor = pluginManager_.buffer.size();
    return true;
  }

  if (event == Event::ArrowUp || event == Event::Character('k')) {
    pluginManager_.selected = (pluginManager_.selected + count - 1) % count;
    return true;
  }
  if (event == Event::ArrowDown || event == Event::Character('j')) {
    pluginManager_.selected = (pluginManager_.selected + 1) % count;
    return true;
  }
  if (event == Event::Home) {
    pluginManager_.selected = 0;
    return true;
  }
  if (event == Event::End) {
    pluginManager_.selected = count - 1;
    return true;
  }
  if (event == Event::Return) {
    const PluginEntry& entry = entries[static_cast<std::size_t>(
        pluginManager_.selected)];
    OpenExtensionSettings(entry.info.id);
    return true;
  }
  if (event == Event::Character('l')) {
    const PluginEntry& entry = entries[static_cast<std::size_t>(
        pluginManager_.selected)];
    OpenExtensionLogin(entry.info.id);
    return true;
  }
  if (event == Event::Character(' ')) {
    const PluginEntry& entry = entries[static_cast<std::size_t>(
        pluginManager_.selected)];
    const std::string name =
        entry.info.name.empty() ? entry.info.id : entry.info.name;
    const bool enable = !entry.enabled;
    std::string error;
    if (!plugins_.SetEnabled(entry.info.id, enable, error)) {
      pluginManager_.message = error;
      return true;
    }
    pluginManager_.message =
        (enable ? T("已启用 ", "Enabled ") : T("已停用 ", "Disabled ")) + name;
    // The module no longer contributes actions, pages or top bar entries.
    pluginActions_ = plugins_.Actions();
    RefreshVisiblePluginActions();
    RebuildTopBar();
    extensions_.ResetPages();
    if (tab_ == Tab::Extensions) extensions_.Activate();
    // Drop any half-open action form that belonged to the module.
    if (mode_ == Mode::PluginManager) {
      pluginForm_ = PluginFormState{};
    }
    return true;
  }
  return true;
}

bool App::HandlePluginMenuKey(Event event) {
  if (event == Event::Escape || event == Event::Character('q') ||
      event == Event::Character('P')) {
    mode_ = Mode::Browse;
    status_.clear();
    return true;
  }
  if (visiblePluginActions_.empty()) return true;

  const int count = static_cast<int>(visiblePluginActions_.size());
  if (event == Event::ArrowUp || event == Event::Character('k')) {
    pluginMenu_.selected = (pluginMenu_.selected + count - 1) % count;
    return true;
  }
  if (event == Event::ArrowDown || event == Event::Character('j')) {
    pluginMenu_.selected = (pluginMenu_.selected + 1) % count;
    return true;
  }
  if (event == Event::Home) {
    pluginMenu_.selected = 0;
    return true;
  }
  if (event == Event::End) {
    pluginMenu_.selected = count - 1;
    return true;
  }
  if (event == Event::Return || event == Event::Character(' ')) {
    OpenPluginAction(visiblePluginActions_[pluginMenu_.selected]);
    return true;
  }
  return true;
}

bool App::HandlePluginFormKey(Event event) {
  if (event == Event::Escape) {
    mode_ = pluginForm_.from_topbar ? Mode::Browse : Mode::PluginMenu;
    pluginForm_.message.clear();
    return true;
  }
  if (pluginForm_.busy) return true;
  if (pluginForm_.action < 0 ||
      pluginForm_.action >= static_cast<int>(pluginActions_.size())) {
    mode_ = Mode::PluginMenu;
    return true;
  }

  const PluginAction& action = pluginActions_[pluginForm_.action];
  const int count = static_cast<int>(action.fields.size());
  const bool submit = event == Event::F5 ||
                      event.input() == std::string(1, '\x12');
  if (count == 0) {
    if (submit || event == Event::Return || event == Event::Character(' ')) {
      RunPluginAction();
    }
    return true;
  }

  if (event == Event::Tab || event == Event::ArrowDown) {
    pluginForm_.field = (pluginForm_.field + 1) % count;
    return true;
  }
  if (event == Event::TabReverse || event == Event::ArrowUp) {
    pluginForm_.field = (pluginForm_.field + count - 1) % count;
    return true;
  }
  if (event == Event::Return) {
    if (action.fields[pluginForm_.field].type == "multiline") {
      std::string error;
      const auto edited = EditTextDocument(
          pluginForm_.values[pluginForm_.field],
          "spark-plugin-" + action.fields[pluginForm_.field].key, error);
      if (edited) {
        pluginForm_.values[pluginForm_.field] = *edited;
        pluginForm_.cursors[pluginForm_.field] = edited->size();
        pluginForm_.message.clear();
      } else if (!error.empty()) {
        pluginForm_.message = error;
      }
      return true;
    }
    // Text fields: Enter advances; the last field submits. F5 / Ctrl-R runs
    // from anywhere so a multi-line field never needs to be the last one.
    if (pluginForm_.field + 1 < count) {
      ++pluginForm_.field;
    } else {
      RunPluginAction();
    }
    return true;
  }
  if (submit) {
    RunPluginAction();
    return true;
  }

  std::string& value = pluginForm_.values[pluginForm_.field];
  std::size_t& cursor = pluginForm_.cursors[pluginForm_.field];

  if (event == Event::Home) {
    cursor = 0;
    return true;
  }
  if (event == Event::End) {
    cursor = value.size();
    return true;
  }
  if (event == Event::ArrowLeft) {
    cursor = Utf8Prev(value, cursor);
    return true;
  }
  if (event == Event::ArrowRight) {
    cursor = Utf8Next(value, cursor);
    return true;
  }
  if (event == Event::Backspace) {
    if (cursor > 0) {
      const std::size_t previous = Utf8Prev(value, cursor);
      value.erase(previous, cursor - previous);
      cursor = previous;
    }
    return true;
  }
  if (event == Event::Delete) {
    if (cursor < value.size()) {
      const std::size_t next = Utf8Next(value, cursor);
      value.erase(cursor, next - cursor);
    }
    return true;
  }
  if (event.is_character()) {
    const std::string character = event.character();
    if (character.size() == 1 &&
        static_cast<unsigned char>(character[0]) >= 32 &&
        character[0] != 127) {
      value.insert(cursor, character);
      cursor += character.size();
    }
  }
  return true;
}

bool App::HandleTopBarSettingsKey(Event event) {
  if (event == Event::Escape) {
    mode_ = Mode::Settings;
    return true;
  }
  if (topBar_.empty()) return true;

  const int count = static_cast<int>(topBar_.size());
  if (event == Event::ArrowUp || event == Event::Character('k')) {
    topBarSettings_.selected = (topBarSettings_.selected + count - 1) % count;
    return true;
  }
  if (event == Event::ArrowDown || event == Event::Character('j')) {
    topBarSettings_.selected = (topBarSettings_.selected + 1) % count;
    return true;
  }
  if (event == Event::Home) {
    topBarSettings_.selected = 0;
    return true;
  }
  if (event == Event::End) {
    topBarSettings_.selected = count - 1;
    return true;
  }

  TopBarEntry& entry =
      topBar_[static_cast<std::size_t>(topBarSettings_.selected)];
  if (event == Event::Character(' ') || event == Event::Character('v')) {
    entry.visible = !entry.visible;
    if (!entry.visible || !entry.collapsed) {
      if (entry.id == topBarCollapsedId_) topBarCollapsedId_.clear();
    }
    SaveTopBarPrefs();
    topBarSettings_.message = T("已保存", "Saved");
    return true;
  }
  if (event == Event::Character('c')) {
    entry.collapsed = !entry.collapsed;
    if (!entry.collapsed && entry.id == topBarCollapsedId_) {
      topBarCollapsedId_.clear();
    }
    SaveTopBarPrefs();
    topBarSettings_.message = T("已保存", "Saved");
    return true;
  }
  if (event == Event::Character('J') || event == Event::Character('K')) {
    const int direction = event == Event::Character('J') ? 1 : -1;
    const int target = topBarSettings_.selected + direction;
    if (target >= 0 && target < count) {
      std::swap(topBar_[static_cast<std::size_t>(topBarSettings_.selected)],
                topBar_[static_cast<std::size_t>(target)]);
      topBarSettings_.selected = target;
      topBarSelected_ = target;
      SaveTopBarPrefs();
      topBarSettings_.message = T("顺序已保存", "Order saved");
    }
    return true;
  }
  return true;
}

bool App::HandleSourceReviewKey(Event event) {
  if (event == Event::Escape || event == Event::Character('q')) {
    ++sourceReview_.generation;
    sourceReview_.busy = false;
    settings_.sync = cfg_.instance.syncUrl;
    settings_.main = cfg_.instance.mainOverride.value_or("");
    settings_.status = cfg_.instance.statusOverride.value_or("");
    settings_.forum = cfg_.instance.forumOverride.value_or("");
    settings_.cursor = SettingsField().size();
    mode_ = Mode::InstanceSettings;
    settings_.message = T("已取消变更", "Changes cancelled");
    return true;
  }
  if (event == Event::Character('r')) {
    ProbeSourceReview();
    return true;
  }
  if (sourceReview_.busy) return true;
  if (event == Event::Return || event == Event::Character('y') ||
      event == Event::Character('Y')) {
    ApplySourceReview();
    return true;
  }
  return true;
}

bool App::HandleLoginMenuKey(Event event) {
  if (event == Event::Escape || event == Event::Character('q')) {
    mode_ = Mode::Browse;
    status_.clear();
    return true;
  }
  if (event == Event::ArrowUp || event == Event::Character('k') ||
      event == Event::ArrowDown || event == Event::Character('j')) {
    loginMenu_.selected = (loginMenu_.selected + 1) % 3;
    return true;
  }
  if (event == Event::Character('p') && !LoggedIn()) {
    OpenPasswordLogin();
    return true;
  }
  if (event == Event::Character('O')) {
    if (ForumLoggedIn()) {
      LogoutForum();
    } else if (LoggedIn()) {
      Logout();
    } else {
      SetStatus(T("未登录", "Not signed in"));
    }
    return true;
  }
  if (event == Event::Return || event == Event::Character(' ')) {
    if (loginMenu_.selected == 0) {
      if (!LoggedIn()) {
        StartLogin();
      } else {
        SetStatus(T("Spark ORG 已登录；按 O 登出",
                    "Signed in to Spark ORG; press O to sign out"));
      }
    } else if (loginMenu_.selected == 1) {
      if (!ForumLoggedIn()) {
        OpenForumLogin();
      } else {
        SetStatus(T("论坛已登录为 ", "Signed in to the forum as ") +
                  ForumAccountLabel() + T("；按 O 退出", "; press O to sign out"));
      }
    } else if (!LoggedIn()) {
      OpenPasswordLogin();
    } else {
      SetStatus(T("Spark ORG 已登录；按 O 登出",
                  "Signed in to Spark ORG; press O to sign out"));
    }
    return true;
  }
  return true;
}

bool App::HandlePasswordLoginKey(Event event) {
  const auto step = passwordLogin_.step;
  if (event == Event::Escape) {
    if (step == PasswordLoginState::Step::AskToken ||
        step == PasswordLoginState::Step::Sudo) {
      // The session is already stored; Esc just declines the token.
      FinishPasswordLogin();
    } else {
      CancelPasswordLogin();
    }
    return true;
  }
  if (passwordLogin_.busy) return true;

  if (step == PasswordLoginState::Step::AskToken) {
    if (event == Event::Character('y') || event == Event::Character('Y')) {
      StartSudoForToken(++passwordLoginGeneration_);
      return true;
    }
    if (event == Event::Return) {
      FinishPasswordLogin();
      return true;
    }
    return true;
  }

  std::string* active = nullptr;
  std::size_t* cursor = nullptr;

  if (step == PasswordLoginState::Step::Sudo) {
    passwordLogin_.field = 3;
    active = passwordLogin_.sudo_use_password ? &passwordLogin_.sudo_password
                                              : &passwordLogin_.sudo_code;
    cursor = &passwordLogin_.cursors[3];
    if (event == Event::Return) {
      SubmitSudoForToken();
      return true;
    }
  } else if (step == PasswordLoginState::Step::TwoFactor) {
    passwordLogin_.field = 2;
    active = &passwordLogin_.code;
    cursor = &passwordLogin_.cursors[2];
    if (event == Event::Return) {
      SubmitPasswordLogin();
      return true;
    }
  } else {
    // Credentials: username, password and the "save token" row.
    if (event == Event::Tab) {
      passwordLogin_.field =
          passwordLogin_.field == 0 ? 1 : (passwordLogin_.field == 1 ? 4 : 0);
      return true;
    }
    if (event == Event::TabReverse) {
      passwordLogin_.field =
          passwordLogin_.field == 0 ? 4 : (passwordLogin_.field == 4 ? 1 : 0);
      return true;
    }
    if (event == Event::ArrowUp || event == Event::ArrowDown) {
      passwordLogin_.field = passwordLogin_.field == 0 ? 1 : 0;
      return true;
    }
    if (passwordLogin_.field == 4) {
      if (event == Event::Character(' ') || event == Event::Return) {
        passwordLogin_.save_token = !passwordLogin_.save_token;
        return true;
      }
      return true;
    }
    if (event == Event::Return) {
      SubmitPasswordLogin();
      return true;
    }
    if (passwordLogin_.field == 0) {
      active = &passwordLogin_.username;
      cursor = &passwordLogin_.cursors[0];
    } else {
      active = &passwordLogin_.password;
      cursor = &passwordLogin_.cursors[1];
    }
  }

  if (active == nullptr || cursor == nullptr) return true;
  if (event == Event::Home) {
    *cursor = 0;
    return true;
  }
  if (event == Event::End) {
    *cursor = active->size();
    return true;
  }
  if (event == Event::ArrowLeft) {
    *cursor = Utf8Prev(*active, *cursor);
    return true;
  }
  if (event == Event::ArrowRight) {
    *cursor = Utf8Next(*active, *cursor);
    return true;
  }
  if (event == Event::Backspace) {
    if (*cursor > 0) {
      const std::size_t previous = Utf8Prev(*active, *cursor);
      active->erase(previous, *cursor - previous);
      *cursor = previous;
    }
    return true;
  }
  if (event == Event::Delete) {
    if (*cursor < active->size()) {
      const std::size_t next = Utf8Next(*active, *cursor);
      active->erase(*cursor, next - *cursor);
    }
    return true;
  }
  if (event.is_character()) {
    const std::string character = event.character();
    if (!character.empty() &&
        static_cast<unsigned char>(character[0]) >= 32 &&
        character[0] != 127) {
      active->insert(*cursor, character);
      *cursor += character.size();
    }
  }
  return true;
}

bool App::HandleForumLoginKey(Event event) {
  if (event == Event::Escape) {
    CancelForumLogin();
    return true;
  }
  if (forumLogin_.busy) return true;
  if (event == Event::Tab || event == Event::ArrowUp ||
      event == Event::ArrowDown) {
    forumLogin_.field = forumLogin_.field == 0 ? 1 : 0;
    forumLogin_.cursor = forumLogin_.field == 0 ? forumLogin_.username.size()
                                                : forumLogin_.password.size();
    return true;
  }
  if (event == Event::Return) {
    SubmitForumLogin();
    return true;
  }

  std::string& field = forumLogin_.field == 0 ? forumLogin_.username
                                               : forumLogin_.password;
  if (event == Event::Home) {
    forumLogin_.cursor = 0;
    return true;
  }
  if (event == Event::End) {
    forumLogin_.cursor = field.size();
    return true;
  }
  if (event == Event::ArrowLeft) {
    forumLogin_.cursor = Utf8Prev(field, forumLogin_.cursor);
    return true;
  }
  if (event == Event::ArrowRight) {
    forumLogin_.cursor = Utf8Next(field, forumLogin_.cursor);
    return true;
  }
  if (event == Event::Backspace) {
    if (forumLogin_.cursor > 0) {
      const std::size_t previous = Utf8Prev(field, forumLogin_.cursor);
      field.erase(previous, forumLogin_.cursor - previous);
      forumLogin_.cursor = previous;
    }
    return true;
  }
  if (event == Event::Delete) {
    if (forumLogin_.cursor < field.size()) {
      const std::size_t next = Utf8Next(field, forumLogin_.cursor);
      field.erase(forumLogin_.cursor, next - forumLogin_.cursor);
    }
    return true;
  }
  if (event.is_character()) {
    const std::string character = event.character();
    if (!character.empty() &&
        static_cast<unsigned char>(character[0]) >= 32 &&
        character[0] != 127) {
      field.insert(forumLogin_.cursor, character);
      forumLogin_.cursor += character.size();
      return true;
    }
  }
  return true;
}

}  // namespace spark
