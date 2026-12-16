// The pending-notice queue (lean B6): failures wait in the launcher's
// footer to be told by a click, never by opening, a flash or a search.
// These pin the queue's arithmetic and the capture notice files.
#include "PendingNotices.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest>

using namespace ws;
using namespace Qt::StringLiterals;

namespace {
constexpr qint64 kDay = 24LL * 60 * 60 * 1000;
constexpr qint64 kNow = 1'800'000'000'000LL;

PendingNotice notice(const QString& key, const QString& text = u"出事了"_s)
{
    PendingNotice n;
    n.key = key;
    n.title = u"标题"_s + key;
    n.text = text;
    n.severity = u"error"_s;
    return n;
}
} // namespace

class TestPendingNotices : public QObject {
    Q_OBJECT
private slots:
    void dedupUpdatesTextTimeAndCallbacks()
    {
        PendingNoticeQueue queue;
        int oldDismissed = 0;
        int newDismissed = 0;
        PendingNotice first = notice(u"a"_s, u"旧正文"_s);
        first.onDismiss = [&] { ++oldDismissed; };
        queue.enqueue(first, kNow);
        PendingNotice again = notice(u"a"_s, u"新正文"_s);
        again.title = u"别的标题"_s;
        again.onDismiss = [&] { ++newDismissed; };
        queue.enqueue(again, kNow + 6 * kDay);
        QCOMPARE(queue.count(), 1);
        QCOMPARE(queue.current()->text, u"新正文"_s);
        QCOMPARE(queue.current()->title, u"标题a"_s); // the title stays
        // The refreshed time is what expiry counts from.
        QCOMPARE(queue.expire(kNow + 8 * kDay), 0);
        QCOMPARE(queue.count(), 1);
        QVERIFY(queue.dismissCurrent(kNow + 8 * kDay));
        QCOMPARE(oldDismissed, 0); // the new owner took the callbacks over
        QCOMPARE(newDismissed, 1);
        QVERIFY(queue.isEmpty());
    }

    void clickDrainsInOrder()
    {
        PendingNoticeQueue queue;
        QStringList told;
        for (const QString& key : {u"a"_s, u"b"_s, u"c"_s}) {
            PendingNotice n = notice(key);
            n.onDismiss = [&told, key] { told.append(key); };
            queue.enqueue(n, kNow);
        }
        QVERIFY(queue.statusLine().startsWith(u"待确认 3 条"_s));
        QVERIFY(queue.dismissCurrent(kNow));
        QVERIFY(queue.statusLine().startsWith(u"待确认 2 条"_s));
        QVERIFY(queue.dismissCurrent(kNow));
        QVERIFY(queue.dismissCurrent(kNow));
        QCOMPARE(told, QStringList({u"a"_s, u"b"_s, u"c"_s}));
        QVERIFY(queue.statusLine().isEmpty());
        QVERIFY(!queue.dismissCurrent(kNow));
    }

    void expiryRunsOnExpireAndClickDoesNotConsumeNext()
    {
        PendingNoticeQueue queue;
        int expired = 0;
        int dismissed = 0;
        PendingNotice old = notice(u"old"_s);
        old.createdMs = kNow - 8 * kDay;
        old.onExpire = [&] { ++expired; };
        // Already stale at queueing time relative to a later now: queued
        // with its own time, then swept.
        queue.enqueue(old, kNow - 8 * kDay);
        PendingNotice fresh = notice(u"fresh"_s);
        fresh.onDismiss = [&] { ++dismissed; };
        queue.enqueue(fresh, kNow);
        QCOMPARE(expired, 1); // swept by the second enqueue
        QCOMPARE(queue.count(), 1);
        // The head expires under the click: the next entry, still fresh,
        // is not consumed unseen; a second click tells it.
        PendingNotice later = notice(u"later"_s);
        later.onDismiss = [&] { ++dismissed; };
        queue.enqueue(later, kNow + 6 * kDay);
        QVERIFY(!queue.dismissCurrent(kNow + 8 * kDay)); // "fresh" expired, "later" did not
        QCOMPARE(dismissed, 0);
        QCOMPARE(queue.count(), 1);
        QVERIFY(queue.dismissCurrent(kNow + 8 * kDay));
        QCOMPARE(dismissed, 1);
        QVERIFY(queue.isEmpty());
    }

    void untoldExpiryNeverMarksTold()
    {
        // keyTaken's rule at queue level: the told flag is written by
        // onDismiss only; expiry leaves it unwritten, so it queues again.
        PendingNoticeQueue queue;
        bool told = false;
        PendingNotice n = notice(u"drop-pie-key-taken"_s);
        n.onDismiss = [&] { told = true; };
        queue.enqueue(n, kNow);
        QCOMPARE(queue.expire(kNow + 8 * kDay), 1);
        QVERIFY(!told);
        queue.enqueue(n, kNow + 8 * kDay);
        QVERIFY(queue.dismissCurrent(kNow + 8 * kDay));
        QVERIFY(told);
    }

    void capEvictsOldestWithExpire()
    {
        PendingNoticeQueue queue;
        QStringList expired;
        for (int i = 0; i <= PendingNoticeQueue::kMax; ++i) {
            PendingNotice n = notice(QString::number(i));
            n.onExpire = [&expired, i] { expired.append(QString::number(i)); };
            queue.enqueue(n, kNow + i);
        }
        QCOMPARE(queue.count(), PendingNoticeQueue::kMax);
        QCOMPARE(expired, QStringList({u"0"_s}));
        QCOMPARE(queue.current()->key, u"1"_s);
    }

    void cancelIsSilent()
    {
        PendingNoticeQueue queue;
        int callbacks = 0;
        PendingNotice n = notice(u"a"_s);
        n.onDismiss = [&] { ++callbacks; };
        n.onExpire = [&] { ++callbacks; };
        queue.enqueue(n, kNow);
        QVERIFY(queue.cancel(u"a"_s));
        QVERIFY(!queue.cancel(u"a"_s));
        QCOMPARE(callbacks, 0);
        QVERIFY(queue.isEmpty());
    }

    void noticeFilesRoundTripAndDedup()
    {
        QTemporaryDir temporary;
        const QString dir = temporary.filePath(u"notices"_s);
        QVERIFY(pendingnoticefile::write(dir, u"capture-save-failed"_s, u"截图保存失败"_s, u"磁盘满了"_s, u"error"_s, kNow));
        QVERIFY(pendingnoticefile::write(dir, u"capture-save-failed"_s, u"截图保存失败"_s, u"还是满的"_s, u"error"_s, kNow + 1000));
        QVERIFY(pendingnoticefile::write(dir, u"capture-pin-group"_s, u"贴图已移入分组"_s, u"已移至分组「甲」"_s, u"info"_s, kNow + 2000));
        // One mtime for all three, as one filesystem tick writes them: the
        // import order is the notices' own createdMs, never the files'.
        for (const QString& name : QDir(dir).entryList({u"*.json"_s}, QDir::Files)) {
            QFile file(QDir(dir).filePath(name));
            QVERIFY(file.open(QIODevice::ReadWrite));
            QVERIFY(file.setFileTime(QDateTime::fromMSecsSinceEpoch(kNow), QFileDevice::FileModificationTime));
        }
        PendingNoticeQueue queue;
        QCOMPARE(pendingnoticefile::importInto(dir, queue, kNow + 3000), 3);
        QCOMPARE(queue.count(), 2); // the same key deduped
        QCOMPARE(queue.current()->key, u"capture-save-failed"_s);
        QCOMPARE(queue.current()->text, u"还是满的"_s);
        QVERIFY(QDir(dir).entryList(QDir::Files).isEmpty()); // claimed files are gone
    }

    void expiredAndCorruptFilesAreDeleted()
    {
        QTemporaryDir temporary;
        const QString dir = temporary.filePath(u"notices"_s);
        QVERIFY(pendingnoticefile::write(dir, u"old"_s, u"旧的"_s, u"过期了"_s, u"error"_s, kNow - 8 * kDay));
        QDir().mkpath(dir);
        QFile corrupt(QDir(dir).filePath(u"corrupt.json"_s));
        QVERIFY(corrupt.open(QIODevice::WriteOnly));
        corrupt.write("not json");
        corrupt.close();
        PendingNoticeQueue queue;
        QStringList logs;
        QCOMPARE(pendingnoticefile::importInto(dir, queue, kNow, [&](const QString& line) { logs.append(line); }), 0);
        QVERIFY(queue.isEmpty());
        QCOMPARE(logs.size(), 2);
        QVERIFY(QDir(dir).entryList(QDir::Files).isEmpty());
    }

    void claimedLeftoverIsImported()
    {
        QTemporaryDir temporary;
        const QString dir = temporary.filePath(u"notices"_s);
        QVERIFY(pendingnoticefile::write(dir, u"a"_s, u"标题"_s, u"正文"_s, u"error"_s, kNow));
        const QStringList files = QDir(dir).entryList({u"*.json"_s}, QDir::Files);
        QCOMPARE(files.size(), 1);
        // As a crashed import left it.
        QVERIFY(QFile::rename(QDir(dir).filePath(files.first()),
            QDir(dir).filePath(files.first() + u".claimed-999-dead"_s)));
        PendingNoticeQueue queue;
        QCOMPARE(pendingnoticefile::importInto(dir, queue, kNow), 1);
        QCOMPARE(queue.count(), 1);
        QVERIFY(QDir(dir).entryList(QDir::Files).isEmpty());
    }

    void writePrunesExpiredAndBeyondCap()
    {
        QTemporaryDir temporary;
        const QString dir = temporary.filePath(u"notices"_s);
        QVERIFY(pendingnoticefile::write(dir, u"old"_s, u"旧的"_s, u"过期了"_s, u"error"_s, kNow - 8 * kDay));
        for (int i = 0; i < PendingNoticeQueue::kMax + 5; ++i)
            QVERIFY(pendingnoticefile::write(dir, QString::number(i), u"标题"_s, u"正文"_s, u"error"_s, kNow + i));
        const QStringList files = QDir(dir).entryList({u"*.json"_s}, QDir::Files);
        QCOMPARE(files.size(), PendingNoticeQueue::kMax);
        PendingNoticeQueue queue;
        pendingnoticefile::importInto(dir, queue, kNow + 1000);
        QVERIFY(!queue.contains(u"old"_s)); // pruned by the writer, not imported
        QVERIFY(!queue.contains(u"0"_s)); // the oldest beyond the cap went too
    }

    void writeLimitsText()
    {
        QTemporaryDir temporary;
        const QString dir = temporary.filePath(u"notices"_s);
        QVERIFY(pendingnoticefile::write(dir, u"a"_s, QString(300, u'题'), QString(900, u'文'), u"error"_s, kNow));
        PendingNoticeQueue queue;
        QCOMPARE(pendingnoticefile::importInto(dir, queue, kNow), 1);
        QCOMPARE(queue.current()->title.size(), 200);
        QCOMPARE(queue.current()->text.size(), 500);
    }
};

QTEST_MAIN(TestPendingNotices)
#include "tst_pendingnotices.moc"
