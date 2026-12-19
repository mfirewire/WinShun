#include "Updates.h"

#include "Host.h"
#include "RemovedPlugins.h"
#include "SafeRemove.h"

#include <QCoreApplication>
#include <QDebug>
#include <QDeadlineTimer>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSet>

using namespace Qt::StringLiterals;

namespace ws::plugin::updates {

namespace {

bool isLink(const QString& path)
{
    const QFileInfo info(path);
    return info.isJunction() || info.isSymLink();
}

bool containsNoCase(const QStringList& list, const QString& item) { return list.contains(item, Qt::CaseInsensitive); }

// The first of `have` that `allowed` does not have, or empty.
QString firstNotIn(const QStringList& have, const QStringList& allowed)
{
    for (const QString& item : have) {
        if (!containsNoCase(allowed, item))
            return item;
    }
    return {};
}

QString key(const char* what, const QString& id) { return u"PluginUpdates/"_s + QLatin1StringView(what) + u'/' + id; }

void removeStage(QSettings& state, const QString& id)
{
    for (const char* what : {"Staged", "StagedFrom", "StagedDir", "StagedTries"})
        state.remove(key(what, id));
}

// A folder of ours to remove, by safe removal (SafeRemove.h): a link is
// removed as a link alone, links inside are never followed, and a failure
// keeps what is left (a `.winshun-remove-<uuid>` holder) for the next start.
void removeFolder(const QString& dir)
{
    if (dir.isEmpty())
        return;
    if (const QString why = saferemove::removeTree(dir); !why.isEmpty())
        qWarning().noquote() << "Plugin updates:" << why;
}

// What an interrupted install::place() left: <userDir>\.winshun-update-XXXXXX\plugin
// is the old version put aside. If the plugin's own folder is missing (or
// half there), the old one goes back; else it is the leftover of a swap that
// finished, and goes.
void repairInterruptedSwaps(const QString& userDir)
{
    const QDir user(userDir);
    // What a removal could not delete after moving it out of the way
    // (a file held open then): its program has had a restart to let go.
    saferemove::sweepHolders(userDir);
    for (const QString& name : user.entryList({u".winshun-update-*"_s}, QDir::Dirs | QDir::Hidden | QDir::NoDotAndDotDot)) {
        const QString holder = user.filePath(name);
        const QString aside = holder + u"/plugin"_s;
        if (!QFileInfo::exists(aside)) {
            removeFolder(holder); // nothing aside: an empty holder
            continue;
        }
        if (isLink(aside)) {
            qWarning().noquote() << "Plugin updates: leaving" << aside << "alone, it is a link";
            continue;
        }
        QString error;
        const std::optional<Manifest> old = Manifest::load(aside + u"/plugin.json"_s, &error);
        if (!old) {
            removeFolder(holder);
            continue;
        }
        const QString target = user.filePath(old->id);
        if (QFileInfo::exists(target + u"/plugin.json"_s)) {
            removeFolder(holder); // the new one is whole: the old is the leftover
            continue;
        }
        if (isLink(target)) {
            qWarning().noquote() << "Plugin updates: leaving" << target << "alone, it is a link";
            continue;
        }
        removeFolder(target); // half of the new one
        if (QDir().rename(aside, target)) {
            qInfo().noquote() << "Plugin updates: put back" << old->id << old->version << "after an interrupted update";
            removeFolder(holder);
        } else
            qWarning().noquote() << "Plugin updates: could not put back" << aside;
    }
}

} // namespace

QStringList permissionsToAllow(const Manifest& candidate, bool enabled, const QStringList& confirmed)
{
    if (!enabled || confirmed.isEmpty())
        return {};
    return install::unconfirmed(candidate, confirmed);
}

QStringList confirmedFor(const Manifest& manifest)
{
    QStringList names = manifest.permissions.names();
    // notifications alone confirms as "none": it is never asked about
    // (install::unconfirmed), so it must not be recorded either.
    names.removeAll(QStringLiteral("notifications"));
    if (names.isEmpty())
        names = {QStringLiteral("none")};
    return names;
}

QString widening(const Manifest& installed, const Manifest& candidate, const QStringList& confirmed, bool enabled)
{
    const Permissions& was = installed.permissions;
    const Permissions& now = candidate.permissions;
    QStringList more; // the permission names the candidate adds
    for (const QString& name : now.names()) {
        if (name.compare(u"notifications"_s, Qt::CaseInsensitive) == 0)
            continue; // gone: a toast lands in the footer, never re-asked
        if (!containsNoCase(was.names(), name) && !containsNoCase(more, name))
            more.push_back(name);
    }
    const std::uint32_t added = now.flags & ~was.flags
        & ~static_cast<std::uint32_t>(Permission::Notifications);
    if (!more.isEmpty() || added != 0)
        return u"要更多权限：%1"_s.arg(more.join(u"、"_s));
    if (const QString path = firstNotIn(now.readPaths, was.readPaths); !path.isEmpty())
        return u"要读更多的路径：%1"_s.arg(path);
    if (const QString port = firstNotIn(now.listens, was.listens); !port.isEmpty())
        return u"要开更多的端口：%1"_s.arg(port);
    if (candidate.runtime && !installed.runtime)
        return u"多了要运行的程序"_s;
    if (candidate.runtime && installed.runtime && installed.runtime->sandbox == SandboxLevel::Strict
        && candidate.runtime->sandbox == SandboxLevel::Normal)
        return u"沙箱放宽了"_s;
    if (enabled) {
        const QStringList before = install::unconfirmed(installed, confirmed);
        if (const QString name = firstNotIn(install::unconfirmed(candidate, confirmed), before); !name.isEmpty())
            return u"要你还没同意过的权限：%1"_s.arg(name);
    }
    return {};
}

QString review(const Manifest& installed, const Manifest& candidate, QStringView id, QStringView version, QStringView appVersion,
    const QStringList& confirmed, bool enabled)
{
    if (candidate.id != id)
        return u"包里的插件是 %1，不是 %2"_s.arg(candidate.id, id);
    if (candidate.version != version)
        return u"包里的版本是 %1，列表说是 %2"_s.arg(candidate.version, version);
    if (compareVersions(candidate.version, installed.version) <= 0)
        return u"包的版本 %1 不比已装的 %2 新"_s.arg(candidate.version, installed.version);
    if (!candidate.minWinShun.isEmpty() && compareVersions(candidate.minWinShun, appVersion) > 0)
        return u"要 Win顺 %1 或更新"_s.arg(candidate.minWinShun);
    if (officialPluginId(candidate.id)) // Win顺's own: whatever it asks for
        return {};
    return widening(installed, candidate, confirmed, enabled);
}

QString replace(Host& host, install::Candidate& candidate, const QString& userDir, int waitMs, const QString& asideForeignTo)
{
    if (!candidate.manifest)
        return candidate.error.isEmpty() ? u"不是可用的插件"_s : candidate.error;
    const QString id = candidate.manifest->id;
    host.stop(id); // its program, if running, lets go of its folder
    // A moment for the process to leave (shutdown is asked for, then the job ends it).
    const QDeadlineTimer deadline(waitMs);
    while (!deadline.hasExpired()) {
        const Host::State::Status s = host.state(id).status;
        if (s != Host::State::Status::Running && s != Host::State::Status::Starting)
            break;
        QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
    }
    QString error;
    const QString placed = install::place(candidate, userDir, &error, asideForeignTo);
    install::discard(candidate);
    return placed.isEmpty() ? error : QString();
}

QList<Applied> prepare(const QString& stagingRoot, const QString& userDir, QSettings& state, QStringView appVersion,
    const std::function<std::pair<bool, QStringList>(const QString& id)>& switchOf, const QString& bundledDir)
{
    QList<Applied> applied;
    repairInterruptedSwaps(userDir);
    // The bundled folder's removal holders too (a residue deleted from the
    // settings page, B7.1): same sweep, failures kept for the next start.
    saferemove::sweepHolders(bundledDir);

    // Records of the library era nothing reads any more (the applied-update
    // notice and the dismissed list went with the library, B4.3): stock
    // from an upstream install is cleared, and nothing writes them again.
    for (const QString& group : {u"Updated"_s, u"UpdatedFrom"_s, u"UpdatedAt"_s, u"Dismissed"_s})
        state.remove(u"PluginUpdates/"_s + group);

    state.beginGroup(u"PluginUpdates/Staged"_s);
    const QStringList ids = state.childKeys();
    state.endGroup();
    for (const QString& id : ids) {
        Applied a;
        a.id = id;
        a.version = state.value(key("Staged", id)).toString();
        a.from = state.value(key("StagedFrom", id)).toString();
        const QString dir = state.value(key("StagedDir", id)).toString();
        const auto drop = [&](const QString& why) {
            qInfo().noquote() << "Plugin updates: dropped the staged" << id << a.version << "-" << why;
            removeFolder(dir);
            removeStage(state, id);
            a.error = why;
            a.dropped = true;
        };
        QString error;
        const std::optional<Manifest> installed = Manifest::load(QDir(userDir).filePath(id + u"/plugin.json"_s), &error);
        // A staged update of a removed official plugin (lean B7.1) is
        // never applied: the stage goes, the record with it.
        if (removedOfficialPluginId(id)) {
            drop(u"a removed official plugin"_s);
            applied.push_back(a);
            continue;
        }
        std::optional<install::Candidate> candidate;
        if (!validPluginId(id) || dir.isEmpty())
            drop(u"the record is no good"_s);
        else if (!installed)
            drop(u"the plugin is no longer there"_s);
        else if (isLink(QDir(userDir).filePath(id)))
            drop(u"the plugin is a link"_s);
        else if (compareVersions(installed->version, a.from) != 0)
            drop(u"the installed version is %1, not %2"_s.arg(installed->version, a.from));
        else if (!(candidate = install::adopt(dir)) || !candidate->manifest)
            drop(candidate ? candidate->error : u"the staged folder is gone"_s);
        else {
            const auto [enabled, confirmed] = switchOf(id);
            if (const QString why = review(*installed, *candidate->manifest, id, a.version, appVersion, confirmed, enabled); !why.isEmpty()) {
                drop(why);
            } else if (QString placeError; install::place(*candidate, userDir, &placeError).isEmpty()) {
                // Locked (its program still running?): once more at the next start.
                const int tries = state.value(key("StagedTries", id), 0).toInt() + 1;
                if (tries >= 2)
                    drop(placeError);
                else {
                    state.setValue(key("StagedTries", id), tries);
                    a.error = placeError;
                    qWarning().noquote() << "Plugin updates: could not apply the staged" << id << a.version << "-" << placeError;
                }
            } else {
                install::discard(*candidate);
                removeStage(state, id);
                qInfo().noquote() << "Plugin updates: applied the staged" << id << a.from << "->" << a.version;
            }
        }
        applied.push_back(a);
    }
    state.sync();

    // Whatever the records do not name goes.
    QSet<QString> kept;
    state.beginGroup(u"PluginUpdates/StagedDir"_s);
    for (const QString& id : state.childKeys())
        kept.insert(QDir::cleanPath(state.value(id).toString()).toLower());
    state.endGroup();
    const QDir root(stagingRoot);
    for (const QString& idDir : root.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        const QDir inner(root.filePath(idDir));
        for (const QString& name : inner.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
            if (!kept.contains(QDir::cleanPath(inner.filePath(name)).toLower()))
                removeFolder(inner.filePath(name));
        }
        for (const QString& file : inner.entryList(QDir::Files))
            QFile::remove(inner.filePath(file));
        if (inner.isEmpty(QDir::AllEntries | QDir::NoDotAndDotDot))
            QDir().rmdir(inner.path());
    }
    return applied;
}

} // namespace ws::plugin::updates
