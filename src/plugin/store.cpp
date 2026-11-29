#include "plugin/store.h"

#include <sqlite3.h>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <utility>

#include <toml++/toml.hpp>

#include "util.h"

namespace spark::plugin_store {
namespace {

struct Database {
  sqlite3* handle = nullptr;
  ~Database() {
    if (handle != nullptr) sqlite3_close(handle);
  }
};

bool OpenDatabase(Database& db, std::string& error) {
  std::error_code ec;
  std::filesystem::create_directories(
      std::filesystem::path(DatabasePath()).parent_path(), ec);
  if (ec) {
    error = "cannot create the config directory: " + ec.message();
    return false;
  }
  if (sqlite3_open_v2(DatabasePath().c_str(), &db.handle,
                      SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) !=
      SQLITE_OK) {
    error = "cannot open the extension database";
    return false;
  }
  const char* schema =
      "CREATE TABLE IF NOT EXISTS settings ("
      " plugin TEXT NOT NULL,"
      " key TEXT NOT NULL,"
      " value TEXT NOT NULL,"
      " PRIMARY KEY (plugin, key));";
  char* message = nullptr;
  if (sqlite3_exec(db.handle, schema, nullptr, nullptr, &message) !=
      SQLITE_OK) {
    error = message == nullptr ? "cannot create the settings table"
                               : std::string(message);
    sqlite3_free(message);
    return false;
  }
  return true;
}

nlohmann::json TomlToJson(const toml::node& node) {
  if (node.is_table()) {
    nlohmann::json out = nlohmann::json::object();
    for (const auto& [key, value] : *node.as_table()) {
      out[key.str()] = TomlToJson(value);
    }
    return out;
  }
  if (node.is_array()) {
    nlohmann::json out = nlohmann::json::array();
    for (const auto& value : *node.as_array()) out.push_back(TomlToJson(value));
    return out;
  }
  if (const auto value = node.value<std::string>()) return *value;
  if (const auto value = node.value<int64_t>()) return *value;
  if (const auto value = node.value<double>()) return *value;
  if (const auto value = node.value<bool>()) return *value;
  return nullptr;
}

toml::table JsonToToml(const nlohmann::json& object) {
  toml::table table;
  if (!object.is_object()) return table;
  for (const auto& [key, value] : object.items()) {
    if (value.is_object()) {
      table.insert(key, JsonToToml(value));
    } else if (value.is_array()) {
      toml::array array;
      for (const auto& entry : value) {
        if (entry.is_object()) {
          array.push_back(JsonToToml(entry));
        } else if (entry.is_string()) {
          array.push_back(entry.get<std::string>());
        } else if (entry.is_number_integer()) {
          array.push_back(entry.get<int64_t>());
        } else if (entry.is_number()) {
          array.push_back(entry.get<double>());
        } else if (entry.is_boolean()) {
          array.push_back(entry.get<bool>());
        }
      }
      table.insert(key, std::move(array));
    } else if (value.is_string()) {
      table.insert(key, value.get<std::string>());
    } else if (value.is_number_integer()) {
      table.insert(key, value.get<int64_t>());
    } else if (value.is_number()) {
      table.insert(key, value.get<double>());
    } else if (value.is_boolean()) {
      table.insert(key, value.get<bool>());
    }
  }
  return table;
}

bool Exec(sqlite3* db, const char* sql, std::string& error) {
  char* message = nullptr;
  if (sqlite3_exec(db, sql, nullptr, nullptr, &message) != SQLITE_OK) {
    error = message == nullptr ? std::string(sql) : std::string(message);
    sqlite3_free(message);
    return false;
  }
  return true;
}

bool ReplaceRows(sqlite3* db, const std::string& pluginId,
                 const nlohmann::json& values, std::string& error) {
  if (!Exec(db, "BEGIN IMMEDIATE", error)) return false;
  sqlite3_stmt* remove = nullptr;
  if (sqlite3_prepare_v2(db, "DELETE FROM settings WHERE plugin = ?", -1,
                         &remove, nullptr) != SQLITE_OK) {
    error = sqlite3_errmsg(db);
    Exec(db, "ROLLBACK", error);
    return false;
  }
  sqlite3_bind_text(remove, 1, pluginId.c_str(), -1, SQLITE_TRANSIENT);
  const bool removed = sqlite3_step(remove) == SQLITE_DONE;
  sqlite3_finalize(remove);
  if (!removed) {
    error = sqlite3_errmsg(db);
    Exec(db, "ROLLBACK", error);
    return false;
  }

  sqlite3_stmt* insert = nullptr;
  if (sqlite3_prepare_v2(
          db,
          "INSERT INTO settings (plugin, key, value) VALUES (?, ?, ?)", -1,
          &insert, nullptr) != SQLITE_OK) {
    error = sqlite3_errmsg(db);
    Exec(db, "ROLLBACK", error);
    return false;
  }
  for (const auto& [key, value] : values.items()) {
    const std::string encoded = value.dump();
    sqlite3_reset(insert);
    sqlite3_bind_text(insert, 1, pluginId.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(insert, 2, key.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(insert, 3, encoded.c_str(), -1, SQLITE_TRANSIENT);
    if (sqlite3_step(insert) != SQLITE_DONE) {
      error = sqlite3_errmsg(db);
      sqlite3_finalize(insert);
      Exec(db, "ROLLBACK", error);
      return false;
    }
  }
  sqlite3_finalize(insert);
  return Exec(db, "COMMIT", error);
}

}  // namespace

std::string DataBase() {
  const char* xdg = std::getenv("XDG_DATA_HOME");
  std::string base;
  if (xdg != nullptr && *xdg != '\0') {
    base = xdg;
  } else {
#ifdef _WIN32
    const char* local = std::getenv("LOCALAPPDATA");
    base = local != nullptr && *local != '\0' ? local : HomeDir() + "/AppData";
#else
    base = HomeDir() + "/.local/share";
#endif
  }
  return (std::filesystem::path(base) / "spark-client").string();
}

std::string DatabasePath() {
  return (std::filesystem::path(DataBase()) / "extensions.db").string();
}

std::string DataRoot() {
  return (std::filesystem::path(DataBase()) / "plugin-data").string();
}

std::string DataDir(const std::string& pluginId) {
  return (std::filesystem::path(DataRoot()) / pluginId).string();
}

bool SafeId(const std::string& pluginId) {
  if (pluginId.empty() || pluginId == "." || pluginId == "..") return false;
  return pluginId.find('/') == std::string::npos &&
         pluginId.find('\\') == std::string::npos &&
         pluginId.find(':') == std::string::npos &&
         pluginId.find('\0') == std::string::npos;
}

std::vector<std::string> Plugins() {
  std::vector<std::string> plugins;
  Database db;
  std::string error;
  if (!OpenDatabase(db, error)) return plugins;
  sqlite3_stmt* statement = nullptr;
  if (sqlite3_prepare_v2(db.handle,
                         "SELECT DISTINCT plugin FROM settings ORDER BY plugin",
                         -1, &statement, nullptr) != SQLITE_OK) {
    return plugins;
  }
  while (sqlite3_step(statement) == SQLITE_ROW) {
    const auto* id = reinterpret_cast<const char*>(
        sqlite3_column_text(statement, 0));
    if (id != nullptr) plugins.push_back(id);
  }
  sqlite3_finalize(statement);
  return plugins;
}

nlohmann::json Load(const std::string& pluginId) {
  if (!SafeId(pluginId)) return nlohmann::json::object();
  Database db;
  std::string error;
  if (!OpenDatabase(db, error)) return nlohmann::json::object();

  sqlite3_stmt* statement = nullptr;
  if (sqlite3_prepare_v2(db.handle,
                         "SELECT key, value FROM settings WHERE plugin = ?",
                         -1, &statement, nullptr) != SQLITE_OK) {
    return nlohmann::json::object();
  }
  sqlite3_bind_text(statement, 1, pluginId.c_str(), -1, SQLITE_TRANSIENT);
  nlohmann::json values = nlohmann::json::object();
  while (sqlite3_step(statement) == SQLITE_ROW) {
    const auto* key = reinterpret_cast<const char*>(
        sqlite3_column_text(statement, 0));
    const auto* value = reinterpret_cast<const char*>(
        sqlite3_column_text(statement, 1));
    if (key == nullptr || value == nullptr) continue;
    const nlohmann::json parsed = nlohmann::json::parse(value, nullptr, false);
    if (!parsed.is_discarded()) values[key] = parsed;
  }
  sqlite3_finalize(statement);
  return values;
}

bool Save(const std::string& pluginId, const nlohmann::json& values,
          std::string& error) {
  if (!SafeId(pluginId)) {
    error = "invalid plugin id";
    return false;
  }
  if (!values.is_object()) {
    error = "settings must be a JSON object";
    return false;
  }
  Database db;
  if (!OpenDatabase(db, error)) return false;
  if (!Exec(db.handle, "BEGIN IMMEDIATE", error)) return false;
  sqlite3_stmt* statement = nullptr;
  if (sqlite3_prepare_v2(
          db.handle,
          "INSERT INTO settings (plugin, key, value) VALUES (?, ?, ?) "
          "ON CONFLICT(plugin, key) DO UPDATE SET value = excluded.value",
          -1, &statement, nullptr) != SQLITE_OK) {
    error = sqlite3_errmsg(db.handle);
    Exec(db.handle, "ROLLBACK", error);
    return false;
  }
  for (const auto& [key, value] : values.items()) {
    const std::string encoded = value.dump();
    sqlite3_reset(statement);
    sqlite3_bind_text(statement, 1, pluginId.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(statement, 2, key.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(statement, 3, encoded.c_str(), -1, SQLITE_TRANSIENT);
    if (sqlite3_step(statement) != SQLITE_DONE) {
      error = sqlite3_errmsg(db.handle);
      sqlite3_finalize(statement);
      Exec(db.handle, "ROLLBACK", error);
      return false;
    }
  }
  sqlite3_finalize(statement);
  return Exec(db.handle, "COMMIT", error);
}

bool Replace(const std::string& pluginId, const nlohmann::json& values,
             std::string& error) {
  if (!SafeId(pluginId)) {
    error = "invalid plugin id";
    return false;
  }
  Database db;
  if (!OpenDatabase(db, error)) return false;
  return ReplaceRows(db.handle, pluginId, values, error);
}

std::string ToToml(const nlohmann::json& values) {
  std::ostringstream out;
  out << "# Extension configuration. Only settings are stored here.\n"
      << "# Data (caches, downloads) lives in the XDG data directory and is\n"
      << "# managed from the client (clear / backup / import), not edited.\n\n";
  out << JsonToToml(values) << '\n';
  return out.str();
}

bool FromToml(const std::string& text, nlohmann::json& values,
              std::string& error) {
  try {
    const toml::table table = toml::parse(text);
    const nlohmann::json parsed = TomlToJson(table);
    if (!parsed.is_object()) {
      error = "the config root must be a table";
      return false;
    }
    values = parsed;
    return true;
  } catch (const std::exception& e) {
    error = e.what();
    return false;
  }
}

bool ExportToml(const std::string& pluginId, const std::string& path,
                std::string& error) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out) {
    error = "cannot write " + path;
    return false;
  }
  out << ToToml(Load(pluginId));
  if (!out) {
    error = "cannot write " + path;
    return false;
  }
  return true;
}

bool ImportToml(const std::string& pluginId, const std::string& path,
                std::string& error) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    error = "cannot read " + path;
    return false;
  }
  std::ostringstream buffer;
  buffer << in.rdbuf();
  nlohmann::json values;
  if (!FromToml(buffer.str(), values, error)) return false;
  return Replace(pluginId, values, error);
}

bool EditToml(const std::string& pluginId, std::string& error) {
  const auto path = WriteTempFile("spark-extension-" + pluginId, ToToml(Load(pluginId)));
  if (!path) {
    error = "cannot create a temporary file";
    return false;
  }
  const bool edited = EditFile(*path);
  if (!edited) {
    std::remove(path->c_str());
    error = "editor exited with an error";
    return false;
  }
  const bool ok = ImportToml(pluginId, *path, error);
  std::remove(path->c_str());
  return ok;
}

bool ClearData(const std::string& pluginId, std::string& error) {
  if (!SafeId(pluginId)) {
    error = "invalid plugin id";
    return false;
  }
  std::error_code ec;
  std::filesystem::remove_all(DataDir(pluginId), ec);
  if (ec) {
    error = "cannot remove " + DataDir(pluginId) + ": " + ec.message();
    return false;
  }
  return true;
}

bool BackupData(const std::string& pluginId, const std::string& directory,
                std::string& error) {
  if (!SafeId(pluginId)) {
    error = "invalid plugin id";
    return false;
  }
  const std::filesystem::path source(DataDir(pluginId));
  std::error_code ec;
  if (!std::filesystem::exists(source, ec)) {
    error = "no data for " + pluginId;
    return false;
  }
  const std::filesystem::path target =
      std::filesystem::path(directory) / pluginId;
  if (std::filesystem::exists(target, ec)) {
    error = "backup target already exists: " + target.string();
    return false;
  }
  std::filesystem::create_directories(target.parent_path(), ec);
  std::filesystem::copy(source, target,
                        std::filesystem::copy_options::recursive, ec);
  if (ec) {
    error = "cannot copy data: " + ec.message();
    return false;
  }
  return true;
}

bool ImportData(const std::string& pluginId, const std::string& directory,
                std::string& error) {
  if (!SafeId(pluginId)) {
    error = "invalid plugin id";
    return false;
  }
  const std::filesystem::path source =
      std::filesystem::path(directory) / pluginId;
  std::error_code ec;
  if (!std::filesystem::exists(source, ec)) {
    error = "backup not found: " + source.string();
    return false;
  }
  const std::filesystem::path target(DataDir(pluginId));
  std::filesystem::remove_all(target, ec);
  if (ec) {
    error = "cannot replace " + target.string() + ": " + ec.message();
    return false;
  }
  std::filesystem::create_directories(target.parent_path(), ec);
  std::filesystem::copy(source, target,
                        std::filesystem::copy_options::recursive, ec);
  if (ec) {
    error = "cannot copy data: " + ec.message();
    return false;
  }
  return true;
}

}  // namespace spark::plugin_store
