// Legacy residue (lean B7): what an older Win顺 left in the folders --
// removed official plugins in the bundled folder, a user copy shadowed
// by the bundled one, bin/ws.exe and WinShunMcp.exe -- and the safe
// deletion all of it goes through: a link is removed as a link alone,
// never followed into what it points to. The sentinels outside the
// deleted trees are the point: they must still be there afterwards.
#include "Catalog.h"
#include "CommandLine.h"
#include "LegacyResidue.h"
#include "SettingsSyncFiles.h"
#include "RemovedPlugins.h"
#include "SafeRemove.h"
#include "Updates.h"
#include "TestJunction.h"

#include <QDir>
#include <QFile>
#include <QSettings>
#include <QTemporaryDir>
#include <QtTest>

#include <windows.h>

using namespace ws::plugin;
using namespace Qt::StringLiterals;

namespace {

bool writeFile(const QString& path, const QByteArray& bytes)
{
    if (!QDir().mkpath(QFileInfo(path).absolutePath()))
        return false;
    QFile file(path);
    return file.open(QIODevice::WriteOnly | QIODevice::Truncate) && file.write(bytes) == bytes.size();
}

QByteArray manifest(const QString& id, const QString& version = u"1.0.0"_s)
{
    return (uR"({"manifest":1,"id":"%1","name":"%1","version":"%2","commands":[{"id":"go","keyword":"go","run":{"folder":"C:\\"}}]})"_s
                .arg(id, version))
        .toUtf8();
}

QByteArray readFile(const QString& path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

} // namespace

class TestLegacyResidue : public QObject {
    Q_OBJECT
private slots:
    // A folder with a junction and a file symlink inside, both pointing
    // at sentinels outside it: the folder goes, the sentinels stay.
    void nestedLinksAreNotFollowed()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        MadeLinks links;
        const QString outside = dir.path() + u"/outside"_s;
        QVERIFY(writeFile(outside + u"/sentinel.txt"_s, "keep me"));
        QVERIFY(writeFile(outside + u"/sub/deep.txt"_s, "keep me too"));
        const QString tree = dir.path() + u"/tree"_s;
        QVERIFY(writeFile(tree + u"/plugin.json"_s, "{}"));
        QVERIFY(writeFile(tree + u"/bin/x.exe"_s, "x"));
        QVERIFY2(makeJunction(links << (tree + u"/linked"_s), outside), "makeJunction");
        const bool symlinked = ::CreateSymbolicLinkW(QDir::toNativeSeparators(tree + u"/file-link.txt"_s).toStdWString().c_str(),
                                    QDir::toNativeSeparators(outside + u"/sentinel.txt"_s).toStdWString().c_str(), 0)
            != 0;
        QVERIFY2(symlinked, qPrintable(u"CreateSymbolicLinkW failed, error %1"_s.arg(::GetLastError())));
        // A hidden folder with a junction in it: the scan must not miss it.
        QVERIFY(writeFile(tree + u"/.hidden/keep.txt"_s, "h"));
        QVERIFY(::SetFileAttributesW(QDir::toNativeSeparators(tree + u"/.hidden"_s).toStdWString().c_str(),
            FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM));
        QVERIFY2(makeJunction(links << (tree + u"/.hidden/deep-link"_s), outside + u"/sub"_s), "makeJunction hidden");

        const QString why = saferemove::removeTree(tree);
        QVERIFY2(why.isEmpty(), qPrintable(why));
        QVERIFY(!QFileInfo::exists(tree));
        QCOMPARE(readFile(outside + u"/sentinel.txt"_s), QByteArray("keep me"));
        QCOMPARE(readFile(outside + u"/sub/deep.txt"_s), QByteArray("keep me too"));
        QVERIFY(QDir(dir.path()).entryList({u".winshun-remove-*"_s}, QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot).isEmpty());
    }

    // The top itself a junction: only the link goes.
    void topLevelJunctionIsRemovedAlone()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        MadeLinks links;
        const QString outside = dir.path() + u"/outside"_s;
        QVERIFY(writeFile(outside + u"/sentinel.txt"_s, "keep me"));
        const QString link = dir.path() + u"/winshun.web"_s;
        QVERIFY2(makeJunction(links << link, outside), "makeJunction");
        const saferemove::LinkInfo info = saferemove::linkInfo(link);
        QVERIFY(info.link);
        QVERIFY(info.directory);
        QCOMPARE(QDir::cleanPath(info.target), QDir::cleanPath(outside));
        const QString why = saferemove::removeTree(link);
        QVERIFY2(why.isEmpty(), qPrintable(why));
        QVERIFY(!QFileInfo::exists(link));
        QCOMPARE(readFile(outside + u"/sentinel.txt"_s), QByteArray("keep me"));
    }

    // A file held open inside (its program running): the rename aside
    // fails whole, the folder stays as it was, no holder is left.
    void renameFailureKeepsTheFolderWhole()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString tree = dir.path() + u"/tree"_s;
        QVERIFY(writeFile(tree + u"/plugin.json"_s, "{}"));
        QVERIFY(writeFile(tree + u"/bin/held.exe"_s, "held"));
        const std::wstring heldPath = QDir::toNativeSeparators(tree + u"/bin/held.exe"_s).toStdWString();
        HANDLE held = ::CreateFileW(heldPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        QVERIFY(held != INVALID_HANDLE_VALUE);
        const QString why = saferemove::removeTree(tree);
        QVERIFY2(!why.isEmpty(), "removal under a held file must fail");
        QVERIFY(QFileInfo::exists(tree + u"/plugin.json"_s));
        QVERIFY(QFileInfo::exists(tree + u"/bin/held.exe"_s));
        QVERIFY(QDir(dir.path()).entryList({u".winshun-remove-*"_s}, QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot).isEmpty());
        ::CloseHandle(held);
        QVERIFY2(saferemove::removeTree(tree).isEmpty(), "removal after the file was let go");
        QVERIFY(!QFileInfo::exists(tree));
    }

    // A holder an earlier removal left, with a junction inside it: the
    // sweep takes the holder and leaves the sentinel.
    void sweepHoldersKeepsSentinels()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        MadeLinks links;
        const QString outside = dir.path() + u"/outside"_s;
        QVERIFY(writeFile(outside + u"/sentinel.txt"_s, "keep me"));
        const QString holder = dir.path() + u"/plugins/.winshun-remove-00000000-0000-0000-0000-000000000000"_s;
        QVERIFY(writeFile(holder + u"/plugin.json"_s, "{}"));
        QVERIFY2(makeJunction(links << (holder + u"/linked"_s), outside), "makeJunction");
        QVERIFY(writeFile(dir.path() + u"/plugins/winshun.tools/plugin.json"_s, "{}"));
        saferemove::sweepHolders(dir.path() + u"/plugins"_s);
        QVERIFY(!QFileInfo::exists(holder));
        QVERIFY(QFileInfo::exists(dir.path() + u"/plugins/winshun.tools/plugin.json"_s));
        QCOMPARE(readFile(outside + u"/sentinel.txt"_s), QByteArray("keep me"));
        saferemove::sweepHolders(QString()); // nothing to do, no crash
        saferemove::sweepHolders(dir.path() + u"/missing"_s);
    }

    // The removed-id list itself: sync and go are not in it.
    void removedListScope()
    {
        for (const char16_t* id : ws::kRemovedOfficialPlugins)
            QVERIFY2(ws::removedOfficialPluginId(QStringView(id)), qPrintable(QString::fromUtf16(id)));
        QVERIFY(!ws::removedOfficialPluginId(u"winshun.sync"));
        QVERIFY(!ws::removedOfficialPluginId(u"winshun.go"));
        QVERIFY(!ws::removedOfficialPluginId(u"winshun.tools"));
        QVERIFY(ws::removedOfficialPluginId(u"WinShun.Web")); // folder names, case aside
    }

    // Bundled leftovers of removed plugins are not loaded; the same id
    // in the user's folder is a local install and loads; sync/go load
    // from either folder.
    void bundledRemovedPluginsAreNotLoaded()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString user = dir.path() + u"/user"_s;
        const QString bundled = dir.path() + u"/bundled"_s;
        for (const QString& id : {u"winshun.web"_s, u"winshun.switches"_s, u"winshun.kill"_s, u"winshun.sync"_s, u"winshun.go"_s,
                 u"winshun.tools"_s})
            QVERIFY(writeFile(bundled + u'/' + id + u"/plugin.json"_s, manifest(id)));
        QVERIFY(writeFile(user + u"/winshun.web/plugin.json"_s, manifest(u"winshun.web"_s, u"2.0.0"_s)));
        Catalog catalog(user, bundled);
        catalog.scan();
        QVERIFY(!catalog.find(u"winshun.switches"));
        QVERIFY(!catalog.find(u"winshun.kill"));
        const Entry* web = catalog.find(u"winshun.web");
        QVERIFY(web);
        QCOMPARE(web->source, Entry::Source::User); // the local install, not the bundled leftover
        QCOMPARE(web->manifest->version, u"2.0.0"_s);
        QVERIFY(catalog.find(u"winshun.sync"));
        QCOMPARE(catalog.find(u"winshun.sync")->source, Entry::Source::Bundled);
        QVERIFY(catalog.find(u"winshun.go"));
        QVERIFY(catalog.find(u"winshun.tools"));
    }

    // A staged update of a removed plugin is dropped, never applied,
    // even when the plugin is installed in the user's folder.
    void stagedRemovedPluginIsDropped()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString user = dir.path() + u"/user"_s;
        const QString staging = dir.path() + u"/staging"_s;
        QVERIFY(writeFile(user + u"/winshun.web/plugin.json"_s, manifest(u"winshun.web"_s, u"1.0.0"_s)));
        const QString stageDir = staging + u"/winshun.web/2.0.0"_s;
        QVERIFY(writeFile(stageDir + u"/plugin.json"_s, manifest(u"winshun.web"_s, u"2.0.0"_s)));
        QSettings state(dir.path() + u"/update.ini"_s, QSettings::IniFormat);
        state.setValue(u"PluginUpdates/Staged/winshun.web"_s, u"2.0.0"_s);
        state.setValue(u"PluginUpdates/StagedFrom/winshun.web"_s, u"1.0.0"_s);
        state.setValue(u"PluginUpdates/StagedDir/winshun.web"_s, stageDir);
        // Library-era stock records nothing reads, and a stage folder no
        // record names: prepare clears and sweeps both.
        state.setValue(u"PluginUpdates/Updated/winshun.web"_s, u"1.0.0"_s);
        state.setValue(u"PluginUpdates/UpdatedFrom/winshun.web"_s, u"0.9.0"_s);
        state.setValue(u"PluginUpdates/Dismissed/winshun.web"_s, u"2.0.0"_s);
        const QString orphan = staging + u"/winshun.kill/9.9.9"_s;
        QVERIFY(writeFile(orphan + u"/plugin.json"_s, manifest(u"winshun.kill"_s, u"9.9.9"_s)));
        state.sync();
        const auto applied = updates::prepare(staging, user, state, u"0.87.0"_s,
            [](const QString&) { return std::pair<bool, QStringList> {true, {}}; });
        QCOMPARE(applied.size(), 1);
        QVERIFY(applied.first().dropped);
        QVERIFY(!QFileInfo::exists(stageDir));
        QVERIFY(!state.contains(u"PluginUpdates/Staged/winshun.web"_s));
        QVERIFY(!state.contains(u"PluginUpdates/Updated/winshun.web"_s));
        QVERIFY(!state.contains(u"PluginUpdates/UpdatedFrom/winshun.web"_s));
        QVERIFY(!state.contains(u"PluginUpdates/Dismissed/winshun.web"_s));
        QVERIFY(!QFileInfo::exists(orphan));
        // The installed copy is untouched.
        QVERIFY(readFile(user + u"/winshun.web/plugin.json"_s).contains("1.0.0"));
    }

    // The settings page's enumeration: every state of a bundled residue
    // is listed, and only proven residue is deletable.
    void bundledResidueEnumerationAndRemoval()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        MadeLinks links;
        const QString bundled = dir.path() + u"/bundled"_s;
        const QString outside = dir.path() + u"/outside"_s;
        QVERIFY(writeFile(outside + u"/sentinel.txt"_s, "keep me"));
        QVERIFY(writeFile(bundled + u"/winshun.web/plugin.json"_s, manifest(u"winshun.web"_s, u"2.0.0"_s)));
        QVERIFY(writeFile(bundled + u"/winshun.web/bin/x.exe"_s, "x"));
        QVERIFY(writeFile(bundled + u"/winshun.kill/plugin.json"_s, "{broken"));
        QVERIFY(writeFile(bundled + u"/winshun.topmost/readme.txt"_s, "no manifest"));
        QVERIFY(writeFile(bundled + u"/winshun.translate/plugin.json"_s, manifest(u"someone.else"_s)));
        QVERIFY(writeFile(bundled + u"/winshun.tools/plugin.json"_s, manifest(u"winshun.tools"_s)));
        QVERIFY2(makeJunction(links << (bundled + u"/winshun.gestures"_s), outside), "makeJunction");

        const QList<legacy::BundledResidue> found = legacy::bundledResidues(bundled);
        QCOMPARE(found.size(), 5); // tools is not residue
        const auto byId = [&](const QString& id) {
            for (const legacy::BundledResidue& r : found)
                if (r.id == id)
                    return r;
            return legacy::BundledResidue {};
        };
        QVERIFY(byId(u"winshun.web"_s).deletable);
        QCOMPARE(byId(u"winshun.web"_s).version, u"2.0.0"_s);
        QVERIFY(byId(u"winshun.kill"_s).deletable); // broken manifest: the folder name is the proof
        QVERIFY(byId(u"winshun.kill"_s).state.contains(u"plugin.json"_s));
        QVERIFY(byId(u"winshun.topmost"_s).deletable);
        QVERIFY(!byId(u"winshun.translate"_s).deletable); // positively another plugin
        QVERIFY(byId(u"winshun.gestures"_s).link);
        QCOMPARE(QDir::cleanPath(byId(u"winshun.gestures"_s).linkTarget), QDir::cleanPath(outside));

        // Refusals: not in the list, escaping the folder, id mismatch.
        QVERIFY(!legacy::removeBundledResidue(bundled, u"winshun.tools"_s).isEmpty());
        QVERIFY(QFileInfo::exists(bundled + u"/winshun.tools/plugin.json"_s));
        QVERIFY(!legacy::removeBundledResidue(bundled, u"../winshun.web"_s).isEmpty());
        QVERIFY(!legacy::removeBundledResidue(bundled, u"winshun.translate"_s).isEmpty());
        QVERIFY(QFileInfo::exists(bundled + u"/winshun.translate/plugin.json"_s));

        QVERIFY2(legacy::removeBundledResidue(bundled, u"winshun.web"_s).isEmpty(), "remove web residue");
        QVERIFY(!QFileInfo::exists(bundled + u"/winshun.web"_s));
        QVERIFY2(legacy::removeBundledResidue(bundled, u"winshun.gestures"_s).isEmpty(), "remove link residue");
        QVERIFY(!QFileInfo::exists(bundled + u"/winshun.gestures"_s));
        QCOMPARE(readFile(outside + u"/sentinel.txt"_s), QByteArray("keep me"));
        QVERIFY(legacy::removeBundledResidue(bundled, u"winshun.web"_s).isEmpty()); // already gone
    }

    // The shadowed user copy and the old ws/MCP programs.
    void shadowedCopyAndLegacyFiles()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        MadeLinks links;
        const QString user = dir.path() + u"/user"_s;
        const QString outside = dir.path() + u"/outside"_s;
        QVERIFY(writeFile(outside + u"/sentinel.txt"_s, "keep me"));
        QVERIFY(writeFile(user + u"/winshun.capture/plugin.json"_s, manifest(u"winshun.capture"_s, u"1.0.0"_s)));
        QVERIFY2(makeJunction(links << (user + u"/winshun.capture/linked"_s), outside), "makeJunction");
        const legacy::ShadowedCopy shadow = legacy::shadowedUserCopy(user, u"winshun.capture"_s);
        QVERIFY(shadow.present);
        QCOMPARE(shadow.version, u"1.0.0"_s);
        QVERIFY(!legacy::shadowedUserCopy(user, u"winshun.tools"_s).present);
        QVERIFY2(legacy::removeShadowedUserCopy(user, u"winshun.capture"_s).isEmpty(), "remove shadowed copy");
        QVERIFY(!QFileInfo::exists(user + u"/winshun.capture"_s));
        QCOMPARE(readFile(outside + u"/sentinel.txt"_s), QByteArray("keep me"));
        QVERIFY(!legacy::removeShadowedUserCopy(user, u"../x"_s).isEmpty());

        const QString app = dir.path() + u"/app"_s;
        QVERIFY(writeFile(app + u"/bin/ws.exe"_s, ""));
        QVERIFY(writeFile(app + u"/WinShunMcp.exe"_s, ""));
        QVERIFY(writeFile(app + u"/WinShun.exe"_s, ""));
        const QList<legacy::LegacyFile> files = legacy::legacyFiles(app);
        QCOMPARE(files.size(), 2);
        QVERIFY(!legacy::removeLegacyFile(app, app + u"/WinShun.exe"_s).isEmpty());
        QVERIFY(QFileInfo::exists(app + u"/WinShun.exe"_s));
        QVERIFY2(legacy::removeLegacyFile(app, files.first().path).isEmpty(), "remove ws.exe");
        QVERIFY(!QFileInfo::exists(app + u"/bin/ws.exe"_s));
        QVERIFY2(legacy::removeLegacyFile(app, app + u"/WinShunMcp.exe"_s).isEmpty(), "remove WinShunMcp.exe");
        QVERIFY(legacy::legacyFiles(app).isEmpty());
    }

    // The sync denylist (lean B7.4): removed features and removed
    // plugins do not travel; winshun.web's sites do.
    void travelsDenylist()
    {
        using ws::settingssync::travels;
        for (const QString& key : {u"Mcp/Enabled"_s, u"Mcp/Port"_s, u"Update/Auto"_s, u"Update/Channel"_s,
                 u"Appearance/UiStyle"_s, u"Appearance/DonateOnGleaningPage"_s,
                 u"Launcher/ExplorerTypingFrame"_s, u"Favorites/Hotkeys/One"_s, u"Taskbar/SearchBox"_s,
                 u"Plugins/GalleryOrder"_s, u"Setup/Completed"_s, u"Plugin.winshun.kill/Setting/x"_s,
                 u"Plugin.winshun.cloudbackup/Setting/repo"_s, u"Plugin.winshun.switches/Setting/x"_s,
                 u"Plugin.winshun.translate/Setting/key"_s, u"Clipboard/ExcludedApps"_s})
            QVERIFY2(!travels(key), qPrintable(key));
        // The carve-out: web's own settings travel, its switch does not.
        QVERIFY(travels(u"Plugin.winshun.web/Setting/sites"_s));
        QVERIFY(!travels(u"Plugin.winshun.web/Enabled"_s));
        QVERIFY(!travels(u"Plugin.winshun.web/Confirmed"_s));
        // Kept plugins and ordinary settings still travel.
        QVERIFY(travels(u"Plugin.winshun.capture/Setting/keyword"_s));
        QVERIFY(travels(u"Plugin.winshun.sync/Setting/x"_s));
        QVERIFY(travels(u"Launcher/DoubleCtrl"_s));
        QVERIFY(travels(u"Appearance/Theme"_s));
    }

    void removingNothingIsFine()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QVERIFY(saferemove::removeTree(dir.path() + u"/missing"_s).isEmpty());
        QVERIFY(writeFile(dir.path() + u"/plain.txt"_s, "p"));
        QVERIFY(saferemove::removeTree(dir.path() + u"/plain.txt"_s).isEmpty());
        QVERIFY(!QFileInfo::exists(dir.path() + u"/plain.txt"_s));
    }
    // notifications is removed: it parses for old manifests, a toast
    // lands in the footer, and gaining it never re-asks consent -- while
    // a real new permission still does. First-enable confirmation is
    // untouched (confirmed.isEmpty triggers it on its own).
    void notificationsNeverWidens()
    {
        Manifest was, now;
        now.permissions.flags = static_cast<std::uint32_t>(Permission::Notifications);
        QVERIFY(updates::widening(was, now, {u"none"_s}, true).isEmpty());
        QVERIFY(install::unconfirmed(now, {u"none"_s}).isEmpty());
        QCOMPARE(updates::confirmedFor(now), QStringList {u"none"_s});
        now.permissions.flags |= static_cast<std::uint32_t>(Permission::Network);
        QVERIFY(!updates::widening(was, now, {u"none"_s}, true).isEmpty());
        QCOMPARE(install::unconfirmed(now, {u"none"_s}), QStringList {u"network"_s});
        QCOMPARE(updates::confirmedFor(now), QStringList {u"network"_s});
    }

    // The PATH text helpers UninstallCleanup still uses to take WinShun's
    // own entry back out (the ws command line is gone; this is its tail).
    // Pure text: quoted ';' stays in its entry, exact-entry removal takes
    // only the spelling WinShun wrote.
    void commandLinePathText()
    {
        using namespace ws::cli;
        const QString path = uR"(C:\Windows;"C:\a;b\bin";%JAVA_HOME%\bin;)"_s;
        QCOMPARE(splitPath(path).join(u';'), path);
        QCOMPARE(splitPath(path).size(), 4);
        QVERIFY(hasExactEntry(path, uR"("C:\a;b\bin")"_s));
        QVERIFY(!hasExactEntry(path, uR"(C:\a;b\bin)"_s));
        QCOMPARE(withoutExactEntry(path, uR"("C:\a;b\bin")"_s), uR"(C:\Windows;%JAVA_HOME%\bin;)"_s);
        QCOMPARE(withoutExactEntry(path, uR"(C:\elsewhere)"_s), path);
        QCOMPARE(withEntry(uR"(C:\Windows)"_s, uR"(C:\WinShun\bin)"_s), uR"(C:\Windows;C:\WinShun\bin)"_s);
        QCOMPARE(withEntry(uR"(C:\WinShun\bin)"_s, uR"(C:\WinShun\bin)"_s), uR"(C:\WinShun\bin)"_s);
        QCOMPARE(entryOf(uR"(C:\a;b)"_s), uR"("C:\a;b")"_s);
    }
};

QTEST_MAIN(TestLegacyResidue)
#include "tst_legacyresidue.moc"
