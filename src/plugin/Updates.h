#pragma once

// What is left of updating the plugins the user has installed, now that
// the plugin library is gone (lean branch): whether a package put over
// an installed copy asks for more than the one installed (review,
// widening), the swap of a folder for a newer one (replace), and the
// recovery at start (prepare -- what an earlier run kept aside for the
// next start, and what an interrupted swap left). No window and no
// timer here: the service that drives these lives in the app.

#include "Install.h"

#include <QList>
#include <QSettings>
#include <QString>
#include <QStringList>

#include <functional>
#include <utility>

namespace ws::plugin {
class Host;
}

namespace ws::plugin::updates {

// Why `candidate` may not replace `installed`, or empty: it asks for more
// (permissions, the paths it reads, the ports it opens, a sandbox loosened, a
// program where there was none), or, when it is on, for permissions the
// installed one did not need the user's yes for.
QString widening(const Manifest& installed, const Manifest& candidate, const QStringList& confirmed, bool enabled);
// The whole check of a package before it replaces the installed copy: it is
// the plugin and version named, newer, for this Win顺, and
// widening() finds nothing (not asked of Win顺's own: officialPluginId).
// Why not, or empty.
QString review(const Manifest& installed, const Manifest& candidate, QStringView id, QStringView version, QStringView appVersion,
    const QStringList& confirmed, bool enabled);

// A newer version of a plugin that is on, naming permissions the user has not
// said yes to: those names (empty: nothing to ask, the plugin is off, or it
// was never confirmed -- turning it on asks then). The 更新并允许 question.
QStringList permissionsToAllow(const Manifest& candidate, bool enabled, const QStringList& confirmed);
// Confirmed= once the user said yes to `manifest`: its permission names ("none" for no permission at all, and for notifications alone).
QStringList confirmedFor(const Manifest& manifest);

// Puts `candidate` in the place of the plugin of its id in `userDir`: its
// program is asked to leave (up to `waitMs`, the event loop running), then
// install::place(), then the candidate's folder is discarded. Empty on
// success, else why not (what was there is left as it was). The caller holds
// the plugin's claim: this runs an event loop. `asideForeignTo`: as
// install::place()'s, for a folder there that is no installed plugin.
QString replace(Host& host, install::Candidate& candidate, const QString& userDir, int waitMs = 2500, const QString& asideForeignTo = {});

struct Applied {
    QString id, version, from, error;
    bool dropped = false; // the stage is gone, not applied
};
// At start, before the Host is made: puts back what an interrupted swap left
// aside, applies what was staged (checking it again against the plugin as it
// is now), and clears what nothing records out of `stagingRoot`.
// `switchOf(id)`: whether the plugin is on, and what the user said yes to.
// `bundledDir`: the folder the bundled plugins came in, for sweeping the
// removal holders a residue deletion there left; empty: none.
QList<Applied> prepare(const QString& stagingRoot, const QString& userDir, QSettings& state, QStringView appVersion,
    const std::function<std::pair<bool, QStringList>(const QString& id)>& switchOf, const QString& bundledDir = {});

} // namespace ws::plugin::updates
