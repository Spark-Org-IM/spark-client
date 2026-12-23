#pragma once

#include <string>
#include <vector>

#include "config.h"

namespace spark {

// Session-bus names (`org.unifiedpush.Distributor.*`) that are currently
// running or activatable.
std::vector<std::string> ListUnifiedPushDistributors();

// Chooses a distributor without prompting: a valid UNIFIEDPUSH_DISTRIBUTOR
// environment value first, then the saved choice, then the only available
// one. Returns an empty string when the user has to choose (several
// distributors, none saved) or none is installed.
std::string ResolveUnifiedPushDistributor(const Config& cfg);

// Random connection token (UUIDv4 format).
std::string NewUnifiedPushToken();

// Human-readable distributor name (strips the D-Bus prefix).
std::string UnifiedPushDistributorLabel(const std::string& name);

}  // namespace spark
