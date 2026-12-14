// The screenshot's settings, [Capture] of WinShun.ini up to 0.16, moved to
// the plugin's capture.ini (GitHub #138, src/app/MovedPlugins). The plugins
// that went to the library are not fetched in this branch: those cases went
// with the installer (2026-12-14).

#include "MovedPlugins.h"

#include "Catalog.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QtTest>

#include <memory>

using namespace Qt::StringLiterals;

class MovedPluginsTest : public QObject {
    Q_OBJECT

private slots:
    void captureSettingsMove()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString ini = dir.filePath(u"WinShun.ini"_s);
        const QString dataRoot = dir.filePath(u"plugins"_s);
        const QString captureIni = dataRoot + u"/winshun.capture.data/capture.ini"_s;
        {
            QSettings s(ini, QSettings::IniFormat);
            s.setValue(u"Capture/Enabled"_s, true);
            s.setValue(u"Capture/Hotkey"_s, u"Ctrl+Alt+A"_s);
            s.setValue(u"Capture/PrintScreen"_s, true);
            s.setValue(u"Capture/PrintScreenBefore"_s, u"absent"_s);
            s.setValue(u"Capture/ToolbarHidden"_s, u"pin,redo"_s);
            s.setValue(u"Capture/Keyword"_s, u"sc"_s);
            s.setValue(u"Launcher/Hotkey"_s, u"Alt+Space"_s);
        }
        QVERIFY(ws::moved::moveCaptureSettings(ini, dataRoot));
        {
            QSettings moved(captureIni, QSettings::IniFormat);
            QCOMPARE(moved.value(u"Capture/Hotkey"_s).toString(), u"Ctrl+Alt+A"_s);
            QCOMPARE(moved.value(u"Capture/PrintScreen"_s).toBool(), true);
            QCOMPARE(moved.value(u"Capture/PrintScreenBefore"_s).toString(), u"absent"_s); // the plugin gives PrtScn back
            QCOMPARE(moved.value(u"Capture/ToolbarHidden"_s).toString(), u"pin,redo"_s);
            QVERIFY(!moved.contains(u"Capture/Enabled"_s)); // the plugin's switch is [Plugin.winshun.capture]
            QVERIFY(!moved.contains(u"Capture/Keyword"_s)); // Win顺's
        }
        {
            QSettings left(ini, QSettings::IniFormat);
            QCOMPARE(left.value(u"Capture/Keyword"_s).toString(), u"sc"_s);
            QVERIFY(!left.contains(u"Capture/Enabled"_s));
            QVERIFY(!left.contains(u"Capture/Hotkey"_s));
            QCOMPARE(left.value(u"Capture/PrintScreenBefore"_s).toString(), u"absent"_s);
            QCOMPARE(left.value(u"Plugin.winshun.capture/Enabled"_s).toBool(), true);
            QCOMPARE(left.value(u"Plugin.winshun.capture/Confirmed"_s).toStringList(), ws::moved::capturePermissions());
            QCOMPARE(left.value(u"Launcher/Hotkey"_s).toString(), u"Alt+Space"_s);
        }
        // Moved: not again.
        QVERIFY(!ws::moved::moveCaptureSettings(ini, dataRoot));

        // A capture.ini there already (the plugin installed by hand first) is kept as it is.
        {
            QSettings s(ini, QSettings::IniFormat);
            s.setValue(u"Capture/Enabled"_s, true);
            s.setValue(u"Capture/Hotkey"_s, u"Ctrl+Alt+Q"_s);
        }
        QVERIFY(ws::moved::moveCaptureSettings(ini, dataRoot));
        QCOMPARE(QSettings(captureIni, QSettings::IniFormat).value(u"Capture/Hotkey"_s).toString(), u"Ctrl+Alt+A"_s);
        QVERIFY(!QSettings(ini, QSettings::IniFormat).contains(u"Capture/Hotkey"_s));
    }

    void captureOffIsLeftAlone()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString ini = dir.filePath(u"WinShun.ini"_s);
        {
            QSettings s(ini, QSettings::IniFormat);
            s.setValue(u"Capture/Enabled"_s, false);
            s.setValue(u"Capture/Hotkey"_s, u"Ctrl+Alt+A"_s);
        }
        QVERIFY(!ws::moved::moveCaptureSettings(ini, dir.filePath(u"plugins"_s)));
        QVERIFY(!QFile::exists(dir.filePath(u"plugins/winshun.capture.data/capture.ini"_s)));
        QCOMPARE(QSettings(ini, QSettings::IniFormat).value(u"Capture/Hotkey"_s).toString(), u"Ctrl+Alt+A"_s);
    }

    // The old built-in switch moves over with the permissions it had. A
    // later version asking for more does not wait for a yes: it is Win顺's
    // own (officialPluginId), trusted as it comes. Exercised with the
    // persisted migration, the current production manifest and the
    // catalog's actual consent gate.
    void captureMigrationKeepsItOn()
    {
        const QStringList original {u"ui"_s, u"clipboard:read"_s, u"clipboard:write"_s,
            u"files:write"_s, u"winshun:open"_s};
        QCOMPARE(ws::moved::capturePermissions(), original);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString ini = dir.filePath(u"WinShun.ini"_s);
        const QString userDir = dir.filePath(u"plugins"_s);
        {
            QSettings settings(ini, QSettings::IniFormat);
            settings.setValue(u"Capture/Enabled"_s, true);
        }
        QVERIFY(ws::moved::moveCaptureSettings(ini, userDir));
        const QStringList confirmed = QSettings(ini, QSettings::IniFormat)
                                          .value(u"Plugin.winshun.capture/Confirmed"_s).toStringList();
        QCOMPARE(confirmed, original);
        const QString folder = userDir + u"/winshun.capture"_s;
        QVERIFY(QDir().mkpath(folder));
        QVERIFY(QFile::copy(QStringLiteral(WINSHUN_SOURCE_DIR) + u"/src/capture-plugin/package/plugin.json"_s,
            folder + u"/plugin.json"_s));
        ws::plugin::Catalog catalog(userDir, {});
        catalog.scan();
        const auto* entry = catalog.find(ws::moved::kCapture);
        QVERIFY(entry);
        QVERIFY2(entry->usable(), qPrintable(entry->error));
        QVERIFY(entry->manifest->permissions.has(ws::plugin::Permission::Processes));
        QVERIFY(entry->manifest->permissions.has(ws::plugin::Permission::Elevated)); // GitHub #517
        catalog.setConfirmed({{ws::moved::kCapture.toString(), confirmed}});
        catalog.setEnabled(ws::moved::kCapture.toString(), true);
        QVERIFY(catalog.switchedOn(ws::moved::kCapture));
        QVERIFY(catalog.enabled(ws::moved::kCapture));
        QVERIFY(catalog.awaitingConsent(ws::moved::kCapture).isEmpty());
        QCOMPARE(catalog.match(u"cap x"_s).size(), 1u);

        // Another start must not change what was confirmed during migration.
        QVERIFY(!ws::moved::moveCaptureSettings(ini, userDir));
        QCOMPARE(QSettings(ini, QSettings::IniFormat).value(u"Plugin.winshun.capture/Confirmed"_s).toStringList(), original);
    }

    void failedCopyKeepsOldSettings()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString ini = dir.filePath(u"WinShun.ini"_s);
        {
            QSettings settings(ini, QSettings::IniFormat);
            settings.setValue(u"Capture/Enabled"_s, true);
            settings.setValue(u"Capture/Hotkey"_s, u"Ctrl+Alt+A"_s);
        }
        QFile obstruction(dir.filePath(u"plugins"_s));
        QVERIFY(obstruction.open(QIODevice::WriteOnly));
        obstruction.close(); // a file where the destination directory would be
        QVERIFY(!ws::moved::moveCaptureSettings(ini, obstruction.fileName()));
        QSettings original(ini, QSettings::IniFormat);
        QCOMPARE(original.value(u"Capture/Enabled"_s).toBool(), true);
        QCOMPARE(original.value(u"Capture/Hotkey"_s).toString(), u"Ctrl+Alt+A"_s);
        QVERIFY(!original.contains(u"Plugin.winshun.capture/Enabled"_s));
    }

};

QTEST_GUILESS_MAIN(MovedPluginsTest)
#include "tst_movedplugins.moc"
