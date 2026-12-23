#include "push/service.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#ifdef SPARK_HAVE_DBUS
#include <dbus/dbus.h>
#endif

#include "api/client.h"
#include "i18n.h"
#include "push/distributor.h"
#include "push/hook.h"
#include "push/payload.h"
#include "push/process.h"
#include "util.h"

namespace spark {
namespace {

#ifdef SPARK_HAVE_DBUS
using Clock = std::chrono::steady_clock;

int MillisecondsUntil(Clock::time_point deadline) {
  const auto now = Clock::now();
  if (now >= deadline) return 0;
  const auto ms =
      std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now)
          .count();
  return static_cast<int>(std::max<long long>(0, ms));
}
#endif

}  // namespace

std::string PushRegistrationErrorText(const std::string& code,
                                      const std::string& language) {
  const std::string lang = IsEnglish(language) ? "en" : "zh";
  if (code == "disabled") {
    return lang == "en" ? "Push is disabled" : "推送已关闭";
  }
  if (code == "no_distributor") {
    return lang == "en"
               ? "No UnifiedPush distributor is installed"
               : "未安装 UnifiedPush 分发器";
  }
  if (code == "distributor_required") {
    return lang == "en" ? "Choose a UnifiedPush distributor"
                        : "请选择 UnifiedPush 分发器";
  }
  if (code == "dbus_unavailable") {
    return lang == "en" ? "Cannot connect to the session bus"
                        : "无法连接会话总线";
  }
  if (code == "service_busy") {
    return lang == "en" ? "Another push process is busy; try again"
                        : "另一个推送进程正在处理，请稍后重试";
  }
  if (code == "network_error") {
    return lang == "en" ? "Network error while registering"
                        : "注册时网络错误";
  }
  if (code == "action_required") {
    return lang == "en" ? "The distributor needs your attention"
                        : "分发器需要用户处理";
  }
  if (code == "vapid_required") {
    return lang == "en" ? "The distributor requires VAPID"
                        : "分发器要求 VAPID";
  }
  if (code == "unauthorized") {
    return lang == "en" ? "The distributor rejected the registration"
                        : "分发器拒绝了注册";
  }
  if (code == "internal_error") {
    return lang == "en" ? "Distributor internal error"
                        : "分发器内部错误";
  }
  if (code == "endpoint_pending") {
    return lang == "en" ? "Registered; waiting for an endpoint"
                        : "已注册，正在等待端点";
  }
  if (code == "unregistered" || code == "registration_unregistered") {
    return lang == "en" ? "The distributor unregistered this device"
                        : "分发器已取消此设备的注册";
  }
  if (code == "not_signed_in") {
    return lang == "en" ? "Sign in to sync the push hook"
                        : "登录后才能同步推送 Hook";
  }
  if (code == "timeout") {
    return lang == "en" ? "The distributor did not respond"
                        : "分发器未响应";
  }
  if (code == "registration_failed") {
    return lang == "en" ? "Registration failed" : "注册失败";
  }
  if (code == "session_expired") {
    return lang == "en" ? "Sign in to sync the push hook"
                        : "登录后才能同步推送 Hook";
  }
  if (code.empty()) return {};
  return code;
}

#ifdef SPARK_HAVE_DBUS
namespace {

DBusConnection* OpenSessionBus(std::string* error) {
  DBusError err;
  dbus_error_init(&err);
  DBusConnection* conn = dbus_bus_get_private(DBUS_BUS_SESSION, &err);
  if (conn == nullptr || dbus_error_is_set(&err)) {
    if (error != nullptr) {
      *error = dbus_error_is_set(&err) ? err.name : "dbus_unavailable";
    }
    if (dbus_error_is_set(&err)) dbus_error_free(&err);
    if (conn != nullptr) {
      dbus_connection_close(conn);
      dbus_connection_unref(conn);
    }
    return nullptr;
  }
  dbus_connection_set_exit_on_disconnect(conn, FALSE);
  return conn;
}

void CloseBus(DBusConnection* conn) {
  if (conn == nullptr) return;
  dbus_connection_close(conn);
  dbus_connection_unref(conn);
}

bool RequestServiceName(DBusConnection* conn, int* result) {
  DBusError err;
  dbus_error_init(&err);
  const int reply = dbus_bus_request_name(
      conn, kUnifiedPushServiceName, DBUS_NAME_FLAG_DO_NOT_QUEUE, &err);
  if (dbus_error_is_set(&err)) {
    dbus_error_free(&err);
    return false;
  }
  if (result != nullptr) *result = reply;
  return true;
}

struct IdValue {
  int type = DBUS_TYPE_INVALID;
  std::string text;
  dbus_int64_t signed_value = 0;
  dbus_uint64_t unsigned_value = 0;

  bool Valid() const { return type != DBUS_TYPE_INVALID; }
};

struct ConnectorArgs {
  std::string token;
  std::string endpoint;
  std::string message;
  bool has_message = false;
  IdValue id;
};

bool VariantAsString(DBusMessageIter* iter, std::string* out) {
  const int type = dbus_message_iter_get_arg_type(iter);
  if (type == DBUS_TYPE_STRING || type == DBUS_TYPE_OBJECT_PATH ||
      type == DBUS_TYPE_SIGNATURE) {
    const char* text = nullptr;
    dbus_message_iter_get_basic(iter, &text);
    if (text != nullptr) out->assign(text);
    return true;
  }
  if (type == DBUS_TYPE_ARRAY) {
    DBusMessageIter array;
    dbus_message_iter_recurse(iter, &array);
    if (dbus_message_iter_get_arg_type(&array) != DBUS_TYPE_BYTE) return false;
    out->clear();
    while (dbus_message_iter_get_arg_type(&array) != DBUS_TYPE_INVALID) {
      unsigned char byte = 0;
      dbus_message_iter_get_basic(&array, &byte);
      out->push_back(static_cast<char>(byte));
      dbus_message_iter_next(&array);
    }
    return true;
  }
  return false;
}

void ParseId(DBusMessageIter* variant, IdValue* id) {
  const int type = dbus_message_iter_get_arg_type(variant);
  switch (type) {
    case DBUS_TYPE_STRING:
    case DBUS_TYPE_OBJECT_PATH: {
      const char* text = nullptr;
      dbus_message_iter_get_basic(variant, &text);
      id->type = DBUS_TYPE_STRING;
      id->text = text != nullptr ? text : "";
      break;
    }
    case DBUS_TYPE_INT32: {
      dbus_int32_t value = 0;
      dbus_message_iter_get_basic(variant, &value);
      id->type = type;
      id->signed_value = value;
      break;
    }
    case DBUS_TYPE_INT64: {
      dbus_int64_t value = 0;
      dbus_message_iter_get_basic(variant, &value);
      id->type = type;
      id->signed_value = value;
      break;
    }
    case DBUS_TYPE_UINT32: {
      dbus_uint32_t value = 0;
      dbus_message_iter_get_basic(variant, &value);
      id->type = type;
      id->unsigned_value = value;
      break;
    }
    case DBUS_TYPE_UINT64: {
      dbus_uint64_t value = 0;
      dbus_message_iter_get_basic(variant, &value);
      id->type = type;
      id->unsigned_value = value;
      break;
    }
    default:
      break;
  }
}

bool ParseConnectorArgs(DBusMessage* message, ConnectorArgs* out) {
  DBusMessageIter iter;
  if (!dbus_message_iter_init(message, &iter)) return true;
  if (dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_ARRAY) return false;
  DBusMessageIter array;
  dbus_message_iter_recurse(&iter, &array);
  while (dbus_message_iter_get_arg_type(&array) == DBUS_TYPE_DICT_ENTRY) {
    DBusMessageIter entry;
    dbus_message_iter_recurse(&array, &entry);
    if (dbus_message_iter_get_arg_type(&entry) != DBUS_TYPE_STRING) {
      dbus_message_iter_next(&array);
      continue;
    }
    const char* raw_key = nullptr;
    dbus_message_iter_get_basic(&entry, &raw_key);
    const std::string key = raw_key != nullptr ? raw_key : "";
    if (!dbus_message_iter_next(&entry) ||
        dbus_message_iter_get_arg_type(&entry) != DBUS_TYPE_VARIANT) {
      dbus_message_iter_next(&array);
      continue;
    }
    DBusMessageIter variant;
    dbus_message_iter_recurse(&entry, &variant);
    if (key == "token") {
      VariantAsString(&variant, &out->token);
    } else if (key == "endpoint") {
      VariantAsString(&variant, &out->endpoint);
    } else if (key == "message" || key == "content") {
      if (VariantAsString(&variant, &out->message)) out->has_message = true;
    } else if (key == "id") {
      ParseId(&variant, &out->id);
    }
    dbus_message_iter_next(&array);
  }
  return true;
}

void AppendVariantString(DBusMessageIter* array, const char* key,
                         const std::string& value) {
  DBusMessageIter entry;
  DBusMessageIter variant;
  dbus_message_iter_open_container(array, DBUS_TYPE_DICT_ENTRY, nullptr,
                                   &entry);
  dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
  dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "s", &variant);
  const char* raw = value.c_str();
  dbus_message_iter_append_basic(&variant, DBUS_TYPE_STRING, &raw);
  dbus_message_iter_close_container(&entry, &variant);
  dbus_message_iter_close_container(array, &entry);
}

DBusMessage* NewStringDictMethodCall(const char* destination,
                                     const char* interface,
                                     const char* method,
                                     const std::vector<std::pair<const char*,
                                                                 std::string>>&
                                         entries) {
  DBusMessage* call = dbus_message_new_method_call(
      destination, kUnifiedPushDistributorPath, interface, method);
  if (call == nullptr) return nullptr;
  DBusMessageIter iter;
  DBusMessageIter array;
  dbus_message_iter_init_append(call, &iter);
  dbus_message_iter_open_container(&iter, DBUS_TYPE_ARRAY, "{sv}", &array);
  for (const auto& [key, value] : entries) {
    AppendVariantString(&array, key, value);
  }
  dbus_message_iter_close_container(&iter, &array);
  return call;
}

void SendReply(DBusConnection* conn, DBusMessage* reply) {
  if (conn == nullptr || reply == nullptr) {
    if (reply != nullptr) dbus_message_unref(reply);
    return;
  }
  dbus_connection_send(conn, reply, nullptr);
  dbus_connection_flush(conn);
  dbus_message_unref(reply);
}

void ReplyEmpty(DBusConnection* conn, DBusMessage* call) {
  DBusMessage* reply = dbus_message_new_method_return(call);
  if (reply == nullptr) return;
  DBusMessageIter iter;
  DBusMessageIter array;
  dbus_message_iter_init_append(reply, &iter);
  dbus_message_iter_open_container(&iter, DBUS_TYPE_ARRAY, "{sv}", &array);
  dbus_message_iter_close_container(&iter, &array);
  SendReply(conn, reply);
}

void ReplyWithId(DBusConnection* conn, DBusMessage* call, const IdValue& id) {
  if (!id.Valid()) {
    ReplyEmpty(conn, call);
    return;
  }
  DBusMessage* reply = dbus_message_new_method_return(call);
  if (reply == nullptr) return;
  DBusMessageIter iter;
  DBusMessageIter array;
  dbus_message_iter_init_append(reply, &iter);
  dbus_message_iter_open_container(&iter, DBUS_TYPE_ARRAY, "{sv}", &array);
  DBusMessageIter entry;
  DBusMessageIter variant;
  dbus_message_iter_open_container(&array, DBUS_TYPE_DICT_ENTRY, nullptr,
                                   &entry);
  const char* key = "id";
  dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
  const char signature[] = {static_cast<char>(id.type), '\0'};
  dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, signature,
                                   &variant);
  switch (id.type) {
    case DBUS_TYPE_STRING: {
      const char* text = id.text.c_str();
      dbus_message_iter_append_basic(&variant, DBUS_TYPE_STRING, &text);
      break;
    }
    case DBUS_TYPE_INT32: {
      const dbus_int32_t value = static_cast<dbus_int32_t>(id.signed_value);
      dbus_message_iter_append_basic(&variant, DBUS_TYPE_INT32, &value);
      break;
    }
    case DBUS_TYPE_INT64:
      dbus_message_iter_append_basic(&variant, DBUS_TYPE_INT64,
                                     &id.signed_value);
      break;
    case DBUS_TYPE_UINT32: {
      const dbus_uint32_t value =
          static_cast<dbus_uint32_t>(id.unsigned_value);
      dbus_message_iter_append_basic(&variant, DBUS_TYPE_UINT32, &value);
      break;
    }
    case DBUS_TYPE_UINT64:
      dbus_message_iter_append_basic(&variant, DBUS_TYPE_UINT64,
                                     &id.unsigned_value);
      break;
    default:
      break;
  }
  dbus_message_iter_close_container(&entry, &variant);
  dbus_message_iter_close_container(&array, &entry);
  dbus_message_iter_close_container(&iter, &array);
  SendReply(conn, reply);
}

void ReplyError(DBusConnection* conn, DBusMessage* call, const char* name,
                const char* text) {
  DBusMessage* reply = dbus_message_new_error(call, name, text);
  if (reply != nullptr) SendReply(conn, reply);
}

void ReplyString(DBusConnection* conn, DBusMessage* call,
                 const std::string& text) {
  DBusMessage* reply = dbus_message_new_method_return(call);
  if (reply == nullptr) return;
  DBusMessageIter iter;
  dbus_message_iter_init_append(reply, &iter);
  const char* raw = text.c_str();
  dbus_message_iter_append_basic(&iter, DBUS_TYPE_STRING, &raw);
  SendReply(conn, reply);
}

const char* const kIntrospectionXml =
    "<node>"
    "<interface name=\"org.unifiedpush.Connector2\">"
    "<method name=\"Message\"><arg type=\"a{sv}\" direction=\"in\"/>"
    "<arg type=\"a{sv}\" direction=\"out\"/></method>"
    "<method name=\"NewEndpoint\"><arg type=\"a{sv}\" direction=\"in\"/>"
    "<arg type=\"a{sv}\" direction=\"out\"/></method>"
    "<method name=\"Unregistered\"><arg type=\"a{sv}\" direction=\"in\"/>"
    "<arg type=\"a{sv}\" direction=\"out\"/></method>"
    "</interface>"
    "</node>";

std::unique_ptr<ApiClient> MakeApiClient(const Config& cfg) {
  auto api = std::make_unique<ApiClient>(cfg.EffectiveMain(), cfg.insecure,
                                         cfg.token.plaintext);
  api->SetSession(cfg.session.cookie);
  return api;
}

std::string NormalizeRegisterReason(const std::string& raw) {
  const std::string lower = ToLower(Trim(raw));
  if (lower == "internal_error" || lower == "network" ||
      lower == "network_error" || lower == "action_required" ||
      lower == "vapid_required" || lower == "unauthorized") {
    return lower == "network" ? "network_error" : lower;
  }
  if (lower.empty()) return "registration_failed";
  return "registration_failed:" + lower;
}

enum class ConnectorOutcome { None, Message, NewEndpoint, Unregistered };

ConnectorOutcome HandleConnectorCall(DBusConnection* conn, DBusMessage* msg,
                                     Config& cfg, bool network_side_effects) {
  const char* iface = dbus_message_get_interface(msg);
  const char* member = dbus_message_get_member(msg);
  if (member == nullptr) return ConnectorOutcome::None;

  if (dbus_message_is_method_call(msg, DBUS_INTERFACE_INTROSPECTABLE,
                                  "Introspect")) {
    ReplyString(conn, msg, kIntrospectionXml);
    return ConnectorOutcome::None;
  }
  if (dbus_message_is_method_call(msg, DBUS_INTERFACE_PEER, "Ping")) {
    DBusMessage* reply = dbus_message_new_method_return(msg);
    SendReply(conn, reply);
    return ConnectorOutcome::None;
  }

  if (iface == nullptr ||
      std::strcmp(iface, kUnifiedPushConnectorInterface) != 0) {
    ReplyError(conn, msg, DBUS_ERROR_UNKNOWN_METHOD, "unknown method");
    return ConnectorOutcome::None;
  }

  ConnectorArgs args;
  if (!ParseConnectorArgs(msg, &args)) {
    ReplyError(conn, msg, DBUS_ERROR_INVALID_ARGS, "expected a{sv}");
    return ConnectorOutcome::None;
  }
  const bool token_ok =
      args.token.empty() ? cfg.push.token.empty()
                         : args.token == cfg.push.token;
  if (std::strcmp(member, "NewEndpoint") == 0) {
    if (!token_ok || !cfg.push.enabled) {
      ReplyEmpty(conn, msg);
      return ConnectorOutcome::None;
    }
    const std::string endpoint = SafePushLink(args.endpoint);
    if (endpoint.empty()) {
      ReplyEmpty(conn, msg);
      cfg.push.lastError = "invalid_endpoint";
      cfg.Save();
      return ConnectorOutcome::NewEndpoint;
    }
    ReplyEmpty(conn, msg);
    SetPushEndpoint(cfg.push, endpoint);
    cfg.push.lastError.clear();
    cfg.Save();
    if (network_side_effects && cfg.HasCredentials()) {
      const auto api = MakeApiClient(cfg);
      const PushHookSyncResult synced = SyncPushHook(*api, cfg);
      if (!synced.ok && cfg.push.lastError.empty()) {
        cfg.push.lastError = synced.error;
      }
      cfg.Save();
    }
    return ConnectorOutcome::NewEndpoint;
  }

  if (std::strcmp(member, "Message") == 0) {
    if (!token_ok || !cfg.push.enabled || !args.has_message) {
      ReplyEmpty(conn, msg);
      return ConnectorOutcome::None;
    }
    const auto payload = ParsePushPayload(args.message, cfg.language);
    if (!payload) {
      ReplyWithId(conn, msg, args.id);
      return ConnectorOutcome::None;
    }
    std::string id = payload->id;
    const bool fresh = RememberPushMessage(id, cfg.push.seenIds);
    // Reply immediately; the relay is a separate short-lived process.
    ReplyWithId(conn, msg, args.id);
    if (fresh) {
      cfg.push.lastMessageAt = static_cast<long long>(std::time(nullptr));
      const std::string descriptor = PushPayloadToJson(*payload);
      cfg.Save();
      SpawnSparkClient({"--unifiedpush-relay", descriptor});
    }
    return ConnectorOutcome::Message;
  }

  if (std::strcmp(member, "Unregistered") == 0) {
    if (!token_ok) {
      ReplyEmpty(conn, msg);
      return ConnectorOutcome::None;
    }
    ReplyEmpty(conn, msg);
    if (!cfg.push.enabled) return ConnectorOutcome::None;
    SetPushEndpoint(cfg.push, "");
    if (network_side_effects && cfg.HasCredentials()) {
      const auto api = MakeApiClient(cfg);
      DeletePushHook(*api, cfg);
    } else {
      ClearLocalPushHook(cfg);
    }
    cfg.push.lastError = "unregistered";
    cfg.Save();
    return ConnectorOutcome::Unregistered;
  }

  ReplyError(conn, msg, DBUS_ERROR_UNKNOWN_METHOD, "unknown method");
  return ConnectorOutcome::None;
}

bool ParseResultDict(DBusMessage* message, std::string* success,
                     std::string* reason) {
  DBusMessageIter iter;
  if (!dbus_message_iter_init(message, &iter)) return false;
  if (dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_ARRAY) return false;
  DBusMessageIter array;
  dbus_message_iter_recurse(&iter, &array);
  bool parsed = false;
  while (dbus_message_iter_get_arg_type(&array) == DBUS_TYPE_DICT_ENTRY) {
    DBusMessageIter entry;
    dbus_message_iter_recurse(&array, &entry);
    if (dbus_message_iter_get_arg_type(&entry) != DBUS_TYPE_STRING) {
      dbus_message_iter_next(&array);
      continue;
    }
    const char* raw_key = nullptr;
    dbus_message_iter_get_basic(&entry, &raw_key);
    const std::string key = raw_key != nullptr ? raw_key : "";
    if (!dbus_message_iter_next(&entry) ||
        dbus_message_iter_get_arg_type(&entry) != DBUS_TYPE_VARIANT) {
      dbus_message_iter_next(&array);
      continue;
    }
    DBusMessageIter variant;
    dbus_message_iter_recurse(&entry, &variant);
    const int type = dbus_message_iter_get_arg_type(&variant);
    std::string value;
    bool have_value = false;
    if (VariantAsString(&variant, &value)) {
      have_value = true;
    } else if (type == DBUS_TYPE_UINT32) {
      dbus_uint32_t number = 0;
      dbus_message_iter_get_basic(&variant, &number);
      value = std::to_string(number);
      have_value = true;
    } else if (type == DBUS_TYPE_BOOLEAN) {
      dbus_bool_t flag = FALSE;
      dbus_message_iter_get_basic(&variant, &flag);
      value = flag ? "true" : "false";
      have_value = true;
    }
    if (have_value) {
      if (key == "success") {
        *success = value;
        parsed = true;
      } else if (key == "reason") {
        *reason = value;
        parsed = true;
      }
    }
    dbus_message_iter_next(&array);
  }
  return parsed;
}

/// Sends Distributor2.Register and pumps the bus until the reply arrives and,
/// on success, NewEndpoint is delivered to us. Returns the outcome.
PushRegisterResult RegisterOnConnection(DBusConnection* conn, Config& cfg,
                                        const std::string& distributor,
                                        int wait_ms,
                                        ConnectorOutcome* final_outcome) {
  PushRegisterResult out;
  out.push = cfg.push;
  DBusMessage* call = NewStringDictMethodCall(
      distributor.c_str(), kUnifiedPushDistributorInterface, "Register",
      {{"service", kUnifiedPushServiceName},
       {"token", cfg.push.token},
       {"description", "Spark ORG"}});
  if (call == nullptr) {
    out.error = "dbus_unavailable";
    return out;
  }
  dbus_uint32_t serial = 0;
  if (!dbus_connection_send(conn, call, &serial)) {
    dbus_message_unref(call);
    out.error = "dbus_unavailable";
    return out;
  }
  dbus_message_unref(call);
  dbus_connection_flush(conn);

  const auto deadline =
      Clock::now() + std::chrono::milliseconds(std::max(1000, wait_ms));
  bool register_done = false;
  bool register_success = false;
  bool got_endpoint = false;
  bool got_unregistered = false;
  std::string reason;
  std::string call_error;

  while (MillisecondsUntil(deadline) > 0) {
    const int slice = std::max(1, std::min(100, MillisecondsUntil(deadline)));
    if (!dbus_connection_read_write(conn, slice)) break;
    while (DBusMessage* msg = dbus_connection_pop_message(conn)) {
      const int type = dbus_message_get_type(msg);
      if (type == DBUS_MESSAGE_TYPE_METHOD_CALL) {
        const ConnectorOutcome outcome =
            HandleConnectorCall(conn, msg, cfg, /*network_side_effects=*/false);
        if (outcome == ConnectorOutcome::NewEndpoint) got_endpoint = true;
        if (outcome == ConnectorOutcome::Unregistered) got_unregistered = true;
      } else if (type == DBUS_MESSAGE_TYPE_METHOD_RETURN &&
                 dbus_message_get_reply_serial(msg) == serial) {
        std::string success;
        std::string reason_text;
        ParseResultDict(msg, &success, &reason_text);
        register_success = success == "REGISTRATION_SUCCEEDED";
        reason = reason_text;
        if (!success.empty() && success != "REGISTRATION_SUCCEEDED") {
          register_success = false;
        }
        register_done = true;
      } else if (type == DBUS_MESSAGE_TYPE_ERROR &&
                 dbus_message_get_reply_serial(msg) == serial) {
        const char* name = dbus_message_get_error_name(msg);
        const char* text = dbus_message_get_args(msg, nullptr,
                                                 DBUS_TYPE_STRING, &text)
                               ? text
                               : nullptr;
        if (name != nullptr &&
            std::strcmp(name, "org.freedesktop.DBus.Error.ServiceUnknown") ==
                0) {
          call_error = "no_distributor";
        } else {
          call_error = text != nullptr && *text != '\0' ? text : "dbus_unavailable";
        }
        register_done = true;
        register_success = false;
      }
      dbus_message_unref(msg);
    }
    if (register_done) {
      if (!register_success) break;
      if (got_endpoint || got_unregistered) break;
    }
    if (!register_done && (got_endpoint || got_unregistered)) {
      // NewEndpoint should follow the Register reply; keep waiting for it
      // until the deadline so we can distinguish failure from success.
      continue;
    }
  }

  if (!register_done) {
    if (got_endpoint) {
      // A distributor sent the endpoint before the reply; treat it as success
      // and wait no further.
      register_done = true;
      register_success = true;
    } else {
      out.ok = false;
      out.retryable = true;
      out.error = call_error.empty() ? "timeout" : call_error;
      cfg.push.lastError = out.error;
      cfg.Save();
      out.push = cfg.push;
      return out;
    }
  }
  if (!register_success) {
    out.ok = false;
    out.reason = reason;
    if (!call_error.empty()) {
      out.error = call_error;
    } else {
      out.error = NormalizeRegisterReason(reason);
      if (out.error == "network_error") out.retryable = true;
      if (out.error == "action_required") out.actionRequired = true;
    }
    cfg.push.lastError = out.error;
    cfg.Save();
    out.push = cfg.push;
    return out;
  }
  if (got_unregistered) {
    out.ok = false;
    out.error = "unregistered";
    cfg.push.lastError = "unregistered";
    cfg.Save();
    out.push = cfg.push;
    return out;
  }
  if (!got_endpoint) {
    out.ok = true;
    out.retryable = true;
    out.error = "endpoint_pending";
    cfg.push.lastError = "endpoint_pending";
    cfg.Save();
    out.push = cfg.push;
    return out;
  }

  // NewEndpoint handler saved the endpoint; now reconcile the site hook.
  if (cfg.HasCredentials()) {
    const auto api = MakeApiClient(cfg);
    const PushHookSyncResult synced = SyncPushHook(*api, cfg);
    if (!synced.ok && cfg.push.lastError.empty()) {
      cfg.push.lastError = synced.error;
    }
    cfg.Save();
  }
  out.ok = true;
  out.endpoint = cfg.push.endpoint;
  out.error.clear();
  out.push = cfg.push;
  if (final_outcome != nullptr) *final_outcome = ConnectorOutcome::NewEndpoint;
  return out;
}

}  // namespace
#endif  // SPARK_HAVE_DBUS

PushRegisterResult RegisterUnifiedPush(const Config& base, int wait_ms) {
  PushRegisterResult out;
  Config cfg = base;
  out.push = cfg.push;
  if (!cfg.push.enabled) {
    out.error = "disabled";
    return out;
  }
  if (cfg.push.token.empty()) cfg.push.token = NewUnifiedPushToken();

  std::string distributor;
  const auto available = ListUnifiedPushDistributors();
  auto available_has = [&](const std::string& name) {
    return !name.empty() &&
           std::find(available.begin(), available.end(), name) !=
               available.end();
  };
  if (const char* env = std::getenv("UNIFIEDPUSH_DISTRIBUTOR");
      env != nullptr && available_has(env)) {
    distributor = env;
  } else if (available_has(cfg.push.distributor)) {
    distributor = cfg.push.distributor;
  } else if (available.size() == 1) {
    distributor = available.front();
  }
  if (distributor.empty()) {
    out.error = available.empty() ? "no_distributor" : "distributor_required";
    cfg.push.lastError = out.error;
    cfg.Save();
    out.push = cfg.push;
    return out;
  }
  cfg.push.distributor = distributor;
  // Persist the token and distributor before the distributor can call us back.
  cfg.Save();
  out.push = cfg.push;

#ifdef SPARK_HAVE_DBUS
  std::string bus_error;
  DBusConnection* conn = OpenSessionBus(&bus_error);
  if (conn == nullptr) {
    out.error = "dbus_unavailable";
    cfg.push.lastError = out.error;
    cfg.Save();
    out.push = cfg.push;
    return out;
  }
  int name_result = 0;
  if (!RequestServiceName(conn, &name_result)) {
    CloseBus(conn);
    out.error = "dbus_unavailable";
    cfg.push.lastError = out.error;
    cfg.Save();
    out.push = cfg.push;
    return out;
  }
  if (name_result != DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER &&
      name_result != DBUS_REQUEST_NAME_REPLY_ALREADY_OWNER) {
    CloseBus(conn);
    out.error = "service_busy";
    out.retryable = true;
    cfg.push.lastError = out.error;
    cfg.Save();
    out.push = cfg.push;
    return out;
  }

  ConnectorOutcome outcome = ConnectorOutcome::None;
  out = RegisterOnConnection(conn, cfg, distributor, wait_ms, &outcome);
  CloseBus(conn);
  out.push = cfg.push;
  return out;
#else
  (void)wait_ms;
  out.error = "dbus_unavailable";
  cfg.push.lastError = out.error;
  cfg.Save();
  out.push = cfg.push;
  return out;
#endif
}

PushUnregisterResult UnregisterUnifiedPush(const Config& base) {
  PushUnregisterResult out;
  Config cfg = base;
  out.push = cfg.push;
  std::string error;

#ifdef SPARK_HAVE_DBUS
  if (!cfg.push.distributor.empty() && !cfg.push.token.empty()) {
    DBusConnection* conn = OpenSessionBus(&error);
    if (conn != nullptr) {
      DBusMessage* call = NewStringDictMethodCall(
          cfg.push.distributor.c_str(), kUnifiedPushDistributorInterface,
          "Unregister",
          {{"service", kUnifiedPushServiceName},
           {"token", cfg.push.token}});
      if (call != nullptr) {
        dbus_uint32_t serial = 0;
        if (dbus_connection_send(conn, call, &serial)) {
          dbus_connection_flush(conn);
          const auto deadline = Clock::now() + std::chrono::seconds(5);
          bool done = false;
          while (MillisecondsUntil(deadline) > 0 && !done) {
            const int slice =
                std::max(1, std::min(100, MillisecondsUntil(deadline)));
            if (!dbus_connection_read_write(conn, slice)) break;
            while (DBusMessage* msg = dbus_connection_pop_message(conn)) {
              const int type = dbus_message_get_type(msg);
              if (type == DBUS_MESSAGE_TYPE_ERROR &&
                  dbus_message_get_reply_serial(msg) == serial) {
                const char* name = dbus_message_get_error_name(msg);
                if (name == nullptr ||
                    std::strcmp(
                        name,
                        "org.freedesktop.DBus.Error.ServiceUnknown") != 0) {
                  error = "dbus_error";
                }
                done = true;
              } else if (type == DBUS_MESSAGE_TYPE_METHOD_RETURN &&
                         dbus_message_get_reply_serial(msg) == serial) {
                done = true;
              } else if (type == DBUS_MESSAGE_TYPE_METHOD_CALL) {
                ConnectorOutcome ignored = ConnectorOutcome::None;
                HandleConnectorCall(conn, msg, cfg,
                                    /*network_side_effects=*/false);
                (void)ignored;
              }
              dbus_message_unref(msg);
            }
          }
        }
        dbus_message_unref(call);
      }
      CloseBus(conn);
    } else {
      error = "dbus_unavailable";
    }
  }
#endif

  if (cfg.HasCredentials()) {
    const auto api = MakeApiClient(cfg);
    DeletePushHook(*api, cfg);
  } else {
    ClearLocalPushHook(cfg);
  }
  cfg.push.enabled = false;
  cfg.push.endpoint.clear();
  cfg.push.oldEndpoints.clear();
  cfg.push.lastError = error;
  cfg.Save();
  out.ok = error.empty();
  out.error = error;
  out.push = cfg.push;
  return out;
}

int RunUnifiedPushBackground(const std::string& configPath) {
#ifdef SPARK_HAVE_DBUS
  Config cfg = Config::Load(configPath);
  std::string error;
  DBusConnection* conn = OpenSessionBus(&error);
  if (conn == nullptr) return 1;
  int name_result = 0;
  if (!RequestServiceName(conn, &name_result) ||
      (name_result != DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER &&
       name_result != DBUS_REQUEST_NAME_REPLY_ALREADY_OWNER)) {
    CloseBus(conn);
    return 0;
  }

  bool handled = false;
  auto deadline = Clock::now() + std::chrono::seconds(5);
  auto drain_deadline = Clock::time_point::max();
  while (true) {
    const auto active_deadline = handled ? drain_deadline : deadline;
    const int remaining = MillisecondsUntil(active_deadline);
    if (remaining <= 0) break;
    const int slice = std::max(1, std::min(100, remaining));
    if (!dbus_connection_read_write(conn, slice)) break;
    bool got_call_this_round = false;
    while (DBusMessage* msg = dbus_connection_pop_message(conn)) {
      if (dbus_message_get_type(msg) == DBUS_MESSAGE_TYPE_METHOD_CALL) {
        const ConnectorOutcome outcome =
            HandleConnectorCall(conn, msg, cfg, /*network_side_effects=*/true);
        if (outcome != ConnectorOutcome::None) {
          handled = true;
          got_call_this_round = true;
        }
      }
      dbus_message_unref(msg);
    }
    if (got_call_this_round && drain_deadline == Clock::time_point::max()) {
      drain_deadline = Clock::now() + std::chrono::milliseconds(200);
    }
  }
  CloseBus(conn);
  return 0;
#else
  (void)configPath;
  return 1;
#endif
}

}  // namespace spark
