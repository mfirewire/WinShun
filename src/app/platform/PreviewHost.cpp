#include "PreviewHost.h"

#include "WindowEffects.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <QPointer>
#include <QScopeGuard>

#include <windows.h>
#include <objbase.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <atomic>
#include <map>
#include <mutex>
#include <optional>
#include <thread>

using Microsoft::WRL::ComPtr;
using namespace std::chrono_literals;
using namespace Qt::StringLiterals;

namespace ws {

namespace {

// Word, Excel and PowerPoint start their program the first time (3–6 s
// measured); a handler still busy after this counts as failed.
constexpr auto kTimeout = 10s;
constexpr UINT kShow = WM_APP + 1;
constexpr UINT kMove = WM_APP + 2;
constexpr UINT kHide = WM_APP + 3;
constexpr UINT kQuit = WM_APP + 4;
constexpr UINT_PTR kWaitChild = 1; // timer: the handler's window has not come yet
constexpr UINT_PTR kIdle = 2; // timer: no preview for a while, the class factories go
constexpr UINT kWaitChildMs = 50;
constexpr int kWaitChildTimes = 60; // 3 s: then shown as it is
constexpr UINT kIdleMs = 60'000;
constexpr wchar_t kClass[] = L"WinShun.PreviewHost";

// How many times a handler did not answer in time since it last did. Given up
// on after twice, for as long as Win顺 runs (the MAPI mail handler without
// Outlook never returns from CreateInstance); not after once, which Word
// starting for the first time on a slow disk can be.
constexpr int kGiveUpAfter = 2;
std::mutex g_hungMutex;
std::map<QUuid, int> g_hung;
// When the default preview handler for (ext, primary) fails with missing COM registration
// (e.g. dual-installed WPS + Office conflict, GitHub #764) and an alternate previewer works,
// remember it for the rest of this run until tryAgain() clears it.
std::map<std::pair<QString, QUuid>, QUuid> g_fallback;

constexpr wchar_t kPreviewHandlerIid[] = L"{8895b1c6-b41f-4c1c-a562-0d564250836f}";
const QUuid kWordPreviewer(u"{84F66100-FF7C-4fb4-B0C0-02CD7FB668FE}"_s);
const QUuid kExcelPreviewer(u"{00020827-0000-0000-C000-000000000046}"_s);
const QUuid kWpsSpreadsheetPreviewer(u"{e260f96c-8ef4-4c24-a2b9-455f1d116531}"_s);
const QUuid kPowerPointPreviewer(u"{65235197-874B-4A07-BDC5-E65EA825B718}"_s);

std::optional<QUuid> parseUuid(const QString& text)
{
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty())
        return std::nullopt;
    GUID guid {};
    if (FAILED(::CLSIDFromString(trimmed.toStdWString().c_str(), &guid)))
        return std::nullopt;
    return QUuid(guid);
}

bool isOfficeBuiltinClsid(const QUuid& clsid)
{
    return !clsid.isNull() && (clsid == kWordPreviewer || clsid == kExcelPreviewer || clsid == kPowerPointPreviewer);
}

bool isPresentationExtension(const QString& ext)
{
    static const QStringList kPpt {u".ppt"_s, u".pptx"_s, u".pptm"_s, u".pps"_s, u".ppsx"_s, u".ppsm"_s, u".pot"_s,
        u".potx"_s, u".potm"_s, u".dps"_s, u".dpt"_s};
    return kPpt.contains(ext.toLower());
}

bool isMsOfficeHandler(const PreviewHost::HandlerInfo& info)
{
    const QString lowerProg = info.progId.toLower();
    const QString lowerName = info.name.toLower();
    const QString lowerBin = (info.localServer + u' ' + info.inproc).toLower();
    return lowerProg.startsWith(u"word."_s) || lowerProg.startsWith(u"excel."_s)
        || lowerProg.startsWith(u"powerpoint."_s) || lowerName.contains(u"microsoft word"_s)
        || lowerName.contains(u"microsoft excel"_s) || lowerName.contains(u"microsoft powerpoint"_s)
        || lowerBin.contains(u"winword"_s) || lowerBin.contains(u"excel"_s) || lowerBin.contains(u"powerpnt"_s)
        || isOfficeBuiltinClsid(info.clsid);
}

std::optional<QUuid> officePreviewerFor(const QString& ext)
{
    static const QStringList kWord {u".doc"_s, u".docx"_s, u".docm"_s, u".dotx"_s, u".dotm"_s, u".rtf"_s};
    static const QStringList kExcel {u".xls"_s, u".xlsx"_s, u".xlsm"_s, u".xlsb"_s};
    static const QStringList kPpt {u".ppt"_s, u".pptx"_s, u".pptm"_s, u".pps"_s, u".ppsx"_s, u".ppsm"_s, u".pot"_s,
        u".potx"_s, u".potm"_s};
    const QString lower = ext.toLower();
    if (kWord.contains(lower))
        return kWordPreviewer;
    if (kExcel.contains(lower))
        return kExcelPreviewer;
    if (kPpt.contains(lower))
        return kPowerPointPreviewer;
    return std::nullopt;
}

bool registrationError(HRESULT hr)
{
    return hr == REGDB_E_CLASSNOTREG || hr == CO_E_CLASSSTRING || hr == CO_E_DLLNOTFOUND
        || hr == HRESULT_FROM_WIN32(ERROR_MOD_NOT_FOUND) || hr == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND)
        || hr == HRESULT_FROM_WIN32(ERROR_PATH_NOT_FOUND);
}

QString extensionOf(const QString& pathOrExtension)
{
    const qsizetype dot = pathOrExtension.lastIndexOf(u'.');
    if (dot >= 0 && pathOrExtension.indexOf(u'\\', dot) < 0 && pathOrExtension.indexOf(u'/', dot) < 0)
        return pathOrExtension.mid(dot).toLower();
    if (!pathOrExtension.isEmpty() && !pathOrExtension.contains(u'\\') && !pathOrExtension.contains(u'/'))
        return u'.' + pathOrExtension.toLower();
    return {};
}

// IPreviewHandler's shellex key as Explorer finds it: the type's ProgID (the
// user's choice) first, then the extension, its perceived type,
// SystemFileAssociations, the user's own handlers (HKCU) among them.
std::optional<QUuid> registeredHandler(const QString& path)
{
    const qsizetype dot = path.lastIndexOf(u'.');
    if (dot < 0 || path.indexOf(u'\\', dot) >= 0 || path.indexOf(u'/', dot) >= 0)
        return std::nullopt;
    const std::wstring extension = path.mid(dot).toStdWString();
    wchar_t clsid[64] {};
    DWORD length = 64;
    if (::AssocQueryStringW(ASSOCF_NONE, ASSOCSTR_SHELLEXTENSION, extension.c_str(),
            L"{8895b1c6-b41f-4c1c-a562-0d564250836f}", clsid, &length)
        != S_OK)
        return std::nullopt;
    GUID guid;
    if (FAILED(::CLSIDFromString(clsid, &guid)))
        return std::nullopt;
    return QUuid(guid);
}

QString assocString(const QString& ext, ASSOCSTR which)
{
    if (ext.isEmpty())
        return {};
    wchar_t text[MAX_PATH] {};
    DWORD length = MAX_PATH;
    if (::AssocQueryStringW(ASSOCF_NONE, which, ext.toStdWString().c_str(), nullptr, text, &length) != S_OK)
        return {};
    return QString::fromWCharArray(text);
}

bool givenUp(const QUuid& handler)
{
    std::lock_guard lock(g_hungMutex);
    const auto it = g_hung.find(handler);
    return it != g_hung.end() && it->second >= kGiveUpAfter;
}

// The host's side of the handler (IPreviewHandlerFrame), what Word asks for:
// no accelerators of ours (the keys stay in the launcher anyway: the popup
// is never active).
class Frame final : public IPreviewHandlerFrame {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override
    {
        if (!out)
            return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IPreviewHandlerFrame) {
            *out = static_cast<IPreviewHandlerFrame*>(this);
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++m_refs; }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const ULONG left = --m_refs;
        if (left == 0)
            delete this;
        return left;
    }
    HRESULT STDMETHODCALLTYPE GetWindowContext(PREVIEWHANDLERFRAMEINFO* info) override
    {
        if (!info)
            return E_POINTER;
        info->haccel = nullptr;
        info->cAccelEntries = 0;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE TranslateAccelerator(MSG*) override { return S_FALSE; }

private:
    std::atomic<ULONG> m_refs {1};
};


QString registryTextInView(HKEY root, const std::wstring& key, const wchar_t* value, REGSAM view, bool* present = nullptr)
{
    if (present)
        *present = false;
    HKEY handle = nullptr;
    if (::RegOpenKeyExW(root, key.c_str(), 0, KEY_QUERY_VALUE | view, &handle) != ERROR_SUCCESS)
        return {};
    wchar_t text[MAX_PATH * 2] {};
    DWORD size = sizeof text;
    const LSTATUS status = ::RegGetValueW(handle, nullptr, value, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ, nullptr, text, &size);
    ::RegCloseKey(handle);
    if (status != ERROR_SUCCESS)
        return {};
    if (present)
        *present = true;
    return QString::fromWCharArray(text);
}

QString registryText(const std::wstring& key, const wchar_t* value, bool* present = nullptr)
{
    bool found = false;
    QString text = registryTextInView(HKEY_CLASSES_ROOT, key, value, KEY_WOW64_64KEY, &found);
    if (!found)
        text = registryTextInView(HKEY_CLASSES_ROOT, key, value, KEY_WOW64_32KEY, &found);
    if (present)
        *present = found;
    return text;
}

QString registryTextInClassRoot(HKEY hive, const std::wstring& subKey, const wchar_t* value, bool* present = nullptr)
{
    const std::wstring full = L"Software\\Classes\\" + subKey;
    bool found = false;
    QString text = registryTextInView(hive, full, value, KEY_WOW64_64KEY, &found);
    if (!found)
        text = registryTextInView(hive, full, value, KEY_WOW64_32KEY, &found);
    if (present)
        *present = found;
    return text;
}

QStringList enumValueNames(HKEY hive, const std::wstring& fullKey, REGSAM view)
{
    QStringList names;
    HKEY handle = nullptr;
    if (::RegOpenKeyExW(hive, fullKey.c_str(), 0, KEY_QUERY_VALUE | view, &handle) != ERROR_SUCCESS)
        return names;
    wchar_t name[256] {};
    for (DWORD index = 0; index < 64; ++index) {
        DWORD length = 256;
        if (::RegEnumValueW(handle, index, name, &length, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS)
            break;
        if (length > 0)
            names << QString::fromWCharArray(name, static_cast<qsizetype>(length));
    }
    ::RegCloseKey(handle);
    return names;
}

bool registryKeyExists(HKEY root, const std::wstring& key, REGSAM view)
{
    HKEY handle = nullptr;
    if (::RegOpenKeyExW(root, key.c_str(), 0, KEY_QUERY_VALUE | view, &handle) != ERROR_SUCCESS)
        return false;
    ::RegCloseKey(handle);
    return true;
}

QString extractTargetPath(QString raw, bool mayHaveArgs)
{
    raw = raw.trimmed();
    if (raw.isEmpty())
        return {};
    if (raw.startsWith(u'"')) {
        const qsizetype close = raw.indexOf(u'"', 1);
        return close > 1 ? raw.mid(1, close - 1).trimmed() : raw.mid(1).trimmed();
    }
    if (mayHaveArgs) {
        const qsizetype exe = raw.indexOf(u".exe"_s, 0, Qt::CaseInsensitive);
        if (exe >= 0)
            return raw.left(exe + 4).trimmed();
        const qsizetype dll = raw.indexOf(u".dll"_s, 0, Qt::CaseInsensitive);
        if (dll >= 0)
            return raw.left(dll + 4).trimmed();
    }
    return raw;
}

QString baseNameOf(const QString& target)
{
    if (target.isEmpty())
        return {};
    const qsizetype sep = std::max(target.lastIndexOf(u'\\'), target.lastIndexOf(u'/'));
    return target.mid(sep + 1).trimmed().toLower();
}

// Local drive paths only (never probe UNC / network paths).
std::optional<bool> localTargetExists(const QString& target)
{
    if (target.size() < 3 || !target[0].isLetter() || target[1] != u':' || (target[2] != u'\\' && target[2] != u'/'))
        return std::nullopt;
    return ::GetFileAttributesW(target.toStdWString().c_str()) != INVALID_FILE_ATTRIBUTES;
}

// The file name of the program that serves the handler (lower case): its
// LocalServer32 ("WINWORD.EXE" -Embedding), else the surrogate its AppID
// names (prevhost.exe), else COM's own surrogate.
QString serverProgram(const QUuid& handler)
{
    const std::wstring clsid = L"CLSID\\" + handler.toString(QUuid::WithBraces).toStdWString();
    QString command = registryText(clsid + L"\\LocalServer32", nullptr);
    if (command.isEmpty()) {
        const QString appId = registryText(clsid, L"AppID");
        if (!appId.isEmpty())
            command = registryText(L"AppID\\" + appId.toStdWString(), L"DllSurrogate");
        if (command.isEmpty())
            command = u"dllhost.exe"_s;
    }
    command.remove(u'"');
    const qsizetype exe = command.indexOf(u".exe"_s, 0, Qt::CaseInsensitive);
    if (exe >= 0)
        command.truncate(exe + 4);
    command = command.mid(command.lastIndexOf(u'\\') + 1);
    return command.trimmed().toLower();
}

// The call did not reach the handler's program, or it went while in it.
bool programGone(HRESULT hr)
{
    return hr == HRESULT_FROM_WIN32(RPC_S_SERVER_UNAVAILABLE) || hr == HRESULT_FROM_WIN32(RPC_S_CALL_FAILED)
        || hr == HRESULT_FROM_WIN32(RPC_S_CALL_FAILED_DNE) || hr == RPC_E_DISCONNECTED || hr == RPC_E_SERVER_DIED
        || hr == RPC_E_SERVER_DIED_DNE || hr == CO_E_OBJNOTCONNECTED || hr == CO_E_SERVER_STOPPING;
}

QString programOf(HWND window)
{
    DWORD process = 0;
    ::GetWindowThreadProcessId(window, &process);
    const HANDLE handle = process ? ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, process) : nullptr;
    if (!handle)
        return {};
    wchar_t path[MAX_PATH * 2] {};
    DWORD length = MAX_PATH * 2;
    const BOOL ok = ::QueryFullProcessImageNameW(handle, 0, path, &length);
    ::CloseHandle(handle);
    if (!ok)
        return {};
    const QString full = QString::fromWCharArray(path, static_cast<qsizetype>(length));
    return full.mid(full.lastIndexOf(u'\\') + 1).toLower();
}

} // namespace

// The thread, its popup and the handler in it. Shared with the thread, which
// may outlive the PreviewHost (a handler that hangs, the program exiting).
struct PreviewHost::Worker {
    struct Request {
        quint64 ticket = 0;
        std::wstring path;
        GUID handler {};
        RECT rect {};
        HWND window = nullptr; // the preview window: the popup goes just above it
        bool dark = false;
    };

    QPointer<PreviewHost> owner; // the results go to it, queued
    std::mutex mutex;
    std::optional<Request> pending; // the latest show() not taken up yet
    std::optional<RECT> moveTo;
    bool hideWanted = false;
    std::atomic<HWND> popup {nullptr};
    std::atomic<DWORD> handlerProcess {0}; // the process the handler's window is in (prevhost.exe, WINWORD.EXE…)
    HANDLE ready = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);

    // On the thread.
    ComPtr<IPreviewHandler> handler;
    ComPtr<Frame> frame;
    std::map<QUuid, ComPtr<IClassFactory>> factories; // kept (locked) while previews come: Word stays up
    HWND above = nullptr; // the preview window, which the popup goes just above
    bool busy = false; // inside a call to the handler: COM's loop may bring our messages meanwhile
    Failure lastFailure; // why the last start() failed, for the repair guidance
    COLORREF background = RGB(249, 249, 249);
    quint64 shownTicket = 0; // waiting for the handler's window (kWaitChild)
    int waits = 0;

    ~Worker() { ::CloseHandle(ready); }

    void post(UINT message)
    {
        if (const HWND hwnd = popup.load())
            ::PostMessageW(hwnd, message, 0, 0);
    }

    // To the GUI thread: how a request ended.
    void report(quint64 ticket, bool ok)
    {
        QPointer<PreviewHost> to;
        {
            std::lock_guard lock(mutex);
            to = owner;
        }
        if (!to)
            return;
        QMetaObject::invokeMethod(to, [to, ticket, ok] {
            if (!to || to->m_waiting != ticket)
                return;
            to->m_watchdog.stop();
            to->m_waiting = 0;
            if (ok) { // it answers: an earlier time-out is forgotten
                std::lock_guard lock(g_hungMutex);
                g_hung.erase(to->m_handler);
            } else {
                emit to->failed(ticket);
            }
        }, Qt::QueuedConnection);
    }

    void unload()
    {
        const HWND hwnd = popup.load();
        ::KillTimer(hwnd, kWaitChild);
        shownTicket = 0;
        handlerProcess = 0;
        if (!handler)
            return;
        busy = true;
        handler->Unload();
        if (ComPtr<IObjectWithSite> site; SUCCEEDED(handler.As(&site)))
            site->SetSite(nullptr);
        busy = false;
        handler.Reset();
    }

    void doShow()
    {
        if (busy)
            return; // a call to the handler is under way (COM's loop dispatched this): after it
        std::optional<Request> request;
        {
            std::lock_guard lock(mutex);
            request.swap(pending);
            hideWanted = false;
        }
        if (!request)
            return;
        const HWND hwnd = popup.load();
        ::KillTimer(hwnd, kIdle);
        ::ShowWindow(hwnd, SW_HIDE);
        unload();
        background = request->dark ? RGB(32, 32, 32) : RGB(249, 249, 249);
        const bool ok = start(*request, hwnd);
        if (!ok) {
            unload();
            report(request->ticket, false);
        } else {
            // Shown once the handler's window is there (Edge's PDF handler
            // returns at once and draws a moment later): until then the
            // preview window says it is reading, not an empty box.
            shownTicket = request->ticket;
            waits = 0;
            ::SetTimer(hwnd, kWaitChild, kWaitChildMs, nullptr);
            waitChild();
        }
        // What came in meanwhile.
        std::lock_guard lock(mutex);
        if (pending)
            ::PostMessageW(hwnd, kShow, 0, 0);
        else if (hideWanted)
            ::PostMessageW(hwnd, kHide, 0, 0);
        else if (moveTo)
            ::PostMessageW(hwnd, kMove, 0, 0);
    }

    void waitChild()
    {
        const HWND hwnd = popup.load();
        if (!shownTicket)
            return;
        const HWND child = ::GetWindow(hwnd, GW_CHILD);
        if (!child && ++waits < kWaitChildTimes)
            return;
        ::KillTimer(hwnd, kWaitChild);
        if (child) {
            DWORD process = 0;
            ::GetWindowThreadProcessId(child, &process);
            handlerProcess = process;
        }
        ::ShowWindow(hwnd, SW_SHOWNA);
        report(std::exchange(shownTicket, 0), true);
    }

    // The class factory kept for the handler, else one from its program,
    // started if need be.
    HRESULT factory(const GUID& clsid, ComPtr<IClassFactory>& out)
    {
        const QUuid key(clsid);
        if (const auto at = factories.find(key); at != factories.end()) {
            out = at->second;
            return S_OK;
        }
        // Out of process, as Explorer has them: in the surrogate the handler's
        // AppID names (prevhost.exe), or the program that serves it (WINWORD.EXE);
        // never inside Win顺, where one that crashes would take it along.
        const HRESULT hr = ::CoGetClassObject(clsid, CLSCTX_LOCAL_SERVER, nullptr, IID_PPV_ARGS(&out));
        if (FAILED(hr))
            return hr;
        out->LockServer(TRUE);
        factories.emplace(key, out);
        return S_OK;
    }

    void forgetFactory(const GUID& clsid)
    {
        if (const auto at = factories.find(QUuid(clsid)); at != factories.end()) {
            busy = true;
            at->second->LockServer(FALSE); // nothing, to a program that has gone
            factories.erase(at);
            busy = false;
        }
    }

    // The file shown by its handler, or not. A factory kept from an earlier
    // file may be of a program that has gone since (Word closed, crashed or
    // updated; prevhost.exe ended): every call to it fails from then on, so
    // it is let go and the program started afresh, once.
    bool start(const Request& r, HWND hwnd)
    {
        const bool kept = factories.contains(QUuid(r.handler));
        const char* step = "";
        HRESULT hr = open(r, hwnd, step);
        if (FAILED(hr) && (kept || programGone(hr))) {
            qInfo("Preview: asking %s again, afresh (%s failed, 0x%08lX)",
                qUtf8Printable(serverProgram(QUuid(r.handler))), step, static_cast<unsigned long>(hr));
            unload();
            forgetFactory(r.handler);
            hr = open(r, hwnd, step);
        }
        if (FAILED(hr)) {
            const QString path = QString::fromStdWString(r.path);
            qWarning("Preview: %s could not show a .%s file (%s, 0x%08lX)",
                qUtf8Printable(serverProgram(QUuid(r.handler))),
                qUtf8Printable(path.mid(path.lastIndexOf(u'.') + 1).toLower()), step, static_cast<unsigned long>(hr));
            lastFailure = Failure {};
            lastFailure.error = hr;
            const QString at = QString::fromLatin1(step);
            lastFailure.step = at.contains(u"making") ? Failure::Making
                : at.contains(u"giving") ? Failure::Giving
                : at.contains(u"drawing") ? Failure::Drawing : Failure::Starting;
        }
        return SUCCEEDED(hr);
    }

    // One try: the handler made, given the file and told to draw it. `step`:
    // where it stopped, for the log.
    HRESULT open(const Request& r, HWND hwnd, const char*& step)
    {
        busy = true;
        const auto done = qScopeGuard([this] { busy = false; });
        step = "starting it";
        ComPtr<IClassFactory> source;
        HRESULT hr = factory(r.handler, source);
        if (FAILED(hr))
            return hr;
        step = "making the handler";
        ComPtr<IPreviewHandler> made;
        hr = source->CreateInstance(nullptr, IID_PPV_ARGS(&made));
        if (FAILED(hr))
            return hr;
        if (!frame)
            frame.Attach(new Frame);
        if (ComPtr<IObjectWithSite> site; SUCCEEDED(made.As(&site)))
            site->SetSite(frame.Get());
        step = "giving it the file";
        hr = initialize(made, r.path);
        if (FAILED(hr)) {
            if (ComPtr<IObjectWithSite> site; SUCCEEDED(made.As(&site)))
                site->SetSite(nullptr);
            return hr;
        }
        // The theme's colours, for the few that take them (PowerPoint's);
        // the popup's own background is the theme's too.
        if (ComPtr<IPreviewHandlerVisuals> visuals; SUCCEEDED(made.As(&visuals))) {
            visuals->SetBackgroundColor(background);
            visuals->SetTextColor(r.dark ? RGB(243, 243, 243) : RGB(27, 27, 27));
        }
        above = r.window;
        place(hwnd, r.rect, r.window);
        handler = made;
        // Physical pixels, the popup's client area; never empty (PowerToys'
        // handlers put off DoPreview until it is not).
        RECT client {0, 0, std::max(1L, r.rect.right - r.rect.left), std::max(1L, r.rect.bottom - r.rect.top)};
        step = "drawing it";
        hr = handler->SetWindow(hwnd, &client);
        if (SUCCEEDED(hr))
            hr = handler->DoPreview();
        // Word's handler, started as another goes that showed the file at its
        // own size (the preview window's, handed to the search panel's 预览
        // tab), may lay the page out for that one's: its top cut off (GitHub
        // #224). A size it did not have makes it lay out for this one; the
        // popup is still hidden.
        if (SUCCEEDED(hr)) {
            RECT other = client;
            ++other.bottom;
            handler->SetRect(&other);
            handler->SetRect(&client);
        }
        return hr;
    }

    // Stream, file, item: whichever it takes (Word, Excel, PowerPoint and
    // Edge's PDF handler a path, the text and Adobe's PDF handlers a stream).
    static HRESULT initialize(const ComPtr<IPreviewHandler>& made, const std::wstring& path)
    {
        HRESULT hr = E_NOINTERFACE;
        if (ComPtr<IInitializeWithStream> init; SUCCEEDED(made.As(&init))) {
            ComPtr<IStream> stream;
            hr = ::SHCreateStreamOnFileEx(path.c_str(), STGM_READ | STGM_SHARE_DENY_NONE | STGM_FAILIFTHERE,
                FILE_ATTRIBUTE_NORMAL, FALSE, nullptr, &stream);
            if (SUCCEEDED(hr))
                hr = init->Initialize(stream.Get(), STGM_READ);
        }
        if (FAILED(hr)) {
            if (ComPtr<IInitializeWithFile> init; SUCCEEDED(made.As(&init)))
                hr = init->Initialize(path.c_str(), STGM_READ);
        }
        if (FAILED(hr)) {
            if (ComPtr<IInitializeWithItem> init; SUCCEEDED(made.As(&init))) {
                ComPtr<IShellItem> item;
                hr = ::SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&item));
                if (SUCCEEDED(hr))
                    hr = init->Initialize(item.Get(), STGM_READ);
            }
        }
        return hr;
    }

    // Over the preview window's content area, just above it (and so under
    // the launcher, which is just above the preview window). Still hidden.
    // (Again on every move: the preview window itself may have gone in
    // front of the launcher meanwhile, FilePreview::showWindow.)
    static void place(HWND hwnd, const RECT& r, HWND window)
    {
        const HWND after = window ? ::GetWindow(window, GW_HWNDPREV) : nullptr;
        UINT flags = SWP_NOACTIVATE;
        if (after == hwnd)
            flags |= SWP_NOZORDER; // there already
        ::SetWindowPos(hwnd, after ? after : HWND_TOPMOST, r.left, r.top, r.right - r.left, r.bottom - r.top, flags);
    }

    void doMove()
    {
        if (busy)
            return; // taken up after the call (doShow)
        std::optional<RECT> rect;
        {
            std::lock_guard lock(mutex);
            rect.swap(moveTo);
        }
        const HWND hwnd = popup.load();
        if (!rect)
            return;
        place(hwnd, *rect, above);
        if (handler) {
            RECT client {0, 0, std::max(1L, rect->right - rect->left), std::max(1L, rect->bottom - rect->top)};
            busy = true;
            handler->SetRect(&client);
            busy = false;
        }
    }

    void doHide()
    {
        if (busy) {
            std::lock_guard lock(mutex);
            hideWanted = true;
            return;
        }
        const HWND hwnd = popup.load();
        ::ShowWindow(hwnd, SW_HIDE);
        unload();
        ::SetTimer(hwnd, kIdle, kIdleMs, nullptr);
    }

    void releaseFactories()
    {
        if (busy || handler)
            return;
        ::KillTimer(popup.load(), kIdle);
        busy = true;
        for (auto& [clsid, f] : factories)
            f->LockServer(FALSE);
        factories.clear();
        busy = false;
    }

    static LRESULT CALLBACK windowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
    {
        auto* self = reinterpret_cast<Worker*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        switch (message) {
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE; // a click in it leaves the launcher in front
        case WM_ERASEBKGND:
            if (self) {
                RECT r;
                ::GetClientRect(hwnd, &r);
                const HBRUSH brush = ::CreateSolidBrush(self->background);
                ::FillRect(reinterpret_cast<HDC>(wParam), &r, brush);
                ::DeleteObject(brush);
                return 1;
            }
            break;
        case WM_TIMER:
            if (self && wParam == kWaitChild)
                self->waitChild();
            else if (self && wParam == kIdle)
                self->releaseFactories();
            return 0;
        case kShow:
            if (self)
                self->doShow();
            return 0;
        case kMove:
            if (self)
                self->doMove();
            return 0;
        case kHide:
            if (self)
                self->doHide();
            return 0;
        case kQuit:
            if (self && !self->busy) {
                self->unload();
                self->frame.Reset();
                self->releaseFactories();
                ::DestroyWindow(hwnd);
            }
            return 0;
        case WM_DESTROY:
            ::PostQuitMessage(0);
            return 0;
        default:
            break;
        }
        return ::DefWindowProcW(hwnd, message, wParam, lParam);
    }

    static void run(std::shared_ptr<Worker> self)
    {
        const HRESULT com = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        // Per monitor, as the rest of Win顺; the handler's window (another
        // process, often system DPI aware) is a child of it all the same.
        ::SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        ::SetThreadDpiHostingBehavior(DPI_HOSTING_BEHAVIOR_MIXED);
        static const ATOM atom = [] {
            WNDCLASSEXW wc {sizeof wc};
            wc.lpfnWndProc = windowProc;
            wc.hInstance = ::GetModuleHandleW(nullptr);
            wc.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
            wc.lpszClassName = kClass;
            return ::RegisterClassExW(&wc);
        }();
        // No owner, no parent: either would join this thread's input to the
        // launcher's (see the class).
        const HWND hwnd = atom ? ::CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TOPMOST, kClass, L"",
                                     WS_POPUP | WS_CLIPCHILDREN, 0, 0, 0, 0, nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr)
                               : nullptr;
        if (hwnd) {
            ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self.get()));
            win::setWindowCorners(hwnd, true); // a page inside the preview window
            self->popup.store(hwnd);
        }
        ::SetEvent(self->ready);
        if (hwnd) {
            MSG msg;
            while (::GetMessageW(&msg, nullptr, 0, 0) > 0) {
                ::TranslateMessage(&msg);
                ::DispatchMessageW(&msg);
            }
        }
        self->popup.store(nullptr);
        if (SUCCEEDED(com))
            ::CoUninitialize();
    }
};

PreviewHost::PreviewHost()
{
    m_watchdog.setSingleShot(true);
    m_watchdog.setInterval(kTimeout);
    connect(&m_watchdog, &QTimer::timeout, this, [this] {
        // Still inside the handler: given up on, thread and all (a call
        // into a server that hangs cannot even be released); the next file
        // gets a new thread. Its popup goes out of sight without waiting.
        const quint64 ticket = std::exchange(m_waiting, 0);
        if (m_worker) {
            if (const HWND hwnd = m_worker->popup.load())
                ::ShowWindowAsync(hwnd, SW_HIDE);
            {
                std::lock_guard lock(m_worker->mutex);
                m_worker->owner = nullptr;
                m_worker->pending.reset();
            }
            m_worker->post(kQuit); // taken up once (if ever) the handler returns
            m_worker.reset();
        }
        if (!m_handler.isNull()) {
            qWarning("Preview: %s did not answer in %lld s", qUtf8Printable(m_server),
                static_cast<long long>(kTimeout.count()));
            std::lock_guard lock(g_hungMutex);
            ++g_hung[m_handler];
        }
        if (ticket)
            emit failed(ticket);
    });
}

PreviewHost::~PreviewHost()
{
    if (m_worker) {
        {
            std::lock_guard lock(m_worker->mutex);
            m_worker->owner = nullptr;
        }
        m_worker->post(kQuit); // not waited for
    }
}

std::shared_ptr<PreviewHost::Worker> PreviewHost::worker()
{
    if (m_worker && m_worker->popup.load())
        return m_worker;
    auto made = std::make_shared<Worker>();
    made->owner = this;
    std::thread(&Worker::run, made).detach();
    ::WaitForSingleObject(made->ready, 2000); // a window made, no more
    if (!made->popup.load())
        return nullptr;
    m_worker = made;
    return m_worker;
}

std::optional<QUuid> PreviewHost::handlerFor(const QString& path)
{
    const std::optional<QUuid> handler = registeredHandler(path);
    return handler && !givenUp(*handler) ? handler : std::nullopt;
}

bool PreviewHost::gaveUpOn(const QString& path)
{
    const std::optional<QUuid> handler = registeredHandler(path);
    return handler && givenUp(*handler);
}

void PreviewHost::tryAgain(const QString& path)
{
    if (const std::optional<QUuid> handler = registeredHandler(path)) {
        std::lock_guard lock(g_hungMutex);
        g_hung.erase(*handler);
    }
}

QList<QUuid> PreviewHost::alternateHandlers(const QString& pathOrExtension, const QUuid& primary, bool checkFile)
{
    QList<QUuid> result;
    const QString ext = extensionOf(pathOrExtension);
    if (ext.isEmpty())
        return result;
    QList<QUuid> seen;
    if (!primary.isNull())
        seen << primary;
    const auto consider = [&](const QUuid& candidate) {
        if (candidate.isNull() || seen.contains(candidate))
            return;
        seen << candidate;
        if (givenUp(candidate))
            return;
        const HandlerInfo info = inspect(ext, candidate, checkFile);
        if (info.scope == u"missing"_s)
            return;
        if (info.localServer.isEmpty() && info.surrogate.isEmpty())
            return;
        if (info.serverFileExists == std::optional<bool>(false))
            return;
        result << candidate;
    };
    const std::wstring wext = ext.toStdWString();
    const std::wstring extShellex = wext + L"\\shellex\\" + kPreviewHandlerIid;
    // Direct extension shellex in both HKCU and HKLM (HKCU shadows HKLM in HKCR).
    if (const auto id = parseUuid(registryTextInClassRoot(HKEY_CURRENT_USER, extShellex, nullptr)))
        consider(*id);
    if (const auto id = parseUuid(registryTextInClassRoot(HKEY_LOCAL_MACHINE, extShellex, nullptr)))
        consider(*id);
    // ProgIDs associated with this extension (default ProgID + OpenWithProgids in HKCU and HKLM).
    QStringList progIds;
    const auto addProgId = [&](const QString& p) {
        const QString trimmed = p.trimmed();
        if (!trimmed.isEmpty() && !progIds.contains(trimmed, Qt::CaseInsensitive))
            progIds << trimmed;
    };
    addProgId(registryTextInClassRoot(HKEY_CURRENT_USER, wext, nullptr));
    addProgId(registryTextInClassRoot(HKEY_LOCAL_MACHINE, wext, nullptr));
    const std::wstring owp = L"Software\\Classes\\" + wext + L"\\OpenWithProgids";
    for (const QString& p : enumValueNames(HKEY_CURRENT_USER, owp, KEY_WOW64_64KEY))
        addProgId(p);
    for (const QString& p : enumValueNames(HKEY_LOCAL_MACHINE, owp, KEY_WOW64_64KEY))
        addProgId(p);
    const std::wstring fileExtsOwp = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\FileExts\\" + wext + L"\\OpenWithProgids";
    for (const QString& p : enumValueNames(HKEY_CURRENT_USER, fileExtsOwp, KEY_WOW64_64KEY))
        addProgId(p);
    for (const QString& progId : progIds) {
        const std::wstring progShellex = progId.toStdWString() + L"\\shellex\\" + kPreviewHandlerIid;
        if (const auto id = parseUuid(registryTextInClassRoot(HKEY_CURRENT_USER, progShellex, nullptr)))
            consider(*id);
        if (const auto id = parseUuid(registryTextInClassRoot(HKEY_LOCAL_MACHINE, progShellex, nullptr)))
            consider(*id);
    }
    // Microsoft Office registers its previewers under .docx/.xlsx/.pptx\shellex
    // rather than Word.Document.12\shellex, so a conflicting suite overwriting
    // the extension key hides an intact Office previewer.
    if (const auto office = officePreviewerFor(ext))
        consider(*office);
    return result;
}

PreviewHost::HandlerInfo PreviewHost::inspect(const QString& pathOrExtension, const QUuid& knownClsid, bool checkFile)
{
    HandlerInfo info;
    info.extension = extensionOf(pathOrExtension);
    if (!info.extension.isEmpty()) {
        info.progId = assocString(info.extension, ASSOCSTR_PROGID);
        const std::wstring extShellex = info.extension.toStdWString() + L"\\shellex\\" + kPreviewHandlerIid;
        info.hkcuShellex = registryTextInClassRoot(HKEY_CURRENT_USER, extShellex, nullptr).trimmed();
        info.hklmShellex = registryTextInClassRoot(HKEY_LOCAL_MACHINE, extShellex, nullptr).trimmed();
    }
    info.clsid = !knownClsid.isNull() ? knownClsid
        : !info.extension.isEmpty()   ? registeredHandler(info.extension).value_or(QUuid())
                                      : QUuid();
    if (info.clsid.isNull())
        return info;
    const std::wstring clsidKey = L"CLSID\\" + info.clsid.toString(QUuid::WithBraces).toStdWString();
    const std::wstring classKey = L"Software\\Classes\\" + clsidKey;
    QStringList scopes;
    if (registryKeyExists(HKEY_CURRENT_USER, classKey, KEY_WOW64_64KEY))
        scopes << u"hkcu"_s;
    if (registryKeyExists(HKEY_LOCAL_MACHINE, classKey, KEY_WOW64_64KEY))
        scopes << u"hklm"_s;
    if (registryKeyExists(HKEY_CURRENT_USER, classKey, KEY_WOW64_32KEY))
        scopes << u"hkcu-wow64"_s;
    if (registryKeyExists(HKEY_LOCAL_MACHINE, classKey, KEY_WOW64_32KEY))
        scopes << u"hklm-wow64"_s;
    info.scope = scopes.isEmpty() ? u"missing"_s : scopes.join(u',');
    info.name = registryText(clsidKey, nullptr).trimmed();
    const QString localRaw = registryText(clsidKey + L"\\LocalServer32", nullptr);
    const QString inprocRaw = registryText(clsidKey + L"\\InprocServer32", nullptr);
    const QString localTarget = extractTargetPath(localRaw, true);
    const QString inprocTarget = extractTargetPath(inprocRaw, false);
    info.localServer = baseNameOf(localTarget);
    info.inproc = baseNameOf(inprocTarget);
    info.appId = registryText(clsidKey, L"AppID").trimmed();
    if (!info.appId.isEmpty()) {
        bool surrogatePresent = false;
        const QString surrogateRaw = registryText(L"AppID\\" + info.appId.toStdWString(), L"DllSurrogate", &surrogatePresent);
        if (surrogatePresent)
            info.surrogate = surrogateRaw.trimmed().isEmpty() ? u"dllhost.exe"_s : baseNameOf(extractTargetPath(surrogateRaw, true));
    }
    info.server = !info.localServer.isEmpty() ? info.localServer : info.surrogate;
    if (checkFile) {
        if (!localTarget.isEmpty())
            info.serverFileExists = localTargetExists(localTarget);
        else if (!inprocTarget.isEmpty())
            info.serverFileExists = localTargetExists(inprocTarget);
    }
    return info;
}

const char* nameOf(PreviewHost::Failure::Step step)
{
    switch (step) {
    case PreviewHost::Failure::Starting: return "starting";
    case PreviewHost::Failure::Making: return "making";
    case PreviewHost::Failure::Giving: return "giving";
    case PreviewHost::Failure::SettingWindow: return "set_window";
    case PreviewHost::Failure::Drawing: return "do_preview";
    case PreviewHost::Failure::NoAnswer: return "no_answer";
    case PreviewHost::Failure::AreaNotReady: return "area_not_ready";
    }
    return "unknown";
}

QString PreviewHost::stepName(Failure::Step step)
{
    return QString::fromLatin1(nameOf(step));
}

QStringList PreviewHost::initAttempts(unsigned detail)
{
    QStringList list;
    if (detail & Failure::TriedStream)
        list << u"stream"_s;
    if (detail & Failure::TriedFile)
        list << u"file"_s;
    if (detail & Failure::TriedItem)
        list << u"item"_s;
    return list;
}

bool PreviewHost::missingRegistration(const Failure& failure)
{
    return (failure.step == Failure::Starting || failure.step == Failure::Making) && registrationError(failure.error);
}

bool PreviewHost::HandlerInfo::isWps() const
{
    // The preview class and the default application can belong to different suites.
    if (clsid == kWpsSpreadsheetPreviewer)
        return true;
    if (isOfficeBuiltinClsid(clsid))
        return false;
    const QString prog = progId.toLower();
    const QString bin = (localServer + u' ' + inproc).toLower();
    return prog.startsWith(u"kwps."_s) || prog.startsWith(u"ket."_s) || prog.startsWith(u"kwpp."_s)
        || prog.startsWith(u"wps."_s) || prog.startsWith(u"et."_s) || prog.startsWith(u"wpp."_s)
        || name.contains(u"wps"_s, Qt::CaseInsensitive) || name.contains(u"kingsoft"_s, Qt::CaseInsensitive)
        || bin.contains(u"wps"_s) || bin.contains(u"kso"_s);
}

QString PreviewHost::failureMessage(const Failure& failure, const HandlerInfo& info, bool skippedEarlier)
{
    static const QStringList kOffice {u".doc"_s, u".docx"_s, u".docm"_s, u".dot"_s, u".dotx"_s, u".dotm"_s, u".xls"_s,
        u".xlsx"_s, u".xlsm"_s, u".xlsb"_s, u".xlt"_s, u".xltx"_s, u".xltm"_s, u".ppt"_s, u".pptx"_s, u".pptm"_s,
        u".pps"_s, u".ppsx"_s, u".ppsm"_s, u".pot"_s, u".potx"_s, u".potm"_s, u".rtf"_s, u".wps"_s, u".wpt"_s,
        u".et"_s, u".ett"_s, u".dps"_s, u".dpt"_s};
    const bool office = kOffice.contains(info.extension.toLower());
    const bool presentation = isPresentationExtension(info.extension);
    const bool genericSurrogate = info.server == u"prevhost.exe"_s || info.server == u"dllhost.exe"_s;
    const QString who = !info.server.isEmpty() && !genericSurrogate ? info.server
        : !info.name.isEmpty()                                      ? info.name
                                                                    : info.server;
    const QString code = failure.error != 0
        ? u"0x"_s + QString::number(static_cast<quint32>(failure.error), 16).rightJustified(8, u'0').toUpper()
        : QString();

    if (skippedEarlier) {
        return who.isEmpty()
            ? QCoreApplication::translate("ws::FilePreview", "预览程序之前多次没有响应，已暂时跳过；可点“重试”再试一次，或导出诊断包发给开发者")
            : QCoreApplication::translate("ws::FilePreview", "预览程序（%1）之前多次没有响应，已暂时跳过；可点“重试”再试一次，或导出诊断包发给开发者")
                  .arg(who);
    }
    if (failure.step == Failure::NoAnswer) {
        return who.isEmpty()
            ? QCoreApplication::translate("ws::FilePreview", "预览程序长时间没有响应，可能正在启动或卡住，可点“重试”；若一直如此，请导出诊断包发给开发者")
            : QCoreApplication::translate("ws::FilePreview", "预览程序（%1）长时间没有响应，可能正在启动或卡住，可点“重试”；若一直如此，请导出诊断包发给开发者")
                  .arg(who);
    }
    if (failure.step == Failure::AreaNotReady)
        return QCoreApplication::translate("ws::FilePreview", "预览区域还没准备好，请点“重试”；若仍无法显示，请导出诊断包发给开发者");

    const HRESULT hr = static_cast<HRESULT>(failure.error);
    if (registrationError(hr)
        || (failure.step == Failure::Starting && (info.scope == u"missing"_s || info.serverFileExists == false))) {
        const QString detail = code.isEmpty() ? QString() : QCoreApplication::translate("ws::FilePreview", "（%1）").arg(code);
        const bool isMsOffice = isMsOfficeHandler(info);
        if (info.isWps()) {
            return presentation
                ? QCoreApplication::translate("ws::FilePreview",
                    "WPS 预览不可用%1，暂不支持内置幻灯片排版预览。请在 WPS 首页「设置 › 系统预览窗格设置」开启该格式的预览。若已开启，请在「配置和修复工具 › 高级 › 重置修复」点“重新注册组件”。仍有问题请导出诊断发给开发者")
                      .arg(detail)
                : QCoreApplication::translate("ws::FilePreview",
                    "WPS 预览不可用%1。请在 WPS 首页「设置 › 系统预览窗格设置」开启该格式的预览。若已开启，请在「配置和修复工具 › 高级 › 重置修复」点“重新注册组件”。仍有问题请导出诊断发给开发者")
                      .arg(detail);
        }
        if (isMsOffice) {
            return presentation
                ? QCoreApplication::translate("ws::FilePreview",
                    "Microsoft Office 的预览组件未注册或已失效%1，暂不支持内置幻灯片排版预览。可在系统「已安装的应用」里对 Office 执行“快速修复”后再点“重试”；仍有问题请导出诊断包发给开发者")
                      .arg(detail)
                : QCoreApplication::translate("ws::FilePreview",
                    "Microsoft Office 的预览组件未注册或已失效%1。可在系统「已安装的应用」里对 Office 执行“快速修复”后再点“重试”；仍有问题请导出诊断包发给开发者")
                      .arg(detail);
        }
        if (presentation) {
            return QCoreApplication::translate("ws::FilePreview",
                "WPS 预览不可用%1。请在 WPS 首页「设置 › 系统预览窗格设置」开启该格式的预览。若已开启，请在「配置和修复工具 › 高级 › 重置修复」点“重新注册组件”。仍有问题请导出诊断发给开发者")
                .arg(detail);
        if (isMsOffice)
            return QCoreApplication::translate("ws::FilePreview",
                "Microsoft Office 的预览组件未注册或已失效%1。可在系统「已安装的应用」里对 Office 执行“快速修复”后再点“重试”；仍有问题请导出诊断包发给开发者")
                .arg(detail);
        }
        return office
            ? QCoreApplication::translate("ws::FilePreview",
                "系统的 Office / WPS 预览组件未注册或已失效%1。可在「WPS 配置工具 › 重置修复」或系统「已安装的应用 › Office 快速修复」修复后再点“重试”；仍有问题请导出诊断包发给开发者")
                  .arg(detail)
            : QCoreApplication::translate("ws::FilePreview", "系统的预览组件未注册或已失效%1，可尝试修复安装对应软件；仍有问题请导出诊断包发给开发者")
                  .arg(detail);
    }
    if (hr == HRESULT_FROM_WIN32(ERROR_SHARING_VIOLATION) || hr == HRESULT_FROM_WIN32(ERROR_LOCK_VIOLATION)
        || hr == STG_E_SHAREVIOLATION || hr == STG_E_LOCKVIOLATION) {
        return QCoreApplication::translate("ws::FilePreview", "文件正被其他程序占用，关闭后再点“重试”（%1）").arg(code);
    }
    if (hr == E_ACCESSDENIED || hr == STG_E_ACCESSDENIED || hr == CO_E_SERVER_EXEC_FAILURE
        || hr == CO_E_RUNAS_CREATEPROCESS_FAILURE) {
        return QCoreApplication::translate("ws::FilePreview", "预览程序启动被拒绝或没有权限（%1），可能被安全软件拦截或权限不匹配；可点“重试”或导出诊断包发给开发者")
            .arg(code);
    }

    QString stage;
    switch (failure.step) {
    case Failure::Starting: stage = QCoreApplication::translate("ws::FilePreview", "启动组件"); break;
    case Failure::Making: stage = QCoreApplication::translate("ws::FilePreview", "创建预览器"); break;
    case Failure::Giving: stage = QCoreApplication::translate("ws::FilePreview", "加载文件"); break;
    case Failure::SettingWindow: stage = QCoreApplication::translate("ws::FilePreview", "绑定窗口"); break;
    case Failure::Drawing: stage = QCoreApplication::translate("ws::FilePreview", "渲染页面"); break;
    case Failure::NoAnswer: stage = QCoreApplication::translate("ws::FilePreview", "响应超时"); break;
    case Failure::AreaNotReady: stage = QCoreApplication::translate("ws::FilePreview", "准备预览区域"); break;
    }
    if (!who.isEmpty() && !code.isEmpty())
        return QCoreApplication::translate("ws::FilePreview", "预览程序（%1）没能打开它（%2，%3）。可先确认资源管理器预览窗格（Alt+P）能否显示，或导出诊断包发给开发者")
            .arg(who, stage, code);
    if (!code.isEmpty())
        return QCoreApplication::translate("ws::FilePreview", "预览程序没能打开它（%1，%2）。可先确认资源管理器预览窗格（Alt+P）能否显示，或导出诊断包发给开发者")
            .arg(stage, code);
    return who.isEmpty()
        ? QCoreApplication::translate("ws::FilePreview", "预览程序没能打开它（%1）。可先确认资源管理器预览窗格（Alt+P）能否显示，或导出诊断包发给开发者").arg(stage)
        : QCoreApplication::translate("ws::FilePreview", "预览程序（%1）没能打开它（%2）。可先确认资源管理器预览窗格（Alt+P）能否显示，或导出诊断包发给开发者")
              .arg(who, stage);
}

QString PreviewHost::noHandlerMessage(const HandlerInfo& info)
{
    const QString ext = info.extension.toLower();
    const bool presentation = isPresentationExtension(ext);
    const bool wpsOnly = ext == u".dps"_s || ext == u".dpt"_s;
    if (info.isWps()) {
        return presentation
            ? QCoreApplication::translate("ws::FilePreview",
                "暂不支持内置幻灯片排版预览。请在 WPS 首页「设置 › 系统预览窗格设置」开启该格式的预览；若已开启，请在「配置和修复工具 › 高级 › 重置修复」点“重新注册组件”")
            : QCoreApplication::translate("ws::FilePreview",
                "WPS 未开启该格式的预览，不能按原样显示。请在 WPS 首页「设置 › 系统预览窗格设置」开启；若已开启，请在「配置和修复工具 › 高级 › 重置修复」点“重新注册组件”");
    }
    if (isMsOfficeHandler(info)) {
        return presentation
            ? QCoreApplication::translate("ws::FilePreview",
                "暂不支持内置幻灯片排版预览，Microsoft Office 预览组件未注册。可在系统「已安装的应用」里对 Office 执行“快速修复”")
            : QCoreApplication::translate("ws::FilePreview",
                "Microsoft Office 预览组件未注册，不能按原样显示。可在系统「已安装的应用」里对 Office 执行“快速修复”");
    }
    if (wpsOnly) {
        return QCoreApplication::translate("ws::FilePreview",
            "电脑上没有它的预览程序，暂不支持内置幻灯片排版预览（WPS 演示文件请安装较新的 WPS Office 并开启系统预览窗格）");
    }
    if (presentation) {
        return QCoreApplication::translate("ws::FilePreview",
            "电脑上没有它的预览程序，暂不支持内置幻灯片排版预览（请安装 Microsoft Office 或较新的 WPS Office 并开启预览）");
    }
    return {};
}

QJsonObject PreviewHost::handlerJson(const HandlerInfo& info)
{
    QJsonObject o;
    if (!info.progId.isEmpty())
        o[u"prog_id"_s] = info.progId;
    if (!info.clsid.isNull())
        o[u"clsid"_s] = info.clsid.toString(QUuid::WithBraces);
    if (!info.name.isEmpty())
        o[u"name"_s] = info.name;
    if (!info.server.isEmpty())
        o[u"server"_s] = info.server;
    if (!info.localServer.isEmpty())
        o[u"local_server"_s] = info.localServer;
    if (!info.inproc.isEmpty())
        o[u"inproc"_s] = info.inproc;
    if (!info.appId.isEmpty())
        o[u"app_id"_s] = info.appId;
    if (!info.surrogate.isEmpty())
        o[u"surrogate"_s] = info.surrogate;
    if (!info.scope.isEmpty())
        o[u"scope"_s] = info.scope;
    if (!info.hkcuShellex.isEmpty())
        o[u"hkcu_shellex"_s] = info.hkcuShellex;
    if (!info.hklmShellex.isEmpty())
        o[u"hklm_shellex"_s] = info.hklmShellex;
    if (info.serverFileExists.has_value())
        o[u"server_file_exists"_s] = *info.serverFileExists;
    return o;
}

QJsonObject PreviewHost::failureJson(const Failure& failure, const HandlerInfo& info, bool elevated)
{
    QJsonObject o {
        {u"ext"_s, info.extension},
        {u"step"_s, stepName(failure.step)},
        {u"hresult"_s, u"0x"_s + QString::number(static_cast<quint32>(failure.error), 16).rightJustified(8, u'0').toUpper()},
        {u"via_helper"_s, failure.viaHelper},
        {u"elevated"_s, elevated},
    };
    if (const QStringList tried = initAttempts(failure.detail); !tried.isEmpty())
        o[u"init"_s] = QJsonArray::fromStringList(tried);
    if (failure.detail & Failure::Retried)
        o[u"retried"_s] = true;
    if (failure.detail & Failure::TriedAlternate)
        o[u"tried_alternate"_s] = true;
    o[u"handler"_s] = handlerJson(info);
    return o;
}

QJsonArray PreviewHost::registeredPreviewers()
{
    static constexpr wchar_t kKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\PreviewHandlers";
    struct Root {
        HKEY hive;
        REGSAM view;
        const char* label;
    };
    const Root kRoots[] = {
        {HKEY_LOCAL_MACHINE, KEY_WOW64_64KEY, "hklm"},
        {HKEY_CURRENT_USER, KEY_WOW64_64KEY, "hkcu"},
        {HKEY_LOCAL_MACHINE, KEY_WOW64_32KEY, "hklm-wow64"},
        {HKEY_CURRENT_USER, KEY_WOW64_32KEY, "hkcu-wow64"},
    };
    QJsonArray out;
    QStringList seen;
    for (const Root& root : kRoots) {
        HKEY handle = nullptr;
        if (::RegOpenKeyExW(root.hive, kKey, 0, KEY_QUERY_VALUE | root.view, &handle) != ERROR_SUCCESS)
            continue;
        wchar_t name[128] {};
        wchar_t data[256] {};
        for (DWORD index = 0; index < 64 && out.size() < 64; ++index) {
            DWORD nameLen = static_cast<DWORD>(std::size(name));
            DWORD dataBytes = sizeof data;
            DWORD type = 0;
            const LSTATUS status = ::RegEnumValueW(
                handle, index, name, &nameLen, nullptr, &type, reinterpret_cast<LPBYTE>(data), &dataBytes);
            if (status == ERROR_NO_MORE_ITEMS)
                break;
            if (status != ERROR_SUCCESS || nameLen == 0)
                continue;
            const QString clsid = QString::fromWCharArray(name, static_cast<qsizetype>(nameLen)).trimmed();
            const std::optional<QUuid> parsed = parseUuid(clsid);
            if (!parsed)
                continue;
            const QString key = parsed->toString(QUuid::WithBraces).toLower() + u'@' + QString::fromLatin1(root.label);
            if (seen.contains(key))
                continue;
            seen << key;
            QString label;
            if ((type == REG_SZ || type == REG_EXPAND_SZ) && dataBytes >= sizeof(wchar_t)) {
                const auto chars = static_cast<qsizetype>(dataBytes / sizeof(wchar_t));
                label = QString::fromWCharArray(data, chars).trimmed();
                while (!label.isEmpty() && label.back() == u'\0')
                    label.chop(1);
                label = label.trimmed();
            }
            QJsonObject entry {
                {u"clsid"_s, parsed->toString(QUuid::WithBraces)},
                {u"hive"_s, QString::fromLatin1(root.label)},
            };
            if (!label.isEmpty())
                entry[u"name"_s] = label;
            out.append(entry);
        }
        ::RegCloseKey(handle);
    }
    return out;
}

PreviewHost::Failure PreviewHost::failure() const
{
    return m_worker ? m_worker->lastFailure : Failure {};
}

void PreviewHost::show(quint64 ticket, const QString& path, const QUuid& handler, int left, int top, int right,
    int bottom, HWND window, bool dark)
{
    const std::shared_ptr<Worker> w = worker();
    if (!w) {
        QMetaObject::invokeMethod(this, [this, ticket] { emit failed(ticket); }, Qt::QueuedConnection);
        return;
    }
    {
        std::lock_guard lock(w->mutex);
        Worker::Request r;
        r.ticket = ticket;
        r.path = QString(path).replace(u'/', u'\\').toStdWString();
        r.handler = static_cast<GUID>(handler);
        r.rect = RECT {left, top, right, bottom};
        r.window = window;
        r.dark = dark;
        w->pending = std::move(r);
        w->moveTo.reset();
    }
    m_waiting = ticket;
    m_handler = handler;
    m_since.start();
    m_server = serverProgram(handler);
    m_watchdog.start();
    w->post(kShow);
}

void PreviewHost::move(int left, int top, int right, int bottom)
{
    if (!m_worker)
        return;
    {
        std::lock_guard lock(m_worker->mutex);
        if (m_worker->pending) { // not shown yet: there, when it is
            m_worker->pending->rect = RECT {left, top, right, bottom};
            return;
        }
        m_worker->moveTo = RECT {left, top, right, bottom};
    }
    m_worker->post(kMove);
}

void PreviewHost::hide()
{
    m_watchdog.stop();
    m_waiting = 0;
    if (!m_worker)
        return;
    {
        std::lock_guard lock(m_worker->mutex);
        m_worker->pending.reset();
        m_worker->moveTo.reset();
    }
    if (const HWND hwnd = m_worker->popup.load())
        ::ShowWindowAsync(hwnd, SW_HIDE); // at once, whatever the thread is doing
    m_worker->post(kHide);
}

std::optional<QRect> PreviewHost::visibleRect() const
{
    const HWND popup = m_worker ? m_worker->popup.load() : nullptr;
    RECT rect {};
    if (!popup || !::IsWindowVisible(popup) || !::GetWindowRect(popup, &rect)) return {};
    return QRect(rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top);
}

bool PreviewHost::owns(HWND window) const
{
    if (!m_worker || !window)
        return false;
    const HWND popup = m_worker->popup.load();
    if (popup && (window == popup || ::GetAncestor(window, GA_ROOT) == popup))
        return true;
    // A window of the handler's program in front just after a file was
    // given to it (Word, say, taking the focus as it starts): the preview's
    // too. Not later: the user's own Word window, clicked, is Word's.
    if (!m_since.isValid() || m_since.elapsed() > 8000)
        return false;
    DWORD process = 0;
    ::GetWindowThreadProcessId(window, &process);
    if (process != 0 && process == m_worker->handlerProcess.load())
        return true;
    // Before its window is there (Excel shows its own for a moment as it
    // starts): by the program's name.
    return !m_server.isEmpty() && programOf(window) == m_server;
}

} // namespace ws
