#include "instance_sync.h"

#include "i18n.h"

#include <utility>

#include "service_source.h"

namespace spark {

void StartInstanceSync(Config& cfg, Worker& worker,
                       std::function<void(const InstanceSyncApply&)> done,
                       std::function<bool()> still_current) {
  const Config snapshot = cfg;
  worker.Submit([&cfg, &worker, snapshot, done = std::move(done),
                  still_current = std::move(still_current)]() mutable {
    Config working = snapshot;
    const SyncOutcome outcome = SyncInstanceConfig(working);
    worker.Post([&cfg, working, outcome, done = std::move(done),
                 still_current = std::move(still_current)]() mutable {
      InstanceSyncApply applied;
      applied.error = outcome.error;
      // A newer user action may have changed the addresses while the sync was
      // in flight; in that case both the result and the error are stale, but
      // the caller still needs its completion callback to clear its flags.
      if (still_current && !still_current()) {
        applied.stale = true;
        if (done) done(applied);
        return;
      }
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
      // A rejected credential on the new main server or a changed forum
      // server clears the local login rather than carrying old credentials to
      // a different host.
      if (outcome.mainSignedOut) {
        cfg.token = StoredToken{};
        cfg.session = StoredSession{};
      }
      if (outcome.forumSignedOut) {
        cfg.forum = ForumAccount{};
      }
      const bool saved = cfg.Save();

      applied.ok = saved;
      if (!saved) {
        applied.error =
            cfg.loadError.empty()
                ? Tr("无法保存配置", "Could not save the configuration")
                : cfg.loadError;
      }
      applied.mainSignedOut = outcome.mainSignedOut;
      applied.forumSignedOut = outcome.forumSignedOut;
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
