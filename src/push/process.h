#pragma once

#include <string>
#include <vector>

namespace spark {

// Path of the running executable (resolved through /proc/self/exe on Linux).
std::string SelfExecutablePath();

// Looks for `name` next to the running executable first, then in PATH.
std::string FindSiblingOrPath(const std::string& name);

// Starts `exe` with `args` detached (double fork, stdio redirected to
// /dev/null). Returns false when the process could not be started.
bool SpawnDetached(const std::string& exe,
                   const std::vector<std::string>& args);

// Starts spark-client (next to the running binary or in PATH) with `args`.
bool SpawnSparkClient(const std::vector<std::string>& args);

// Starts the graphical frontend to handle an in-app push action (the JSON
// descriptor for --unifiedpush-open). Returns false when no frontend exists.
bool SpawnFrontendOpen(const std::string& descriptorJson);

}  // namespace spark
