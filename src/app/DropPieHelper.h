#pragma once

#include "Win32Util.h"

#include <QElapsedTimer>
#include <QCoreApplication>
#include <QJsonObject>
#include <QObject>
#include <QTemporaryDir>
#include <QTimer>
#include <QStringList>

#include <functional>

namespace ws {

class Favorites;
struct Settings;

// An elevated launcher cannot receive Explorer's OLE drops. Keep only the
// pie and its input listener in a process with the desktop user's token.
// It is started again whenever it is not running: once the desktop shell is
// there (an elevated autostart at logon comes first), and after it exits.
class DropPieHelper : public QObject {
    Q_DECLARE_TR_FUNCTIONS(DropPieHelper)
public:
    // How failures are told (lean B6): queued as pending notices in the
    // launcher's footer under a stable key, told only by the user's click
    // there. `queue` takes the dismiss/expire callbacks (QPointer captures:
    // this helper may be gone when they run, and then they do nothing while
    // the entry stays). `cancel` takes an entry back silently (it works
    // again). `keyTaken` is the pie's key held by another program, told
    // once ever (App::queueKeyTakenNotice).
    struct Notify {
        std::function<void(const QString& key, const QString& title, const QString& text,
            std::function<void()> onDismiss, std::function<void()> onExpire)>
            queue;
        std::function<void(const QString& key)> cancel;
        std::function<void(const QString& title, const QString& text)> keyTaken;
    };
    DropPieHelper(Favorites* favorites, Notify notify, QObject* parent = nullptr);
    ~DropPieHelper() override;
    void update(const Settings& settings);
    void retry(); // now, not at the next try: the shell is back (TaskbarCreated)
    QJsonObject state() const;
    // Where the helper and this hand each other files (its favorites'
    // snapshot, 收藏's request, its log): for the checks (Preview.cpp).
    QString profilePath() const { return m_profile.path(); }
private:
    enum class Failure { Start, Exit, NoAnswer };
    bool snapshot();
    void start();
    void poll();
    void relayLog();
    void failed(Failure kind, const QString& detail, unsigned long code);
    // Queue this run's failure under its one key, with the callbacks that
    // settle m_noticeQueued/m_noticeAcknowledged (lean B6).
    void queueFailure(const QString& title, const QString& text);
    Favorites* m_favorites;
    Notify m_notify;
    QTemporaryDir m_profile;
    win32::UniqueHandle m_process;
    QTimer m_poll; // while it runs
    QTimer m_retry; // the next start
    QElapsedTimer m_starting;
    qint64 m_shellSince = 0; // when the desktop shell started (ms since the epoch)
    qint64 m_logRead = 0; // of helper.log, relayed so far
    int m_relayed = 0; // lines, for the diagnostics
    int m_failures = 0; // in a row
    int m_noShell = 0; // WINSHUN_TEST_PIE_NO_SHELL: lookups still to fail
    QString m_failure; // the last one, for the log and the diagnostics
    bool m_ready = false;
    // This run of failures and its pending notice: queued (waiting in the
    // footer, the retry gate and the dedup) and acknowledged (the user
    // clicked it away: this run is not queued again). Expired untold clears
    // queued only, so a failure still going on can queue again.
    bool m_noticeQueued = false;
    bool m_noticeAcknowledged = false;
};

int runDropPieHelper(const QStringList& arguments);

} // namespace ws
