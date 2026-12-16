#include "PendingNotices.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QUuid>

#include <algorithm>
#include <utility>

using namespace Qt::StringLiterals;

namespace ws {

bool PendingNoticeQueue::contains(const QString& key) const
{
    return std::ranges::any_of(m_notices, [&](const PendingNotice& n) { return n.key == key; });
}

int PendingNoticeQueue::expire(qint64 nowMs)
{
    QList<std::function<void()>> callbacks;
    int removed = 0;
    for (qsizetype i = m_notices.size() - 1; i >= 0; --i) {
        if (nowMs - m_notices.at(i).createdMs <= kLifetimeMs)
            continue;
        ++removed;
        if (m_notices.at(i).onExpire)
            callbacks.prepend(std::move(m_notices[i].onExpire));
        m_notices.removeAt(i);
    }
    // After the removal: a callback may queue a fresh entry (a failure
    // still going on), which must not be swept by this same pass.
    for (const auto& callback : callbacks)
        callback();
    return removed;
}

void PendingNoticeQueue::enqueue(PendingNotice notice, qint64 nowMs)
{
    expire(nowMs);
    if (notice.key.isEmpty())
        notice.key = notice.title;
    if (notice.key.isEmpty() && notice.text.isEmpty())
        return;
    if (notice.createdMs <= 0)
        notice.createdMs = nowMs;
    if (nowMs - notice.createdMs > kLifetimeMs) { // already stale: never queued, never told
        if (notice.onExpire)
            notice.onExpire();
        return;
    }
    for (PendingNotice& held : m_notices) {
        if (held.key != notice.key)
            continue;
        // The same failure again: the words and the time are new, the place
        // in the queue and the title stay, and the new owner's callbacks
        // take over from the old one's.
        held.text = notice.text;
        held.severity = notice.severity;
        held.createdMs = notice.createdMs;
        held.onDismiss = std::move(notice.onDismiss);
        held.onExpire = std::move(notice.onExpire);
        return;
    }
    QList<std::function<void()>> evicted;
    while (count() >= kMax) {
        if (m_notices.first().onExpire)
            evicted.append(std::move(m_notices.first().onExpire));
        m_notices.removeFirst();
    }
    m_notices.append(std::move(notice));
    for (const auto& callback : evicted)
        callback();
}

bool PendingNoticeQueue::dismissCurrent(qint64 nowMs)
{
    if (m_notices.isEmpty())
        return false;
    const QString head = m_notices.first().key;
    expire(nowMs);
    if (m_notices.isEmpty() || m_notices.first().key != head)
        return false; // what was clicked had just expired; the next entry is not consumed unseen
    PendingNotice taken = std::move(m_notices.first());
    m_notices.removeFirst();
    if (taken.onDismiss)
        taken.onDismiss();
    return true;
}

bool PendingNoticeQueue::cancel(const QString& key)
{
    const auto it = std::ranges::find(m_notices, key, &PendingNotice::key);
    if (it == m_notices.end())
        return false;
    m_notices.erase(it);
    return true;
}

QString PendingNoticeQueue::statusLine() const
{
    if (m_notices.isEmpty())
        return {};
    const PendingNotice& head = m_notices.first();
    const QString words = head.title.isEmpty() ? head.text
        : head.text.isEmpty()                  ? head.title
                                               : head.title + u"："_s + head.text;
    return QCoreApplication::translate("ws::PendingNoticeQueue", "待确认 %1 条 · %2（点击确认）")
        .arg(count())
        .arg(words);
}

namespace pendingnoticefile {
namespace {

constexpr int kVersion = 1;
constexpr qsizetype kTitleLimit = 200;
constexpr qsizetype kTextLimit = 500;
constexpr qint64 kFileLimit = 64 * 1024;

// When a notice file counts as made: its createdMs, or the file's own time
// when it cannot be read as one (the importer's problem, pruned by age).
qint64 madeMs(const QFileInfo& file)
{
    QFile in(file.absoluteFilePath());
    if (in.open(QIODevice::ReadOnly) && in.size() <= kFileLimit) {
        const QJsonObject json = QJsonDocument::fromJson(in.readAll()).object();
        const qint64 created = json.value(u"createdMs"_s).toInteger();
        if (created > 0)
            return created;
    }
    return file.lastModified().toMSecsSinceEpoch();
}

} // namespace

bool write(const QString& dir, const QString& key, const QString& title, const QString& text,
    const QString& severity, qint64 nowMs)
{
    QDir folder(dir);
    if (!folder.exists() && !QDir().mkpath(dir))
        return false;
    // Prune before writing: past the lifetime, then oldest beyond the cap
    // (the new file included in the count).
    QList<std::pair<qint64, QFileInfo>> files;
    for (const QFileInfo& file : folder.entryInfoList({u"*.json"_s}, QDir::Files))
        files.append({madeMs(file), file});
    std::ranges::sort(files, {}, &std::pair<qint64, QFileInfo>::first);
    for (qsizetype i = files.size() - 1; i >= 0; --i) {
        if (nowMs - files.at(i).first > PendingNoticeQueue::kLifetimeMs
            && QFile::remove(files.at(i).second.absoluteFilePath()))
            files.removeAt(i);
    }
    for (qsizetype i = 0; i + PendingNoticeQueue::kMax <= files.size(); ++i)
        QFile::remove(files.at(i).second.absoluteFilePath());

    const QJsonObject json {{u"version"_s, kVersion},
        {u"key"_s, key},
        {u"title"_s, title.left(kTitleLimit)},
        {u"text"_s, text.left(kTextLimit)},
        {u"createdMs"_s, nowMs},
        {u"severity"_s, severity}};
    const QString name = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const QString temporary = folder.filePath(name + u".tmp"_s);
    {
        QFile out(temporary);
        if (!out.open(QIODevice::WriteOnly) || out.write(QJsonDocument(json).toJson(QJsonDocument::Compact)) < 0
            || !out.flush()) {
            QFile::remove(temporary);
            return false;
        }
    }
    if (!QFile::rename(temporary, folder.filePath(name + u".json"_s))) {
        QFile::remove(temporary);
        return false;
    }
    return true;
}

int importInto(const QString& dir, PendingNoticeQueue& queue, qint64 nowMs,
    const std::function<void(const QString&)>& log)
{
    const QDir folder(dir);
    if (!folder.exists())
        return 0;
    const auto say = [&](const QString& words) {
        if (log)
            log(words);
    };
    // Claimed leftovers of an import that died halfway are taken in too.
    const QList<QFileInfo> files = folder.entryInfoList({u"*.json"_s, u"*.claimed-*"_s}, QDir::Files);
    struct Claimed {
        PendingNotice notice;
        QString path; // the claimed file, deleted once queued
        QString name; // as found, for the log and to break createdMs ties
    };
    QList<Claimed> claimedNotices;
    for (const QFileInfo& file : files) {
        // Claim by renaming first: a notice written meanwhile is a new file
        // and untouched, and another importer loses the rename and skips.
        const QString claimed = file.absoluteFilePath() + u".claimed-%1-%2"_s.arg(QCoreApplication::applicationPid())
                                    .arg(QUuid::createUuid().toString(QUuid::WithoutBraces));
        if (!QFile::rename(file.absoluteFilePath(), claimed))
            continue;
        QFile in(claimed);
        if (!in.open(QIODevice::ReadOnly)) {
            // Not deleted: read again at the next import.
            say(u"pending notice %1 not read (%2), left for the next import"_s.arg(file.fileName(), in.errorString()));
            continue;
        }
        const QByteArray bytes = in.size() <= kFileLimit ? in.readAll() : QByteArray();
        in.close();
        const QJsonObject json = QJsonDocument::fromJson(bytes).object();
        PendingNotice notice;
        notice.key = json.value(u"key"_s).toString();
        notice.title = json.value(u"title"_s).toString();
        notice.text = json.value(u"text"_s).toString();
        notice.severity = json.value(u"severity"_s).toString();
        notice.createdMs = json.value(u"createdMs"_s).toInteger();
        const bool sound = json.value(u"version"_s).toInt() == kVersion && !notice.key.isEmpty()
            && (!notice.title.isEmpty() || !notice.text.isEmpty()) && notice.createdMs > 0;
        if (!sound) {
            say(u"pending notice %1 is not a notice file, deleted"_s.arg(file.fileName()));
            QFile::remove(claimed);
            continue;
        }
        if (nowMs - notice.createdMs > PendingNoticeQueue::kLifetimeMs) {
            say(u"pending notice %1 (%2) expired untold, deleted"_s.arg(file.fileName(), notice.key));
            QFile::remove(claimed);
            continue;
        }
        claimedNotices.append({std::move(notice), claimed, file.fileName()});
    }
    // Oldest first by the time the notice itself carries, not the file's:
    // notices written in the same filesystem tick share an mtime, and the
    // folder's order for them is their random names', so mtime order made
    // the queue's head a coin toss.
    std::ranges::sort(claimedNotices, [](const Claimed& a, const Claimed& b) {
        return a.notice.createdMs != b.notice.createdMs ? a.notice.createdMs < b.notice.createdMs
                                                        : a.name < b.name;
    });
    int imported = 0;
    for (Claimed& entry : claimedNotices) {
        queue.enqueue(std::move(entry.notice), nowMs);
        ++imported;
        if (!QFile::remove(entry.path))
            say(u"pending notice %1 queued but its file stays; the key dedups it next time"_s.arg(entry.name));
    }
    return imported;
}

} // namespace pendingnoticefile

} // namespace ws
