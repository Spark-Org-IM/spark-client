// Tiny helper for tests/test_push_dbus.py: calls RegisterUnifiedPush against
// the fake distributor on the current session bus and prints the outcome.
#include <cstdio>
#include <string>

#include "config.h"
#include "push/service.h"

int main(int argc, char** argv) {
  if (argc < 2) return 2;
  spark::Config config = spark::Config::Load(argv[1]);
  const spark::PushRegisterResult result =
      spark::RegisterUnifiedPush(config, 5000);
  std::printf("ok=%d error=%s endpoint=%s\n", result.ok ? 1 : 0,
              result.error.c_str(), result.endpoint.c_str());
  return result.ok && result.error.empty() ? 0 : 1;
}
