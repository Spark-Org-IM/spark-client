#include "instance_sync.h"

#include <utility>

#include "service_source.h"

namespace spark {

void StartInstanceSync(Config& cfg, Worker& worker,
                       std::function<void(const InstanceSyncApply&)> done) {
  const Config snapshot = cfg;
  worker.Submit([&cfg, &worker, snapshot, done = std::move(done)]() mutable {
    Config working = snapshot;
    const SyncOutcome outcome = SyncInstanceConfig(working);
    worker.Post([&cfg, working, outcome,
                 done = std::move(done)]() mutable {
      InstanceSyncApply applied;
      applied.error = outcome.error;
      if (!outcome.success) {
        if (done) done(applied);
        return;
      }

      const std::string oldMain = cfg.EffectiveMain();
      const std::string oldStatus = cfg.EffectiveStatus();
      const std::string oldForum = cfg.EffectiveForum();
      cfg.instance.autoMain = working.instance.autoMain;
      cfg.instance.autoStatus = working.instance.autoStatus;
      cfg.instance.autoForum = working.instance.autoForum;
      cfg.Save();

      applied.ok = true;
      applied.mainHeld = outcome.mainHeld;
      applied.mainRejected = outcome.mainRejected;
      applied.forumHeld = outcome.forumHeld;
      applied.forumRejected = outcome.forumRejected;
      applied.mainUrl = cfg.EffectiveMain();
      applied.statusUrl = cfg.EffectiveStatus();
      applied.forumUrl = cfg.EffectiveForum();
      applied.mainChanged = applied.mainUrl != oldMain;
      applied.statusChanged = applied.statusUrl != oldStatus;
      applied.forumChanged = applied.forumUrl != oldForum;
      if (done) done(applied);
    });
  });
}

}  // namespace spark
