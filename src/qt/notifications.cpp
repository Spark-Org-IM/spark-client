#include "qt/notifications.h"

#include <string>

#if defined(_WIN32)
#if defined(SPARK_HAVE_WINRT)
#define SPARK_WINRT_ENABLED 1
#elif defined(__has_include)
#if __has_include(<winrt/Windows.UI.Notifications.h>) && \
    __has_include(<winrt/Windows.Data.Xml.Dom.h>)
#define SPARK_WINRT_ENABLED 1
#endif
#endif
#endif

#if defined(_WIN32) && defined(SPARK_WINRT_ENABLED)
#include <windows.h>
#include <shobjidl.h>

#include <winrt/Windows.Data.Xml.Dom.h>
#include <winrt/Windows.UI.Notifications.h>

#include <string>
#elif defined(_WIN32)
#include <windows.h>
#else
#include <dlfcn.h>
#include <QProcess>
#include <QStringList>
#endif

namespace spark::qt {
namespace {

#if !defined(_WIN32)
// libnotify is only present as a runtime library on many distributions (and
// this project does not depend on its development headers), so resolve the
// few entry points through dlopen. The process keeps one loaded copy.
struct Libnotify {
  using InitFn = int (*)(const char*);
  using NewFn = void* (*)(const char*, const char*, const char*);
  using SetUrgencyFn = void (*)(void*, int);
  using SetTimeoutFn = void (*)(void*, int);
  using ShowFn = int (*)(void*, void**);
  using UninitFn = void (*)();
  using UnrefFn = void (*)(void*);
  using ErrorFreeFn = void (*)(void*);

  void* library = nullptr;
  InitFn init = nullptr;
  NewFn new_notification = nullptr;
  SetUrgencyFn set_urgency = nullptr;
  SetTimeoutFn set_timeout = nullptr;
  ShowFn show = nullptr;
  UninitFn uninit = nullptr;
  void* gobject = nullptr;
  UnrefFn unref = nullptr;
  void* glib = nullptr;
  ErrorFreeFn error_free = nullptr;
  bool loaded = false;
  bool ready = false;

  void Load() {
    if (loaded) return;
    loaded = true;
    library = dlopen("libnotify.so.4", RTLD_LAZY | RTLD_LOCAL);
    if (library == nullptr) {
      library = dlopen("libnotify.so", RTLD_LAZY | RTLD_LOCAL);
    }
    if (library == nullptr) return;
    init = reinterpret_cast<InitFn>(dlsym(library, "notify_init"));
    new_notification = reinterpret_cast<NewFn>(
        dlsym(library, "notify_notification_new"));
    set_urgency = reinterpret_cast<SetUrgencyFn>(
        dlsym(library, "notify_notification_set_urgency"));
    set_timeout = reinterpret_cast<SetTimeoutFn>(
        dlsym(library, "notify_notification_set_timeout"));
    show = reinterpret_cast<ShowFn>(
        dlsym(library, "notify_notification_show"));
    uninit = reinterpret_cast<UninitFn>(dlsym(library, "notify_uninit"));

    gobject = dlopen("libgobject-2.0.so.0", RTLD_LAZY | RTLD_LOCAL);
    if (gobject == nullptr) {
      gobject = dlopen("libgobject-2.0.so", RTLD_LAZY | RTLD_LOCAL);
    }
    if (gobject != nullptr) {
      unref = reinterpret_cast<UnrefFn>(dlsym(gobject, "g_object_unref"));
    }
    glib = dlopen("libglib-2.0.so.0", RTLD_LAZY | RTLD_LOCAL);
    if (glib == nullptr) {
      glib = dlopen("libglib-2.0.so", RTLD_LAZY | RTLD_LOCAL);
    }
    if (glib != nullptr) {
      error_free = reinterpret_cast<ErrorFreeFn>(dlsym(glib, "g_error_free"));
    }
    if (init == nullptr || new_notification == nullptr ||
        set_urgency == nullptr || show == nullptr || unref == nullptr) {
      return;
    }
    ready = init("spark-qt") != 0;
  }

  ~Libnotify() {
    if (ready && uninit != nullptr) uninit();
  }

  bool Show(const std::string& title, const std::string& body, int level) {
    Load();
    if (!ready) return false;
    const char* icon = level >= 2 ? "dialog-error"
                       : level == 1 ? "dialog-warning"
                                    : "spark-tui";
    void* notification = new_notification(title.c_str(), body.c_str(), icon);
    if (notification == nullptr) return false;
    set_urgency(notification, level >= 2 ? 2 : (level == 1 ? 1 : 0));
    if (set_timeout != nullptr) set_timeout(notification, 6000);
    void* error = nullptr;
    const int ok = show(notification, &error);
    if (error != nullptr && error_free != nullptr) error_free(error);
    unref(notification);
    return ok != 0;
  }
};

Libnotify& Notifier() {
  static Libnotify notifier;
  return notifier;
}

bool ShowWithNotifySend(const std::string& title, const std::string& body,
                        int level) {
  QStringList arguments;
  arguments << "-u"
            << (level >= 2   ? "critical"
                : level == 1 ? "normal"
                             : "low")
            << "-t" << "6000" << QString::fromStdString(title)
            << QString::fromStdString(body);
  return QProcess::startDetached("notify-send", arguments);
}
#endif

#if defined(_WIN32) && defined(SPARK_WINRT_ENABLED)
std::wstring EscapeXml(const std::wstring& input) {
  std::wstring out;
  out.reserve(input.size());
  for (const wchar_t c : input) {
    switch (c) {
      case L'&': out += L"&amp;"; break;
      case L'<': out += L"&lt;"; break;
      case L'>': out += L"&gt;"; break;
      case L'"': out += L"&quot;"; break;
      case L'\'': out += L"&apos;"; break;
      default: out.push_back(c); break;
    }
  }
  return out;
}

std::wstring Widen(const std::string& text) {
  if (text.empty()) return {};
  const int size = MultiByteToWideChar(CP_UTF8, 0, text.c_str(),
                                       static_cast<int>(text.size()), nullptr,
                                       0);
  if (size <= 0) return {};
  std::wstring out(static_cast<std::size_t>(size), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, text.c_str(),
                      static_cast<int>(text.size()), out.data(), size);
  return out;
}

bool ShowWindowsToast(const std::string& title, const std::string& body) {
  try {
    static bool apartment_ready = false;
    if (!apartment_ready) {
      try {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
      } catch (...) {
        // The GUI thread may already be in another apartment; the WinRT
        // activation still works as long as COM is initialized (Qt does).
      }
      apartment_ready = true;
    }
    SetCurrentProcessExplicitAppUserModelID(L"SparkORG.SparkClient");
    const std::wstring xml =
        L"<toast><visual><binding template=\"ToastGeneric\"><text>" +
        EscapeXml(Widen(title)) + L"</text><text>" + EscapeXml(Widen(body)) +
        L"</text></binding></visual></toast>";
    winrt::Windows::Data::Xml::Dom::XmlDocument document;
    document.LoadXml(xml);
    winrt::Windows::UI::Notifications::ToastNotification notification(
        document);
    auto notifier = winrt::Windows::UI::Notifications::ToastNotificationManager::
        CreateToastNotifier(L"SparkORG.SparkClient");
    notifier.Show(notification);
    return true;
  } catch (...) {
    return false;
  }
}
#endif

}  // namespace

bool ShowSystemNotification(const std::string& title,
                            const std::string& body, int level) {
  if (title.empty() && body.empty()) return false;
#if defined(_WIN32)
#if defined(SPARK_WINRT_ENABLED)
  (void)level;
  return ShowWindowsToast(title, body);
#else
  (void)level;
  return false;
#endif
#else
  if (Notifier().Show(title, body, level)) return true;
  return ShowWithNotifySend(title, body, level);
#endif
}

}  // namespace spark::qt
