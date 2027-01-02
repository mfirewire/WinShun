#include "QuickLook.h"

#include "DiagnosticLog.h"
#include "FilePreview.h"
#include "platform/ComWorker.h"
#include "platform/ExplorerSelection.h"
#include "platform/FolderViewHit.h"
#include "platform/Foreground.h"
#include "platform/IniStore.h"
#include "platform/KeyRouter.h" // kOwnInput

#include <QClipboard>
#include <QCursor>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QGuiApplication>
#include <QScreen>

#include <windows.h>

#include <dwmapi.h>

#include <chrono>

using namespace Qt::StringLiterals;
using namespace std::chrono_literals;

namespace ws {

namespace {

// While a preview is up: how often to look whether another file was clicked,
// or another window came to the front.
constexpr auto kWatchEvery = 150ms;
// An arrow typed: Explorer has moved its selection by then.
constexpr auto kAfterKey = 30ms;
// A video or a document let go of the file before Delete reaches Explorer.
constexpr auto kLetGo = 250ms;
constexpr int kHintTimes = 3;
// Space pressed and no word of what is selected: the worker waits on
// something (Explorer is given up after half a second and a bit).
constexpr auto kAnswerLate = 4s;
// A preview just shown is on the screen by then.
constexpr auto kSeenBy = 500ms;

QScreen* screenOfWindow(HWND window)
{
    const HMONITOR monitor = ::MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST);
    for (QScreen* screen : QGuiApplication::screens())
        if (const auto* native = screen->nativeInterface<QNativeInterface::QWindowsScreen>();
            native && native->handle() == monitor)
            return screen;
    return QGuiApplication::primaryScreen();
}

} // namespace

QuickLook::QuickLook(QString stateFile, QObject* parent)
    : QObject(parent)
    , m_stateFile(std::move(stateFile))
    , m_preview(std::make_unique<FilePreview>(u"quicklook"_s, false))
    , m_reader(std::make_shared<explorerselection::Reader>())
    , m_worker(std::make_unique<ComWorker>(ComWorker::Apartment::SingleThreaded, [reader = m_reader] { reader->clear(); }))
{
    m_preview->setStandalone(nullptr);
    m_preview->setEnlarged(ini::Store::of(m_stateFile).value(u"QuickLook/Enlarged"_s).toBool());
    connect(m_preview.get(), &FilePreview::enlargedChanged, this, [this] {
        ini::Store::of(m_stateFile).setValue(u"QuickLook/Enlarged"_s, m_preview->enlarged());
    });
    connect(m_preview.get(), &FilePreview::contentChanged, this, &QuickLook::stateChanged);
    connect(m_preview.get(), &FilePreview::selectionChanged, this, &QuickLook::stateChanged);
    connect(m_preview.get(), &FilePreview::selectableChanged, this, &QuickLook::stateChanged);
    connect(m_preview.get(), &FilePreview::closedByUser, this, &QuickLook::close);
    connect(m_preview.get(), &FilePreview::openRequested, this, [this](const QString& path) {
        close();
        emit openRequested(path);
    });
    m_watch.setInterval(kWatchEvery);
    connect(&m_watch, &QTimer::timeout, this, &QuickLook::watch);
}

QuickLook::~QuickLook() = default;

bool QuickLook::isShowing() const
{
    return m_waiting || m_preview->isOpen();
}

bool QuickLook::hasTextPicked() const
{
    return m_preview->isOpen() && m_preview->hasSelection();
}

bool QuickLook::hasSelectableText() const
{
    return m_preview->hasSelectableText(); // open and ours, or false there
}

bool QuickLook::holdsFile() const
{
    const FilePreview::Kind kind = m_preview->kind();
    return m_preview->isOpen()
        && (kind == FilePreview::Video || kind == FilePreview::Handler || kind == FilePreview::Pages);
}

void QuickLook::key(spacepreview::Act act, HWND root, HWND tab, unsigned vk)
{
    switch (act) {
    case spacepreview::Act::Show:
        open(root, tab);
        break;
    case spacepreview::Act::Close:
        // If the hook thought a preview was still showing after it closed
        // (desynced m_previewState), recover and open instead of silently
        // dropping Space (#831), unless it closed moments ago.
        if (vk == VK_SPACE && !isShowing() && root) {
            const qint64 closedAgo = m_closedAt.isValid() ? m_closedAt.elapsed() : -1;
            const bool recover = !m_closedAt.isValid() || closedAgo > 250;
            journal(u"stale-showing"_s, {{u"closed_ms_ago"_s, closedAgo}, {u"recovered"_s, recover}});
            if (recover)
                open(root, tab);
            break;
        }
        close();
        break;
    case spacepreview::Act::Follow:
        if (isShowing())
            QTimer::singleShot(kAfterKey, this, &QuickLook::look);
        break;
    case spacepreview::Act::SelectAll:
        m_preview->selectAll();
        break;
    case spacepreview::Act::Copy:
        if (const QString text = m_preview->selectedText(); !text.isEmpty())
            QGuiApplication::clipboard()->setText(text);
        break;
    case spacepreview::Act::Release:
        typeAfterClosing(vk);
        break;
    case spacepreview::Act::None:
        break;
    }
}

void QuickLook::open(HWND root, HWND tab)
{
    ++m_session;
    m_root = root;
    m_tab = tab;
    m_waiting = true;
    m_lookAgain = false;
    m_buttonWasDown = false;
    m_openedAt.restart();
    // The desktop spans every monitor: the one the pointer is on.
    QScreen* screen = tab ? screenOfWindow(root) : QGuiApplication::screenAt(QCursor::pos());
    m_preview->setStandalone(screen ? screen : QGuiApplication::primaryScreen());
    emit stateChanged();
    look();
    QTimer::singleShot(kAnswerLate, this, [this, session = m_session] {
        if (session == m_session && m_waiting)
            journal(u"no-answer"_s);
    });
}

// Space taken and no preview to be seen: where that ended, for the diagnostics
// (two reports, after File Explorer had crashed and after Windows' Photos, and
// nothing in the package to tell by). Throttle bursts, not the rest of the
// run: the failure being reported may be hours after the first one (#875).
// Explorer's restart makes a new object, so the steps are told again then;
// no file's name.
void QuickLook::journal(const QString& step, QJsonObject details)
{
    // A rejected press never set m_tab. Its source comes from the hook,
    // not the previous preview (which may have been on another surface).
    const QString surface = details.value(u"surface"_s).toString(m_tab ? u"folder"_s : u"desktop"_s);
    auto& last = m_journaled[step + u'/' + surface];
    if (last.isValid() && last.elapsed() < 10000)
        return;
    last.start();
    details[u"step"_s] = step;
    details[u"desktop"_s] = surface == u"desktop";
    diagnostics::record(u"space-preview"_s, std::move(details));
}

void QuickLook::recordIgnored(const QString& why, QJsonObject details)
{
    // Settings takes the foreground before diagnostics are exported (#875).
    // Keep the latest report even when the journal suppresses a repeat.
    m_lastIgnored = details;
    m_lastIgnored[u"why"_s] = why;
    m_ignoredAt.restart();
    journal(u"ignored:"_s + why, std::move(details));
}

QJsonObject QuickLook::diagnosticStatus() const
{
    const QQuickWindow* window = m_preview ? m_preview->window() : nullptr;
    QJsonObject ignored = m_lastIgnored;
    if (m_ignoredAt.isValid())
        ignored[u"ms_ago"_s] = m_ignoredAt.elapsed();
    return {
        {u"showing"_s, isShowing()},
        {u"last_ignored"_s, ignored},
        {u"last_open_ms_ago"_s, m_openedAt.isValid() ? m_openedAt.elapsed() : -1},
        {u"waiting"_s, m_waiting},
        {u"looking"_s, m_looking},
        {u"preview_open"_s, m_preview && m_preview->isOpen()},
        {u"preview_reading"_s, m_preview && m_preview->reading()},
        {u"preview_kind"_s, m_preview ? static_cast<int>(m_preview->kind()) : -1},
        {u"window_exists"_s, window != nullptr},
        {u"window_visible"_s, window != nullptr && window->isVisible()},
    };
}

void QuickLook::close()
{
    const bool was = isShowing();
    const bool hadRoot = m_root != nullptr;
    ++m_session;
    m_waiting = false;
    m_lookAgain = false;
    m_root = m_tab = nullptr;
    m_watch.stop();
    m_preview->close();
    if (was || hadRoot)
        m_closedAt.restart();
    if (was)
        emit stateChanged();
}

void QuickLook::look()
{
    if (!isShowing())
        return;
    if (m_looking) { // one question at a time; this one once that is answered
        m_lookAgain = true;
        return;
    }
    m_looking = true;
    m_worker->post([this, reader = m_reader, tab = m_tab, session = m_session] {
        QElapsedTimer clock;
        clock.start();
        std::optional<explorerselection::Item> item = reader->read(tab);
        const int took = static_cast<int>(clock.elapsed());
        const bool unanswered = !item && reader->unanswered();
        QMetaObject::invokeMethod(
            this, [this, session, item = std::move(item), took, unanswered] { looked(session, item, took, unanswered); },
            Qt::QueuedConnection);
    });
}

void QuickLook::looked(quint64 session, std::optional<explorerselection::Item> item, int tookMs, bool unanswered)
{
    m_looking = false;
    const bool again = std::exchange(m_lookAgain, false);
    if (session != m_session) {
        if (again)
            look();
        return;
    }
    if (item) {
        FilePreview::Item shown;
        shown.path = QString::fromStdWString(item->path);
        shown.name = QFileInfo(shown.path).fileName();
        if (shown.name.isEmpty()) // a drive, or nothing on disk
            shown.name = QString::fromStdWString(item->name);
        shown.isDir = item->folder;
        shown.archiveMember = QString::fromStdWString(item->archiveMember);
        if (shown.path.isEmpty())
            shown.message = tr("“%1”不是电脑上的文件，没法预览").arg(shown.name);
        if (m_waiting) {
            m_waiting = false;
            countForHint();
            m_preview->show(shown);
            m_watch.start();
            emit stateChanged();
            QTimer::singleShot(kSeenBy, this, [this, session] {
                if (session != m_session || !m_preview->isOpen())
                    return;
                const QQuickWindow* window = m_preview->window();
                const HWND hwnd = window && window->handle() ? reinterpret_cast<HWND>(window->winId()) : nullptr;
                if (!hwnd) {
                    journal(u"no-window"_s, {{u"kind"_s, static_cast<int>(m_preview->kind())}, {u"reading"_s, m_preview->reading()}});
                    return;
                }
                DWORD cloaked = 0;
                ::DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof cloaked);
                const bool topmost = (::GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
                if (!::IsWindowVisible(hwnd) || cloaked || !topmost)
                    journal(u"not-on-screen"_s, {{u"window"_s, ::IsWindow(hwnd) != FALSE}, {u"visible"_s, ::IsWindowVisible(hwnd) != FALSE},
                        {u"cloaked"_s, static_cast<int>(cloaked)}, {u"topmost"_s, topmost}});
            });
        } else {
            m_preview->follow(shown);
        }
    } else if (m_waiting) {
        journal(unanswered ? u"no-view"_s : u"nothing-selected"_s, {{u"milliseconds"_s, tookMs}});
        close(); // nothing selected: nothing to show
        return;
    }
    // Nothing selected while open (a click on blank space): what is shown stays.
    if (again)
        look();
}

void QuickLook::watch()
{
    const auto noteEarlyClose = [this](const QString& why, HWND front = nullptr) {
        if (!m_openedAt.isValid() || m_openedAt.elapsed() >= 2000)
            return;
        QJsonObject details {{u"why"_s, why}, {u"ms"_s, m_openedAt.elapsed()}};
        if (front) {
            wchar_t cls[64] {};
            if (::GetClassNameW(front, cls, static_cast<int>(std::size(cls))) > 0)
                details[u"front_class"_s] = QString::fromWCharArray(cls);
            details[u"front_program"_s] = foreground::programOf(front);
        }
        journal(u"closed-by-watch"_s, std::move(details));
    };
    if (!m_preview->isOpen() || !::IsWindow(m_root) || ::IsIconic(m_root) || !::IsWindowVisible(m_root)) {
        noteEarlyClose(!m_preview->isOpen() ? u"not-open"_s : u"root-gone"_s);
        close();
        return;
    }
    if (const HWND front = ::GetForegroundWindow(); front && front != m_root) {
        if (m_preview->owns(front)) {
            // A click into a document: the keys go back to the files, once the
            // button is up (taken during a drag, the drag would end).
            if (!((::GetAsyncKeyState(VK_LBUTTON) | ::GetAsyncKeyState(VK_RBUTTON)) & 0x8000))
                ::SetForegroundWindow(m_root);
        } else if (m_tab || folderview::desktopHostOf(front) != folderview::DesktopHost::Shell) {
            noteEarlyClose(u"front-changed"_s, front);
            close();
            return;
        }
    }
    if (folderview::isOpusLister(m_root)) {
        watchOpus();
        return;
    }
    if (m_tab) // another tab of the window brought up: its selection from now on
        if (const HWND active = ::FindWindowExW(m_root, nullptr, L"ShellTabWindowClass", nullptr))
            m_tab = active;
    look();
}

// Opus is asked by starting its dopusrt.exe, so not at every tick as Explorer
// is: when the other pane or another tab has the keyboard, and after a click
// (a key that moves the selection comes from the hook).
void QuickLook::watchOpus()
{
    const bool down = ((::GetAsyncKeyState(VK_LBUTTON) | ::GetAsyncKeyState(VK_RBUTTON)) & 0x8001) != 0; // or since asked last
    const bool clicked = std::exchange(m_buttonWasDown, down) && !down;
    const HWND view = folderview::opusTypingView(m_root); // none during a menu or a drag
    const bool moved = view && view != m_tab;
    if (moved)
        m_tab = view;
    if (moved || clicked)
        look();
}

// Delete or F2 with a video or a document open: Explorer would say the file
// is in use. Closed first, the key typed again a moment later (as Win顺's
// own, which no hook of ours takes).
void QuickLook::typeAfterClosing(unsigned vk)
{
    const HWND root = m_root;
    close();
    QTimer::singleShot(kLetGo, this, [root, vk] {
        if (::GetForegroundWindow() != root)
            return;
        INPUT keys[2] {};
        keys[0].type = INPUT_KEYBOARD;
        keys[0].ki.wVk = static_cast<WORD>(vk);
        keys[0].ki.wScan = static_cast<WORD>(::MapVirtualKeyW(vk, MAPVK_VK_TO_VSC));
        keys[0].ki.dwFlags = vk == VK_DELETE ? KEYEVENTF_EXTENDEDKEY : 0;
        keys[0].ki.dwExtraInfo = kOwnInput;
        keys[1] = keys[0];
        keys[1].ki.dwFlags |= KEYEVENTF_KEYUP;
        ::SendInput(2, keys, sizeof(INPUT));
    });
}

void QuickLook::countForHint()
{
    ini::Store& state = ini::Store::of(m_stateFile);
    const int shown = state.value(u"QuickLook/Previews"_s).toInt();
    const bool hint = shown < kHintTimes && !state.value(u"QuickLook/HintDone"_s).toBool();
    if (hint)
        state.setValue(u"QuickLook/Previews"_s, shown + 1);
    if (std::exchange(m_hint, hint) != hint)
        emit hintChanged();
}

void QuickLook::dismissHint()
{
    ini::Store::of(m_stateFile).setValue(u"QuickLook/HintDone"_s, true);
    if (std::exchange(m_hint, false))
        emit hintChanged();
}

void QuickLook::turnOff()
{
    dismissHint();
    close();
    emit turnOffRequested();
}

} // namespace ws
