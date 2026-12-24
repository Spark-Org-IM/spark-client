#include "push/service.h"

#include "push/payload.h"
#include "push/process.h"
#include "util.h"

namespace spark {

int RunUnifiedPushClick(const std::string& descriptorJson) {
  const auto payload = PushPayloadFromJson(descriptorJson);
  if (!payload) return 1;

  if (payload->approval) {
    return SpawnFrontendOpen(descriptorJson) ? 0 : 1;
  }
  if (!PushNoticeItemId(*payload).empty()) {
    return SpawnFrontendOpen(descriptorJson) ? 0 : 1;
  }
  if (!payload->link.empty()) {
    return OpenUrl(payload->link) ? 0 : 1;
  }
  return SpawnFrontendOpen(descriptorJson) ? 0 : 1;
}

}  // namespace spark
