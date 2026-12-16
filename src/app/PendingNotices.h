#pragma once

#include <QList>
#include <QString>

#include <functional>

namespace ws {

// A failure (or a result the user would otherwise never see) waiting to be
// told in the launcher's footer, lean B6: Windows notifications are not
// restored, so what went wrong queues here instead. An entry is told only
// when the user clicks it in the footer (onDismiss); opening the launcher
// shows it but does not consume it, and an entry that expires untold
// (onExpire) was never told -- no state machine may advance as if it had
// been. The queue is the Launcher's; this class is its arithmetic, kept
// apart so it can be tested without a window (tst_pendingnotices).
struct PendingNotice {
    QString key; // stable dedup key: the same failure again updates, not adds
    QString title;
    QString text;
    QString severity; // "error" or "info", as written to a notice file
    qint64 createdMs = 0; // when queued (ms since the epoch); expiry counts from it
    // Only ever QPointer/weak captures: the owner may be gone by the time
    // the entry is clicked or expires, and then the callback is a no-op
    // while the entry itself stays until clicked or expired.
    std::function<void()> onDismiss;
    std::function<void()> onExpire;
};

class PendingNoticeQueue {
public:
    static constexpr int kMax = 50;
    static constexpr qint64 kLifetimeMs = 7LL * 24 * 60 * 60 * 1000; // a week untold: expired

    // Expired entries are swept first (each onExpire). The same key again
    // updates the entry's text, time and callbacks in place (a new owner
    // takes the callbacks over) and adds nothing. Beyond kMax the oldest
    // entries go, each onExpire. An entry already past its lifetime at
    // `nowMs` is not queued; its onExpire runs instead.
    void enqueue(PendingNotice notice, qint64 nowMs);
    // The footer was clicked: sweep first, then consume the head entry and
    // run its onDismiss. False when there is nothing, or when the head the
    // user saw had just expired (the next entry was not what they clicked).
    bool dismissCurrent(qint64 nowMs);
    // Taken back silently (the thing works again): no callback runs.
    bool cancel(const QString& key);
    // Drop every entry past its lifetime, each onExpire; how many went.
    int expire(qint64 nowMs);

    int count() const { return int(m_notices.size()); }
    bool isEmpty() const { return m_notices.isEmpty(); }
    bool contains(const QString& key) const;
    const PendingNotice* current() const { return m_notices.isEmpty() ? nullptr : &m_notices.first(); }
    // The footer's line for the head entry, the count first so eliding the
    // tail cannot swallow how many are waiting; empty when none wait.
    QString statusLine() const;

private:
    QList<PendingNotice> m_notices;
};

// Notice files: how the capture plugin (its own process) hands failures to
// the launcher. One JSON file per notice in a notices/ folder of the
// plugin's data: {version, key, title, text, createdMs, severity}. The
// writer never judges whether a window is up; it always writes. The
// importer claims each file by renaming it before reading, so a file
// written meanwhile is untouched, and leftovers of a crashed import
// (.claimed-*) are taken in next time.
namespace pendingnoticefile {

// Write one notice into `dir` (made if needed), atomically: a temporary
// file renamed to <uuid>.json. Before writing, files past the lifetime or
// beyond the cap (oldest first) are pruned. Title and text are cut to a
// sane length. False when the file could not be written.
bool write(const QString& dir, const QString& key, const QString& title, const QString& text,
    const QString& severity, qint64 nowMs);

// Claim, read and queue every notice file in `dir` (oldest first, dedup by
// key in the queue). Expired or unreadable-as-JSON files are deleted and
// logged; a file that cannot be opened at all is left claimed for the next
// import and logged once. How many notices were queued (or updated).
int importInto(const QString& dir, PendingNoticeQueue& queue, qint64 nowMs,
    const std::function<void(const QString&)>& log = {});

} // namespace pendingnoticefile

} // namespace ws
