#pragma once

#include <string>

namespace spark::qt {

// Sends a notification through the operating system's notification service:
//   · Linux: libnotify (loaded at runtime via dlopen so no build-time header
//     is required), falling back to notify-send when libnotify is missing.
//   · Windows: a WinRT toast notification (when the C++/WinRT headers are
//     available at build time); returns false so the caller can fall back to
//     the tray balloon.
// `level` matches PluginNotification::level: 0 info, 1 warning, 2 error.
// Returns false when no notification could be delivered.
bool ShowSystemNotification(const std::string& title, const std::string& body,
                            int level);

}  // namespace spark::qt
