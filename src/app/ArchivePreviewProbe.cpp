#include "ArchivePreviewProbe.h"

#include "ArchiveRows.h"
#include "FilePreview.h"
#include "platform/ExplorerSelection.h"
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
#include <QScopeGuard>
#include <QScreen>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <QTimer>
#include <miniz.h>
#include <shobjidl.h>
#include <windows.h>
#include <wrl/client.h>

#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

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
// A tar whose only member's name is `nameBytes` long: past the reader's
// name budget, its list is cut with no member in it at all.
QByteArray tarLongNameBytes(qsizetype nameBytes)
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
    const QByteArray deep = QByteArray(nameBytes, 'a') + QByteArrayLiteral(".txt");
    entry(QByteArrayLiteral("././@LongLink"), 'L', deep + '\0');
    entry(deep, '0', QByteArrayLiteral("deep\n"));
    tar += QByteArray(1024, '\0');
    return tar;
}

// The smallest Word document, spreadsheet and Photoshop picture the
// readers take (as tst_archivepreview makes them), for members of those
// kinds; and a SQLite database made here, as the app can.
QByteArray zipBytes(const QList<QPair<QByteArray, QByteArray>>& parts)
{
    mz_zip_archive zip {};
    if (!mz_zip_writer_init_heap(&zip, 0, 0))
        return {};
    for (const auto& [name, bytes] : parts)
        mz_zip_writer_add_mem(&zip, name.constData(), bytes.constData(), static_cast<size_t>(bytes.size()),
            MZ_BEST_SPEED);
    void* raw = nullptr;
    size_t len = 0;
    mz_zip_writer_finalize_heap_archive(&zip, &raw, &len);
    const QByteArray out(static_cast<const char*>(raw), static_cast<qsizetype>(len));
    mz_free(raw);
    mz_zip_writer_end(&zip);
    return out;
}

QByteArray docxBytes()
{
    return zipBytes({
        {"_rels/.rels",
            "<?xml version=\"1.0\"?>"
            "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
            "<Relationship Id=\"rId1\" "
            "Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument\" "
            "Target=\"word/document.xml\"/></Relationships>"},
        {"word/document.xml",
            u"<?xml version=\"1.0\"?><w:document xmlns:w=\"urn:w\"><w:body>"
            "<w:p><w:pPr><w:outlineLvl w:val=\"0\"/></w:pPr><w:r><w:t>成员标题</w:t></w:r></w:p>"
            "<w:p><w:r><w:t>成员正文</w:t></w:r></w:p>"
            "</w:body></w:document>"_s.toUtf8()},
    });
}

QByteArray xlsxBytes()
{
    return zipBytes({
        {"_rels/.rels",
            "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
            "<Relationship Id=\"rId1\" "
            "Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument\" "
            "Target=\"xl/workbook.xml\"/></Relationships>"},
        {"xl/workbook.xml",
            u"<workbook xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\" "
            "xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\">"
            "<sheets><sheet name=\"销售\" sheetId=\"1\" r:id=\"rId1\"/></sheets></workbook>"_s.toUtf8()},
        {"xl/_rels/workbook.xml.rels",
            "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
            "<Relationship Id=\"rId1\" "
            "Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/worksheet\" "
            "Target=\"worksheets/sheet1.xml\"/></Relationships>"},
        {"xl/worksheets/sheet1.xml",
            u"<worksheet xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\"><sheetData>"
            "<row r=\"1\"><c r=\"A1\" t=\"inlineStr\"><is><t>客户</t></is></c>"
            "<c r=\"B1\" t=\"inlineStr\"><is><t>华东科技</t></is></c></row>"
            "</sheetData></worksheet>"_s.toUtf8()},
    });
}

QByteArray psdBytes()
{
    std::string psd = "8BPS";
    const auto big = [&](quint64 value, int size) {
        for (int i = size - 1; i >= 0; --i)
            psd.push_back(static_cast<char>(value >> (8 * i)));
    };
    big(1, 2);
    psd.append(6, '\0');
    big(3, 2);
    big(2, 4);
    big(2, 4);
    big(8, 2);
    big(3, 2);
    big(0, 4);
    big(0, 4);
    big(0, 4);
    big(0, 2);
    psd += std::string("\xFF\x00\x00\x00", 4);
    psd += std::string("\x00\xFF\x00\x00", 4);
    psd += std::string("\x00\x00\xFF\x00", 4);
    return QByteArray::fromStdString(psd);
}

QByteArray sqliteBytes(const QString& path)
{
    {
        QSqlDatabase db = QSqlDatabase::addDatabase(u"QSQLITE"_s, u"archive-probe"_s);
        db.setDatabaseName(path);
        if (!db.open())
            return {};
        QSqlQuery query(db);
        query.exec(u"create table t (name text, n integer)"_s);
        query.exec(u"insert into t values ('member', 3)"_s);
        db.close();
    }
    QSqlDatabase::removeDatabase(u"archive-probe"_s);
    QFile in(path);
    return in.open(QIODevice::ReadOnly) ? in.readAll() : QByteArray();
}

// A PDF of pages, each a list of lines (Helvetica, so ASCII only), with
// a cross-reference table that points right: tests/MakePdf.h's shape,
// made here, for a member of that kind. A page with no lines is blank.
QByteArray pdfBytes(const std::vector<std::vector<std::string>>& pages)
{
    std::vector<std::string> objects;
    const std::size_t pageCount = pages.size();
    std::string kids;
    for (std::size_t p = 0; p < pageCount; ++p)
        kids += std::to_string(3 + 2 * p) + " 0 R ";
    const std::size_t font = 3 + 2 * pageCount;
    objects.push_back("<< /Type /Catalog /Pages 2 0 R >>");
    objects.push_back("<< /Type /Pages /Kids [" + kids + "] /Count " + std::to_string(pageCount) + " >>");
    for (std::size_t p = 0; p < pageCount; ++p) {
        std::string content = "BT /F1 12 Tf 20 180 Td";
        for (const std::string& line : pages[p])
            content += " (" + line + ") Tj 0 -20 Td";
        content += " ET";
        objects.push_back("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 400 200] /Contents "
            + std::to_string(4 + 2 * p) + " 0 R /Resources << /Font << /F1 " + std::to_string(font)
            + " 0 R >> >> >>");
        objects.push_back("<< /Length " + std::to_string(content.size()) + " >>\nstream\n" + content + "\nendstream");
    }
    objects.push_back("<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>");
    std::string pdf = "%PDF-1.4\n";
    std::vector<std::size_t> offsets;
    for (std::size_t i = 0; i < objects.size(); ++i) {
        offsets.push_back(pdf.size());
        pdf += std::to_string(i + 1) + " 0 obj\n" + objects[i] + "\nendobj\n";
    }
    const std::size_t xref = pdf.size();
    pdf += "xref\n0 " + std::to_string(objects.size() + 1) + "\n0000000000 65535 f \n";
    for (const std::size_t o : offsets) {
        char line[24];
        std::snprintf(line, sizeof line, "%010zu 00000 n \n", o);
        pdf += line;
    }
    pdf += "trailer\n<< /Size " + std::to_string(objects.size() + 1) + " /Root 1 0 R >>\nstartxref\n"
        + std::to_string(xref) + "\n%%EOF\n";
    return QByteArray::fromStdString(pdf);
}

// A print-replica book (.azw4) holding `pdf` in whole records, so the
// PDF is one stretch of the container (as tst_contentdetails assembles
// one, from the MOBI offset table).
QByteArray azw4Bytes(const QByteArray& pdf)
{
    const auto putBe16 = [](std::string& at, std::size_t offset, std::uint16_t v) {
        at[offset] = static_cast<char>(v >> 8);
        at[offset + 1] = static_cast<char>(v);
    };
    const auto putBe32 = [](std::string& at, std::size_t offset, std::uint32_t v) {
        at[offset] = static_cast<char>(v >> 24);
        at[offset + 1] = static_cast<char>(v >> 16);
        at[offset + 2] = static_cast<char>(v >> 8);
        at[offset + 3] = static_cast<char>(v);
    };
    std::string record0(256, '\0');
    putBe16(record0, 0, 1); // no compression
    putBe16(record0, 12, 0); // no encryption
    record0.replace(16, 4, "MOBI");
    putBe32(record0, 20, 232); // header length, from the identifier
    putBe32(record0, 240, 0); // extra data flags
    const std::vector<std::string> records {
        record0, "GUIDE", std::string(pdf.constData(), static_cast<std::size_t>(pdf.size())), "NCX"};
    std::string out(78 + 8 * records.size() + 2, '\0');
    out.replace(60, 8, "BOOKMOBI");
    putBe16(out, 76, static_cast<std::uint16_t>(records.size()));
    std::size_t at = out.size();
    for (std::size_t i = 0; i < records.size(); ++i) {
        putBe32(out, 78 + 8 * i, static_cast<std::uint32_t>(at));
        at += records[i].size();
    }
    for (const std::string& record : records)
        out += record;
    return QByteArray::fromStdString(out);
}

// A system font's bytes for a member, the first .ttf/.ttc of a size the
// specimen takes; empty when there is none to take.
QByteArray systemFontBytes()
{
    const QDir fonts(qEnvironmentVariable("WINDIR") + u"/Fonts"_s);
    for (const QFileInfo& font : fonts.entryInfoList({u"*.ttf"_s, u"*.ttc"_s}, QDir::Files, QDir::Name)) {
        if (font.size() <= 0 || font.size() > 32 * 1024 * 1024)
            continue;
        QFile in(font.filePath());
        if (in.open(QIODevice::ReadOnly))
            return in.readAll();
    }
    return {};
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
    // One of each face a member can take, a sound member, a text member
    // past the whole-member cap (its head shows), a raw binary member
    // past the hex head, a kind nothing reads, a PDF and a print-replica
    // book for their pages, a PDF that is words and one that is empty
    // and one with no words (its pages' fall to text, and text's fall
    // back), and a PDF past the cap last. A system font joins them when
    // there is one of a size the specimen takes.
    QImage dot(16, 16, QImage::Format_RGB32);
    dot.fill(Qt::red);
    QByteArray png;
    QBuffer pngOut(&png);
    pngOut.open(QIODevice::WriteOnly);
    dot.save(&pngOut, "PNG");
    QByteArray bigText;
    while (bigText.size() < 65 * 1024 * 1024)
        bigText += QByteArrayLiteral("a line of the big member\n");
    QList<QPair<QString, QByteArray>> memberParts {
        {u"01.png"_s, png},
        {u"02.txt"_s, QByteArray("hello member\nsecond line\n")},
        {u"03.csv"_s, QByteArray("name,score\nann,3\nbob,5\n")},
        {u"04.docx"_s, docxBytes()},
        {u"05.xlsx"_s, xlsxBytes()},
        {u"06.eml"_s, QByteArrayLiteral("From: zhang@example.com\r\nSubject: member mail\r\n"
                                        "Content-Type: text/plain; charset=utf-8\r\n\r\nmember body\r\n")},
        {u"07.html"_s, QByteArrayLiteral("<html><head><title>Member Page</title></head>"
                                         "<body><h1>Member Heading</h1><p>member words</p></body></html>")},
        {u"08.json"_s, QByteArrayLiteral("{\"outer\": {\"inner\": [1, 2, 3]}}")},
        {u"09.psd"_s, psdBytes()},
        {u"10.db"_s, sqliteBytes(zips + u"/member.db"_s)},
    };
    const QByteArray font = systemFontBytes();
    const bool hasFont = !font.isEmpty();
    if (hasFont)
        memberParts.append({u"11.ttf"_s, font});
    memberParts.append({u"12.mp3"_s, QByteArray(400, '\0')});
    memberParts.append({u"13-big.txt"_s, bigText});
    memberParts.append({u"14.bin"_s, QByteArray(300 * 1024, '\x5a')});
    memberParts.append({u"15.zzq"_s, QByteArrayLiteral("a kind nothing reads\n")});
    memberParts.append({u"16.pdf"_s, pdfBytes({{"Member page one"}, {"Member page two"}, {"Member page three"}})});
    memberParts.append({u"17.azw4"_s, azw4Bytes(pdfBytes({{"Book page one"}, {"Book page two"}}))});
    memberParts.append({u"18-broken.pdf"_s, QByteArrayLiteral("words in a file called pdf\nsecond line\n")});
    memberParts.append({u"19-empty.pdf"_s, QByteArray()});
    memberParts.append({u"20-blank.pdf"_s, pdfBytes({{}})});
    memberParts.append({u"21-big.pdf"_s, QByteArray(65 * 1024 * 1024, '\0')});
    const int memberCount = static_cast<int>(memberParts.size());
    const QString members = zips + u"/成员.zip"_s;
    check(writeZipData(members, memberParts), u"made the members zip"_s);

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
    check(look.archiveMemberCount() == memberCount,
        u"every member to step through: %1"_s.arg(look.archiveMemberCount()));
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
    check(text(u"previewArchiveMemberCount").contains(u"1 / %1"_s.arg(memberCount)),
        u"the bar says which: "_s + text(u"previewArchiveMemberCount"));
    grab(u"archive-member-picture.png"_s);
    const auto step = [&](int member, FilePreview::Kind kind, const QString& what) {
        look.stepArchiveMember(1);
        waitMember();
        check(look.kind() == kind && look.archiveMember() == member,
            what + u": kind %1 member %2 summary %3"_s.arg(look.kind()).arg(look.archiveMember()).arg(look.summary()));
    };
    step(1, FilePreview::Text, u"the next member is its text"_s);
    check(look.lineAt(0) == u"hello member"_s, u"its first line: "_s + look.lineAt(0));
    step(2, FilePreview::Table, u"the csv member is its table"_s);
    look.toggleTable();
    waitMember();
    check(look.kind() == FilePreview::Text && look.archiveMember() == 2,
        u"the csv member toggles to its text, still in the archive"_s);
    look.toggleTable();
    waitMember();
    check(look.kind() == FilePreview::Table && look.archiveMember() == 2, u"and back to its table"_s);
    grab(u"archive-member-csv.png"_s);
    step(3, FilePreview::Text, u"the docx member is its structure"_s);
    check(look.structDocument() || look.summary().contains(u"文档结构"_s),
        u"its summary says so: "_s + look.summary());
    step(4, FilePreview::Table, u"the xlsx member is its table"_s);
    step(5, FilePreview::Text, u"the eml member is its mail"_s);
    check(look.summary().contains(u"邮件"_s), u"its summary says so: "_s + look.summary());
    step(6, FilePreview::Text, u"the html member is its structure"_s);
    check(look.summary().contains(u"网页结构"_s), u"its summary says so: "_s + look.summary());
    look.toggleSource();
    waitMember();
    check(look.kind() == FilePreview::Text && look.summary().contains(u"网页源码"_s),
        u"and its source a click away: "_s + look.summary());
    look.toggleSource();
    waitMember();
    check(look.kind() == FilePreview::Text && look.summary().contains(u"网页结构"_s),
        u"and back to its structure: "_s + look.summary());
    step(7, FilePreview::Rows, u"the json member is its tree"_s);
    look.toggleRows();
    waitMember();
    check(look.kind() == FilePreview::Text && look.archiveMember() == 7,
        u"the json member toggles to its text, still in the archive"_s);
    look.toggleRows();
    waitMember();
    check(look.kind() == FilePreview::Rows && look.archiveMember() == 7, u"and back to its tree"_s);
    step(8, FilePreview::Picture, u"the psd member is its picture"_s);
    step(9, FilePreview::Table, u"the sqlite member is its table"_s);
    int at = 9;
    if (hasFont) {
        step(++at, FilePreview::Picture, u"the font member is its specimen"_s);
        check(look.summary().contains(u"字体样张"_s), u"its summary says so: "_s + look.summary());
        if (look.fontFaces().size() > 1) {
            look.showFontFace(1);
            waitMember();
            check(look.kind() == FilePreview::Picture && look.archiveMember() == at,
                u"another face of the font member"_s);
            look.showFontFace(0);
            waitMember();
            check(look.kind() == FilePreview::Picture && look.archiveMember() == at, u"and back to its first"_s);
        }
    }
    step(++at, FilePreview::Facts, u"a sound member is its facts"_s);
    check(look.facts().join(u' ').contains(u"音视频"_s), u"saying so: "_s + look.facts().join(u' '));
    check(!look.hexAvailable(), u"and no hex button on it"_s);
    step(++at, FilePreview::Text, u"a text member past 64 MB shows its head"_s);
    check(look.summary().contains(u"前"_s), u"and says it is the head: "_s + look.summary());
    step(++at, FilePreview::Hex, u"a raw binary member is its dump at once"_s);
    check(look.hexAvailable() && look.hexMode(), u"with the way back to its facts"_s);
    check(look.summary().contains(u"前 256 KB"_s), u"and says it is the head: "_s + look.summary());
    grab(u"archive-member-hex.png"_s);
    look.toggleHex();
    waitMember();
    check(look.kind() == FilePreview::Facts && look.archiveMember() == at && look.hexAvailable()
            && !look.hexMode(),
        u"the binary member toggles to its facts, still in the archive"_s);
    look.toggleHex();
    waitMember();
    check(look.kind() == FilePreview::Hex && look.archiveMember() == at, u"and back to its dump"_s);
    step(++at, FilePreview::Facts, u"a kind nothing reads is its facts first"_s);
    check(look.hexAvailable() && !look.hexMode(), u"with the dump a click away"_s);
    look.toggleHex();
    waitMember();
    check(look.kind() == FilePreview::Hex && look.archiveMember() == at && look.hexMode(),
        u"and its dump on the click, still in the archive"_s);
    look.toggleHex();
    waitMember();
    check(look.kind() == FilePreview::Facts && look.archiveMember() == at && !look.hexMode(),
        u"and back to its facts"_s);
    const auto shown = [&](QStringView object) {
        auto* item = named(window->contentItem(), object);
        return item && item->property("visible").toBool();
    };
    step(++at, FilePreview::Pages, u"a PDF member is its pages"_s);
    check(look.paged() && !look.ebookPdf() && look.pages()->pageCount() == 3,
        u"three of them: %1"_s.arg(look.pages()->pageCount()));
    check(look.summary().contains(u"3 页"_s), u"and its summary says so: "_s + look.summary());
    check(shown(u"previewPdfText") && !look.hexAvailable(), u"its text a click away, no hex button"_s);
    grab(u"archive-member-pdf.png"_s);
    look.togglePages();
    waitMember();
    check(look.kind() == FilePreview::Text && look.archiveMember() == at && look.paged()
            && look.plain() == FilePreview::Formatted,
        u"the PDF member toggles to its text, still in the archive"_s);
    check(look.lineAt(0).contains(u"第 1 页"_s) || look.lineAt(1).contains(u"Member page one"_s),
        u"its first page's words: "_s + look.lineAt(0) + u" / "_s + look.lineAt(1));
    check(shown(u"previewPdfText"), u"and its pages a click away"_s);
    look.togglePages();
    waitMember();
    check(look.kind() == FilePreview::Pages && look.archiveMember() == at && look.pages()->pageCount() == 3,
        u"and back to its pages"_s);
    step(++at, FilePreview::Pages, u"a print-replica book member is its pages"_s);
    check(look.paged() && look.ebookPdf() && look.pages()->pageCount() == 2
            && look.summary().contains(u"2 页"_s),
        u"two of them, said so: "_s + look.summary());
    check(!shown(u"previewPdfText"), u"and no text button on it"_s);
    look.togglePages();
    waitMember();
    check(look.kind() == FilePreview::Pages && look.archiveMember() == at,
        u"asking for its text anyway changes nothing"_s);
    step(++at, FilePreview::Text, u"a PDF member that is words is its text"_s);
    check(look.paged() && look.plain() == FilePreview::HandlerFailed
            && look.plainNote().contains(u"压缩包可能改动过"_s),
        u"with why its pages could not be drawn over it: "_s + look.plainNote());
    check(shown(u"previewPdfText") && !shown(u"previewShowFormatted"),
        u"its pages a click away to try again, no handler retry under it"_s);
    look.togglePages();
    waitMember();
    check(look.kind() == FilePreview::Text && look.archiveMember() == at && look.paged(),
        u"trying its pages again falls to its text again"_s);
    step(++at, FilePreview::Facts, u"an empty PDF member is its facts"_s);
    check(look.paged() && look.facts().join(u' ').contains(u"压缩包可能改动过"_s)
            && look.summary().contains(u"没有可提取的文字"_s),
        u"both whys said: "_s + look.facts().join(u' ') + u" / "_s + look.summary());
    check(shown(u"previewPdfText"), u"and its pages a click away to try again"_s);
    look.togglePages();
    waitMember();
    check(look.kind() == FilePreview::Facts && look.archiveMember() == at && look.paged(),
        u"trying again is its facts again"_s);
    step(++at, FilePreview::Pages, u"a PDF member with no words is its pages"_s);
    look.togglePages();
    waitMember();
    check(look.kind() == FilePreview::Message && look.archiveMember() == at && look.paged()
            && look.message().contains(u"没有可以复制的文字"_s),
        u"its text is the message, its pages a click away: "_s + look.message());
    check(shown(u"previewPdfText"), u"and the button is there"_s);
    look.togglePages();
    waitMember();
    check(look.kind() == FilePreview::Pages && look.archiveMember() == at, u"and back to its pages"_s);
    step(++at, FilePreview::Facts, u"a PDF member past 64 MB is its facts"_s);
    check(!look.paged() && !look.ebookPdf() && look.facts().join(u' ').contains(u"超过 64 MB"_s),
        u"saying so, with no pages toggle: "_s + look.facts().join(u' '));
    check(!shown(u"previewPdfText"), u"and no text button on it"_s);
    check(at == memberCount - 1, u"every member was stepped to"_s);
    look.stepArchiveMember(1);
    waitMember();
    check(look.archiveMember() == memberCount - 1, u"no step past the last member"_s);
    look.stepArchiveMember(-1);
    waitMember();
    check(look.kind() == FilePreview::Pages && look.paged(), u"back a member, its pages again"_s);
    look.closeArchiveMember();
    wait(100);
    check(look.kind() == FilePreview::Archive && look.archiveMember() == -1, u"back to the list"_s);
    check(!look.hexAvailable() && !look.hexMode(), u"the member's hex button does not stay on the list"_s);
    check(!look.paged() && !look.ebookPdf() && look.pages()->pageCount() == 0 && !shown(u"previewPdfText"),
        u"nor its pages, or their button"_s);
    grab(u"archive-members.png"_s);


    // An archive inside an archive: its list in the outer list's place,
    // its members on their faces, and back -- the outer list as it was
    // left, a folder closed and the scroll place kept. The bar on the
    // inner list is the outer archive's: it steps the outer members.
    const QByteArray innerZip = zipBytes({
        {"01.png", png},
        {"02.txt", QByteArrayLiteral("hello inner\n")},
        {"03-third.zip", zipBytes({{"x.txt", QByteArrayLiteral("third\n")}})},
        {"04.pdf", pdfBytes({{"Inner page"}})},
        {"05-big.docx", QByteArray(65 * 1024 * 1024, '\0')},
        {"06.zzq", QByteArrayLiteral("a kind nothing reads\n")},
        {"07-dir/08-note.txt", QByteArrayLiteral("inner note\n")},
    });
    const QByteArray cutTar = tarLongNameBytes(17 * 1024 * 1024);
    QList<QPair<QString, QByteArray>> nestedParts {
        {u"a-folder/01-inner.zip"_s, innerZip},
        {u"a-folder/02-plain.txt"_s, QByteArrayLiteral("plain outer\n")},
        {u"a-folder/03-empty.zip"_s, zipBytes({})},
        {u"a-folder/04-fake.zip"_s, QByteArrayLiteral("words in a file called zip\n")},
        {u"a-folder/05-cut.tar"_s, cutTar},
        {u"b-folder/06-note.txt"_s, QByteArrayLiteral("outer note\n")},
    };
    for (int i = 7; i <= 36; ++i)
        nestedParts.append({u"filler/%1.txt"_s.arg(i, 2, 10, QLatin1Char('0')), QByteArrayLiteral("filler\n")});
    const int outerCount = static_cast<int>(nestedParts.size());
    const QString nested = zips + u"/nested.zip"_s;
    check(writeZipData(nested, nestedParts), u"made the nested zip"_s);
    const QString cutEmpty = zips + u"/cut-empty.tar"_s;
    {
        QFile out(cutEmpty);
        check(out.open(QIODevice::WriteOnly) && out.write(cutTar) == cutTar.size(), u"made the cut-empty tar"_s);
    }
    showFile(nested);
    check(look.kind() == FilePreview::Archive && look.archiveMember() == -1
            && look.archiveMemberCount() == outerCount,
        u"the outer list first: %1 members"_s.arg(look.archiveMemberCount()));
    const auto visibleRow = [&](const QString& name) {
        for (int i = 0; i < rows(); ++i) {
            if (look.archiveRows()->index(i, 0).data(ArchiveRows::NameRole).toString() == name)
                return i;
        }
        return -1;
    };
    const int bFolder = visibleRow(u"b-folder"_s);
    check(bFolder >= 0, u"the outer list has its second folder"_s);
    if (bFolder >= 0)
        look.toggleArchiveFolder(bFolder);
    wait(50);
    const int rowsClosed = rows();
    QQuickItem* archiveList = named(window->contentItem(), u"previewArchiveRows");
    check(archiveList, u"the archive list is there"_s);
    if (archiveList) {
        archiveList->setProperty("contentY", 150.0);
        wait(50);
        check(qAbs(archiveList->property("contentY").toDouble() - 150.0) < 2.0,
            u"the outer list scrolled: %1"_s.arg(archiveList->property("contentY").toDouble()));
    }
    look.openArchiveMember(0);
    waitMember();
    check(look.kind() == FilePreview::Archive && look.archiveMember() == 0
            && look.archiveMemberCount() == outerCount && look.archiveMemberName() == u"01-inner.zip"_s,
        u"the inner list, the bar the outer archive's: member %1 of %2, %3"_s.arg(look.archiveMember())
            .arg(look.archiveMemberCount())
            .arg(look.archiveMemberName()));
    check(look.archiveSummary().contains(u"7"_s), u"what the inner archive holds: "_s + look.archiveSummary());
    grab(u"archive-nested-list.png"_s);
    look.openArchiveMember(0);
    waitMember();
    check(look.kind() == FilePreview::Picture && look.archiveMember() == 0 && look.archiveMemberCount() == 7,
        u"an inner picture: member %1 of %2"_s.arg(look.archiveMember()).arg(look.archiveMemberCount()));
    const auto innerStep = [&](int member, FilePreview::Kind kind, const QString& what) {
        look.stepArchiveMember(1);
        waitMember();
        check(look.kind() == kind && look.archiveMember() == member && look.archiveMemberCount() == 7,
            what + u": kind %1 member %2"_s.arg(look.kind()).arg(look.archiveMember()));
    };
    innerStep(1, FilePreview::Text, u"an inner text"_s);
    check(look.lineAt(0) == u"hello inner"_s, u"its first line: "_s + look.lineAt(0));
    innerStep(2, FilePreview::Facts, u"a third level is its facts"_s);
    check(look.facts().join(u' ').contains(u"包中包中包"_s), u"saying so: "_s + look.facts().join(u' '));
    innerStep(3, FilePreview::Facts, u"an inner PDF is its facts"_s);
    check(look.facts().join(u' ').contains(u"包中包里的 PDF"_s) && !look.paged(),
        u"saying so, no pages toggle: "_s + look.facts().join(u' '));
    innerStep(4, FilePreview::Facts, u"an inner member past 64 MB is its facts"_s);
    check(look.facts().join(u' ').contains(u"超过 64 MB"_s), u"saying so: "_s + look.facts().join(u' '));
    innerStep(5, FilePreview::Facts, u"an inner kind nothing reads is its facts"_s);
    check(look.hexAvailable() && !look.hexMode(), u"with the dump a click away"_s);
    look.toggleHex();
    waitMember();
    check(look.kind() == FilePreview::Hex && look.archiveMember() == 5, u"and its dump on the click"_s);
    look.toggleHex();
    waitMember();
    check(look.kind() == FilePreview::Facts && look.archiveMember() == 5, u"and back to its facts"_s);
    look.closeArchiveMember();
    wait(100);
    check(look.kind() == FilePreview::Archive && look.archiveMember() == 0
            && look.archiveMemberCount() == outerCount,
        u"back to the inner list"_s);
    look.stepArchiveMember(-1);
    wait(100);
    check(look.kind() == FilePreview::Archive && look.archiveMember() == 0,
        u"no step past the first outer member, and the inner list is kept"_s);
    look.closeArchiveMember();
    wait(100);
    check(look.kind() == FilePreview::Archive && look.archiveMember() == -1 && rows() == rowsClosed,
        u"back to the outer list as it was left: %1 rows"_s.arg(rows()));
    const int bAgain = visibleRow(u"b-folder"_s);
    check(bAgain >= 0 && !look.archiveRows()->index(bAgain, 0).data(ArchiveRows::OpenRole).toBool(),
        u"its folder still closed"_s);
    if (archiveList)
        check(qAbs(archiveList->property("contentY").toDouble() - 150.0) < 2.0,
            u"and its scroll place given back: %1"_s.arg(archiveList->property("contentY").toDouble()));
    // From the inner list, the bar steps the outer archive's members.
    look.openArchiveMember(0);
    waitMember();
    look.stepArchiveMember(1);
    waitMember();
    check(look.kind() == FilePreview::Text && look.archiveMember() == 1
            && look.archiveMemberCount() == outerCount && look.lineAt(0) == u"plain outer"_s,
        u"stepping from the inner list lands on the next outer member"_s);
    look.closeArchiveMember();
    wait(100);
    check(look.kind() == FilePreview::Archive && look.archiveMember() == -1, u"and back to the outer list"_s);
    // An inner archive empty, fake, and cut to no rows: a message and
    // facts with no frame pushed, and an empty frame whose note says why.
    look.openArchiveMember(2);
    waitMember();
    check(look.kind() == FilePreview::Message && look.archiveMember() == 2
            && look.message().contains(u"没有文件"_s),
        u"an empty inner archive says so: "_s + look.message());
    look.closeArchiveMember();
    wait(100);
    look.openArchiveMember(3);
    waitMember();
    check(look.kind() == FilePreview::Facts && look.archiveMember() == 3
            && look.facts().join(u' ').contains(u"暂不支持包内预览"_s),
        u"a fake inner archive is its facts: "_s + look.facts().join(u' '));
    look.closeArchiveMember();
    wait(100);
    look.openArchiveMember(4);
    waitMember();
    check(look.kind() == FilePreview::Archive && look.archiveMember() == 4 && rows() == 0
            && look.archiveSummary().contains(u"0 个文件"_s) && !look.archiveNote().isEmpty(),
        u"an inner list cut to no rows is an empty frame: "_s + look.archiveSummary() + u" / "_s
            + look.archiveNote());
    look.closeArchiveMember();
    wait(100);
    check(look.kind() == FilePreview::Archive && look.archiveMember() == -1 && rows() == rowsClosed,
        u"and back from the empty frame"_s);
    grab(u"archive-nested.png"_s);
    // Another file shown from the inner list: the bar is gone at once.
    look.openArchiveMember(0);
    waitMember();
    look.show({.path = QDir::toNativeSeparators(empty), .name = QFileInfo(empty).fileName()});
    check(look.archiveMember() == -1 && look.archiveMemberCount() == 0,
        u"another file shown from the inner list: the member is gone before it loads"_s);
    showFile(empty);
    check(look.kind() == FilePreview::Message && look.archiveSummary().isEmpty() && look.archiveNote().isEmpty(),
        u"an empty outer archive: its message, nothing held or noted"_s);
    showFile(cutEmpty);
    check(look.kind() == FilePreview::Archive && look.archiveMember() == -1 && look.archiveMemberCount() == 0
            && look.archiveSummary().contains(u"0 个文件"_s) && !look.archiveNote().isEmpty(),
        u"an outer list cut to no rows: "_s + look.archiveSummary() + u" / "_s + look.archiveNote());
    // A folder's tree between nested archives, and back: no member
    // identity crosses, and its scroll place is not kept.
    const QString folderMany = zips + u"/folder-many"_s;
    QDir().mkpath(folderMany);
    for (int i = 0; i < 30; ++i) {
        QFile note(folderMany + u"/note-%1.txt"_s.arg(i, 2, 10, QLatin1Char('0')));
        if (note.open(QIODevice::WriteOnly))
            note.write("hi");
    }
    showFile(folderMany);
    check(look.kind() == FilePreview::Archive && look.archiveMember() == -1 && look.archiveMemberCount() == 0
            && look.archiveSummary().contains(u"30"_s),
        u"a folder tree holds its files: "_s + look.archiveSummary());
    look.stepArchiveMember(1);
    look.closeArchiveMember();
    wait(100);
    check(look.kind() == FilePreview::Archive && look.archiveMember() == -1,
        u"stepping and returning do nothing on a folder tree"_s);
    if (archiveList) {
        archiveList->setProperty("contentY", 100.0);
        wait(50);
    }
    showFile(nested);
    look.openArchiveMember(0);
    waitMember();
    check(look.kind() == FilePreview::Archive && look.archiveMember() == 0, u"the inner list again"_s);
    showFile(folderMany);
    check(look.kind() == FilePreview::Archive && look.archiveMember() == -1 && look.archiveMemberCount() == 0,
        u"a folder tree after the inner list: no member carried over"_s);
    if (archiveList)
        check(qAbs(archiveList->property("contentY").toDouble()) < 2.0,
            u"and its scroll place not kept: %1"_s.arg(archiveList->property("contentY").toDouble()));
    showFile(nested);
    look.openArchiveMember(0);
    waitMember();
    check(look.kind() == FilePreview::Archive && look.archiveMember() == 0
            && look.archiveMemberCount() == outerCount,
        u"and the nested archive after the folder tree"_s);
    look.closeArchiveMember();
    wait(100);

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

    // Explorer's entry, past Explorer itself: an item naming a member of
    // the archive at path opens that member in the list's place, the
    // polling follow of the same item never drags a return to the list
    // back to it, another member reloads, and a name the list cannot
    // prove unique lands on the list with why. A member of a file that
    // is not an archive kind is a message, never that file's own face.
    const QString entryZip = zips + u"/entry.zip"_s;
    check(writeZipData(entryZip,
              {{u"notes.txt"_s, QByteArrayLiteral("first notes\n")},
                  {u"notes.txt"_s, QByteArrayLiteral("second notes\n")},
                  {u"sub/unique.txt"_s, QByteArrayLiteral("unique member\n")},
                  {u"other.txt"_s, QByteArrayLiteral("another member\n")}}),
        u"made the entry zip"_s);
    const auto showEntry = [&](const QString& archive, const QString& member) {
        const QString native = QDir::toNativeSeparators(archive);
        look.show({.path = native, .name = QFileInfo(archive).fileName(), .archiveMember = member});
        waitMember();
        return FilePreview::Item {.path = native, .name = QFileInfo(archive).fileName(), .archiveMember = member};
    };
    const FilePreview::Item uniqueItem = showEntry(entryZip, u"sub\\unique.txt"_s);
    check(look.kind() == FilePreview::Text && look.archiveMember() >= 0
            && look.archiveMemberName() == u"unique.txt"_s && look.name() == u"unique.txt"_s
            && look.lineAt(0) == u"unique member"_s,
        u"an entry naming a member opens it: kind %1 member %2 line %3"_s.arg(look.kind())
            .arg(look.archiveMember())
            .arg(look.lineAt(0)));
    look.closeArchiveMember();
    wait(100);
    check(look.kind() == FilePreview::Archive && look.archiveMember() == -1
            && look.name() == u"entry.zip"_s,
        u"back to the list, its title the archive's again: "_s + look.name());
    look.follow(uniqueItem);
    wait(500);
    window->grabWindow();
    check(look.kind() == FilePreview::Archive && look.archiveMember() == -1,
        u"the same item followed does not drag the list back to the member"_s);
    look.follow(FilePreview::Item {.path = uniqueItem.path, .name = uniqueItem.name,
        .archiveMember = u"other.txt"_s});
    waitMember();
    check(look.kind() == FilePreview::Text && look.archiveMemberName() == u"other.txt"_s
            && look.lineAt(0) == u"another member"_s,
        u"another member followed reloads to it: "_s + look.lineAt(0));
    showEntry(entryZip, u"notes.txt"_s);
    check(look.kind() == FilePreview::Archive && look.archiveMember() == -1
            && (look.archiveNote().contains(u"无法唯一确定"_s) || look.archiveNote().contains(u"uniquely"_s)),
        u"a name twice over lands on the list, saying why: "_s + look.archiveNote());
    showEntry(entryZip, u"gone.txt"_s);
    check(look.kind() == FilePreview::Archive && look.archiveMember() == -1
            && (look.archiveNote().contains(u"没能在清单里找到"_s)
                || look.archiveNote().contains(u"not found in the list"_s)),
        u"a name not in the list lands on the list, saying why: "_s + look.archiveNote());
    const QString ancestor = zips + u"/ancestor.xlsx"_s;
    {
        QFile out(ancestor);
        check(out.open(QIODevice::WriteOnly) && out.write(docxBytes()) > 0, u"made the spreadsheet ancestor"_s);
    }
    showEntry(ancestor, u"sheet.txt"_s);
    check(look.kind() == FilePreview::Message
            && (look.message().contains(u"暂不支持在压缩包内预览"_s)
                || look.message().contains(u"inside an archive is not supported"_s)),
        u"a member of a non-archive ancestor is a message, not its table: "_s + look.message());
    grab(u"archive-entry.png"_s);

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
        // Explorer's entry against the fixtures: a cut list proves no
        // name unique, a locked member lands on its facts, and describe()
        // itself against the shell namespace (skipped, not failed, where
        // the namespace will not answer -- the device run is the judge).
        showEntry(fixture(u"cut-short.zip"_s), u"notes\\Read Me.TXT"_s);
        check(look.kind() == FilePreview::Archive && look.archiveMember() == -1
                && (look.archiveNote().contains(u"无法唯一确定"_s)
                    || look.archiveNote().contains(u"uniquely"_s)),
            u"a cut list opens no member by name: "_s + look.archiveNote());
        showEntry(fixture(u"locked-files.7z"_s), u"notes\\会议纪要.md"_s);
        check(look.kind() == FilePreview::Facts && look.archiveMember() >= 0
                && (look.facts().join(u' ').contains(u"加了密码"_s)
                    || look.facts().join(u' ').contains(u"password"_s)),
            u"a locked member by entry is its facts: "_s + look.facts().join(u' '));
        {
            const HRESULT com = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
            const auto comGuard = qScopeGuard([com] {
                if (SUCCEEDED(com))
                    ::CoUninitialize();
            });
            if (com == RPC_E_CHANGED_MODE) {
                qInfo() << "skip: describe() -- COM already initialised another way";
            } else {
                const QString named = zips + u"/资料 2026.zip"_s;
                check(QFile::copy(fixture(u"names-utf8.zip"_s), named), u"copied the names zip for describe"_s);
                const QString plain = zips + u"/plain.txt"_s;
                {
                    QFile out(plain);
                    out.open(QIODevice::WriteOnly);
                    out.write("plain\n");
                }
                const QString zipFolder = zips + u"/not-an-archive.zip"_s;
                QDir().mkpath(zipFolder);
                const auto describePath = [](const QString& parsing) {
                    Microsoft::WRL::ComPtr<IShellItem> item;
                    const std::wstring wide = QDir::toNativeSeparators(parsing).toStdWString();
                    if (FAILED(::SHCreateItemFromParsingName(wide.c_str(), nullptr, IID_PPV_ARGS(&item))) || !item)
                        return std::optional<explorerselection::Item>();
                    return std::optional<explorerselection::Item>(explorerselection::describe(item.Get()));
                };
                const QString nativeNamed = QDir::toNativeSeparators(named);
                for (const QString& member : {u"notes\\Read Me.TXT"_s, u"notes\\会议纪要.md"_s}) {
                    const auto described = describePath(named + u"/"_s + member);
                    if (!described) {
                        qInfo() << "skip: describe() of" << member << "-- the shell namespace would not make it";
                        continue;
                    }
                    check(QString::fromStdWString(described->path).compare(nativeNamed, Qt::CaseInsensitive) == 0
                            && described->archiveMember == member.toStdWString() && !described->folder,
                        u"describe() of a member: "_s + member + u" -> "_s
                            + QString::fromStdWString(described->archiveMember));
                }
                if (const auto described = describePath(named + u"/notes"_s)) {
                    check(QString::fromStdWString(described->path).compare(nativeNamed, Qt::CaseInsensitive) == 0
                            && described->archiveMember.empty() && !described->folder,
                        u"describe() of a folder in the archive is the archive alone"_s);
                } else {
                    qInfo() << "skip: describe() of a folder in the archive -- no shell item";
                }
                if (const auto described = describePath(plain)) {
                    check(described->archiveMember.empty() && !described->folder
                            && QString::fromStdWString(described->path)
                                   .compare(QDir::toNativeSeparators(plain), Qt::CaseInsensitive)
                                == 0,
                        u"describe() of a plain file is itself"_s);
                } else {
                    qInfo() << "skip: describe() of a plain file -- no shell item";
                }
                if (const auto described = describePath(zipFolder)) {
                    check(described->archiveMember.empty() && described->folder
                            && QString::fromStdWString(described->path)
                                   .compare(QDir::toNativeSeparators(zipFolder), Qt::CaseInsensitive)
                                == 0,
                        u"describe() of a folder named *.zip is the folder"_s);
                } else {
                    qInfo() << "skip: describe() of a folder named *.zip -- no shell item";
                }
            }
        }
    }
    look.close();
    check(look.archiveRows()->rowCount() == 0, u"closed: the rows are let go"_s);
    root.reset();
    return passed;
}

} // namespace ws::preview
