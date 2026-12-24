#pragma once

#include <functional>
#include <string>

#include "config.h"
#include "worker.h"

namespace spark {

// Result of one service-source sync, delivered on the UI thread.
struct InstanceSyncApply {
  bool ok = false;
  std::string error;
  bool mainChanged = false;
  bool statusChanged = false;
  bool forumChanged = false;
  // Set when the new address could not be adopted: `*Rejected` means the old
  // token was refused, `*Held` also covers unreachable servers.
  bool mainHeld = false;
  bool mainRejected = false;
  bool forumHeld = false;
  bool forumRejected = false;
  bool mainSignedOut = false;
  bool forumSignedOut = false;
  // The frontend asked to drop a superseded result: nothing was written, and
  // the callback still runs so the caller can clear its "sync running" state.
  bool stale = false;
  std::string mainUrl;
  std::string statusUrl;
  std::string forumUrl;
};

// Runs the service-source sync for `cfg` on `worker`, merges the refreshed
// auto_* values on the UI thread and saves the config when the sync succeeded.
// `done` is posted back through the worker, so frontends may touch widgets.
//
// `still_current` is optional. It runs on the UI thread right before the merge
// and lets a frontend drop a result that a newer user action has superseded;
// when it returns false nothing is written and `done` is called with
// `stale = true` so the caller can clear its "sync in progress" state.
//
// Call on the UI thread. Callers own the "sync in progress" state and are
// expected to ignore overlapping calls; the sync never mutates `cfg` on a
// worker thread.
void StartInstanceSync(Config& cfg, Worker& worker,
                       std::function<void(const InstanceSyncApply&)> done,
                       std::function<bool()> still_current = nullptr);

}  // namespace spark
