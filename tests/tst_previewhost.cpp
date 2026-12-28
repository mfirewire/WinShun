// PreviewHost, which shows a Word file, a PDF… through its preview handler,
// with a handler of the test's own: this program started again with --serve,
// the way WINWORD.EXE or prevhost.exe serves a real one.
#include "Documents.h"
#include "platform/PreviewHost.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QScopeGuard>
#include <QProcess>
#include <QSignalSpy>
#include <QTemporaryFile>
#include <QtTest>

#include <windows.h>
#include <objbase.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <atomic>
#include <cstring>
#include <memory>

using namespace Qt::StringLiterals;

namespace {

// A class only a running server registers: nothing in the registry.
const QUuid kHandler(u"{7d0c4c7e-5a1b-4a55-9a63-2f6a0d9c1b44}"_s);

class FakeHandler final : public IPreviewHandler, public IInitializeWithFile {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override
    {
        if (riid == IID_IUnknown || riid == __uuidof(IPreviewHandler))
            *out = static_cast<IPreviewHandler*>(this);
        else if (riid == __uuidof(IInitializeWithFile))
            *out = static_cast<IInitializeWithFile*>(this);
        else {
            *out = nullptr;
            return E_NOINTERFACE;
        }
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++m_refs; }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const ULONG left = --m_refs;
        if (left == 0)
            delete this;
        return left;
    }

    HRESULT STDMETHODCALLTYPE Initialize(LPCWSTR, DWORD) override { return S_OK; }

    HRESULT STDMETHODCALLTYPE SetWindow(HWND parent, const RECT* rect) override
    {
        m_parent = parent;
        m_rect = *rect;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetRect(const RECT* rect) override
    {
        m_rect = *rect;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DoPreview() override
    {
        m_page = ::CreateWindowExW(0, L"STATIC", L"page", WS_CHILD | WS_VISIBLE, 0, 0, m_rect.right, m_rect.bottom,
            m_parent, nullptr, ::GetModuleHandleW(nullptr), nullptr);
        return m_page ? S_OK : E_FAIL;
    }
    HRESULT STDMETHODCALLTYPE Unload() override
    {
        if (m_page)
            ::DestroyWindow(m_page);
        m_page = nullptr;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetFocus() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE QueryFocus(HWND*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE TranslateAccelerator(MSG*) override { return S_FALSE; }

private:
    std::atomic<ULONG> m_refs {1};
    HWND m_parent = nullptr;
    HWND m_page = nullptr;
    RECT m_rect {};
};

class FakeFactory final : public IClassFactory {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override
    {
        if (riid != IID_IUnknown && riid != IID_IClassFactory) {
            *out = nullptr;
            return E_NOINTERFACE;
        }
        *out = static_cast<IClassFactory*>(this);
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return 2; } // lives as long as the server
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown*, REFIID riid, void** out) override
    {
        Microsoft::WRL::ComPtr<FakeHandler> made;
        made.Attach(new FakeHandler);
        return made->QueryInterface(riid, out);
    }
    HRESULT STDMETHODCALLTYPE LockServer(BOOL) override { return S_OK; }
};

int serve(const char* readyEvent)
{
    if (FAILED(::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)))
        return 1;
    static FakeFactory factory;
    DWORD cookie = 0;
    if (FAILED(::CoRegisterClassObject(static_cast<GUID>(kHandler), &factory, CLSCTX_LOCAL_SERVER, REGCLS_MULTIPLEUSE, &cookie)))
        return 2;
    const HANDLE ready = ::OpenEventA(EVENT_MODIFY_STATE, FALSE, readyEvent);
    if (!ready)
        return 3;
    ::SetEvent(ready);
    ::CloseHandle(ready);
    ::SetTimer(nullptr, 0, 60'000, nullptr); // never left behind by a test that died
    MSG msg;
    while (::GetMessageW(&msg, nullptr, 0, 0) > 0 && !(msg.message == WM_TIMER && !msg.hwnd))
        ::DispatchMessageW(&msg);
    ::CoRevokeClassObject(cookie);
    ::CoUninitialize();
    return 0;
}

// The handler's program, running until end() or the end of the test.
class Server {
public:
    Server()
    {
        static int count = 0;
        const QByteArray name = "WinShun.test.previewhost."
            + QByteArray::number(::GetCurrentProcessId()) + '.' + QByteArray::number(++count);
        const HANDLE ready = ::CreateEventA(nullptr, TRUE, FALSE, name.constData());
        m_process.start(QCoreApplication::applicationFilePath(), {u"--serve"_s, QString::fromLatin1(name)});
        m_ready = ::WaitForSingleObject(ready, 10'000) == WAIT_OBJECT_0;
        ::CloseHandle(ready);
    }
    ~Server() { end(); }
    bool ready() const { return m_ready; }
    void end()
    {
        if (m_process.state() == QProcess::NotRunning)
            return;
        m_process.kill();
        m_process.waitForFinished(10'000);
    }

private:
    QProcess m_process;
    bool m_ready = false;
};

// The host's window on the screen with the handler's page in it.
bool pageShown()
{
    HWND popup = nullptr;
    while ((popup = ::FindWindowExW(nullptr, popup, L"WinShun.PreviewHost", nullptr))) {
        DWORD process = 0;
        ::GetWindowThreadProcessId(popup, &process);
        if (process == ::GetCurrentProcessId() && ::IsWindowVisible(popup) && ::GetWindow(popup, GW_CHILD))
            return true;
    }
    return false;
}

} // namespace


// A handler class registered for the user alone (HKCU), as WPS registers its
// previewer: inspect() and alternateHandlers() read it from the registry.
class UsersOwnClass {
public:
    explicit UsersOwnClass(const QUuid& handler)
        : m_key(L"Software\\Classes\\CLSID\\" + handler.toString(QUuid::WithBraces).toStdWString())
    {
        const std::wstring command = L'"' + QDir::toNativeSeparators(QCoreApplication::applicationFilePath()).toStdWString() + L"\" --serve";
        m_ok = ::RegSetKeyValueW(HKEY_CURRENT_USER, (m_key + L"\\LocalServer32").c_str(), nullptr, REG_SZ, command.c_str(),
                   DWORD((command.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
    }
    ~UsersOwnClass() { ::RegDeleteTreeW(HKEY_CURRENT_USER, m_key.c_str()); }
    bool ok() const { return m_ok; }

private:
    std::wstring m_key;
    bool m_ok = false;
};

class TestPreviewHost : public QObject {
    Q_OBJECT

private slots:
    // B4: Word/slides/RTF/EPUB preview as extracted text by default; the
    // handler face is asked for. Spreadsheets and PDF are built in
    // otherwise and must not fall into the text-document face.
    void textDocumentsPreviewBuiltInByDefault()
    {
        for (const char* ext : {"doc", "docx", "wps", "ppt", "pptx", "dps", "rtf", "epub"})
            QVERIFY2(ws::isTextDocumentExtension(ext), ext);
        for (const char* ext : {"xls", "xlsx", "et", "pdf", "txt", "csv", "ttf", "mp3", "eml", "msg", ""})
            QVERIFY2(!ws::isTextDocumentExtension(ext), ext);
        // Every text document is a document the reader can extract.
        for (const std::string_view ext : ws::kTextDocumentExtensions)
            QVERIFY2(ws::isDocumentExtension(ext), ext.data());
    }

    void initTestCase()
    {
        QVERIFY(m_file.open());
    }

    // The second preview of a document came up without its formatting: Word,
    // kept from the first, had gone meanwhile (closed, crashed, updated), and
    // the host went on asking the one that was no longer there.
    void aHandlerWhoseProgramWentIsStartedAgain()
    {
        ws::PreviewHost host;
        QSignalSpy failed(&host, &ws::PreviewHost::failed);

        auto server = std::make_unique<Server>();
        QVERIFY(server->ready());
        show(host, 1);
        QTRY_VERIFY_WITH_TIMEOUT(pageShown() || !failed.isEmpty(), 15'000);
        QCOMPARE(failed.size(), 0);
        host.hide();
        QTRY_VERIFY(!pageShown());

        for (quint64 ticket = 2; ticket <= 3; ++ticket) { // every time it goes, not only once
            server->end();
            server = std::make_unique<Server>(); // as Windows starts it again when asked
            QVERIFY(server->ready());
            show(host, ticket);
            QTRY_VERIFY_WITH_TIMEOUT(pageShown() || !failed.isEmpty(), 15'000);
            QCOMPARE(failed.size(), 0);
            host.hide();
            QTRY_VERIFY(!pageShown());
        }
    }

    // Nothing to start again: said once, and no going round.
    void oneThatCannotBeStartedFails()
    {
        ws::PreviewHost host;
        QSignalSpy failed(&host, &ws::PreviewHost::failed);

        Server server;
        QVERIFY(server.ready());
        show(host, 1);
        QTRY_VERIFY_WITH_TIMEOUT(pageShown() || !failed.isEmpty(), 15'000);
        QCOMPARE(failed.size(), 0);
        host.hide();
        server.end();

        show(host, 2);
        QTRY_COMPARE_WITH_TIMEOUT(failed.size(), 1, 15'000);
        QCOMPARE(failed.first().first().toULongLong(), 2ULL);
        QTest::qWait(300);
        QCOMPARE(failed.size(), 1);
    }









    // GitHub #764: preview failures record privacy-safe handler metadata and
    // explain what failed instead of a bare "could not open it".
    void inspectAndExplainFailures()
    {
        const QUuid missingClsid(u"{7d0c4c7e-5a1b-4a55-9a63-2f6a0d9c1b99}"_s);
        const ws::PreviewHost::HandlerInfo missing = ws::PreviewHost::inspect(u"C:\\secret\\report.docx"_s, missingClsid, true);
        QCOMPARE(missing.extension, u".docx"_s);
        QCOMPARE(missing.clsid, missingClsid);
        QCOMPARE(missing.scope, u"missing"_s);
        QVERIFY(missing.server.isEmpty()); // missing CLSID must not fabricate "dllhost.exe"

        // Register a temporary HKCU class with InprocServer32 + AppID + DllSurrogate.
        const QUuid probeClsid(u"{7d0c4c7e-5a1b-4a55-9a63-2f6a0d9c1b98}"_s);
        const QUuid probeAppId(u"{7d0c4c7e-5a1b-4a55-9a63-2f6a0d9c1b97}"_s);
        const std::wstring clsidPath = L"Software\\Classes\\CLSID\\" + probeClsid.toString(QUuid::WithBraces).toStdWString();
        const std::wstring appIdPath = L"Software\\Classes\\AppID\\" + probeAppId.toString(QUuid::WithBraces).toStdWString();
        const auto regWrite = [](const std::wstring& subKey, const wchar_t* value, const std::wstring& data) {
            return ::RegSetKeyValueW(HKEY_CURRENT_USER, subKey.c_str(), value, REG_SZ, data.c_str(),
                       DWORD((data.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
        };
        const auto cleanupReg = qScopeGuard([&] {
            ::RegDeleteTreeW(HKEY_CURRENT_USER, clsidPath.c_str());
            ::RegDeleteTreeW(HKEY_CURRENT_USER, appIdPath.c_str());
        });
        const std::wstring appIdStr = probeAppId.toString(QUuid::WithBraces).toStdWString();
        const std::wstring existingExe = QDir::toNativeSeparators(QCoreApplication::applicationFilePath()).toStdWString();
        QVERIFY(regWrite(clsidPath, nullptr, L"Test Word Previewer"));
        QVERIFY(regWrite(clsidPath + L"\\InprocServer32", nullptr, existingExe));
        QVERIFY(regWrite(clsidPath, L"AppID", appIdStr));
        QVERIFY(regWrite(appIdPath, L"DllSurrogate", L"%SystemRoot%\\system32\\prevhost.exe"));

        const ws::PreviewHost::HandlerInfo found = ws::PreviewHost::inspect(u"D:\\private\\季度财报.docx"_s, probeClsid, true);
        QVERIFY(found.scope.contains(u"hkcu"_s));
        QCOMPARE(found.name, u"Test Word Previewer"_s);
        QCOMPARE(found.surrogate, u"prevhost.exe"_s);
        QCOMPARE(found.server, u"prevhost.exe"_s);
        QCOMPARE(found.inproc, QFileInfo(QCoreApplication::applicationFilePath()).fileName().toLower());
        QCOMPARE(found.serverFileExists, std::optional<bool>(true));

        // Empty DllSurrogate maps to COM's default dllhost.exe; a nonexistent local path sets serverFileExists=false.
        QVERIFY(regWrite(appIdPath, L"DllSurrogate", L""));
        QVERIFY(regWrite(clsidPath + L"\\LocalServer32", nullptr, L"\"C:\\NoSuchWinShunDir\\fakeword.exe\" -Embedding"));
        const ws::PreviewHost::HandlerInfo broken = ws::PreviewHost::inspect(u".docx"_s, probeClsid, true);
        QCOMPARE(broken.surrogate, u"dllhost.exe"_s);
        QCOMPARE(broken.localServer, u"fakeword.exe"_s);
        QCOMPARE(broken.server, u"fakeword.exe"_s);
        QCOMPARE(broken.serverFileExists, std::optional<bool>(false));

        // JSON payload never contains user paths or file names.
        ws::PreviewHost::Failure drawFail;
        drawFail.step = ws::PreviewHost::Failure::Drawing;
        drawFail.error = E_FAIL;
        drawFail.detail = ws::PreviewHost::Failure::TriedStream | ws::PreviewHost::Failure::TriedFile
            | ws::PreviewHost::Failure::Retried | ws::PreviewHost::Failure::TriedAlternate;
        drawFail.viaHelper = true;
        const QJsonObject json = ws::PreviewHost::failureJson(drawFail, found, true);
        const QString serialized = QString::fromUtf8(QJsonDocument(json).toJson(QJsonDocument::Compact));
        QVERIFY(!serialized.contains(u"private"_s));
        QVERIFY(!serialized.contains(u"季度财报"_s));
        QVERIFY(!serialized.contains(u":\\"_s));
        QCOMPARE(json[u"step"_s].toString(), u"do_preview"_s);
        QCOMPARE(json[u"hresult"_s].toString(), u"0x80004005"_s);
        QCOMPARE(json[u"via_helper"_s].toBool(), true);
        QCOMPARE(json[u"retried"_s].toBool(), true);
        QCOMPARE(json[u"tried_alternate"_s].toBool(), true);
        QCOMPARE(json[u"init"_s].toArray().size(), 2);

        // Distinct human-readable failure messages by cause.
        const QString msgGeneric = ws::PreviewHost::failureMessage(drawFail, found);
        QVERIFY(msgGeneric.contains(u"Test Word Previewer"_s));
        QVERIFY(msgGeneric.contains(u"渲染页面"_s));
        QVERIFY(msgGeneric.contains(u"0x80004005"_s));
        QVERIFY(msgGeneric.contains(u"Alt+P"_s));
        QVERIFY(msgGeneric.contains(u"诊断包"_s));

        ws::PreviewHost::Failure setWinFail = drawFail;
        setWinFail.step = ws::PreviewHost::Failure::SettingWindow;
        QVERIFY(ws::PreviewHost::failureMessage(setWinFail, found).contains(u"绑定窗口"_s));

        ws::PreviewHost::Failure timeoutFail;
        timeoutFail.step = ws::PreviewHost::Failure::NoAnswer;
        QVERIFY(ws::PreviewHost::failureMessage(timeoutFail, found).contains(u"长时间没有响应"_s));
        QVERIFY(ws::PreviewHost::failureMessage(timeoutFail, found, true).contains(u"之前多次没有响应"_s));

        ws::PreviewHost::Failure areaFail;
        areaFail.step = ws::PreviewHost::Failure::AreaNotReady;
        QVERIFY(ws::PreviewHost::failureMessage(areaFail, found).contains(u"预览区域还没准备好"_s));

        ws::PreviewHost::Failure notReg;
        notReg.step = ws::PreviewHost::Failure::Starting;
        notReg.error = REGDB_E_CLASSNOTREG;
        QVERIFY(ws::PreviewHost::missingRegistration(notReg));
        QVERIFY(!ws::PreviewHost::missingRegistration({ws::PreviewHost::Failure::Drawing, REGDB_E_CLASSNOTREG}));
        QVERIFY(!ws::PreviewHost::missingRegistration({ws::PreviewHost::Failure::Starting, E_ACCESSDENIED}));

        const auto checkWps = [&](const QString& extension, const QString& progId) {
            ws::PreviewHost::HandlerInfo info;
            info.extension = extension;
            info.progId = progId;
            info.clsid = missingClsid;
            const QString hint = ws::PreviewHost::failureMessage(notReg, info);
            QVERIFY(hint.contains(u"0x80040154"_s));
            const auto settings = hint.indexOf(u"系统预览窗格设置");
            QVERIFY(settings >= 0 && hint.indexOf(u"重新注册组件") > settings);
        };
        checkWps(u".docx"_s, u"KWPS.Document.12"_s);
        checkWps(u".xlsm"_s, u"ET.Xlsm.6"_s);
        checkWps(u".et"_s, u"KET.Workbook.9"_s);

        ws::PreviewHost::HandlerInfo msOfficeInfo;
        msOfficeInfo.extension = u".docx"_s;
        msOfficeInfo.progId = u"Word.Document.12"_s;
        msOfficeInfo.clsid = missingClsid;
        const QString msNotReg = ws::PreviewHost::failureMessage(notReg, msOfficeInfo);
        QVERIFY(msNotReg.contains(u"Microsoft Office"_s) && msNotReg.contains(u"快速修复"_s) && msNotReg.contains(u"0x80040154"_s));

        ws::PreviewHost::HandlerInfo msOfficeByClsid;
        msOfficeByClsid.extension = u".xlsx"_s;
        msOfficeByClsid.progId = u"ET.Xlsx.6"_s; // The default app need not own the chosen preview handler.
        msOfficeByClsid.clsid = QUuid(u"{00020827-0000-0000-C000-000000000046}"_s);
        QVERIFY(!msOfficeByClsid.isWps());
        QVERIFY(ws::PreviewHost::failureMessage(notReg, msOfficeByClsid).contains(u"Microsoft Office"_s));

        ws::PreviewHost::HandlerInfo genericOfficeInfo;
        genericOfficeInfo.extension = u".docx"_s;
        genericOfficeInfo.clsid = missingClsid;
        const QString officeNotReg = ws::PreviewHost::failureMessage(notReg, genericOfficeInfo);
        QVERIFY(officeNotReg.contains(u"Office / WPS"_s) && officeNotReg.contains(u"0x80040154"_s));

        ws::PreviewHost::HandlerInfo pdfInfo;
        pdfInfo.extension = u".pdf"_s;
        pdfInfo.clsid = missingClsid;
        const QString pdfNotReg = ws::PreviewHost::failureMessage(notReg, pdfInfo);
        QVERIFY(!pdfNotReg.contains(u"Office / WPS"_s) && pdfNotReg.contains(u"对应软件"_s));

        ws::PreviewHost::Failure locked;
        locked.step = ws::PreviewHost::Failure::Giving;
        locked.error = HRESULT_FROM_WIN32(ERROR_SHARING_VIOLATION);
        QVERIFY(ws::PreviewHost::failureMessage(locked, found).contains(u"占用"_s));

        ws::PreviewHost::Failure denied;
        denied.step = ws::PreviewHost::Failure::Starting;
        denied.error = E_ACCESSDENIED;
        QVERIFY(ws::PreviewHost::failureMessage(denied, found).contains(u"没有权限"_s));
    }

    // GitHub #764: when the default preview handler fails with missing COM registration
    // (common with dual-installed WPS + Microsoft Office), lean lists a
    // healthy alternate registered for the same extension.
    void alternateHandlersListsHealthyAlternate()
    {
        const QUuid brokenPrimary(u"{7d0c4c7e-5a1b-4a55-9a63-2f6a0d9c1b90}"_s);
        constexpr wchar_t kIid[] = L"{8895b1c6-b41f-4c1c-a562-0d564250836f}";
        const std::wstring extKey = L"Software\\Classes\\.wsalt";
        const std::wstring brokenProgKey = L"Software\\Classes\\WinShun.TestBroken.1";
        const std::wstring altProgKey = L"Software\\Classes\\WinShun.TestAlt.1";
        const auto regWrite = [](const std::wstring& subKey, const wchar_t* value, const std::wstring& data) {
            return ::RegSetKeyValueW(HKEY_CURRENT_USER, subKey.c_str(), value, REG_SZ, data.c_str(),
                       DWORD((data.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
        };

        QTemporaryFile altFile(QDir::tempPath() + u"/wsalt_XXXXXX.wsalt"_s);
        QVERIFY(altFile.open());
        const UsersOwnClass registeredAlt(kHandler);
        QVERIFY(registeredAlt.ok());
        const auto cleanupReg = qScopeGuard([&] {
            ws::PreviewHost::tryAgain(altFile.fileName());
            ::RegDeleteTreeW(HKEY_CURRENT_USER, extKey.c_str());
            ::RegDeleteTreeW(HKEY_CURRENT_USER, brokenProgKey.c_str());
            ::RegDeleteTreeW(HKEY_CURRENT_USER, altProgKey.c_str());
        });

        const std::wstring primaryStr = brokenPrimary.toString(QUuid::WithBraces).toStdWString();
        const std::wstring altStr = kHandler.toString(QUuid::WithBraces).toStdWString();
        QVERIFY(regWrite(extKey, nullptr, L"WinShun.TestBroken.1"));
        QVERIFY(regWrite(extKey + L"\\shellex\\" + kIid, nullptr, primaryStr));
        QVERIFY(regWrite(brokenProgKey + L"\\shellex\\" + kIid, nullptr, primaryStr));
        QVERIFY(regWrite(extKey + L"\\OpenWithProgids", L"WinShun.TestAlt.1", L""));
        QVERIFY(regWrite(altProgKey + L"\\shellex\\" + kIid, nullptr, altStr));

        const ws::PreviewHost::HandlerInfo inspected = ws::PreviewHost::inspect(altFile.fileName(), {}, true);
        QCOMPARE(inspected.clsid, brokenPrimary);
        QCOMPARE(inspected.hkcuShellex.toLower(), brokenPrimary.toString(QUuid::WithBraces).toLower());
        QCOMPARE(ws::PreviewHost::handlerFor(altFile.fileName()), std::optional<QUuid>(brokenPrimary));
        const QList<QUuid> alts = ws::PreviewHost::alternateHandlers(altFile.fileName(), brokenPrimary, true);
        QVERIFY(alts.contains(kHandler));

        ws::PreviewHost::tryAgain(altFile.fileName());
        QCOMPARE(ws::PreviewHost::handlerFor(altFile.fileName()), std::optional<QUuid>(brokenPrimary));
    }

    void registeredPreviewersListsHkcuEntries()
    {
        const QUuid probeClsid = QUuid::createUuid();
        const std::wstring clsidText = probeClsid.toString(QUuid::WithBraces).toStdWString();
        static constexpr wchar_t kKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\PreviewHandlers";
        HKEY key = nullptr;
        QCOMPARE(::RegCreateKeyExW(HKEY_CURRENT_USER, kKey, 0, nullptr, 0, KEY_SET_VALUE | KEY_WOW64_64KEY, nullptr, &key, nullptr),
            ERROR_SUCCESS);
        const auto cleanup = qScopeGuard([&] {
            ::RegDeleteValueW(key, clsidText.c_str());
            ::RegCloseKey(key);
        });
        static constexpr wchar_t kLabel[] = L"WinShun Test Previewer";
        QCOMPARE(::RegSetValueExW(key, clsidText.c_str(), 0, REG_SZ, reinterpret_cast<const BYTE*>(kLabel), sizeof kLabel),
            ERROR_SUCCESS);
        const QJsonArray list = ws::PreviewHost::registeredPreviewers();
        bool found = false;
        for (const QJsonValue& item : list) {
            const QJsonObject o = item.toObject();
            if (o.value(u"clsid"_s).toString().compare(probeClsid.toString(QUuid::WithBraces), Qt::CaseInsensitive) == 0
                && o.value(u"hive"_s).toString() == u"hkcu"_s) {
                QCOMPARE(o.value(u"name"_s).toString(), u"WinShun Test Previewer"_s);
                found = true;
                break;
            }
        }
        QVERIFY(found);
    }


private:
    void show(ws::PreviewHost& host, quint64 ticket)
    {
        // Off the screen: nothing flashes up while the test runs.
        host.show(ticket, m_file.fileName(), kHandler, -4000, 100, -3600, 500, nullptr, false);
    }

    QTemporaryFile m_file;
};

int main(int argc, char** argv)
{
    if (argc == 3 && std::strcmp(argv[1], "--serve") == 0)
        return serve(argv[2]);
    QCoreApplication app(argc, argv);
    TestPreviewHost test;
    return QTest::qExec(&test, argc, argv);
}

#include "tst_previewhost.moc"
