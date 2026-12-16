// A Scoop install (core/ScoopInstall): how it is told, and which path is
// registered for it ("current", not the version folder `scoop cleanup`
// deletes). The bucket is gone (lean B9); detection stays for existing
// Scoop installs.

#include "ScoopInstall.h"
#include "TestJunction.h"

#include <QDir>
#include <QFile>
#include <QProcess>
#include <QTemporaryDir>
#include <QtTest>

using namespace Qt::StringLiterals;
using namespace ws;

namespace {

void touch(const QString& path, const QByteArray& text = "{}")
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    QVERIFY2(file.open(QIODevice::WriteOnly), qPrintable(path));
    file.write(text);
}

// A version folder as Scoop leaves it.
void makeVersion(const QString& appDir, const QString& version, bool newNames = true)
{
    touch(appDir + u'/' + version + u"/WinShun.exe"_s);
    touch(appDir + u'/' + version + (newNames ? u"/scoop-manifest.json"_s : u"/manifest.json"_s));
    touch(appDir + u'/' + version + (newNames ? u"/scoop-install.json"_s : u"/install.json"_s));
}

// `current` as Scoop makes it: a directory junction (mklink /J).
bool junction(const QString& link, const QString& target)
{
    // An earlier `current` goes as a link: removed recursively, it would
    // take what is in the version it leads to.
    if (!removeLinkOnly(link)) {
        QDir(link).removeRecursively();
        QFile::remove(link);
    }
    return makeJunction(link, target);
}

QString native(const QString& path)
{
    return QDir::toNativeSeparators(path);
}

} // namespace

class TstScoopInstall : public QObject {
    Q_OBJECT

private slots:
    void detectsBothRecordNames()
    {
        QTemporaryDir root;
        const QString apps = root.path() + u"/scoop/apps/winshun"_s;
        makeVersion(apps, u"0.18.0"_s);
        makeVersion(apps, u"0.17.0"_s, false);
        const auto install = scoop::detect(apps + u"/0.18.0"_s, u"C:/nowhere"_s);
        QVERIFY(install);
        QCOMPARE(install->name, u"winshun"_s);
        QCOMPARE(install->version, u"0.18.0"_s);
        QVERIFY(!install->global);
        QCOMPARE(install->root, native(root.path() + u"/scoop"_s));
        QCOMPARE(install->appDir(), native(apps));
        QCOMPARE(scoop::updateCommand(*install), u"scoop update winshun"_s);
        QVERIFY(scoop::detect(apps + u"/0.17.0"_s)); // manifest.json + install.json of older Scoop
    }

    void notScoop()
    {
        QTemporaryDir root;
        const QString apps = root.path() + u"/scoop/apps/winshun"_s;
        touch(apps + u"/0.18.0/WinShun.exe"_s);
        QVERIFY(!scoop::detect(apps + u"/0.18.0"_s)); // no records
        touch(apps + u"/0.18.0/scoop-install.json"_s);
        QVERIFY(!scoop::detect(apps + u"/0.18.0"_s)); // one of the two
        makeVersion(root.path() + u"/other/winshun"_s, u"0.18.0"_s);
        QVERIFY(!scoop::detect(root.path() + u"/other/winshun/0.18.0"_s)); // not under apps\
        makeVersion(apps, u"0.18.1"_s);
        QVERIFY(!scoop::detect(apps + u"/0.18.1/sub"_s)); // not the program's own folder
        QVERIFY(!scoop::detect(u"C:/Program Files/WinShun"_s));
        QVERIFY(!scoop::detect({}));
    }

    void globalInstall()
    {
        QTemporaryDir root;
        const QString apps = root.path() + u"/ProgramData/scoop/apps/winshun"_s;
        makeVersion(apps, u"0.18.0"_s);
        const auto global = scoop::detect(apps + u"/0.18.0"_s, root.path() + u"/ProgramData/scoop"_s);
        QVERIFY(global);
        QVERIFY(global->global);
        QCOMPARE(scoop::updateCommand(*global), u"scoop update winshun -g"_s);
        const auto user = scoop::detect(apps + u"/0.18.0"_s, root.path() + u"/elsewhere"_s);
        QVERIFY(user && !user->global);
    }

    void currentIsStable()
    {
        QTemporaryDir root;
        const QString apps = root.path() + u"/scoop/apps/winshun"_s;
        makeVersion(apps, u"0.18.0"_s);
        makeVersion(apps, u"0.18.1"_s);
        QVERIFY(junction(apps + u"/current"_s, apps + u"/0.18.0"_s));

        // The version folder "current" points at maps to it, files and folders alike.
        QCOMPARE(scoop::stablePath(apps + u"/0.18.0/WinShun.exe"_s), native(apps + u"/current/WinShun.exe"_s));
        QCOMPARE(scoop::stablePath(apps + u"/0.18.0"_s), native(apps + u"/current"_s));
        QCOMPARE(scoop::stablePath(apps + u"/0.18.0/bin/ws.exe"_s), native(apps + u"/current/bin/ws.exe"_s));
        QCOMPARE(scoop::stablePath(native(apps + u"/0.18.0/WinShun.exe"_s)), native(apps + u"/current/WinShun.exe"_s));
        // "current" stays; another version does not map to it.
        QCOMPARE(scoop::stablePath(apps + u"/current/WinShun.exe"_s), native(apps + u"/current/WinShun.exe"_s));
        QCOMPARE(scoop::stablePath(apps + u"/0.18.1/WinShun.exe"_s), native(apps + u"/0.18.1/WinShun.exe"_s));

        QVERIFY(scoop::sameCopy(apps + u"/0.18.0/WinShun.exe"_s, apps + u"/current/WinShun.exe"_s));
        QVERIFY(scoop::sameCopy(apps + u"/CURRENT/winshun.EXE"_s, apps + u"/0.18.0/WinShun.exe"_s));
        QVERIFY(!scoop::sameCopy(apps + u"/0.18.1/WinShun.exe"_s, apps + u"/current/WinShun.exe"_s));
        QVERIFY(!scoop::sameCopy({}, {}));

        const auto install = scoop::detect(apps + u"/current"_s);
        QVERIFY(install);
        QCOMPARE(install->version, u"0.18.0"_s); // which version "current" is

        // After `scoop update`: "current" moves on, the old version folder is another copy's no more.
        QVERIFY(junction(apps + u"/current"_s, apps + u"/0.18.1"_s));
        QCOMPARE(scoop::stablePath(apps + u"/0.18.0/WinShun.exe"_s), native(apps + u"/0.18.0/WinShun.exe"_s));
        QCOMPARE(scoop::stablePath(apps + u"/0.18.1/WinShun.exe"_s), native(apps + u"/current/WinShun.exe"_s));
        QCOMPARE(scoop::detect(apps + u"/current"_s)->version, u"0.18.1"_s);
    }

    void noCurrentOrNotScoop()
    {
        QTemporaryDir root;
        const QString apps = root.path() + u"/scoop/apps/winshun"_s;
        makeVersion(apps, u"0.18.0"_s);
        // No "current" yet (the install is under way): the path as it is.
        QCOMPARE(scoop::stablePath(apps + u"/0.18.0/WinShun.exe"_s), native(apps + u"/0.18.0/WinShun.exe"_s));
        // A "current" that is a plain folder, not a junction to this one.
        touch(apps + u"/current/WinShun.exe"_s);
        QCOMPARE(scoop::stablePath(apps + u"/0.18.0/WinShun.exe"_s), native(apps + u"/0.18.0/WinShun.exe"_s));
        // A folder named like Scoop's, without Scoop's records.
        const QString plain = root.path() + u"/tools/apps/thing"_s;
        touch(plain + u"/1.0/thing.exe"_s);
        QVERIFY(junction(plain + u"/current"_s, plain + u"/1.0"_s));
        QCOMPARE(scoop::stablePath(plain + u"/1.0/thing.exe"_s), native(plain + u"/1.0/thing.exe"_s));
        // Not under apps at all, and empty.
        QCOMPARE(scoop::stablePath(u"C:/Program Files/WinShun/WinShun.exe"_s), native(u"C:/Program Files/WinShun/WinShun.exe"_s));
        QCOMPARE(scoop::stablePath({}), QString());
    }

};

QTEST_GUILESS_MAIN(TstScoopInstall)
#include "tst_scoopinstall.moc"
