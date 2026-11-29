#pragma once

#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace spark::plugin_store {

// Core configuration lives in <config dir>/main.toml. Extension settings and
// all other writable state stay under the XDG data directory, so the config
// root only ever contains main.toml:
//   <data dir>/spark-client/extensions.db      (plugins and extensions)
//   <data dir>/spark-client/plugin-data/<id>/  (caches, downloaded files)
std::string DataBase();
std::string DatabasePath();
std::string DataRoot();
std::string DataDir(const std::string& pluginId);

// Plugin ids become table keys and directory names; reject anything that
// could escape either namespace.
bool SafeId(const std::string& pluginId);

// Settings are one JSON object per plugin, stored as key/value rows where the
// value is JSON text. Load() returns {} for an unknown plugin.
// Plugin ids that have at least one settings row.
std::vector<std::string> Plugins();
nlohmann::json Load(const std::string& pluginId);
// Merges `values` into the plugin's rows.
bool Save(const std::string& pluginId, const nlohmann::json& values,
          std::string& error);
// Replaces every row for the plugin (used by the TOML import).
bool Replace(const std::string& pluginId, const nlohmann::json& values,
             std::string& error);

// Config <-> TOML for the editor workflow. Only settings are exported; data
// is not touched.
std::string ToToml(const nlohmann::json& values);
bool FromToml(const std::string& text, nlohmann::json& values,
              std::string& error);
bool ExportToml(const std::string& pluginId, const std::string& path,
                std::string& error);
bool ImportToml(const std::string& pluginId, const std::string& path,
                std::string& error);
// Blocking convenience for the CLI: temp file, $VISUAL/$EDITOR/editor, import.
bool EditToml(const std::string& pluginId, std::string& error);

// Data management. `directory` for Backup/Import is a parent directory:
//   backup:  <directory>/<plugin id>/...
//   import:  reads <directory>/<plugin id>/... and replaces the live data.
bool ClearData(const std::string& pluginId, std::string& error);
bool BackupData(const std::string& pluginId, const std::string& directory,
                std::string& error);
bool ImportData(const std::string& pluginId, const std::string& directory,
                std::string& error);

}  // namespace spark::plugin_store
