#include "ArchivePreviewProbe.h"

#include "ArchiveRows.h"
#include "FilePreview.h"
#include "WindowFrame.h"

#include <QBuffer>
#include <QCoreApplication>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QGuiApplication>
#include <QImage>
#include <QMouseEvent>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QScreen>
#include <QTemporaryDir>
#include <QTimer>
#include <miniz.h>

#include <memory>

using namespace Qt::StringLiterals;

namespace ws::preview {
namespace {

void wait(int ms)
{
    QEventLoop loop;
    QTimer::singleShot(ms, &loop, &QEventLoop::quit);
    loop.exec();
}

QQuickItem* named(QQuickItem* root, QStringView name)
{
    if (!root)
        return nullptr;
    if (root->objectName() == name)
        return root;
    for (auto* child : root->childItems()) {
        if (auto* found = named(child, name))
            return found;
    }
    return nullptr;
}

// A zip of `names`, each with that many bytes (zeros: they pack to nothing).
bool writeZip(const QString& path, const QList<QPair<QString, int>>& names)
{
    mz_zip_archive zip {};
    if (!mz_zip_writer_init_heap(&zip, 0, 0))
        return false;
    bool ok = true;
    for (const auto& [name, size] : names) {
        const QByteArray utf8 = name.toUtf8();
        const QByteArray data(size, '\0');
        ok = ok && mz_zip_writer_add_mem(&zip, utf8.constData(), data.constData(), static_cast<size_t>(data.size()), MZ_BEST_SPEED);
    }
    void* bytes = nullptr;
    size_t size = 0;
    ok = ok && mz_zip_writer_finalize_heap_archive(&zip, &bytes, &size);
    if (ok) {
        QFile out(path);
        ok = out.open(QIODevice::WriteOnly) && out.write(static_cast<const char*>(bytes), static_cast<qint64>(size)) == static_cast<qint64>(size);
    }
    mz_free(bytes);
    mz_zip_writer_end(&zip);
    return ok;
}

bool writeZipData(const QString& path, const QList<QPair<QString, QByteArray>>& names)
{
    mz_zip_archive zip {};
    if (!mz_zip_writer_init_heap(&zip, 0, 0))
        return false;
    bool ok = true;
    for (const auto& [name, data] : names) {
        const QByteArray utf8 = name.toUtf8();
        ok = ok && mz_zip_writer_add_mem(&zip, utf8.constData(), data.constData(), static_cast<size_t>(data.size()), MZ_BEST_SPEED);
    }
    void* bytes = nullptr;
    size_t size = 0;
    ok = ok && mz_zip_writer_finalize_heap_archive(&zip, &bytes, &size);
    if (ok) {
        QFile out(path);
        ok = out.open(QIODevice::WriteOnly) && out.write(static_cast<const char*>(bytes), static_cast<qint64>(size)) == static_cast<qint64>(size);
    }
    mz_free(bytes);
    mz_zip_writer_end(&zip);
    return ok;
}

// A tar holding a.txt and one file whose name alone is past the reader's
// 64 KiB path limit (a GNU longname entry; a zip cannot hold such a name,
// its length field is 16 bits).
bool writeTarLongName(const QString& path)
{
    QByteArray tar;
    const auto entry = [&tar](const QByteArray& name, char type, const QByteArray& data) {
        QByteArray header(512, '\0');
        const auto put = [&header](qsizetype at, const QByteArray& text) {
            header.replace(at, text.size(), text);
        };
        put(0, name.left(100));
        put(100, QByteArrayLiteral("0000644\0"));
        put(108, QByteArrayLiteral("0000000\0"));
        put(116, QByteArrayLiteral("0000000\0"));
        put(124, QByteArray::number(data.size(), 8).rightJustified(11, '0') + '\0');
        put(136, QByteArrayLiteral("00000000000\0"));
        put(148, QByteArrayLiteral("        "));
        header[156] = type;
        put(257, QByteArrayLiteral("ustar\0") + QByteArrayLiteral("00"));
        int sum = 0;
        for (const char c : header)
            sum += static_cast<unsigned char>(c);
        put(148, QByteArray::number(sum, 8).rightJustified(6, '0') + QByteArrayLiteral("\0 "));
        tar += header;
        tar += data;
        tar += QByteArray((512 - data.size() % 512) % 512, '\0');
    };
    entry(QByteArrayLiteral("a.txt"), '0', QByteArrayLiteral("hi\n"));
    const QByteArray deep = QByteArray(66'000, 'a') + QByteArrayLiteral(".txt");
    entry(QByteArrayLiteral("././@LongLink"), 'L', deep + '\0');
    entry(deep, '0', QByteArrayLiteral("deep\n"));
    tar += QByteArray(1024, '\0');
    QFile out(path);
    return out.open(QIODevice::WriteOnly) && out.write(tar) == tar.size();
}
} // namespace

bool checkArchivePreview(QQmlEngine* engine, const QDir& output, const QString& fixtures, bool narrow)
{
    // Windows come up in the middle of the screen: never on the user's.
    if (QGuiApplication::platformName() != u"offscreen")
        return false;
    bool passed = true;
    const auto check = [&](bool okay, const QString& what) {
        passed &= okay;
        qInfo().noquote() << (okay ? u"ok: "_s : u"FAILED: "_s) + what;
    };
    QTemporaryDir temp;
    const QString zips = temp.filePath(u"archives"_s);
    QDir().mkpath(zips);

    // A project's folder: one folder at the top, as most are packed.
    const QString project = zips + u"/WinShun 资料.zip"_s;
    QList<QPair<QString, int>> names {
        {u"WinShun 资料/README.md"_s, 3'400},
        {u"WinShun 资料/合同/2026 年度采购合同.docx"_s, 123'000},
        {u"WinShun 资料/合同/附件/报价单.xlsx"_s, 48'000},
        {u"WinShun 资料/合同/附件/付款计划.pdf"_s, 1'200'000},
        {u"WinShun 资料/会议纪要/2026-03-14 周会.md"_s, 2'100},
        {u"WinShun 资料/会议纪要/2026-03-21 周会.md"_s, 2'300},
        {u"WinShun 资料/a-very-long-file-name-that-does-not-fit-in-a-narrow-preview-window-at-all-and-goes-on.txt"_s, 90},
        {u"WinShun 资料/空文件.txt"_s, 0},
    };
    for (int i = 1; i <= 24; ++i)
        names.append({u"WinShun 资料/截图/屏幕截图 %1.png"_s.arg(i, 3, 10, QLatin1Char('0')), 80'000 + i * 3'111});
    check(writeZip(project, names), u"made the project zip"_s);
    const QString many = zips + u"/批量导出.zip"_s;
    QList<QPair<QString, int>> lots;
    for (int i = 0; i < 6200; ++i)
        lots.append({u"导出/第 %1 批/记录 %2.csv"_s.arg(i / 100 + 1).arg(i + 1), 100 + i});
    check(writeZip(many, lots), u"made the zip of many files"_s);
    const QString empty = zips + u"/空的.zip"_s;
    check(writeZip(empty, {}), u"made the empty zip"_s);
    // One of each face a member can take, and one too large to take out.
    QImage dot(16, 16, QImage::Format_RGB32);
    dot.fill(Qt::red);
    QByteArray png;
    QBuffer pngOut(&png);
    pngOut.open(QIODevice::WriteOnly);
    dot.save(&pngOut, "PNG");
    const QString members = zips + u"/成员.zip"_s;
    check(writeZipData(members,
              {{u"01.png"_s, png},
                  {u"02.txt"_s, QByteArray("hello member\nsecond line\n")},
                  {u"03.csv"_s, QByteArray("name,score\nann,3\nbob,5\n")},
                  {u"04.docx"_s, QByteArray(400, '\0')},
                  {u"05.mp3"_s, QByteArray(400, '\0')},
                  {u"06-big.txt"_s, QByteArray(65 * 1024 * 1024, '\0')}}),
        u"made the members zip"_s);

    FilePreview look;
    look.setBuiltInOnly(true);
    look.addImageProviders(engine);
    WindowFrame frame(false);
    QQmlComponent component(engine, u"WinShun"_s, u"PreviewWindow"_s);
    std::unique_ptr<QObject> root(component.createWithInitialProperties({
        {u"preview"_s, QVariant::fromValue(&look)}, {u"frame"_s, QVariant::fromValue(&frame)}}));
    auto* window = qobject_cast<QQuickWindow*>(root.get());
    check(window, u"the preview window loads: "_s + component.errorString());
    if (!window)
        return false;
    window->create();
    frame.setWindow(window);
    frame.setResizable(true);
    look.setWindowFactory([window] { return window; });
    look.setStandalone(QGuiApplication::primaryScreen());
    if (narrow)
        look.setUserSize(QSize(360, 420)); // the narrowest an edge can be dragged to, and then some height

    const auto showFile = [&](const QString& path) {
        const QString native = QDir::toNativeSeparators(path);
        look.show({.path = native, .name = QFileInfo(path).fileName()});
        for (int i = 0; i < 400 && (look.reading() || !look.isShowing(native) || look.kind() == FilePreview::Loading); ++i)
            wait(20);
        wait(150);
        window->grabWindow(); // drawn once
    };
    const auto grab = [&](const QString& file) {
        wait(50);
        const QImage image = window->grabWindow();
        check(!image.isNull() && image.save(output.filePath(file)), u"saved "_s + file);
    };
    const auto rows = [&] { return look.archiveRows()->rowCount(); };
    const auto text = [&](QStringView object) {
        auto* item = named(window->contentItem(), object);
        return item ? item->property("text").toString() : QString();
    };

    // The project: its folder opens at first, the folders in it closed.
    showFile(project);
    check(look.kind() == FilePreview::Archive, u"a zip is shown as an archive"_s);
    // 5 folders (the top one, 合同, 附件, 会议纪要, 截图) and 32 files.
    check(look.archiveSummary().contains(u"32") && look.archiveSummary().contains(u"5"), u"it says what it holds: "_s + look.archiveSummary());
    check(look.archiveNote().isEmpty(), u"nothing else to say of a whole zip: "_s + look.archiveNote());
    const int atFirst = rows();
    check(atFirst > 5 && atFirst < 40, u"the top folder is open, the rest closed: %1 rows"_s.arg(atFirst));
    check(look.archiveRows()->index(0, 0).data(ArchiveRows::OpenRole).toBool(), u"the first row (the top folder) shows open"_s);
    grab(u"archive-project.png"_s);
    // The head says its words whole, and every row has room for its name.
    if (auto* summary = named(window->contentItem(), u"previewArchiveSummary"))
        check(!summary->property("truncated").toBool(), u"the summary is not cut: "_s + text(u"previewArchiveSummary"));
    if (auto* list = named(window->contentItem(), u"previewArchiveRows"))
        check(list->height() > 100, u"the list has room: %1 px"_s.arg(list->height()));


    // A member in the list's place: a picture by a click on its row, then
    // every other file in tree order by stepping, and the list again.
    showFile(members);
    check(look.kind() == FilePreview::Archive && look.archiveMember() == -1, u"the members zip lists first"_s);
    check(look.archiveMemberCount() == 6, u"six members to step through: %1"_s.arg(look.archiveMemberCount()));
    const auto waitMember = [&] {
        for (int i = 0; i < 400 && look.reading(); ++i)
            wait(20);
        wait(100);
        window->grabWindow();
    };
    const auto clickRow = [&](int visible) {
        QQuickItem* list = named(window->contentItem(), u"previewArchiveRows");
        QQuickItem* item = nullptr;
        if (list)
            QMetaObject::invokeMethod(list, "itemAtIndex", Q_RETURN_ARG(QQuickItem*, item), Q_ARG(int, visible));
        check(item, u"the member's row is made"_s);
        if (!item)
            return;
        const QPointF at = item->mapToScene({item->width() / 2, item->height() / 2});
        for (const auto type : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
            QMouseEvent click(type, at, window->mapToGlobal(at), Qt::LeftButton,
                type == QEvent::MouseButtonPress ? Qt::LeftButton : Qt::NoButton, {});
            QCoreApplication::sendEvent(window, &click);
        }
    };
    int pictureRow = -1;
    for (int i = 0; i < rows(); ++i) {
        if (look.archiveRows()->index(i, 0).data(ArchiveRows::MemberRole).toInt() == 0)
            pictureRow = i;
    }
    check(pictureRow >= 0, u"the picture's row names its member"_s);
    if (pictureRow >= 0)
        clickRow(pictureRow);
    waitMember();
    check(look.kind() == FilePreview::Picture && look.archiveMember() == 0,
        u"a click shows the picture member: kind %1 member %2"_s.arg(look.kind()).arg(look.archiveMember()));
    check(text(u"previewArchiveMemberCount").contains(u"1 / 6"_s),
        u"the bar says which: "_s + text(u"previewArchiveMemberCount"));
    grab(u"archive-member-picture.png"_s);
    look.stepArchiveMember(1);
    waitMember();
    check(look.kind() == FilePreview::Text && look.archiveMember() == 1 && look.lineAt(0) == u"hello member"_s,
        u"the next member is its text: "_s + look.lineAt(0));
    look.stepArchiveMember(1);
    waitMember();
    check(look.kind() == FilePreview::Table && look.archiveMember() == 2, u"the csv member is its table"_s);
    look.toggleTable();
    waitMember();
    check(look.kind() == FilePreview::Text && look.archiveMember() == 2,
        u"the csv member toggles to its text, still in the archive"_s);
    look.toggleTable();
    waitMember();
    check(look.kind() == FilePreview::Table && look.archiveMember() == 2, u"and back to its table"_s);
    grab(u"archive-member-csv.png"_s);
    look.stepArchiveMember(1);
    waitMember();
    check(look.kind() == FilePreview::Facts && look.facts().join(u' ').contains(u"暂不支持包内预览"_s),
        u"a document member is its facts, saying so: "_s + look.facts().join(u' '));
    look.stepArchiveMember(1);
    waitMember();
    check(look.kind() == FilePreview::Facts && look.facts().join(u' ').contains(u"音视频"_s),
        u"a sound member is its facts: "_s + look.facts().join(u' '));
    look.stepArchiveMember(1);
    waitMember();
    check(look.kind() == FilePreview::Facts && look.facts().join(u' ').contains(u"超过 64 MB"_s),
        u"a text member past 64 MB is its facts, saying so: "_s + look.facts().join(u' '));
    look.stepArchiveMember(1);
    waitMember();
    check(look.archiveMember() == 5, u"no step past the last member"_s);
    look.closeArchiveMember();
    wait(100);
    check(look.kind() == FilePreview::Archive && look.archiveMember() == -1, u"back to the list"_s);
    grab(u"archive-members.png"_s);

    // A folder's tree is not an archive's: its file rows open nothing.
    const QString folderPath = zips + u"/folder"_s;
    QDir().mkpath(folderPath);
    {
        QFile note(folderPath + u"/note.txt"_s);
        check(note.open(QIODevice::WriteOnly) && note.write("hi") == 2, u"made the folder's file"_s);
    }
    showFile(folderPath);
    check(look.kind() == FilePreview::Archive && look.archiveMemberCount() == 0,
        u"a folder tree has no members: %1"_s.arg(look.archiveMemberCount()));
    look.openArchiveMember(0);
    wait(100);
    check(look.kind() == FilePreview::Archive && look.archiveMember() == -1, u"a folder's file row opens nothing"_s);

    // Thousands of files: the tree is cut, and says so.
    showFile(many);
    check(look.kind() == FilePreview::Archive, u"a zip of thousands is an archive too"_s);
    // 63 folders and 6200 files make 6263 rows: 5000 are made, 1263 left out.
    check(look.archiveNote().contains(u"1263") || look.archiveNote().contains(u"1,263") || look.archiveNote().contains(u"1 263"),
        u"it says how many rows are left out: "_s + look.archiveNote());
    check(rows() < 400, u"only what fits shows at first: %1 rows"_s.arg(rows()));
    grab(u"archive-many.png"_s);
    const int before = rows();
    // A click on a closed folder opens it, one more closes it again.
    int closedFolder = -1;
    for (int i = 0; i < rows() && closedFolder < 0; ++i) {
        const QModelIndex at = look.archiveRows()->index(i, 0);
        if (at.data(ArchiveRows::FolderRole).toBool() && !at.data(ArchiveRows::OpenRole).toBool())
            closedFolder = i;
    }
    check(closedFolder >= 0, u"a closed folder is in the list"_s);
    if (closedFolder >= 0) {
        QQuickItem* list = named(window->contentItem(), u"previewArchiveRows");
        QQuickItem* item = nullptr;
        QMetaObject::invokeMethod(list, "itemAtIndex", Q_RETURN_ARG(QQuickItem*, item), Q_ARG(int, closedFolder));
        check(item, u"the closed folder's row is made"_s);
        if (item) {
            const QPointF at = item->mapToScene({item->width() / 2, item->height() / 2});
            for (const auto type : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
                QMouseEvent click(type, at, window->mapToGlobal(at), Qt::LeftButton,
                    type == QEvent::MouseButtonPress ? Qt::LeftButton : Qt::NoButton, {});
                QCoreApplication::sendEvent(window, &click);
            }
            wait(50);
            check(rows() > before, u"a click on the folder opens it: %1 -> %2 rows"_s.arg(before).arg(rows()));
            grab(u"archive-many-opened.png"_s);
            for (const auto type : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
                QMouseEvent click(type, at, window->mapToGlobal(at), Qt::LeftButton,
                    type == QEvent::MouseButtonPress ? Qt::LeftButton : Qt::NoButton, {});
                QCoreApplication::sendEvent(window, &click);
            }
            wait(50);
            check(rows() == before, u"another click closes it: %1 rows"_s.arg(rows()));
        }
    }

    // A member whose path is past the reader's limit: its row opens
    // nothing (and does not look as if it does), but stepping onto it
    // lands on its facts, which say why. Then another file shown: the
    // member identity is gone at once, not when the new face lands, so
    // the old bar cannot step the old table over the new file.
    const QString longName = zips + u"/long-name.tar"_s;
    check(writeTarLongName(longName), u"made the tar with a name past the path limit"_s);
    showFile(longName);
    check(look.kind() == FilePreview::Archive && look.archiveMemberCount() == 2,
        u"the long-name tar lists both members: %1"_s.arg(look.archiveMemberCount()));
    int longRow = -1;
    for (int i = 0; i < rows(); ++i) {
        if (look.archiveRows()->index(i, 0).data(ArchiveRows::NameRole).toString().size() > 60'000)
            longRow = i;
    }
    check(longRow >= 0 && look.archiveRows()->index(longRow, 0).data(ArchiveRows::MemberRole).toInt() == -1,
        u"the over-long row names no member to open"_s);
    look.openArchiveMember(0);
    waitMember();
    check(look.kind() == FilePreview::Text && look.archiveMember() == 0, u"the short member opens"_s);
    look.stepArchiveMember(1);
    waitMember();
    check(look.kind() == FilePreview::Facts && look.facts().join(u' ').contains(u"路径太长"_s),
        u"stepping onto the over-long member is its facts: "_s + look.facts().join(u' '));
    look.show({.path = QDir::toNativeSeparators(empty), .name = QFileInfo(empty).fileName()});
    check(look.archiveMember() == -1 && look.archiveMemberCount() == 0,
        u"another file shown: the member is gone before it loads"_s);

    // The empty one.
    showFile(empty);
    check(look.kind() == FilePreview::Message, u"an empty zip says so"_s);
    grab(u"archive-empty.png"_s);

    if (!fixtures.isEmpty()) {
        const auto fixture = [&](const QString& name) { return QDir(fixtures).filePath(name); };
        showFile(fixture(u"locked-files.7z"_s));
        check(look.kind() == FilePreview::Archive && look.archiveNote().length() > 0, u"data behind a password: names shown, and said: "_s + look.archiveNote());
        look.openArchiveMember(0);
        wait(100);
        check(look.kind() == FilePreview::Archive && look.archiveMember() == -1, u"a locked member's row opens nothing"_s);
        grab(u"archive-locked-files.png"_s);
        showFile(fixture(u"locked-names.7z"_s));
        check(look.kind() == FilePreview::Facts && look.facts().size() >= 4, u"names behind a password: the facts, with why"_s);
        grab(u"archive-locked-names.png"_s);
        showFile(fixture(u"cut-short.zip"_s));
        check(look.kind() == FilePreview::Archive && look.archiveNote().length() > 0, u"a zip cut short: what there is, and said: "_s + look.archiveNote());
        grab(u"archive-cut-short.png"_s);
        showFile(fixture(u"not-an-archive.zip"_s));
        check(look.kind() == FilePreview::Facts, u"a text called .zip: the facts"_s);
        grab(u"archive-not-an-archive.png"_s);
        showFile(fixture(u"names-gbk.zip"_s));
        check(look.kind() == FilePreview::Archive, u"an old zip with GBK names"_s);
        grab(u"archive-gbk.png"_s);
        showFile(fixture(u"files.tar.gz"_s));
        check(look.kind() == FilePreview::Archive, u"a .tar.gz"_s);
    }
    look.close();
    check(look.archiveRows()->rowCount() == 0, u"closed: the rows are let go"_s);
    root.reset();
    return passed;
}

} // namespace ws::preview
