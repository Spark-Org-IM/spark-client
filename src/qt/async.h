#pragma once

#include <QCoreApplication>
#include <QMetaObject>

#include <functional>
#include <utility>

namespace spark::qt {

// Runs `fn` on the Qt GUI thread. Results computed on Worker threads must
// come back through here; touching widgets from a worker is undefined.
inline void PostToMainThread(std::function<void()> fn) {
  QMetaObject::invokeMethod(qApp, std::move(fn), Qt::QueuedConnection);
}

}  // namespace spark::qt
