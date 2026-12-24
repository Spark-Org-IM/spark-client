#include "push/service.h"

#include <string>
#include <vector>

#include "i18n.h"
#include "push/payload.h"
#include "push/process.h"
#include "util.h"

#if !defined(_WIN32)
#include <dlfcn.h>
#endif

namespace spark {
namespace {

bool SpawnNotifySend(const PushPayload& payload) {
#ifndef _WIN32
  const std::string exe = FindSiblingOrPath("notify-send");
  if (exe.empty()) return false;
  std::string urgency = "low";
  if (payload.level == "danger") {
    urgency = "critical";
  } else if (payload.level == "warn") {
    urgency = "normal";
  }
  return SpawnDetached(exe, {"-u", urgency, "-t", "8000", "-a", "Spark ORG",
                             payload.title, payload.body});
#else
  (void)payload;
  return false;
#endif
}

#if !defined(_WIN32)
struct Libnotify {
  using InitFn = int (*)(const char*);
  using UninitFn = void (*)();
  using NewFn = void* (*)(const char*, const char*, const char*);
  using SetUrgencyFn = void (*)(void*, int);
  using SetTimeoutFn = void (*)(void*, int);
  using AddActionFn = void (*)(void*, const char*, const char*,
                               void (*)(void*, char*, void*), void*, void*);
  using ShowFn = int (*)(void*, void**);
  using UnrefFn = void (*)(void*);
  using ErrorFreeFn = void (*)(void*);
  using MainLoopNewFn = void* (*)(void*, int);
  using MainLoopRunFn = void (*)(void*);
  using MainLoopQuitFn = void (*)(void*);
  using MainLoopUnrefFn = void (*)(void*);
  using TimeoutAddSecondsFn = unsigned int (*)(unsigned int, int (*)(void*),
                                               void*);
  using SignalConnectDataFn = unsigned long (*)(void*, const char*, void (*)(),
                                                void*, void*, int);

  void* notify_library = nullptr;
  void* glib_library = nullptr;
  void* gobject_library = nullptr;

  InitFn init = nullptr;
  UninitFn uninit = nullptr;
  NewFn new_notification = nullptr;
  SetUrgencyFn set_urgency = nullptr;
  SetTimeoutFn set_timeout = nullptr;
  AddActionFn add_action = nullptr;
  ShowFn show = nullptr;
  UnrefFn unref = nullptr;
  ErrorFreeFn error_free = nullptr;
  MainLoopNewFn main_loop_new = nullptr;
  MainLoopRunFn main_loop_run = nullptr;
  MainLoopQuitFn main_loop_quit = nullptr;
  MainLoopUnrefFn main_loop_unref = nullptr;
  TimeoutAddSecondsFn timeout_add_seconds = nullptr;
  SignalConnectDataFn signal_connect_data = nullptr;

  bool loaded = false;
  bool ready = false;

  void Load() {
    if (loaded) return;
    loaded = true;
    notify_library = dlopen("libnotify.so.4", RTLD_LAZY | RTLD_LOCAL);
    if (notify_library == nullptr) {
      notify_library = dlopen("libnotify.so", RTLD_LAZY | RTLD_LOCAL);
    }
    if (notify_library == nullptr) return;
    init = reinterpret_cast<InitFn>(dlsym(notify_library, "notify_init"));
    uninit = reinterpret_cast<UninitFn>(dlsym(notify_library, "notify_uninit"));
    new_notification = reinterpret_cast<NewFn>(
        dlsym(notify_library, "notify_notification_new"));
    set_urgency = reinterpret_cast<SetUrgencyFn>(
        dlsym(notify_library, "notify_notification_set_urgency"));
    set_timeout = reinterpret_cast<SetTimeoutFn>(
        dlsym(notify_library, "notify_notification_set_timeout"));
    add_action = reinterpret_cast<AddActionFn>(
        dlsym(notify_library, "notify_notification_add_action"));
    show = reinterpret_cast<ShowFn>(
        dlsym(notify_library, "notify_notification_show"));

    glib_library = dlopen("libglib-2.0.so.0", RTLD_LAZY | RTLD_LOCAL);
    if (glib_library == nullptr) {
      glib_library = dlopen("libglib-2.0.so", RTLD_LAZY | RTLD_LOCAL);
    }
    if (glib_library != nullptr) {
      error_free = reinterpret_cast<ErrorFreeFn>(
          dlsym(glib_library, "g_error_free"));
      main_loop_new = reinterpret_cast<MainLoopNewFn>(
          dlsym(glib_library, "g_main_loop_new"));
      main_loop_run = reinterpret_cast<MainLoopRunFn>(
          dlsym(glib_library, "g_main_loop_run"));
      main_loop_quit = reinterpret_cast<MainLoopQuitFn>(
          dlsym(glib_library, "g_main_loop_quit"));
      main_loop_unref = reinterpret_cast<MainLoopUnrefFn>(
          dlsym(glib_library, "g_main_loop_unref"));
      timeout_add_seconds = reinterpret_cast<TimeoutAddSecondsFn>(
          dlsym(glib_library, "g_timeout_add_seconds"));
    }
    gobject_library = dlopen("libgobject-2.0.so.0", RTLD_LAZY | RTLD_LOCAL);
    if (gobject_library == nullptr) {
      gobject_library = dlopen("libgobject-2.0.so", RTLD_LAZY | RTLD_LOCAL);
    }
    if (gobject_library != nullptr) {
      unref = reinterpret_cast<UnrefFn>(
          dlsym(gobject_library, "g_object_unref"));
      signal_connect_data = reinterpret_cast<SignalConnectDataFn>(
          dlsym(gobject_library, "g_signal_connect_data"));
    }
    if (init == nullptr || new_notification == nullptr ||
        set_urgency == nullptr || add_action == nullptr || show == nullptr ||
        unref == nullptr || error_free == nullptr || main_loop_new == nullptr ||
        main_loop_run == nullptr || main_loop_quit == nullptr ||
        main_loop_unref == nullptr || timeout_add_seconds == nullptr ||
        signal_connect_data == nullptr) {
      return;
    }
    ready = init("spark-client") != 0;
  }

  ~Libnotify() {
    if (ready && uninit != nullptr) uninit();
  }
};

struct RelayState {
  void* loop = nullptr;
  bool clicked = false;
};

Libnotify& Notifier() {
  static Libnotify notifier;
  return notifier;
}
#endif

}  // namespace

// Implemented after the Libnotify helper so the GLib callbacks can call back
// into the loaded symbols without adding another translation unit.
#if !defined(_WIN32)
namespace {

struct RelayContext {
  Libnotify* lib = nullptr;
  RelayState state;
};

void StopLoop(RelayContext* ctx, bool clicked) {
  if (ctx == nullptr) return;
  if (clicked) ctx->state.clicked = true;
  if (ctx->state.loop != nullptr && ctx->lib != nullptr &&
      ctx->lib->main_loop_quit != nullptr) {
    ctx->lib->main_loop_quit(ctx->state.loop);
  }
}

void OnAction(void* /*notification*/, char* /*action*/, void* user_data) {
  StopLoop(static_cast<RelayContext*>(user_data), true);
}

void OnClosed(void* /*notification*/, void* user_data) {
  StopLoop(static_cast<RelayContext*>(user_data), false);
}

int OnSafetyTimeout(void* user_data) {
  StopLoop(static_cast<RelayContext*>(user_data), false);
  return 0;
}

}  // namespace
#endif

int RunUnifiedPushRelay(const std::string& descriptorJson) {
  const auto payload = PushPayloadFromJson(descriptorJson);
  if (!payload) return 1;

#if !defined(_WIN32)
  Libnotify& notifier = Notifier();
  notifier.Load();
  if (notifier.ready) {
    RelayContext context;
    context.lib = &notifier;
    context.state.loop = notifier.main_loop_new(nullptr, 0);
    if (context.state.loop == nullptr) {
      return SpawnNotifySend(*payload) ? 0 : 1;
    }

    const std::string icon = payload->level == "danger"
                                 ? "dialog-error"
                                 : payload->level == "warn"
                                       ? "dialog-warning"
                                       : "dialog-information";
    void* notification = notifier.new_notification(
        payload->title.c_str(), payload->body.c_str(), icon.c_str());
    if (notification == nullptr) {
      notifier.main_loop_unref(context.state.loop);
      return SpawnNotifySend(*payload) ? 0 : 1;
    }
    notifier.set_urgency(notification, payload->level == "danger"
                                          ? 2
                                          : (payload->level == "warn" ? 1 : 0));
    notifier.set_timeout(notification, 15000);
    const std::string actionLabel =
        Tr("打开", "Open", SystemLanguageTag());
    notifier.add_action(notification, "default", actionLabel.c_str(),
                        &OnAction, &context, nullptr);
    notifier.signal_connect_data(notification, "closed",
                                 reinterpret_cast<void (*)()>(&OnClosed),
                                 &context, nullptr, 0);
    notifier.timeout_add_seconds(120,
                                 &OnSafetyTimeout, &context);

    void* error = nullptr;
    const int shown = notifier.show(notification, &error);
    if (error != nullptr) {
      notifier.error_free(error);
      error = nullptr;
    }
    if (shown == 0) {
      notifier.unref(notification);
      notifier.main_loop_unref(context.state.loop);
      return SpawnNotifySend(*payload) ? 0 : 1;
    }

    notifier.main_loop_run(context.state.loop);
    notifier.unref(notification);
    notifier.main_loop_unref(context.state.loop);
    if (context.state.clicked) {
      SpawnSparkClient({"--unifiedpush-click", descriptorJson});
    }
    return 0;
  }
#endif

  return SpawnNotifySend(*payload) ? 0 : 1;
}

}  // namespace spark
