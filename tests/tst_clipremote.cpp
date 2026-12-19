// Copies as other programs put them on the clipboard, heard by the watcher.
// Made in a web editor: with a format of the page's own beside the text
// (GitHub #698). A table copied with no text at all (GitHub #711). This
// computer's own mark, put back by another program, is its history entry.
// Copies as Remote Desktop brings them (GitHub #694): offered first and
// their data asked for later (delayed rendering), which can fail at first;
// and carrying Win顺's own mark when that computer runs Win顺 too. And as
// its programs own them, marks and all (GitHub #788): recorded like any
// other copy, and marked remote_desktop in the diagnostics by name alone.
//
// The tests run in a window station of their own, which has a clipboard of its
// own: the user's is neither read nor replaced (the program starts itself
// again there, and runs nothing when that cannot be done).

#include "platform/ClipboardWatcher.h"

#include "CfHtml.h"

#include <QBuffer>
#include <QDir>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonObject>
#include <QScopeGuard>
#include <QFile>
#include <QImage>
#include <QProcess>
#include <QTemporaryDir>
#include <QTest>

#include <atomic>
#include <map>
#include <optional>
#include <tuple>
#include <cstdio>
#include <cstring>
#include <latch>
#include <mutex>
#include <string>
#include <thread>

#include <windows.h>
#include <shellapi.h>
#include <shlobj.h> // DROPFILES

using namespace ws;
using namespace Qt::StringLiterals;

namespace {

HGLOBAL globalOf(const void* data, std::size_t size)
{
    const HGLOBAL memory = ::GlobalAlloc(GMEM_MOVEABLE, size);
    if (memory) {
        std::memcpy(::GlobalLock(memory), data, size);
        ::GlobalUnlock(memory);
    }
    return memory;
}

void setText(const QString& text)
{
    ::SetClipboardData(CF_UNICODETEXT, globalOf(text.utf16(), (text.size() + 1) * sizeof(char16_t)));
}

UINT formatNamed(const QString& name)
{
    return ::RegisterClipboardFormatW(reinterpret_cast<const wchar_t*>(name.utf16()));
}

// What the clipboard has under `name` now; null when it has none.
QByteArray clipboardData(const QString& name)
{
    for (int attempt = 0; attempt < 100 && !::OpenClipboard(nullptr); ++attempt)
        ::Sleep(10);
    QByteArray bytes;
    if (const HANDLE memory = ::GetClipboardData(formatNamed(name))) {
        bytes = QByteArray(static_cast<const char*>(::GlobalLock(memory)), static_cast<qsizetype>(::GlobalSize(memory)));
        ::GlobalUnlock(memory);
    }
    ::CloseClipboard();
    return bytes;
}

// Empty the clipboard (this station's own, never the user's: the caller
// checks). Between cases, so a case's watcher cannot take the previous
// case's leftovers for its initial capture (see init/cleanup below).
void clearClipboard()
{
    for (int attempt = 0; attempt < 100 && !::OpenClipboard(nullptr); ++attempt)
        ::Sleep(10);
    ::EmptyClipboard();
    ::CloseClipboard();
}

// The other program: a window on a thread of its own that puts things on the
// clipboard when told, and renders them when asked.
class Owner {
public:
    Owner()
    {
        std::latch ready(1);
        m_thread = std::thread([this, &ready] {
            WNDCLASSW wc {};
            wc.lpfnWndProc = &Owner::proc;
            wc.hInstance = ::GetModuleHandleW(nullptr);
            wc.lpszClassName = L"WinShun.Test.ClipOwner";
            ::RegisterClassW(&wc);
            m_window = ::CreateWindowExW(0, wc.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, wc.hInstance, nullptr);
            ::SetWindowLongPtrW(m_window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
            ready.count_down();
            MSG msg;
            while (::GetMessageW(&msg, nullptr, 0, 0) > 0)
                ::DispatchMessageW(&msg);
        });
        ready.wait();
    }

    ~Owner()
    {
        ::PostMessageW(m_window, WM_CLOSE, 0, 0);
        m_thread.join();
    }

    // Text offered without its data; the first `refusals` askings get none.
    void offerLater(const QString& text, int refusals)
    {
        run([&] {
            m_text = text;
            m_refusals = refusals;
            m_asked = 0;
            ::SetClipboardData(CF_UNICODETEXT, nullptr);
        });
    }

    // Text with a mark of `format` holding `id`, as a Win顺 writes one.
    void offerMarked(const QString& text, const std::wstring& format, qint64 id)
    {
        run([&] {
            setText(text);
            ::SetClipboardData(::RegisterClipboardFormatW(format.c_str()), globalOf(&id, sizeof id));
        });
    }

    // Text with other formats beside it, each by its registered name; a
    // bitmap and a metafile beside it too, when given.
    void offerFormats(const QString& text, const std::vector<std::pair<QString, QByteArray>>& formats,
        const QByteArray& dib = {}, const QByteArray& emfBits = {})
    {
        run([&] {
            setText(text);
            for (const auto& [name, data] : formats)
                ::SetClipboardData(formatNamed(name), globalOf(data.constData(), static_cast<std::size_t>(data.size())));
            if (!dib.isEmpty())
                ::SetClipboardData(CF_DIB, globalOf(dib.constData(), static_cast<std::size_t>(dib.size())));
            if (!emfBits.isEmpty())
                ::SetClipboardData(CF_ENHMETAFILE,
                    ::SetEnhMetaFileBits(static_cast<UINT>(emfBits.size()), reinterpret_cast<const BYTE*>(emfBits.constData())));
        });
    }

    // Only these formats, no text: by registered name, or a standard one's number.
    void offerOnly(const std::vector<std::pair<QString, QByteArray>>& formats, const QByteArray& dib = {},
        const QByteArray& emfBits = {})
    {
        run([&] {
            for (const auto& [name, data] : formats)
                ::SetClipboardData(formatNamed(name), globalOf(data.constData(), static_cast<std::size_t>(data.size())));
            if (!dib.isEmpty())
                ::SetClipboardData(CF_DIB, globalOf(dib.constData(), static_cast<std::size_t>(dib.size())));
            if (!emfBits.isEmpty())
                ::SetClipboardData(CF_ENHMETAFILE,
                    ::SetEnhMetaFileBits(static_cast<UINT>(emfBits.size()), reinterpret_cast<const BYTE*>(emfBits.constData())));
        });
    }

    // Some of it now, some offered without its data: each delayed format
    // (a registered name, or a standard one's number as its name's digits
    // are not used -- pass the number through `delayed` as a UINT) is
    // refused `refusals` times when asked, then given. Memory formats
    // only; a metafile is a handle and is not delayed here.
    void offerDelayed(const std::optional<QString>& text,
        const std::vector<std::pair<QString, QByteArray>>& immediate,
        const std::vector<std::tuple<UINT, QByteArray, int>>& delayed)
    {
        run([&] {
            if (text)
                setText(*text);
            for (const auto& [name, data] : immediate)
                ::SetClipboardData(formatNamed(name), globalOf(data.constData(), static_cast<std::size_t>(data.size())));
            m_delayed.clear();
            m_askedFor.clear();
            for (const auto& [format, data, refusals] : delayed) {
                m_delayed[format] = {data, refusals};
                ::SetClipboardData(format, nullptr);
            }
        });
    }

    // An empty file list, with a text beside it when given.
    void offerEmptyHDrop(const std::optional<QString>& text = std::nullopt)
    {
        run([&] {
            if (text)
                setText(*text);
            // DROPFILES with no file after it: the double zero ends the list.
            QByteArray drop(static_cast<qsizetype>(sizeof(DROPFILES)) + 2 * static_cast<qsizetype>(sizeof(wchar_t)), '\0');
            auto* files = reinterpret_cast<DROPFILES*>(drop.data());
            files->pFiles = sizeof(DROPFILES);
            files->fWide = TRUE;
            ::SetClipboardData(CF_HDROP, globalOf(drop.constData(), static_cast<std::size_t>(drop.size())));
        });
    }

    int asked() const { return m_asked.load(); }
    int askedFor(UINT format) const
    {
        const std::lock_guard lock(m_askedMutex);
        const auto it = m_askedFor.find(format);
        return it == m_askedFor.end() ? 0 : it->second;
    }

private:
    static constexpr UINT kRun = WM_APP + 1;

    // `what` on the owner's thread, with the clipboard opened and emptied.
    void run(const std::function<void()>& what)
    {
        ::SendMessageW(m_window, kRun, 0, reinterpret_cast<LPARAM>(&what));
    }

    static LRESULT CALLBACK proc(HWND window, UINT msg, WPARAM wParam, LPARAM lParam)
    {
        auto* self = reinterpret_cast<Owner*>(::GetWindowLongPtrW(window, GWLP_USERDATA));
        switch (msg) {
        case kRun:
            for (int attempt = 0; attempt < 100 && !::OpenClipboard(window); ++attempt)
                ::Sleep(10);
            ::EmptyClipboard();
            (*reinterpret_cast<const std::function<void()>*>(lParam))();
            ::CloseClipboard();
            return 0;
        case WM_RENDERFORMAT:
            if (self && wParam == CF_UNICODETEXT) {
                ++self->m_asked;
                if (self->m_refusals > 0)
                    --self->m_refusals;
                else
                    setText(self->m_text);
            } else if (self) {
                const auto it = self->m_delayed.find(static_cast<UINT>(wParam));
                if (it != self->m_delayed.end()) {
                    {
                        const std::lock_guard lock(self->m_askedMutex);
                        ++self->m_askedFor[static_cast<UINT>(wParam)];
                    }
                    if (it->second.second > 0)
                        --it->second.second;
                    else
                        ::SetClipboardData(static_cast<UINT>(wParam),
                            globalOf(it->second.first.constData(), static_cast<std::size_t>(it->second.first.size())));
                }
            }
            return 0;
        case WM_DESTROY:
            ::PostQuitMessage(0);
            return 0;
        default:
            return ::DefWindowProcW(window, msg, wParam, lParam);
        }
    }

    HWND m_window = nullptr;
    std::thread m_thread;
    QString m_text; // the owner's thread's
    int m_refusals = 0;
    std::atomic<int> m_asked = 0;
    std::map<UINT, std::pair<QByteArray, int>> m_delayed; // the owner's thread's
    mutable std::mutex m_askedMutex;
    std::map<UINT, int> m_askedFor;
};

// What the watcher was told.
struct Heard {
    std::mutex mutex;
    QStringList captured;
    QList<ClipCapture> all;
    ClipCapture last;
    QList<qint64> reused;

    ClipboardWatcher::Callbacks callbacks()
    {
        return {.captured =
                    [this](ClipCapture capture) {
                        const std::lock_guard lock(mutex);
                        captured.append(capture.text);
                        all.append(capture);
                        last = std::move(capture);
                    },
            .reused =
                [this](qint64 id) {
                    const std::lock_guard lock(mutex);
                    reused.append(id);
                }};
    }
    QStringList texts()
    {
        const std::lock_guard lock(mutex);
        return captured;
    }
    QList<qint64> ids()
    {
        const std::lock_guard lock(mutex);
        return reused;
    }
    QList<ClipCapture> captures()
    {
        const std::lock_guard lock(mutex);
        return all;
    }
};

// A 4x3 red bitmap as CF_DIB, and as PNG bytes.
QByteArray dibBytes()
{
    QImage image(4, 3, QImage::Format_RGB32);
    image.fill(Qt::red);
    BITMAPINFOHEADER header {sizeof(BITMAPINFOHEADER), 4, -3, 1, 32, BI_RGB};
    QByteArray dib(reinterpret_cast<const char*>(&header), sizeof header);
    dib.append(reinterpret_cast<const char*>(image.constBits()), image.sizeInBytes());
    return dib;
}

QByteArray pngBytes()
{
    QImage image(4, 3, QImage::Format_RGB32);
    image.fill(Qt::red);
    QByteArray png;
    QBuffer buffer(&png);
    buffer.open(QIODevice::WriteOnly);
    image.save(&buffer, "PNG");
    return png;
}

// A metafile with a black box in it (as tst_clipimport's), as its bits.
QByteArray emfBytes()
{
    const RECT frame {0, 0, 5000, 2000}; // 50 x 20 mm
    HDC dc = ::CreateEnhMetaFileW(nullptr, nullptr, &frame, nullptr);
    if (!dc)
        return {};
    const double perMm = static_cast<double>(::GetDeviceCaps(dc, HORZRES)) / ::GetDeviceCaps(dc, HORZSIZE);
    const double perMmY = static_cast<double>(::GetDeviceCaps(dc, VERTRES)) / ::GetDeviceCaps(dc, VERTSIZE);
    const RECT box {static_cast<LONG>(20 * perMm), static_cast<LONG>(8 * perMmY), static_cast<LONG>(30 * perMm),
        static_cast<LONG>(12 * perMmY)};
    ::FillRect(dc, &box, static_cast<HBRUSH>(::GetStockObject(BLACK_BRUSH)));
    HENHMETAFILE emf = ::CloseEnhMetaFile(dc);
    if (!emf)
        return {};
    QByteArray bits(static_cast<qsizetype>(::GetEnhMetaFileBits(emf, 0, nullptr)), Qt::Uninitialized);
    ::GetEnhMetaFileBits(emf, static_cast<UINT>(bits.size()), reinterpret_cast<BYTE*>(bits.data()));
    ::DeleteEnhMetaFile(emf);
    return bits;
}

// The watcher's last read's outcome, from its diagnostics.
QString lastOutcome(ClipboardWatcher& watcher)
{
    const QJsonArray reads = watcher.diagnosticStatus()[u"recent_reads"_s].toArray();
    return reads.isEmpty() ? QString() : reads.last().toObject()[u"outcome"_s].toString();
}

// The watcher's latest captured read, from its diagnostics; empty when none
// has been published yet. The captured callback runs before the diagnostic
// is published, so after a text is heard this still has to be waited for.
QJsonObject latestCaptured(ClipboardWatcher& watcher)
{
    const QJsonArray reads = watcher.diagnosticStatus()[u"recent_reads"_s].toArray();
    for (qsizetype i = reads.size() - 1; i >= 0; --i) {
        const QJsonObject entry = reads.at(i).toObject();
        if (entry[u"outcome"_s].toString() == u"captured"_s)
            return entry;
    }
    return {};
}

// The name of the mark this computer's Win顺 puts on what it writes.
std::wstring ownMark()
{
    std::wstring found;
    for (int attempt = 0; attempt < 100 && !::OpenClipboard(nullptr); ++attempt)
        ::Sleep(10);
    for (UINT format = ::EnumClipboardFormats(0); format; format = ::EnumClipboardFormats(format)) {
        wchar_t name[256] {};
        if (::GetClipboardFormatNameW(format, name, 256) > 0 && std::wstring_view(name).starts_with(L"WinShun.ClipboardEntry"))
            found = name;
    }
    ::CloseClipboard();
    return found;
}

// This program again, copied to WINWORD.EXE and started as the clipboard's
// owner: the Word gate reads the owner's executable name, so only a process
// of that name can pin it (lean B1). It puts a Word copy on the clipboard,
// says so in `readyFile`, and stays until killed.
int fakeWordOwner(const QString& scenario, const QString& readyFile)
{
    WNDCLASSW wc {};
    wc.lpfnWndProc = &DefWindowProcW;
    wc.hInstance = ::GetModuleHandleW(nullptr);
    wc.lpszClassName = L"WinShun.Test.FakeWord";
    ::RegisterClassW(&wc);
    const HWND window = ::CreateWindowExW(0, wc.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, wc.hInstance, nullptr);
    if (!window)
        return 1;
    QString text = u"word words"_s;
    QByteArray rtf = "{\\rtf1\\ansi fake-word-rtf}";
    QByteArray htmlBody = "<p>word words</p>";
    QByteArray native = "PK\x03\x04 word/document.xml";
    if (scenario == u"picture"_s)
        native += " word/media/image1.png";
    else if (scenario == u"blank-table"_s) {
        text = u"\t\r\n\t\r\n"_s;
        rtf = "{\\rtf1\\ansi \\trowd fake-word-table}";
    } else if (scenario == u"table"_s) {
        text = u"a\tb\r\nc\td\r\n"_s;
        rtf = "{\\rtf1\\ansi \\trowd fake-word-table}";
        htmlBody = "<table><tr><td>a</td><td>b</td></tr></table>";
    } else if (scenario == u"large"_s)
        text = QString(9000, u'w');
    for (int attempt = 0; attempt < 100 && !::OpenClipboard(window); ++attempt)
        ::Sleep(10);
    ::EmptyClipboard();
    setText(text);
    ::SetClipboardData(formatNamed(u"Rich Text Format"_s), globalOf(rtf.constData(), static_cast<std::size_t>(rtf.size())));
    const QByteArray html = cfhtml::make(htmlBody);
    ::SetClipboardData(formatNamed(u"HTML Format"_s), globalOf(html.constData(), static_cast<std::size_t>(html.size())));
    ::SetClipboardData(formatNamed(u"Native"_s), globalOf(native.constData(), static_cast<std::size_t>(native.size())));
    ::CloseClipboard();
    QFile ready(readyFile);
    if (!ready.open(QIODevice::WriteOnly))
        return 1;
    ready.close();
    MSG msg;
    while (::GetMessageW(&msg, nullptr, 0, 0) > 0)
        ::DispatchMessageW(&msg);
    return 0;
}

// This program again, copied to a remote-desktop program's name (or a
// password vault's) and started as the clipboard's owner: remote_desktop
// goes by the owner's executable name, so only a process of that name can
// pin it. It puts `text` on the clipboard with CanIncludeInClipboardHistory
// and CanUploadToCloudClipboard holding 0 -- and ExcludeClipboardContent-
// FromMonitorProcessing too, when `excludeToo` -- says so in `readyFile`,
// and stays until killed.
int copyOwner(const QString& text, bool excludeToo, const QString& readyFile)
{
    WNDCLASSW wc {};
    wc.lpfnWndProc = &DefWindowProcW;
    wc.hInstance = ::GetModuleHandleW(nullptr);
    wc.lpszClassName = L"WinShun.Test.CopyOwner";
    ::RegisterClassW(&wc);
    const HWND window = ::CreateWindowExW(0, wc.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, wc.hInstance, nullptr);
    if (!window)
        return 1;
    const DWORD zero = 0;
    for (int attempt = 0; attempt < 100 && !::OpenClipboard(window); ++attempt)
        ::Sleep(10);
    ::EmptyClipboard();
    setText(text);
    ::SetClipboardData(formatNamed(u"CanIncludeInClipboardHistory"_s), globalOf(&zero, sizeof zero));
    ::SetClipboardData(formatNamed(u"CanUploadToCloudClipboard"_s), globalOf(&zero, sizeof zero));
    if (excludeToo)
        ::SetClipboardData(formatNamed(u"ExcludeClipboardContentFromMonitorProcessing"_s), globalOf(&zero, sizeof zero));
    ::CloseClipboard();
    QFile ready(readyFile);
    if (!ready.open(QIODevice::WriteOnly))
        return 1;
    ready.close();
    MSG msg;
    while (::GetMessageW(&msg, nullptr, 0, 0) > 0)
        ::DispatchMessageW(&msg);
    return 0;
}

bool onTheUsersStation()
{
    wchar_t name[256] {};
    DWORD needed = 0;
    return !::GetUserObjectInformationW(::GetProcessWindowStation(), UOI_NAME, name, sizeof name, &needed)
        || ::_wcsicmp(name, L"WinSta0") == 0;
}

// This program again, on a window station of its own; its exit code.
int runOnOwnStation()
{
    const HWINSTA station = ::CreateWindowStationW(nullptr, 0, WINSTA_ALL_ACCESS, nullptr);
    wchar_t name[256] {};
    DWORD needed = 0;
    if (!station || !::GetUserObjectInformationW(station, UOI_NAME, name, sizeof name, &needed)) {
        std::printf("SKIP   : no window station of its own (error %lu): the user's clipboard is left alone\n", ::GetLastError());
        return 0;
    }
    const HWINSTA users = ::GetProcessWindowStation();
    ::SetProcessWindowStation(station);
    const HDESK desktop = ::CreateDesktopW(L"clip", nullptr, nullptr, 0, GENERIC_ALL, nullptr);
    ::SetProcessWindowStation(users);
    if (!desktop) {
        std::printf("SKIP   : no desktop on it (error %lu): the user's clipboard is left alone\n", ::GetLastError());
        return 0;
    }
    std::wstring where = std::wstring(name) + L"\\clip";
    STARTUPINFOW startup {sizeof startup};
    startup.lpDesktop = where.data();
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = ::GetStdHandle(STD_INPUT_HANDLE);
    startup.hStdOutput = ::GetStdHandle(STD_OUTPUT_HANDLE);
    startup.hStdError = ::GetStdHandle(STD_ERROR_HANDLE);
    for (const HANDLE handle : {startup.hStdInput, startup.hStdOutput, startup.hStdError})
        ::SetHandleInformation(handle, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
    std::wstring command = ::GetCommandLineW();
    PROCESS_INFORMATION process {};
    if (!::CreateProcessW(nullptr, command.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &startup, &process)) {
        std::printf("FAIL!  : could not start on the window station (error %lu)\n", ::GetLastError());
        return 1;
    }
    DWORD code = 1;
    if (::WaitForSingleObject(process.hProcess, 120'000) == WAIT_OBJECT_0)
        ::GetExitCodeProcess(process.hProcess, &code);
    else
        ::TerminateProcess(process.hProcess, 1);
    ::CloseHandle(process.hThread);
    ::CloseHandle(process.hProcess);
    ::CloseDesktop(desktop);
    ::CloseWindowStation(station);
    return static_cast<int>(code);
}

} // namespace

class ClipRemoteTest : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() { QVERIFY(!onTheUsersStation()); }

    // The station may be the next clipboard test's too (tst_pinclipboard runs
    // only on an empty one): left as found. Never the user's.
    void cleanupTestCase()
    {
        if (!onTheUsersStation())
            clearClipboard();
    }

    // A watcher records what is already on the clipboard when it starts
    // (copied before WinShun did: aCopyAlreadyThereIsRecorded). Left over
    // from the case before, that initial capture lands in this case's heard
    // whenever the case is slow to offer its own (aWordCopy starts a fake
    // WINWORD.EXE first), and every count is one out. Empty before and
    // after each case: the watcher and owner are gone by cleanup().
    void init()
    {
        if (!onTheUsersStation())
            clearClipboard();
    }
    void cleanup()
    {
        if (!onTheUsersStation())
            clearClipboard();
    }

    // Copied before WinShun started: still history. The watcher records
    // what it finds on the clipboard, once.
    void aCopyAlreadyThereIsRecorded()
    {
        Owner before;
        before.offerFormats(u"copied before WinShun started"_s, {});
        Heard heard;
        ClipboardWatcher watcher({true}, heard.callbacks());
        QTRY_VERIFY(watcher.listening());
        QTRY_COMPARE_WITH_TIMEOUT(heard.texts(), QStringList {u"copied before WinShun started"_s}, 5000);
        QTest::qWait(500); // and not again
        QCOMPARE(heard.texts().size(), 1);
    }

    // A web editor's chips are only in the format its page wrote; the text and
    // HTML have spaces where they were. Kept, and put back with the paste.
    void aWebEditorsOwnFormatsAreKept()
    {
        const QString chromium = u"Chromium Web Custom MIME Data Format"_s;
        const QString firefox = u"application/x-moz-custom-clipdata"_s;
        const QByteArray chips = QByteArray("\x10\0\0\0chips\0\x01\x02", 12);
        const QByteArray moz = QByteArray("\0\0\0\x01moz", 7);
        Owner editor;
        Heard heard;
        ClipboardWatcher watcher({true}, heard.callbacks());
        QTRY_VERIFY(watcher.listening());
        editor.offerFormats(u"words    "_s,
            {{u"HTML Format"_s, QByteArray("Version:0.9\r\n<div>words    </div>")}, {chromium, chips}, {firefox, moz},
                {u"Chromium internal source URL"_s, QByteArray("https://example.com/")}, {u"A.Private.Format"_s, "x"}});
        QTRY_COMPARE(heard.texts(), QStringList {u"words    "_s});
        ClipCapture capture;
        {
            const std::lock_guard lock(heard.mutex);
            capture = heard.last;
        }
        QStringList names;
        for (const ClipFormat& format : unpackClipFormats(capture.formats))
            names.append(format.name);
        QCOMPARE(names, (QStringList {chromium, firefox}));
        std::atomic<int> written = -1;
        watcher.write({.text = capture.text, .html = capture.html, .formats = capture.formats, .id = 3},
            [&](auto sequence) { written = sequence ? 1 : 0; });
        QTRY_COMPARE(written.load(), 1);
        QCOMPARE(clipboardData(chromium).first(chips.size()), chips);
        QCOMPARE(clipboardData(firefox).first(moz.size()), moz);
    }

    // PowerPoint, cells or a whole table copied: HTML and its own format, no
    // text. Recorded by the table's words, tab-separated as Excel copies, with
    // both formats kept for pasting back a table (GitHub #711).
    void aTableWithoutTextIsRecorded()
    {
        const QByteArray html = cfhtml::make(
            "<table><col span=2><tr><td><p><span\r\n style='x'>4</span></p></td><td><p>5 &amp; 6</p></td></tr>"
            "<tr><td><p>7</p></td><td><p>first\r\nline</p><p>second</p></td></tr></table>");
        const QByteArray native = QByteArray("\x01\x02""art", 5);
        const QString table = u"Art::Table ClipFormat"_s;
        Owner office;
        Heard heard;
        ClipboardWatcher watcher({true}, heard.callbacks());
        QTRY_VERIFY(watcher.listening());
        office.offerOnly({{u"HTML Format"_s, html}, {table, native}});
        QTRY_COMPARE_WITH_TIMEOUT(heard.texts(), QStringList {u"4\t5 & 6\n7\tfirst line second"_s}, 5000);
        ClipCapture capture;
        {
            const std::lock_guard lock(heard.mutex);
            capture = heard.last;
        }
        QCOMPARE(capture.kind, ClipKind::Text);
        QCOMPARE(capture.html.first(html.size()), html);
        const QList<ClipFormat> kept = unpackClipFormats(capture.formats);
        QCOMPARE(kept.size(), 1);
        QCOMPARE(kept.first().name, table);
        std::atomic<int> written = -1;
        watcher.write({.text = capture.text, .html = capture.html, .formats = capture.formats, .id = 3},
            [&](auto sequence) { written = sequence ? 1 : 0; });
        QTRY_COMPARE(written.load(), 1);
        QCOMPARE(clipboardData(table).first(native.size()), native);
        QCOMPARE(clipboardData(u"HTML Format"_s).first(html.size()), html);
    }

    // What PowerPoint 16 put on the clipboard for one column of a table.
    void aColumnCopiedInPowerPointIsRecorded()
    {
        QFile file(QStringLiteral(WINSHUN_TEST_DATA "/clipboard/powerpoint-column.html"));
        QVERIFY(file.open(QIODevice::ReadOnly));
        Owner office;
        Heard heard;
        ClipboardWatcher watcher({true}, heard.callbacks());
        QTRY_VERIFY(watcher.listening());
        office.offerOnly({{u"HTML Format"_s, file.readAll()}});
        QTRY_COMPARE_WITH_TIMEOUT(heard.texts(), QStringList {u"2\n5\n8"_s}, 5000);
    }

    // Empty cells are a table still (GitHub #729): PowerPoint's own format says
    // so, and they paste back as one. A whole empty table comes with pictures
    // of itself too; it is the table that is kept. A page's table round a
    // picture, without that format, stays the picture.
    void anEmptyPowerPointTableIsRecorded()
    {
        QFile file(QStringLiteral(WINSHUN_TEST_DATA "/clipboard/powerpoint-empty-row.html"));
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QByteArray html = file.readAll();
        const QByteArray native = QByteArray("\x01\x02""art", 5);
        const QString table = u"Art::Table ClipFormat"_s;
        QImage image(4, 3, QImage::Format_RGB32);
        image.fill(Qt::red);
        BITMAPINFOHEADER header {sizeof(BITMAPINFOHEADER), 4, -3, 1, 32, BI_RGB};
        QByteArray dib(reinterpret_cast<const char*>(&header), sizeof header);
        dib.append(reinterpret_cast<const char*>(image.constBits()), image.sizeInBytes());
        Owner office;
        Heard heard;
        ClipboardWatcher watcher({true}, heard.callbacks());
        QTRY_VERIFY(watcher.listening());
        office.offerOnly({{u"HTML Format"_s, html}, {table, native}});
        QTRY_COMPARE_WITH_TIMEOUT(heard.texts(), QStringList {u"\t\t"_s}, 5000);
        ClipCapture capture;
        {
            const std::lock_guard lock(heard.mutex);
            capture = heard.last;
        }
        QCOMPARE(capture.kind, ClipKind::Text);
        QCOMPARE(capture.html.first(html.size()), html);
        QCOMPARE(unpackClipFormats(capture.formats).size(), 1);
        QCOMPARE(unpackClipFormats(capture.formats).first().name, table);

        office.offerOnly({{u"HTML Format"_s, html}, {table, native}}, dib); // the whole table: pictured too
        QTRY_COMPARE_WITH_TIMEOUT(heard.texts().size(), 2, 5000);
        {
            const std::lock_guard lock(heard.mutex);
            QCOMPARE(heard.last.kind, ClipKind::Text);
            QCOMPARE(heard.last.text, u"\t\t"_s);
        }

        office.offerOnly({{u"HTML Format"_s, cfhtml::make("<table><tr><td><img src=\"a.png\"></td></tr></table>")}}, dib);
        QTRY_COMPARE_WITH_TIMEOUT(heard.texts().size(), 3, 5000);
        const std::lock_guard lock(heard.mutex);
        QCOMPARE(heard.last.kind, ClipKind::Image);
    }

    // An empty table of one column: its rows have no tabs to keep them
    // apart, so each row is a space -- 1x1, 2x1 and 3x1 are three entries,
    // and none of them is the 2x2 one's. A column with words and an empty
    // row between them keeps its empty line as it was (lean B8.4).
    void anEmptySingleColumnTableKeepsItsRows()
    {
        const QByteArray native = QByteArray("\x01\x02""art", 5);
        const QString table = u"Art::Table ClipFormat"_s;
        const auto emptyTable = [](int rows, int columns) {
            QString html = u"<table>"_s;
            for (int row = 0; row < rows; ++row) {
                html += u"<tr>"_s;
                for (int column = 0; column < columns; ++column)
                    html += u"<td></td>"_s;
                html += u"</tr>"_s;
            }
            return cfhtml::make((html + u"</table>"_s).toUtf8());
        };
        Owner office;
        Heard heard;
        ClipboardWatcher watcher({true}, heard.callbacks());
        QTRY_VERIFY(watcher.listening());
        office.offerOnly({{u"HTML Format"_s, emptyTable(1, 1)}, {table, native}});
        QTRY_COMPARE_WITH_TIMEOUT(heard.texts(), QStringList {u" "_s}, 5000);
        office.offerOnly({{u"HTML Format"_s, emptyTable(2, 1)}, {table, native}});
        QTRY_COMPARE_WITH_TIMEOUT(heard.texts(), (QStringList {u" "_s, u" \n "_s}), 5000);
        office.offerOnly({{u"HTML Format"_s, emptyTable(3, 1)}, {table, native}});
        QTRY_COMPARE_WITH_TIMEOUT(heard.texts(), (QStringList {u" "_s, u" \n "_s, u" \n \n "_s}), 5000);
        office.offerOnly({{u"HTML Format"_s, emptyTable(2, 2)}, {table, native}});
        QTRY_COMPARE_WITH_TIMEOUT(heard.texts(), (QStringList {u" "_s, u" \n "_s, u" \n \n "_s, u"\t\n\t"_s}), 5000);
        office.offerOnly({{u"HTML Format"_s,
            cfhtml::make("<table><tr><td>a</td></tr><tr><td></td></tr><tr><td>b</td></tr></table>")}});
        QTRY_COMPARE_WITH_TIMEOUT(heard.texts(),
            (QStringList {u" "_s, u" \n "_s, u" \n \n "_s, u"\t\n\t"_s, u"a\n\nb"_s}), 5000);
    }

    // A browser's "copy image" offers HTML around a bitmap: still the picture.
    // HTML alone, with words and no table, is recorded by the words.
    void htmlWithoutTextBesideAPictureStaysThePicture()
    {
        QImage image(4, 3, QImage::Format_RGB32);
        image.fill(Qt::red);
        BITMAPINFOHEADER header {sizeof(BITMAPINFOHEADER), 4, -3, 1, 32, BI_RGB};
        QByteArray dib(reinterpret_cast<const char*>(&header), sizeof header);
        dib.append(reinterpret_cast<const char*>(image.constBits()), image.sizeInBytes());
        Owner browser;
        Heard heard;
        ClipboardWatcher watcher({true}, heard.callbacks());
        QTRY_VERIFY(watcher.listening());
        browser.offerOnly({{u"HTML Format"_s, cfhtml::make("<img src=\"https://example.com/a.png\" alt=\"words\">")}}, dib);
        QTRY_COMPARE_WITH_TIMEOUT(heard.texts().size(), 1, 5000);
        {
            const std::lock_guard lock(heard.mutex);
            QCOMPARE(heard.last.kind, ClipKind::Image);
            QCOMPARE(heard.last.width, 4);
        }
        browser.offerOnly({{u"HTML Format"_s, cfhtml::make("<div>one<br>two</div><style>p{}</style>")}});
        QTRY_COMPARE_WITH_TIMEOUT(heard.texts().size(), 2, 5000);
        QCOMPARE(heard.texts().last(), u"one\ntwo"_s);
    }

    // Word's own copies (GitHub #729), from an owner really named
    // WINWORD.EXE: a small selection without a picture keeps its RTF, and
    // a table's HTML too (PowerPoint pastes a table of that alone, #729);
    // other HTML is not read. A picture in the saved document, or a selection
    // past the size gate, is plain text only. An empty table's tabs are
    // kept when the RTF says it is a table.
    void aWordCopyKeepsItsRtfOnlyWhenSmallAndPictureless()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString wordExe = QDir(dir.path()).filePath(u"WINWORD.EXE"_s);
        QVERIFY(QFile::copy(QCoreApplication::applicationFilePath(), wordExe));
        Heard heard;
        ClipboardWatcher watcher({true}, heard.callbacks());
        QTRY_VERIFY(watcher.listening());
        int offers = 0;
        ClipCapture capture;
        const auto offer = [&](const QString& scenario) {
            const QString ready = QDir(dir.path()).filePath(u"ready-%1"_s.arg(++offers));
            QProcess word;
            word.start(wordExe, {u"--fake-word-owner"_s, scenario, ready});
            QVERIFY(word.waitForStarted(5000));
            QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(ready), 5000);
            QTRY_COMPARE_WITH_TIMEOUT(heard.texts().size(), offers, 5000);
            word.kill();
            QVERIFY(word.waitForFinished(5000));
            const std::lock_guard lock(heard.mutex);
            capture = heard.last;
        };
        offer(u"rtf"_s);
        QCOMPARE(capture.text, u"word words"_s);
        QVERIFY(capture.rtf.contains("fake-word-rtf"));
        QVERIFY(capture.html.isEmpty()); // Word's HTML is not asked for
        offer(u"picture"_s);
        QCOMPARE(capture.text, u"word words"_s);
        QVERIFY(capture.rtf.isEmpty());
        QVERIFY(capture.html.isEmpty());
        offer(u"table"_s);
        QCOMPARE(capture.text, u"a\tb\r\nc\td\r\n"_s);
        QVERIFY(capture.rtf.contains("\\trowd"));
        QVERIFY(capture.html.contains("<table>")); // kept for PowerPoint (#729)
        offer(u"blank-table"_s);
        QCOMPARE(capture.text, u"\t\r\n\t\r\n"_s);
        QVERIFY(capture.rtf.contains("\\trowd"));
        offer(u"large"_s);
        QCOMPARE(capture.text.size(), 9000);
        QVERIFY(capture.rtf.isEmpty());
    }

    // Remote Desktop fetches the data from the other computer only when asked;
    // asked too soon, or while another program asks, it gives none.
    void aDelayedCopyRefusedAtFirstIsRecorded()
    {
        Owner remote;
        Heard heard;
        ClipboardWatcher watcher({true}, heard.callbacks());
        QTRY_VERIFY(watcher.listening());
        remote.offerLater(u"from the other computer"_s, 2);
        QTRY_COMPARE_WITH_TIMEOUT(heard.texts(), QStringList {u"from the other computer"_s}, 5000);
        QCOMPARE(remote.asked(), 3);
        QTest::qWait(500); // the rendering counts as a change: still one entry
        QCOMPARE(heard.texts().size(), 1);
    }

    void aCopyRefusedForGoodIsGivenUp()
    {
        Owner remote;
        Heard heard;
        ClipboardWatcher watcher({true}, heard.callbacks());
        QTRY_VERIFY(watcher.listening());
        remote.offerLater(u"never comes"_s, 1000);
        QTRY_VERIFY_WITH_TIMEOUT(remote.asked() >= 2, 3000);
        QTest::qWait(5000);
        const int asked = remote.asked();
        QVERIFY2(asked <= 5, qPrintable(QString::number(asked)));
        QTest::qWait(1500);
        QCOMPARE(remote.asked(), asked); // no asking without end
        QVERIFY(heard.texts().isEmpty());
    }

    // The other computer's Win顺 pastes from its history: its mark comes
    // along. Taken for this one's own write it was not recorded, and another
    // entry of this history moved to the top.
    void anotherComputersMarkIsACopy()
    {
        Owner remote;
        Heard heard;
        ClipboardWatcher watcher({true}, heard.callbacks());
        QTRY_VERIFY(watcher.listening());
        remote.offerMarked(u"pasted over there"_s, L"WinShun.ClipboardEntry", 12345);
        QTRY_COMPARE(heard.texts(), QStringList {u"pasted over there"_s});
        QVERIFY(heard.ids().isEmpty());
    }

    // This computer's own write, put back by a program that borrowed the
    // clipboard, is still its history entry.
    void thisComputersMarkIsItsOwnEntry()
    {
        Owner other;
        Heard heard;
        ClipboardWatcher watcher({true}, heard.callbacks());
        QTRY_VERIFY(watcher.listening());
        std::atomic<int> written = -1;
        watcher.write({.text = u"mine"_s, .id = 7}, [&](auto sequence) { written = sequence ? 1 : 0; });
        QTRY_COMPARE(written.load(), 1);
        const std::wstring mark = ownMark();
        QVERIFY(!mark.empty());
        other.offerMarked(u"mine"_s, mark, 7);
        QTRY_COMPARE(heard.ids(), QList<qint64> {7});
        QVERIFY(heard.texts().isEmpty());
    }

    // Privacy marks (private browsing, password managers) no longer stop a
    // copy being recorded: each mark, and CanInclude holding 1, is kept.
    void privacyMarkedCopiesAreRecorded()
    {
        Owner browser;
        Heard heard;
        ClipboardWatcher watcher({true}, heard.callbacks());
        QTRY_VERIFY(watcher.listening());
        const QByteArray zero(sizeof(DWORD), '\0');
        const QByteArray one = QByteArray(1, '\1') + QByteArray(3, '\0');
        // One at a time, each heard before the next: offers inside the
        // watcher's settle window are one copy to it, only the last read.
        const std::vector<std::pair<QString, QString>> rows {
            {u"from a private window"_s, u"ExcludeClipboardContentFromMonitorProcessing"_s},
            {u"viewer ignore"_s, u"Clipboard Viewer Ignore"_s},
            {u"not for history"_s, u"CanIncludeInClipboardHistory"_s},
            {u"not for the cloud"_s, u"CanUploadToCloudClipboard"_s},
        };
        QStringList expected;
        for (const auto& [text, mark] : rows) {
            browser.offerFormats(text, {{mark, zero}});
            expected.append(text);
            QTRY_COMPARE_WITH_TIMEOUT(heard.texts(), expected, 5000);
        }
        browser.offerFormats(u"for history"_s, {{u"CanIncludeInClipboardHistory"_s, one}});
        expected.append(u"for history"_s);
        QTRY_COMPARE_WITH_TIMEOUT(heard.texts(), expected, 5000);
    }

    // A copy a remote-desktop program brings over, marks and all, is
    // recorded like any other (GitHub #788: the marks stop nothing here, so
    // there is no gate to open and no switch to leave just these out), and
    // its captured diagnostic says remote_desktop -- by the owner's name
    // alone, the mark values unread. A vault's copy with the same marks is
    // recorded too and carries no such field; mstsc with all three marks,
    // Exclude among them, is still recorded and marked. Seven offers on one
    // watcher, each asserted as it lands: the diagnostics carry no text, so
    // the latest captured entry is the offer just heard (the ring holds 16,
    // seven do not push anything out), and the vault's is found by its
    // source_exe alone.
    void remoteDesktopCopiesAreRecordedAndMarked()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        Heard heard;
        ClipboardWatcher watcher({true}, heard.callbacks());
        QTRY_VERIFY(watcher.listening());
        int offers = 0;
        const auto offer = [&](const QString& exeName, bool excludeToo, bool remote) {
            const QString exe = QDir(dir.path()).filePath(exeName);
            if (!QFile::exists(exe))
                QVERIFY(QFile::copy(QCoreApplication::applicationFilePath(), exe));
            const QString text = u"from %1, offer %2"_s.arg(exeName).arg(offers + 1);
            const QString ready = QDir(dir.path()).filePath(u"ready-%1"_s.arg(++offers));
            QProcess owner;
            owner.start(exe, {u"--copy"_s, text, excludeToo ? u"3"_s : u"2"_s, ready});
            QVERIFY(owner.waitForStarted(5000));
            QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(ready), 5000);
            QTRY_COMPARE_WITH_TIMEOUT(heard.texts().size(), offers, 5000);
            QCOMPARE(heard.texts().last(), text);
            // The diagnostic is published after the captured callback: wait
            // for this owner's captured entry to be the latest one.
            QTRY_COMPARE_WITH_TIMEOUT(latestCaptured(watcher)[u"source_exe"_s].toString().toLower(),
                exeName.toLower(), 5000);
            const QJsonObject entry = latestCaptured(watcher);
            QCOMPARE(entry[u"outcome"_s].toString(), u"captured"_s);
            if (remote)
                QCOMPARE(entry[u"remote_desktop"_s].toBool(), true);
            else
                QVERIFY(!entry.contains(u"remote_desktop"_s));
            owner.kill();
            QVERIFY(owner.waitForFinished(5000));
        };
        for (const QString& name :
            {u"mstsc.exe"_s, u"rdpclip.exe"_s, u"msrdc.exe"_s, u"vmconnect.exe"_s, u"RDCMan.exe"_s})
            offer(name, false, true);
        offer(u"vault.exe"_s, false, false);
        int vaultEntries = 0;
        for (const QJsonValue& read : watcher.diagnosticStatus()[u"recent_reads"_s].toArray()) {
            const QJsonObject entry = read.toObject();
            if (entry[u"outcome"_s].toString() == u"captured"_s
                && entry[u"source_exe"_s].toString().toLower() == u"vault.exe"_s) {
                ++vaultEntries;
                QVERIFY(!entry.contains(u"remote_desktop"_s));
            }
        }
        QCOMPARE(vaultEntries, 1);
        offer(u"mstsc.exe"_s, true, true); // all three marks: still recorded
        QCOMPARE(heard.texts().size(), 7);
    }

    // A live test's copy (own mark id 0 + WinShun.Test.Copy): the WinShun
    // that runs, without WINSHUN_TEST_NO_CLIP_HISTORY, skips it as its own
    // write; the one under test, with the variable set, records it.
    void testCopyMarkKeepsRunningInstanceOut()
    {
        const bool hadEnv = qEnvironmentVariableIsSet("WINSHUN_TEST_NO_CLIP_HISTORY");
        const QByteArray oldEnv = qgetenv("WINSHUN_TEST_NO_CLIP_HISTORY");
        const auto restoreEnv = qScopeGuard([hadEnv, oldEnv] {
            if (hadEnv)
                qputenv("WINSHUN_TEST_NO_CLIP_HISTORY", oldEnv);
            else
                qunsetenv("WINSHUN_TEST_NO_CLIP_HISTORY");
        });
        qunsetenv("WINSHUN_TEST_NO_CLIP_HISTORY");
        Owner test;
        Heard heard;
        ClipboardWatcher watcher({true}, heard.callbacks());
        QTRY_VERIFY(watcher.listening());
        const QString own = QString::fromStdWString(ownClipboardMarkName());
        const auto offer = [&] {
            test.offerFormats(u"a live test's copy"_s, {{own, QByteArray(8, '\0')}, {u"WinShun.Test.Copy"_s, QByteArray(1, '\1')}});
        };
        offer();
        QTest::qWait(700);
        QVERIFY(heard.texts().isEmpty());
        const QJsonArray reads = watcher.diagnosticStatus()[u"recent_reads"_s].toArray();
        QVERIFY(!reads.isEmpty());
        QCOMPARE(reads.last().toObject()[u"outcome"_s].toString(), u"own-write"_s);
        qputenv("WINSHUN_TEST_NO_CLIP_HISTORY", "1");
        offer(); // offered again: a new sequence, or the watcher takes it for read
        QTRY_COMPARE_WITH_TIMEOUT(heard.texts(), QStringList {u"a live test's copy"_s}, 5000);
    }


    // Whitespace copied is a copy: kept as it was copied.
    void whitespaceCopyIsRecorded()
    {
        Owner other;
        Heard heard;
        ClipboardWatcher watcher({true}, heard.callbacks());
        QTRY_VERIFY(watcher.listening());
        other.offerFormats(u"  \n\t "_s, {});
        QTRY_COMPARE_WITH_TIMEOUT(heard.texts(), QStringList {u"  \n\t "_s}, 5000);
        QCOMPARE(heard.captures().last().kind, ClipKind::Text);
    }

    // An empty text, and nothing beside it: an empty entry.
    void emptyTextCopyIsRecorded()
    {
        Owner other;
        Heard heard;
        ClipboardWatcher watcher({true}, heard.callbacks());
        QTRY_VERIFY(watcher.listening());
        other.offerFormats(u""_s, {});
        QTRY_COMPARE_WITH_TIMEOUT(heard.texts(), QStringList {u""_s}, 5000);
        QTRY_COMPARE_WITH_TIMEOUT(lastOutcome(watcher), u"captured-empty"_s, 5000);
    }

    // An empty text offered but never given is not an empty copy.
    void emptyTextRefusedIsNotRecorded()
    {
        Owner remote;
        Heard heard;
        ClipboardWatcher watcher({true}, heard.callbacks());
        QTRY_VERIFY(watcher.listening());
        remote.offerLater(u""_s, 1000);
        QTRY_COMPARE_WITH_TIMEOUT(lastOutcome(watcher), u"not-given"_s, 9000);
        QVERIFY(heard.texts().isEmpty());
    }

    // The clipboard emptied (a password manager after itself): an empty
    // entry, each time it is emptied from something.
    void emptyClipboardIsRecordedOnce()
    {
        Owner other;
        Heard heard;
        ClipboardWatcher watcher({true}, heard.callbacks());
        QTRY_VERIFY(watcher.listening());
        other.offerFormats(u"before"_s, {});
        QTRY_COMPARE_WITH_TIMEOUT(heard.texts(), QStringList {u"before"_s}, 5000);
        clearClipboard();
        QTRY_COMPARE_WITH_TIMEOUT(heard.texts(), (QStringList {u"before"_s, u""_s}), 5000);
        other.offerFormats(u"x"_s, {});
        QTRY_COMPARE_WITH_TIMEOUT(heard.texts(), (QStringList {u"before"_s, u""_s, u"x"_s}), 5000);
        clearClipboard();
        QTRY_COMPARE_WITH_TIMEOUT(heard.texts(), (QStringList {u"before"_s, u""_s, u"x"_s, u""_s}), 5000);
    }

    // Empty already when the history starts: not a copy, nothing recorded.
    void initialEmptyClipboardIsNotRecorded()
    {
        clearClipboard();
        Heard heard;
        ClipboardWatcher watcher({true}, heard.callbacks());
        QTRY_VERIFY(watcher.listening());
        QTest::qWait(700);
        QVERIFY(heard.texts().isEmpty());
    }

    // Whitespace already there when it starts is content, and recorded.
    void initialWhitespaceIsRecorded()
    {
        Owner before;
        before.offerFormats(u" \n"_s, {});
        Heard heard;
        ClipboardWatcher watcher({true}, heard.callbacks());
        QTRY_VERIFY(watcher.listening());
        QTRY_COMPARE_WITH_TIMEOUT(heard.texts(), QStringList {u" \n"_s}, 5000);
        QVERIFY(heard.captures().last().initial);
    }

    // Only the privacy marks left behind: still an emptying, recorded.
    // Our own mark alone is our own write; a mark with a format nobody
    // reads, or such a format alone, is content unread, not emptiness.
    void marksOnlyClipboardIsRecordedAsEmpty()
    {
        Owner other;
        Heard heard;
        ClipboardWatcher watcher({true}, heard.callbacks());
        QTRY_VERIFY(watcher.listening());
        const QByteArray zero(sizeof(DWORD), '\0');
        other.offerOnly({{u"ExcludeClipboardContentFromMonitorProcessing"_s, zero},
            {u"CanIncludeInClipboardHistory"_s, zero}, {u"CanUploadToCloudClipboard"_s, zero},
            {u"Clipboard Viewer Ignore"_s, zero}});
        QTRY_COMPARE_WITH_TIMEOUT(heard.texts(), QStringList {u""_s}, 5000);
        const QString own = QString::fromStdWString(ownClipboardMarkName());
        other.offerOnly({{own, QByteArray(8, '\0')}});
        QTest::qWait(700);
        QCOMPARE(heard.texts().size(), 1);
        QVERIFY(heard.ids().isEmpty());
        other.offerOnly({{u"CanIncludeInClipboardHistory"_s, zero}, {u"A.Private.Format"_s, "x"}});
        QTest::qWait(700);
        QCOMPARE(heard.texts().size(), 1);
        other.offerOnly({{u"A.Private.Format"_s, "x"}});
        QTest::qWait(700);
        QCOMPARE(heard.texts().size(), 1);
    }

    // An empty file list is a file copy that brought no files, not an
    // empty copy; whitespace beside one is the whitespace.
    void emptyHDropIsNotRecorded()
    {
        Owner other;
        Heard heard;
        ClipboardWatcher watcher({true}, heard.callbacks());
        QTRY_VERIFY(watcher.listening());
        other.offerEmptyHDrop();
        QTest::qWait(700);
        QVERIFY(heard.texts().isEmpty());
        other.offerEmptyHDrop(u"  "_s);
        QTRY_COMPARE_WITH_TIMEOUT(heard.texts(), QStringList {u"  "_s}, 5000);
    }

    // Whitespace beside a picture: the picture.
    void whitespaceWithPictureRecordsPicture()
    {
        Owner other;
        Heard heard;
        ClipboardWatcher watcher({true}, heard.callbacks());
        QTRY_VERIFY(watcher.listening());
        other.offerFormats(u"  \n"_s, {}, dibBytes());
        QTRY_COMPARE_WITH_TIMEOUT(heard.texts().size(), 1, 5000);
        const ClipCapture capture = heard.captures().last();
        QCOMPARE(capture.kind, ClipKind::Image);
        QVERIFY(capture.text.isEmpty());
    }

    // A blank table beside a picture of itself stays the table, whoever
    // copied it (Excel's HTML, another program's RTF, upper-case tags).
    void blankTableWithPictureStaysTable()
    {
        Owner other;
        Heard heard;
        ClipboardWatcher watcher({true}, heard.callbacks());
        QTRY_VERIFY(watcher.listening());
        const QString tabs = u"\t\t\r\n\t\t\r\n"_s;
        other.offerFormats(tabs, {{u"HTML Format"_s, cfhtml::make("<table><tr><td></td><td></td></tr></table>")}},
            dibBytes());
        QTRY_COMPARE_WITH_TIMEOUT(heard.texts(), QStringList {tabs}, 5000);
        QCOMPARE(heard.captures().last().kind, ClipKind::Text);
        QVERIFY(heard.captures().last().html.contains("<table"));
        other.offerFormats(tabs, {{u"Rich Text Format"_s, QByteArray("{\\rtf1\\ansi \\trowd\\cellx1000\\cell\\row}")}},
            dibBytes());
        QTRY_COMPARE_WITH_TIMEOUT(heard.texts().size(), 2, 5000);
        QCOMPARE(heard.captures().last().kind, ClipKind::Text);
        QVERIFY(heard.captures().last().rtf.contains("\\trowd"));
        other.offerFormats(tabs, {{u"HTML Format"_s, cfhtml::make("<TABLE><TR><TD></TD></TR></TABLE>")}}, dibBytes());
        QTRY_COMPARE_WITH_TIMEOUT(heard.texts().size(), 3, 5000);
        QCOMPARE(heard.captures().last().kind, ClipKind::Text);
        QVERIFY(heard.captures().last().html.contains("<TABLE"));
    }

    // A blank table's RTF in hand, its HTML refused for good: the table
    // is recorded from the RTF, asked for the HTML once and no more.
    void blankTableHtmlRefusedStillRecordsRtfTable()
    {
        Owner other;
        Heard heard;
        ClipboardWatcher watcher({true}, heard.callbacks());
        QTRY_VERIFY(watcher.listening());
        const QString tabs = u"\t\t\r\n\t\t\r\n"_s;
        const UINT htmlFormat = formatNamed(u"HTML Format"_s);
        other.offerDelayed(tabs, {{u"Rich Text Format"_s, QByteArray("{\\rtf1\\ansi \\trowd\\cellx1000\\cell\\row}")}},
            {{htmlFormat, cfhtml::make("<table><tr><td></td></tr></table>"), 1000}});
        QTRY_COMPARE_WITH_TIMEOUT(heard.texts(), QStringList {tabs}, 5000);
        const ClipCapture capture = heard.captures().last();
        QCOMPARE(capture.kind, ClipKind::Text);
        QVERIFY(capture.rtf.contains("\\trowd"));
        QVERIFY(capture.html.isEmpty());
        QCOMPARE(other.askedFor(htmlFormat), 1); // no asking again for the supplement
    }

    // Whitespace with a picture in its rich formats and a metafile: the
    // words keep their formats and their look; with a bitmap beside
    // them the picture takes their place and takes none of it along.
    void whitespacePictureClearsKeptAndLook()
    {
        Owner other;
        Heard heard;
        ClipboardWatcher watcher({true}, heard.callbacks());
        QTRY_VERIFY(watcher.listening());
        const std::vector<std::pair<QString, QByteArray>> formats {
            {u"HTML Format"_s, cfhtml::make("<div><img src=\"a.png\"></div>")},
            {u"Rich Text Format"_s, QByteArray("{\\rtf1\\ansi {\\pict\\pngblip 89504e47}}")},
            {u"Chromium Web Custom MIME Data Format"_s, QByteArray("\x10\0\0\0chips\0", 10)},
        };
        const QByteArray emf = emfBytes();
        QVERIFY(!emf.isEmpty());
        other.offerFormats(u"  \n"_s, formats, {}, emf);
        QTRY_COMPARE_WITH_TIMEOUT(heard.texts(), QStringList {u"  \n"_s}, 5000);
        const ClipCapture words = heard.captures().last();
        QCOMPARE(words.kind, ClipKind::Text);
        QVERIFY(!words.formats.isEmpty());
        QVERIFY(!words.look.isEmpty());
        other.offerFormats(u"  \n"_s, formats, dibBytes(), emf);
        QTRY_COMPARE_WITH_TIMEOUT(heard.texts().size(), 2, 5000);
        const ClipCapture picture = heard.captures().last();
        QCOMPARE(picture.kind, ClipKind::Image);
        QVERIFY(picture.text.isEmpty() && picture.html.isEmpty() && picture.rtf.isEmpty());
        QVERIFY(picture.formats.isEmpty());
        QVERIFY(picture.look.isEmpty());
    }

    // No text, but rich formats: recorded by them (HTML, RTF, or a
    // program's own formats alone).
    void emptyTextWithHtmlIsCaptured()
    {
        Owner other;
        Heard heard;
        ClipboardWatcher watcher({true}, heard.callbacks());
        QTRY_VERIFY(watcher.listening());
        other.offerFormats(u""_s, {{u"HTML Format"_s, cfhtml::make("<p>words</p>")}});
        QTRY_COMPARE_WITH_TIMEOUT(heard.texts(), QStringList {u""_s}, 5000);
        QVERIFY(!heard.captures().last().html.isEmpty());
        other.offerFormats(u""_s, {{u"Rich Text Format"_s, QByteArray("{\\rtf1\\ansi words}")}});
        QTRY_COMPARE_WITH_TIMEOUT(heard.texts().size(), 2, 5000);
        QVERIFY(!heard.captures().last().rtf.isEmpty());
        other.offerFormats(u""_s,
            {{u"Chromium Web Custom MIME Data Format"_s, QByteArray("\x10\0\0\0chips\0", 10)}});
        QTRY_COMPARE_WITH_TIMEOUT(heard.texts().size(), 3, 5000);
        QVERIFY(!heard.captures().last().formats.isEmpty());
    }

    // Whitespace offered but not given, or with its HTML refused: not
    // recorded as whitespace -- what was copied may not have arrived.
    void whitespaceRefusedIsNotRecorded()
    {
        Owner remote;
        Heard heard;
        ClipboardWatcher watcher({true}, heard.callbacks());
        QTRY_VERIFY(watcher.listening());
        remote.offerLater(u"  \n"_s, 1000);
        QTRY_COMPARE_WITH_TIMEOUT(lastOutcome(watcher), u"not-given"_s, 9000);
        QVERIFY(heard.texts().isEmpty());
        const UINT htmlFormat = formatNamed(u"HTML Format"_s);
        remote.offerDelayed(u"  \n"_s, {}, {{htmlFormat, cfhtml::make("<p>words</p>"), 1000}});
        QTRY_VERIFY_WITH_TIMEOUT(remote.askedFor(htmlFormat) >= 2, 5000);
        QTRY_COMPARE_WITH_TIMEOUT(lastOutcome(watcher), u"not-given"_s, 9000);
        QVERIFY(heard.texts().isEmpty());
    }

    // Whitespace beside a picture refused: nothing recorded. Beside a
    // picture that will not decode: the whitespace. An empty text
    // beside such a picture: nothing -- it was not empty.
    void whitespacePictureRefusedOrUndecodable()
    {
        Owner other;
        Heard heard;
        ClipboardWatcher watcher({true}, heard.callbacks());
        QTRY_VERIFY(watcher.listening());
        const UINT pngFormat = formatNamed(u"PNG"_s);
        other.offerDelayed(u"  \n"_s, {}, {{pngFormat, pngBytes(), 1000}});
        QTRY_VERIFY_WITH_TIMEOUT(other.askedFor(pngFormat) >= 2, 5000);
        QTRY_COMPARE_WITH_TIMEOUT(lastOutcome(watcher), u"not-given"_s, 9000);
        QVERIFY(heard.texts().isEmpty());
        other.offerFormats(u"  \n"_s, {}, QByteArray(64, 'x'));
        QTRY_COMPARE_WITH_TIMEOUT(heard.texts(), QStringList {u"  \n"_s}, 5000);
        QCOMPARE(heard.captures().last().kind, ClipKind::Text);
        other.offerFormats(u""_s, {}, QByteArray(64, 'x'));
        QTest::qWait(700);
        QCOMPARE(heard.texts().size(), 1);
    }

    // A masked entry pasted is written with the three marks that keep it
    // out of Windows' history, the cloud clipboard and monitors (and no
    // Viewer Ignore); an ordinary paste carries none of them.
    void maskedPasteKeepsOutOfHistories()
    {
        Owner other;
        Heard heard;
        ClipboardWatcher watcher({true}, heard.callbacks());
        QTRY_VERIFY(watcher.listening());
        const QByteArray zero(sizeof(DWORD), '\0');
        std::atomic<int> written = -1;
        watcher.write({.text = u"a masked secret"_s, .keepOutOfHistories = true},
            [&](auto sequence) { written = sequence ? 1 : 0; });
        QTRY_COMPARE(written.load(), 1);
        QCOMPARE(clipboardData(u"ExcludeClipboardContentFromMonitorProcessing"_s).first(4), zero);
        QCOMPARE(clipboardData(u"CanIncludeInClipboardHistory"_s).first(4), zero);
        QCOMPARE(clipboardData(u"CanUploadToCloudClipboard"_s).first(4), zero);
        QVERIFY(clipboardData(u"Clipboard Viewer Ignore"_s).isEmpty());
        written = -1;
        watcher.write({.text = u"ordinary words"_s}, [&](auto sequence) { written = sequence ? 1 : 0; });
        QTRY_COMPARE(written.load(), 1);
        QVERIFY(clipboardData(u"ExcludeClipboardContentFromMonitorProcessing"_s).isEmpty());
        QVERIFY(clipboardData(u"CanIncludeInClipboardHistory"_s).isEmpty());
        QVERIFY(clipboardData(u"CanUploadToCloudClipboard"_s).isEmpty());
    }
};

int main(int argc, char** argv)
{
    if (argc > 3 && std::strcmp(argv[1], "--fake-word-owner") == 0)
        return fakeWordOwner(QString::fromLocal8Bit(argv[2]), QString::fromLocal8Bit(argv[3]));
    if (argc > 4 && std::strcmp(argv[1], "--copy") == 0)
        return copyOwner(QString::fromLocal8Bit(argv[2]), std::strcmp(argv[3], "3") == 0,
            QString::fromLocal8Bit(argv[4]));
    if (onTheUsersStation())
        return runOnOwnStation();
    qputenv("QT_QPA_PLATFORM", "offscreen"); // no window: only the fonts a text document wants
    QGuiApplication app(argc, argv);
    ClipRemoteTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "tst_clipremote.moc"
