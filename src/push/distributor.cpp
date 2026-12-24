#include "push/distributor.h"

#include <algorithm>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <random>
#include <set>
#include <string>
#include <vector>

#ifdef SPARK_HAVE_DBUS
#include <dbus/dbus.h>
#endif

namespace spark {
namespace {

constexpr const char* kDistributorPrefix = "org.unifiedpush.Distributor.";

bool ValidDistributorName(const std::string& name) {
  return name.rfind(kDistributorPrefix, 0) == 0 &&
         name.size() > std::strlen(kDistributorPrefix);
}

#ifdef SPARK_HAVE_DBUS
std::vector<std::string> ListBusNames(DBusConnection* conn,
                                      const char* method) {
  std::vector<std::string> names;
  DBusMessage* call = dbus_message_new_method_call(
      "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
      method);
  if (call == nullptr) return names;
  DBusError error;
  dbus_error_init(&error);
  DBusMessage* reply =
      dbus_connection_send_with_reply_and_block(conn, call, 5000, &error);
  dbus_message_unref(call);
  if (dbus_error_is_set(&error)) dbus_error_free(&error);
  if (reply == nullptr) return names;
  DBusMessageIter iter;
  if (dbus_message_iter_init(reply, &iter) &&
      dbus_message_iter_get_arg_type(&iter) == DBUS_TYPE_ARRAY) {
    DBusMessageIter array;
    dbus_message_iter_recurse(&iter, &array);
    while (dbus_message_iter_get_arg_type(&array) == DBUS_TYPE_STRING) {
      const char* text = nullptr;
      dbus_message_iter_get_basic(&array, &text);
      if (text != nullptr) names.emplace_back(text);
      dbus_message_iter_next(&array);
    }
  }
  dbus_message_unref(reply);
  return names;
}
#endif

}  // namespace

std::vector<std::string> ListUnifiedPushDistributors() {
  std::vector<std::string> names;
#ifdef SPARK_HAVE_DBUS
  DBusError error;
  dbus_error_init(&error);
  DBusConnection* conn = dbus_bus_get_private(DBUS_BUS_SESSION, &error);
  if (conn == nullptr || dbus_error_is_set(&error)) {
    if (dbus_error_is_set(&error)) dbus_error_free(&error);
    if (conn != nullptr) dbus_connection_close(conn);
    if (conn != nullptr) dbus_connection_unref(conn);
    return names;
  }
  dbus_connection_set_exit_on_disconnect(conn, FALSE);

  std::set<std::string> unique;
  for (const char* method : {"ListNames", "ListActivatableNames"}) {
    for (const std::string& name : ListBusNames(conn, method)) {
      if (ValidDistributorName(name)) unique.insert(name);
    }
  }

  dbus_connection_close(conn);
  dbus_connection_unref(conn);
  names.assign(unique.begin(), unique.end());
#endif
  return names;
}

std::string ResolveUnifiedPushDistributor(const Config& cfg) {
  const std::vector<std::string> available = ListUnifiedPushDistributors();
  if (available.empty()) return {};

  const char* env = std::getenv("UNIFIEDPUSH_DISTRIBUTOR");
  if (env != nullptr) {
    const std::string candidate(env);
    if (ValidDistributorName(candidate) &&
        std::find(available.begin(), available.end(), candidate) !=
            available.end()) {
      return candidate;
    }
  }

  if (ValidDistributorName(cfg.push.distributor) &&
      std::find(available.begin(), available.end(), cfg.push.distributor) !=
          available.end()) {
    return cfg.push.distributor;
  }
  if (available.size() == 1) return available.front();
  return {};
}

std::string NewUnifiedPushToken() {
  unsigned char bytes[16] = {};
  bool filled = false;
  if (FILE* file = std::fopen("/dev/urandom", "rb")) {
    if (std::fread(bytes, 1, sizeof(bytes), file) == sizeof(bytes)) {
      filled = true;
    }
    std::fclose(file);
  }
  if (!filled) {
    // Extremely unlikely fallback; still make every byte vary.
    std::random_device random;
    for (std::size_t i = 0; i < sizeof(bytes); ++i) {
      bytes[i] = static_cast<unsigned char>(random() & 0xFF);
    }
  }
  bytes[6] = static_cast<unsigned char>((bytes[6] & 0x0F) | 0x40);
  bytes[8] = static_cast<unsigned char>((bytes[8] & 0x3F) | 0x80);
  char out[37];
  std::snprintf(out, sizeof(out),
                "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-"
                "%02x%02x%02x%02x%02x%02x",
                bytes[0], bytes[1], bytes[2], bytes[3], bytes[4], bytes[5],
                bytes[6], bytes[7], bytes[8], bytes[9], bytes[10], bytes[11],
                bytes[12], bytes[13], bytes[14], bytes[15]);
  return out;
}

std::string UnifiedPushDistributorLabel(const std::string& name) {
  const std::string prefix(kDistributorPrefix);
  if (name.rfind(prefix, 0) == 0 && name.size() > prefix.size()) {
    return name.substr(prefix.size());
  }
  return name;
}

}  // namespace spark
