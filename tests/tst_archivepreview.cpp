// The preview of archives (GitHub #739): what the document reader lists of an
// archive (WinShunExtract.exe asked through DocExtractor, on the small
// archives of tests/fixtures/archives and on some made here), the payload it
// answers with, and the tree the preview shows of that list (ArchiveTree).
// Run on demand: ctest -R ^tst_archivepreview$

#include "ArchiveProtocol.h"
#include "ArchiveTree.h"
#include "DocExtractor.h"
#include "MakePdf.h"
#include "TestJunction.h"
#include "Win32Util.h"

#include <miniz.h>

#include <QElapsedTimer>
#include <QFile>
#include <QRandomGenerator>
#include <QTemporaryDir>
#include <QtTest>

#include <windows.h>
#include <psapi.h>
#include <tlhelp32.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>

using namespace ws;
using namespace Qt::StringLiterals;

namespace {

const QString kFixtures = QStringLiteral(WINSHUN_ARCHIVE_FIXTURES);

archiveproto::Member file(const char* path, std::uint64_t size = 1, bool locked = false, std::int64_t modified = 0)
{
    archiveproto::Member m;
    m.path = path;
    m.size = size;
    m.locked = locked;
    m.modified = modified;
    return m;
}

archiveproto::Member folder(const char* path, std::int64_t modified = 0)
{
    archiveproto::Member m;
    m.path = path;
    m.folder = true;
    m.modified = modified;
    return m;
}

// The files (not the folders) of a list, as the preview would say them.
QStringList filesOf(const DocExtractor::Listed& listed)
{
    QStringList files;
    for (const archiveproto::Member& m : listed.list.members) {
        if (!m.folder)
            files << QString::fromUtf8(m.path);
    }
    files.sort();
    return files;
}

QStringList namesOf(const archivetree::Tree& tree)
{
    QStringList names;
    for (const archivetree::Row& row : tree.rows) {
        const QString shown = row.more > 0 ? u"\u2026 %1"_s.arg(row.more) : QString::fromUtf8(row.name) + (row.folder ? u"\\"_s : QString());
        names << QString(row.depth * 2, u' ') + shown;
    }
    return names;
}

// What the reader processes this program started hold (private bytes), in MB.
double extractorPrivateMB()
{
    double total = 0;
    const win32::UniqueHandle snapshot(::CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
    PROCESSENTRY32W entry {sizeof entry};
    for (BOOL more = ::Process32FirstW(snapshot.get(), &entry); more; more = ::Process32NextW(snapshot.get(), &entry)) {
        if (entry.th32ParentProcessID != ::GetCurrentProcessId() || ::_wcsicmp(entry.szExeFile, L"WinShunExtract.exe") != 0)
            continue;
        const win32::UniqueHandle process(::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ProcessID));
        PROCESS_MEMORY_COUNTERS_EX counters {sizeof counters};
        if (process.valid() && ::GetProcessMemoryInfo(process.get(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters), sizeof counters))
            total += static_cast<double>(counters.PrivateUsage) / (1024.0 * 1024.0);
    }
    return total;
}
// A .tar.gz of one large member and a small one after it: the zero bytes would
// compress so well that one read of the compressed file holds all of it, so
// the data is a block of random bytes repeated.
void writeLargeTarGz(const QString& path, qint64 bytes)
{
    QByteArray pattern(1024, Qt::Uninitialized);
    QRandomGenerator generator(7);
    for (char& c : pattern)
        c = static_cast<char>(generator.generate() & 0xFF);
    const auto tarHeader = [](const char* name, qint64 size) {
        QByteArray header(512, '\0');
        std::memcpy(header.data(), name, std::strlen(name));
        std::memcpy(header.data() + 100, "0000644", 8);
        std::memcpy(header.data() + 108, "0000000", 8);
        std::memcpy(header.data() + 116, "0000000", 8);
        std::memcpy(header.data() + 124, QByteArray::number(size, 8).rightJustified(11, '0').constData(), 12);
        std::memcpy(header.data() + 136, "14000000000", 12);
        std::memset(header.data() + 148, ' ', 8);
        header[156] = '0';
        std::memcpy(header.data() + 257, "ustar\0" "00", 8);
        unsigned sum = 0;
        for (const char c : header)
            sum += static_cast<unsigned char>(c);
        std::memcpy(header.data() + 148, QByteArray::number(sum, 8).rightJustified(6, '0').constData(), 6);
        header[154] = '\0';
        header[155] = ' ';
        return header;
    };

    QFile out(path);
    QVERIFY2(out.open(QIODevice::WriteOnly), "cannot write the .tar.gz");
    const unsigned char gzipHeader[10] = {0x1F, 0x8B, 8, 0, 0, 0, 0, 0, 0, 0xFF};
    out.write(reinterpret_cast<const char*>(gzipHeader), sizeof gzipHeader);
    mz_stream stream {};
    QVERIFY(mz_deflateInit2(&stream, MZ_BEST_SPEED, MZ_DEFLATED, -MZ_DEFAULT_WINDOW_BITS, 9, MZ_DEFAULT_STRATEGY) == MZ_OK);
    mz_ulong crc = MZ_CRC32_INIT;
    qint64 total = 0;
    QByteArray block(1 << 20, Qt::Uninitialized);
    const auto feed = [&](const QByteArray& data, int flush) {
        crc = mz_crc32(crc, reinterpret_cast<const unsigned char*>(data.constData()), static_cast<size_t>(data.size()));
        total += data.size();
        stream.next_in = reinterpret_cast<const unsigned char*>(data.constData());
        stream.avail_in = static_cast<unsigned>(data.size());
        QByteArray compressed(1 << 20, Qt::Uninitialized);
        do {
            stream.next_out = reinterpret_cast<unsigned char*>(compressed.data());
            stream.avail_out = static_cast<unsigned>(compressed.size());
            mz_deflate(&stream, flush);
            out.write(compressed.constData(), compressed.size() - static_cast<qint64>(stream.avail_out));
        } while (stream.avail_in > 0 || stream.avail_out == 0);
    };
    for (int i = 0; i < block.size(); i += pattern.size())
        std::memcpy(block.data() + i, pattern.constData(), static_cast<size_t>(pattern.size()));
    feed(tarHeader("big.bin", bytes), MZ_NO_FLUSH);
    for (qint64 left = bytes; left > 0;) {
        const qint64 n = std::min<qint64>(left, block.size());
        feed(n == block.size() ? block : block.left(n), MZ_NO_FLUSH);
        left -= n;
    }
    feed(QByteArray((512 - bytes % 512) % 512, '\0'), MZ_NO_FLUSH);
    feed(tarHeader("after.txt", 5) + QByteArray("hello") + QByteArray(512 - 5, '\0') + QByteArray(1024, '\0'), MZ_FINISH);
    mz_deflateEnd(&stream);
    const quint32 tail[2] = {static_cast<quint32>(crc), static_cast<quint32>(total)};
    out.write(reinterpret_cast<const char*>(tail), sizeof tail);
}

// A zip of `parts` in memory (a document's own container, or the archive
// a member is read from), and one written to `path`.
QByteArray zipBytesAt(const QList<QPair<QByteArray, QByteArray>>& parts, mz_uint level)
{
    mz_zip_archive zip {};
    if (!mz_zip_writer_init_heap(&zip, 0, 0))
        return {};
    for (const auto& [name, bytes] : parts)
        mz_zip_writer_add_mem(&zip, name.constData(), bytes.constData(), static_cast<size_t>(bytes.size()), level);
    void* raw = nullptr;
    size_t len = 0;
    mz_zip_writer_finalize_heap_archive(&zip, &raw, &len);
    const QByteArray out(static_cast<const char*>(raw), static_cast<qsizetype>(len));
    mz_free(raw);
    mz_zip_writer_end(&zip);
    return out;
}

QByteArray zipBytes(const QList<QPair<QByteArray, QByteArray>>& parts)
{
    return zipBytesAt(parts, MZ_BEST_SPEED);
}

bool writeZipFile(const QString& path, const QList<QPair<QByteArray, QByteArray>>& parts)
{
    const QByteArray bytes = zipBytes(parts);
    QFile out(path);
    return !bytes.isEmpty() && out.open(QIODevice::WriteOnly) && out.write(bytes) == bytes.size();
}

// The smallest Word document and spreadsheet the readers take: the
// relationships that name the main part, and that part (as
// tst_contentdetails makes them, without styles or shared strings).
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

// A Photoshop file with nothing but its flattened picture, 2x2 raw RGB
// planes (as tst_core's makePsd, the one shape needed here).
QByteArray psdBytes()
{
    std::string psd = "8BPS";
    const auto big = [&](quint64 value, int size) {
        for (int i = size - 1; i >= 0; --i)
            psd.push_back(static_cast<char>(value >> (8 * i)));
    };
    big(1, 2); // version
    psd.append(6, '\0');
    big(3, 2); // channels
    big(2, 4); // height
    big(2, 4); // width
    big(8, 2); // depth
    big(3, 2); // RGB
    big(0, 4); // palette
    big(0, 4); // resources
    big(0, 4); // layers
    big(0, 2); // raw
    psd += std::string("\xFF\x00\x00\x00", 4); // red plane
    psd += std::string("\x00\xFF\x00\x00", 4); // green
    psd += std::string("\x00\x00\xFF\x00", 4); // blue
    return QByteArray::fromStdString(psd);
}

// A print-replica book (.azw4) holding `pdf` (as tst_contentdetails
// assembles one, from the MOBI offset table): whole records, so the PDF
// is one stretch of the container, or records with trailing data, so it
// is spliced out of them. `encryption` nonzero is a DRM book.
QByteArray azw4Bytes(const QByteArray& pdf, bool trailing, std::uint16_t encryption = 0)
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
    putBe16(record0, 12, encryption);
    record0.replace(16, 4, "MOBI");
    putBe32(record0, 20, 232); // header length, from the identifier
    putBe32(record0, 240, trailing ? 1 : 0); // extra data flags
    const std::string bytes(pdf.constData(), static_cast<std::size_t>(pdf.size()));
    std::vector<std::string> records;
    if (trailing) {
        const std::string tail("\xAA\x01", 2); // two bytes of trailing data a record
        const std::size_t split = bytes.size() - 2; // the %%EOF straddles the shares
        records = {record0, bytes.substr(0, split) + tail, bytes.substr(split) + tail, "NCX"};
    } else {
        records = {record0, "GUIDE", bytes, "NCX"};
    }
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

} // namespace

class TestArchivePreview : public QObject {
    Q_OBJECT

    std::unique_ptr<DocExtractor> m_reader;

    DocExtractor::Listed list(const QString& path, std::chrono::milliseconds budget = std::chrono::seconds(3),
        const std::function<bool()>& cancelled = {})
    {
        return m_reader->listArchive(QDir::toNativeSeparators(path).toStdWString(), budget, cancelled);
    }
    DocExtractor::Listed fixture(const QString& name) { return list(kFixtures + u'/' + name); }

private slots:
    void initTestCase()
    {
        if (!QFile::exists(QString::fromStdWString(DocExtractor::programPath())))
            QSKIP("WinShunExtract.exe is not built with this preset");
        m_reader = std::make_unique<DocExtractor>(1, DocExtractor::Priority::Normal);
    }
    void cleanupTestCase()
    {
        if (m_reader)
            m_reader->closeIdle();
    }

    // ---- the payload ---------------------------------------------------------------

    void payloadRoundTrips()
    {
        std::string body;
        archiveproto::append(body, file("a\\b.txt", 1234, true, 1'700'000'000));
        archiveproto::append(body, folder("a"));
        archiveproto::append(body, file("名字.md", 0));
        const std::string payload = archiveproto::finish(body, 3, archiveproto::Cut::Time);
        const auto list = archiveproto::parse(payload);
        QVERIFY(list);
        QCOMPARE(list->members.size(), std::size_t {3});
        QCOMPARE(list->cut, archiveproto::Cut::Time);
        QCOMPARE(list->members[0].path, std::string("a\\b.txt"));
        QCOMPARE(list->members[0].size, std::uint64_t {1234});
        QCOMPARE(list->members[0].modified, std::int64_t {1'700'000'000});
        QVERIFY(list->members[0].locked && !list->members[0].folder);
        QVERIFY(list->members[1].folder && !list->members[1].locked);
        QCOMPARE(list->members[2].path, std::string("名字.md"));
        // None at all is a list too.
        const auto none = archiveproto::parse(archiveproto::finish({}, 0, archiveproto::Cut::None));
        QVERIFY(none && none->members.empty());
    }

    // What comes from the reader is checked, whatever it says.
    void payloadRefusesWhatIsNotOurs()
    {
        std::string body;
        archiveproto::append(body, file("a.txt"));
        archiveproto::append(body, file("b.txt"));
        const std::string good = archiveproto::finish(body, 2, archiveproto::Cut::None);
        QVERIFY(archiveproto::parse(good));
        QVERIFY(!archiveproto::parse(good.substr(0, good.size() - 1))); // a path cut short
        QVERIFY(!archiveproto::parse(good.substr(0, 7))); // not even a header
        QVERIFY(!archiveproto::parse(good + "x")); // more than it says
        QVERIFY(!archiveproto::parse(archiveproto::finish(body, 3, archiveproto::Cut::None))); // fewer members than it says
        QVERIFY(!archiveproto::parse(archiveproto::finish(body, 1, archiveproto::Cut::None))); // more members than it says
        QVERIFY(!archiveproto::parse(archiveproto::finish(body, 2, static_cast<archiveproto::Cut>(9)))); // a reason there is not
        QVERIFY(!archiveproto::parse(archiveproto::finish({}, static_cast<std::uint32_t>(archiveproto::kMaxMembers + 1), archiveproto::Cut::None)));
        // A path as long as 4 GB, in a payload of a few bytes.
        std::string lie = good;
        const std::uint32_t huge = 0xFFFF'FFF0;
        std::memcpy(lie.data() + sizeof(archiveproto::Header) + offsetof(archiveproto::Record, pathBytes), &huge, sizeof huge);
        QVERIFY(!archiveproto::parse(lie));
        // A flag nothing sends.
        std::string odd = good;
        const std::uint32_t flags = 0x80;
        std::memcpy(odd.data() + sizeof(archiveproto::Header) + offsetof(archiveproto::Record, flags), &flags, sizeof flags);
        QVERIFY(!archiveproto::parse(odd));
    }

    // ---- the tree ------------------------------------------------------------------

    void treeNestsFoldersTheArchiveHasNoEntryFor()
    {
        // As names-gbk.zip lists: an entry for 合同, none for 合同\附件.
        const archivetree::Tree tree = archivetree::build(
            {folder("合同", 1'700'000'000), file("合同\\2026 年度采购合同.docx", 100), file("合同\\附件\\报价单.xlsx", 20),
                file("notes\\Read Me.TXT", 3), file("notes\\会议纪要.md", 35, false, 1'773'480'412)},
            100);
        QCOMPARE(namesOf(tree), (QStringList {u"notes\\"_s, u"  Read Me.TXT"_s, u"  会议纪要.md"_s, u"合同\\"_s, u"  附件\\"_s,
                                     u"    报价单.xlsx"_s, u"  2026 年度采购合同.docx"_s}));
        QCOMPARE(tree.files, std::uint64_t {4});
        QCOMPARE(tree.folders, std::uint64_t {3});
        QCOMPARE(tree.bytes, std::uint64_t {158});
        QCOMPARE(tree.hidden, std::size_t {0});
        // A folder says what is in it, and when its own entry says it was made.
        const archivetree::Row& contract = tree.rows[3];
        QCOMPARE(contract.name, std::string("合同"));
        QCOMPARE(contract.size, std::uint64_t {120});
        QCOMPARE(contract.items, std::uint32_t {2});
        QCOMPARE(contract.modified, std::int64_t {1'700'000'000});
        QCOMPARE(tree.rows[4].modified, std::int64_t {0}); // 附件: no entry, no time
        QCOMPARE(tree.rows[4].items, std::uint32_t {1});
        // Each row says where what is in it ends.
        QCOMPARE(tree.rows[0].end, std::uint32_t {3});
        QCOMPARE(tree.rows[1].end, std::uint32_t {2});
        QCOMPARE(tree.rows[3].end, std::uint32_t {7});
        QCOMPARE(tree.rows[4].end, std::uint32_t {6});
        QVERIFY(!tree.anyLocked);
    }

    void treeOrdersAsTheFileListDoes()
    {
        QVERIFY(archivetree::compareNames("file2", "file10") < 0);
        QVERIFY(archivetree::compareNames("file10", "file2") > 0);
        QVERIFY(archivetree::compareNames("Zebra", "apple") > 0);
        QVERIFY(archivetree::compareNames("apple", "Zebra") < 0);
        QVERIFY(archivetree::compareNames("abc", "abcd") < 0);
        QVERIFY(archivetree::compareNames("a", "") > 0);
        QVERIFY(archivetree::compareNames("img007", "img7") != 0); // never two names the same to the list
        QCOMPARE(archivetree::compareNames("x", "x"), 0);
        // Case alone still has an order, the same both ways round.
        const auto sign = [](int n) { return n < 0 ? -1 : n > 0 ? 1 : 0; };
        QVERIFY(archivetree::compareNames("A.txt", "a.txt") != 0);
        QCOMPARE(sign(archivetree::compareNames("A.txt", "a.txt")), -sign(archivetree::compareNames("a.txt", "A.txt")));
        const archivetree::Tree tree = archivetree::build({file("b10.txt"), file("B2.txt"), file("a.txt"), folder("zz"), folder("Aa"), file("b10.txt", 5)}, 100);
        QCOMPARE(namesOf(tree), (QStringList {u"Aa\\"_s, u"zz\\"_s, u"a.txt"_s, u"B2.txt"_s, u"b10.txt"_s, u"b10.txt"_s}));
        // Two of one name stay in the archive's order (a zip may hold both).
        QCOMPARE(tree.rows[4].size, std::uint64_t {1});
        QCOMPARE(tree.rows[5].size, std::uint64_t {5});
    }

    // The order Explorer has in a Chinese Windows: by pinyin, not by the bytes of the characters
    // (合同 is he-tong, 会议纪要 hui-yi-ji-yao, 截图 jie-tu; as bytes 会 comes before 合).
    void treeOrdersChineseNamesByPinyin()
    {
        wchar_t locale[LOCALE_NAME_MAX_LENGTH] {};
        ::GetUserDefaultLocaleName(locale, LOCALE_NAME_MAX_LENGTH);
        if (QString::fromWCharArray(locale) != u"zh-CN")
            QSKIP("pinyin is the order of a Chinese (China) Windows");
        const archivetree::Tree tree = archivetree::build({folder("截图"), folder("会议纪要"), folder("合同")}, 10);
        QCOMPARE(namesOf(tree), (QStringList {u"合同\\"_s, u"会议纪要\\"_s, u"截图\\"_s}));
    }

    void treeCutsRowsButCountsAll()
    {
        std::vector<archiveproto::Member> members;
        for (int i = 0; i < 10; ++i)
            members.push_back(file(QByteArray("d\\f" + QByteArray::number(i) + ".txt").constData(), 10));
        const archivetree::Tree tree = archivetree::build(members, 4);
        // d, f0, f1, f2, and a row to say that seven more are in d.
        QCOMPARE(tree.rows.size(), std::size_t {5});
        QCOMPARE(tree.hidden, std::size_t {7}); // f3 ... f9
        QCOMPARE(tree.files, std::uint64_t {10});
        QCOMPARE(tree.folders, std::uint64_t {1});
        QCOMPARE(tree.bytes, std::uint64_t {100});
        QCOMPARE(tree.rows[0].size, std::uint64_t {100}); // the folder knows all it holds
        QCOMPARE(tree.rows[0].items, std::uint32_t {10});
        QCOMPARE(tree.rows[0].end, std::uint32_t {5}); // and ends where its rows do, the one saying so too
        QCOMPARE(tree.rows[4].more, std::uint32_t {7});
        QCOMPARE(tree.rows[4].depth, std::uint32_t {1});
        QCOMPARE(tree.rows[4].end, std::uint32_t {5});
        // Nothing cut: no such row.
        const archivetree::Tree whole = archivetree::build(members, 11);
        QCOMPARE(whole.rows.size(), std::size_t {11});
        QCOMPARE(whole.hidden, std::size_t {0});
        for (const archivetree::Row& row : whole.rows)
            QCOMPARE(row.more, std::uint32_t {0});
    }

    // What is cut is the depth of the big folder, not the folders after it: the
    // archive of a project has node_modules before src, and src is wanted.
    void treeKeepsEveryTopFolderWhenCutting()
    {
        std::vector<archiveproto::Member> members;
        for (int i = 0; i < 100; ++i)
            members.push_back(file(QByteArray("node_modules\\pkg\\file" + QByteArray::number(i) + ".js").constData()));
        members.push_back(file("src\\a.cpp"));
        members.push_back(file("src\\b.cpp"));
        members.push_back(file("docs\\readme.md"));
        const archivetree::Tree tree = archivetree::build(members, 12);
        // The three folders, then one level down (docs: 1, node_modules: pkg, src: 2), then room for 5 of pkg's files.
        QCOMPARE(namesOf(tree), (QStringList {u"docs\\"_s, u"  readme.md"_s, u"node_modules\\"_s, u"  pkg\\"_s, u"    file0.js"_s, u"    file1.js"_s,
                                     u"    file2.js"_s, u"    file3.js"_s, u"    file4.js"_s, u"    \u2026 95"_s, u"src\\"_s, u"  a.cpp"_s, u"  b.cpp"_s}));
        QCOMPARE(tree.hidden, std::size_t {95});
        QCOMPARE(tree.files, std::uint64_t {103});
        QCOMPARE(tree.folders, std::uint64_t {4});
        // Each folder's end takes in the row that says so.
        QCOMPARE(tree.rows[2].end, std::uint32_t {10}); // node_modules
        QCOMPARE(tree.rows[3].end, std::uint32_t {10}); // pkg
        QCOMPARE(tree.rows[9].more, std::uint32_t {95});
    }
    void treeMarksLockedFiles()
    {
        const archivetree::Tree tree = archivetree::build({file("a.txt", 1, true), file("b.txt", 1, false)}, 10);
        QVERIFY(tree.anyLocked);
        QVERIFY(tree.rows[0].locked && !tree.rows[1].locked);
    }

    // An archive's paths are anyone's: nothing in them may make the tree fail.
    void treeSurvivesStrangePaths()
    {
        std::string deep;
        for (int i = 0; i < 5000; ++i)
            deep += "d\\";
        deep += "file.txt";
        archiveproto::Member deepFile;
        deepFile.path = deep;
        deepFile.size = 7;
        const archivetree::Tree tree = archivetree::build({deepFile, file("a\\\\b.txt"), file("\\lead.txt"), file("trail\\"), file(""), folder(""), file("..\\up.txt")}, 100000);
        QCOMPARE(tree.files, std::uint64_t {4}); // the deep one, a\b, lead, up: "trail\" is a folder, the empty ones nothing
        QVERIFY(!tree.rows.empty());
        std::uint32_t deepest = 0;
        for (const archivetree::Row& row : tree.rows)
            deepest = std::max(deepest, row.depth);
        QVERIFY(deepest <= archivetree::kMaxDepth);
        QCOMPARE(tree.bytes, std::uint64_t {7 + 1 + 1 + 1}); // every file's size, once
    }

    void treeOpensAsDeepAsFits()
    {
        // One folder holding 20 folders of 20 files: the top folder opens, the 20 stay closed.
        std::vector<archiveproto::Member> members;
        for (int i = 0; i < 20; ++i) {
            for (int j = 0; j < 20; ++j)
                members.push_back(file(QByteArray("top\\sub" + QByteArray::number(i) + "\\f" + QByteArray::number(j)).constData()));
        }
        archivetree::Tree tree = archivetree::build(members, 10000);
        QCOMPARE(archivetree::openDepth(tree, 200), std::uint32_t {1}); // 1 + 20 rows show, 421 would not
        QCOMPARE(archivetree::openDepth(tree, 1000), std::uint32_t {2}); // everything
        QCOMPARE(archivetree::openDepth(tree, 5), std::uint32_t {0}); // the top level at least
        // Many files at the top: they all show, whatever the limit.
        members.clear();
        for (int i = 0; i < 300; ++i)
            members.push_back(file(QByteArray("f" + QByteArray::number(i)).constData()));
        members.push_back(file("dir\\inside"));
        tree = archivetree::build(members, 10000);
        QCOMPARE(archivetree::openDepth(tree, 200), std::uint32_t {0});
        QCOMPARE(archivetree::openDepth(archivetree::Tree {}, 200), std::uint32_t {0});
    }

    void treeOfManyMembersIsQuick()
    {
        std::vector<archiveproto::Member> members;
        members.reserve(archiveproto::kMaxMembers);
        for (std::size_t i = 0; i < archiveproto::kMaxMembers; ++i) {
            const std::string path = "project\\module" + std::to_string(i % 40) + "\\src\\part" + std::to_string(i % 977) + "\\file" + std::to_string(i) + ".cpp";
            members.push_back(file(path.c_str(), i));
        }
        QElapsedTimer timer;
        timer.start();
        const archivetree::Tree tree = archivetree::build(members, 5000);
        const qint64 ms = timer.elapsed();
        qInfo("a tree of %zu members (%zu rows kept): %lld ms", members.size(), tree.rows.size(), ms);
        // The 5000, and the rows that say where some are left out (here every folder of a part has one).
        QVERIFY2(tree.rows.size() >= 5000 && tree.rows.size() <= 2 * 5000, qPrintable(QString::number(tree.rows.size())));
        QCOMPARE(tree.files, std::uint64_t {archiveproto::kMaxMembers});
        QVERIFY2(ms < 10000, qPrintable(QString::number(ms))); // 0.8 s here; the order is the system's (CompareStringEx)
    }

    // The shape the member and name caps do not bound: every member in 31
    // folders of its own (a unique top, then a chain of x), so the list
    // implies 32 nodes a member -- at the 200,000-member cap, 6.4 million
    // nodes in the host process. Past kMaxNodes a member is only counted:
    // the totals and the hidden count stay exact, the rows stay cut at
    // maxRows, and a locked file past the cap is still said.
    void treeCapsNodesButCountsAll()
    {
        constexpr std::size_t kMembers = 50'000; // 1.6 million implied nodes, past the cap
        std::vector<archiveproto::Member> members;
        members.reserve(kMembers);
        for (std::size_t i = 0; i < kMembers; ++i) {
            std::string path = "d" + std::to_string(100000 + i).substr(1);
            for (int depth = 0; depth < 30; ++depth)
                path += "\\x";
            path += "\\f";
            members.push_back(file(path.c_str(), 3, i + 1 == kMembers));
        }
        const archivetree::Tree tree = archivetree::build(members, 5000);
        QCOMPARE(tree.files, std::uint64_t {kMembers});
        QCOMPARE(tree.folders, std::uint64_t {kMembers * 31});
        QCOMPARE(tree.bytes, std::uint64_t {kMembers * 3});
        QVERIFY(tree.anyLocked); // the last member is far past the cap
        // The 5000 rows, the rows saying what each shown folder leaves out,
        // and one at the end for all the rest, unbuilt included.
        QVERIFY(tree.rows.size() >= 5000 && tree.rows.size() <= 2 * 5000 + 1);
        std::size_t made = 0;
        for (const archivetree::Row& row : tree.rows)
            made += row.more == 0 ? 1 : 0;
        QCOMPARE(tree.hidden, static_cast<std::size_t>(tree.files + tree.folders) - made);
        QVERIFY(tree.rows.back().more > 0);
        // A folder that got a row still says all it holds.
        QCOMPARE(tree.rows[0].name, std::string("d00000"));
        QCOMPARE(tree.rows[0].items, std::uint32_t {1});
        QCOMPARE(tree.rows[0].size, std::uint64_t {3});
    }

    // ---- what the reader lists, in the sandboxed process -----------------------------

    void listsEachKind_data()
    {
        QTest::addColumn<QString>("name");
        QTest::addColumn<QStringList>("files");
        const QStringList sample {u"notes\\Read Me.TXT"_s, u"notes\\会议纪要.md"_s, u"合同\\2026 年度采购合同.docx"_s, u"合同\\附件\\报价单.xlsx"_s};
        for (const QString& name : {u"names-utf8.zip"_s, u"names-gbk.zip"_s, u"names-utf8-unflagged.zip"_s, u"files.7z"_s, u"files.tar"_s,
                 u"files.tar.gz"_s, u"files.tar.xz"_s, u"locked-files.7z"_s})
            QTest::newRow(qPrintable(name)) << name << sample;
        QTest::newRow("rar5.rar") << u"rar5.rar"_s << QStringList {u"helloworld.txt"_s};
    }
    void listsEachKind()
    {
        QFETCH(QString, name);
        QFETCH(QStringList, files);
        const DocExtractor::Listed listed = fixture(name);
        QCOMPARE(listed.status, extractproto::Status::Ok);
        QCOMPARE(listed.list.cut, archiveproto::Cut::None);
        QCOMPARE(filesOf(listed), [&] {
            QStringList sorted = files;
            sorted.sort();
            return sorted;
        }());
        // The tree of it as the preview would show it.
        const archivetree::Tree tree = archivetree::build(listed.list.members, 100);
        QCOMPARE(tree.files, std::uint64_t {static_cast<std::uint64_t>(files.size())});
        QVERIFY(!tree.rows.empty());
    }

    void listsSizesTimesAndLocks()
    {
        DocExtractor::Listed listed = fixture(u"files.7z"_s);
        QCOMPARE(listed.status, extractproto::Status::Ok);
        const archiveproto::Member* notes = nullptr;
        for (const archiveproto::Member& m : listed.list.members) {
            if (m.path == "notes\\会议纪要.md")
                notes = &m;
        }
        QVERIFY(notes);
        QCOMPARE(notes->size, std::uint64_t {35});
        QVERIFY(std::abs(notes->modified - 1'773'480'412) <= 86'400);
        QVERIFY(!notes->locked && !notes->folder);
        // Names in the clear, data behind a password: each file says so.
        listed = fixture(u"locked-files.7z"_s);
        QCOMPARE(listed.status, extractproto::Status::Ok);
        QVERIFY(!listed.list.members.empty());
        for (const archiveproto::Member& m : listed.list.members)
            QVERIFY2(m.locked || m.folder, m.path.c_str());
        QVERIFY(archivetree::build(listed.list.members, 100).anyLocked);
    }

    // One member taken out into memory (the preview of a file inside an
    // archive): its bytes by path and index, a locked one said so, one that
    // is not there broken, one past 64 MB refused whole.
    void readsOneMemberIntoMemory()
    {
        const DocExtractor::Listed listed = fixture(u"names-utf8.zip"_s);
        QCOMPARE(listed.status, extractproto::Status::Ok);
        // The tree's file rows name their member in the list.
        const archivetree::Tree tree = archivetree::build(listed.list.members, 100);
        int fileRows = 0;
        for (const archivetree::Row& row : tree.rows) {
            if (row.folder || row.more > 0)
                continue;
            ++fileRows;
            QVERIFY(row.member < listed.list.members.size());
            QVERIFY(!listed.list.members[row.member].folder);
            QVERIFY(QString::fromUtf8(listed.list.members[row.member].path).endsWith(QString::fromUtf8(row.name)));
        }
        QCOMPARE(fileRows, 4);
        const std::wstring path = QDir::toNativeSeparators(kFixtures + u"/names-utf8.zip").toStdWString();
        std::uint32_t index = 0;
        for (std::size_t i = 0; i < listed.list.members.size(); ++i) {
            if (listed.list.members[i].path == "notes\\Read Me.TXT")
                index = static_cast<std::uint32_t>(i);
        }
        const DocExtractor::Member read = m_reader->readArchiveMember(path, "notes\\Read Me.TXT", index, 0, false, {});
        QCOMPARE(read.status, extractproto::Status::Ok);
        QCOMPARE(read.bytes.size(), static_cast<std::size_t>(listed.list.members[index].size));
        QVERIFY(!read.bytes.empty());
        // Not there any more (the archive changed under the list).
        QCOMPARE(m_reader->readArchiveMember(path, "notes\\gone.txt", 999, 0, false, {}).status,
            extractproto::Status::Broken);
        // Behind a password.
        const DocExtractor::Listed locked = fixture(u"locked-files.7z"_s);
        QCOMPARE(locked.status, extractproto::Status::Ok);
        for (std::size_t i = 0; i < locked.list.members.size(); ++i) {
            if (locked.list.members[i].folder)
                continue;
            const DocExtractor::Member shut = m_reader->readArchiveMember(
                QDir::toNativeSeparators(kFixtures + u"/locked-files.7z").toStdWString(), locked.list.members[i].path,
                static_cast<std::uint32_t>(i), 0, false, {});
            QCOMPARE(shut.status, extractproto::Status::Encrypted);
            QVERIFY(shut.bytes.empty());
            break;
        }
        // Past the cap: refused whole, nothing of it kept.
        QTemporaryDir dir;
        mz_zip_archive zip {};
        QVERIFY(mz_zip_writer_init_heap(&zip, 0, 0));
        const QByteArray zeros(static_cast<qsizetype>(extractproto::kMaxMemberBytes) + 1, '\0');
        QVERIFY(mz_zip_writer_add_mem(&zip, "big.txt", zeros.constData(), static_cast<size_t>(zeros.size()), MZ_BEST_SPEED));
        void* buffer = nullptr;
        size_t size = 0;
        QVERIFY(mz_zip_writer_finalize_heap_archive(&zip, &buffer, &size));
        QFile out(dir.filePath(u"big.zip"_s));
        QVERIFY(out.open(QIODevice::WriteOnly)
            && out.write(static_cast<const char*>(buffer), static_cast<qint64>(size)) == static_cast<qint64>(size));
        out.close();
        mz_zip_writer_end(&zip);
        std::free(buffer);
        const DocExtractor::Member big = m_reader->readArchiveMember(
            QDir::toNativeSeparators(out.fileName()).toStdWString(), "big.txt", 0, 0, false, {});
        QCOMPARE(big.status, extractproto::Status::TooLarge);
        QVERIFY(big.bytes.empty());
    }

    // A preview reads the member at its exact place: of two members of one
    // name each index gives its own bytes, and an index that does not hold
    // the named member is Broken -- never the same-named other, and never
    // the named member found elsewhere. The bytes overload (a member of an
    // archive inside an archive) is held to the same rule.
    void duplicateNamesRequireExactPosition()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath(u"dup.zip"_s);
        QVERIFY(writeZipFile(path,
            {{"notes.txt", QByteArrayLiteral("first")}, // 0
                {"notes.txt", QByteArrayLiteral("second")}, // 1
                {"other.txt", QByteArrayLiteral("other")}})); // 2
        const std::wstring native = QDir::toNativeSeparators(path).toStdWString();
        const DocExtractor::Member first = m_reader->readArchiveMember(native, "notes.txt", 0, 0, false, {});
        QCOMPARE(first.status, extractproto::Status::Ok);
        QCOMPARE(first.bytes, std::string("first"));
        const DocExtractor::Member second = m_reader->readArchiveMember(native, "notes.txt", 1, 0, false, {});
        QCOMPARE(second.status, extractproto::Status::Ok);
        QCOMPARE(second.bytes, std::string("second"));
        // Index 2 holds other.txt: no same-named substitute for notes.txt.
        QCOMPARE(m_reader->readArchiveMember(native, "notes.txt", 2, 0, false, {}).status,
            extractproto::Status::Broken);
        // Index 0 holds notes.txt: other.txt is not fetched from index 2.
        QCOMPARE(m_reader->readArchiveMember(native, "other.txt", 0, 0, false, {}).status,
            extractproto::Status::Broken);
        // The same names one level in, read from the inner archive's bytes.
        const QByteArray inner = zipBytes({{"notes.txt", QByteArrayLiteral("first")},
            {"notes.txt", QByteArrayLiteral("second")}, {"other.txt", QByteArrayLiteral("other")}});
        const QString outerPath = dir.filePath(u"outer.zip"_s);
        QVERIFY(writeZipFile(outerPath, {{"inner.zip", inner}}));
        const std::wstring outerNative = QDir::toNativeSeparators(outerPath).toStdWString();
        const auto chain = [](const char* name, std::uint32_t index) {
            DocExtractor::MemberChain made;
            made.refs[0] = {"inner.zip", 0};
            made.refs[1] = {name, index};
            made.count = 2;
            return made;
        };
        const DocExtractor::Member innerSecond
            = m_reader->readArchiveMember(outerNative, chain("notes.txt", 1), 0, false, {});
        QCOMPARE(innerSecond.status, extractproto::Status::Ok);
        QCOMPARE(innerSecond.bytes, std::string("second"));
        QCOMPARE(m_reader->readArchiveMember(outerNative, chain("notes.txt", 2), 0, false, {}).status,
            extractproto::Status::Broken);
    }

    // Every face the reader makes, of a member: the tail takes it into
    // memory there and the face reads it as it would the file -- a PDF's
    // pages kept open there on the member's bytes, drawn and searched
    // after the answer that opened them. A member past the face's cap
    // is TooLarge and large, not a format refused.
    void memberFacesInSandbox()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath(u"members.zip"_s);
        const QByteArray eml = QByteArrayLiteral(
            "From: zhang@example.com\r\n"
            "To: li@example.com\r\n"
            "Subject: member mail\r\n"
            "Date: Mon, 28 Dec 2026 10:00:00 +0800\r\n"
            "MIME-Version: 1.0\r\n"
            "Content-Type: multipart/mixed; boundary=\"MIX\"\r\n"
            "\r\n"
            "--MIX\r\n"
            "Content-Type: text/plain; charset=utf-8\r\n"
            "\r\n"
            "member body\r\n"
            "--MIX\r\n"
            "Content-Type: application/pdf; name=\"report.pdf\"\r\n"
            "Content-Disposition: attachment; filename=\"report.pdf\"\r\n"
            "Content-Transfer-Encoding: base64\r\n"
            "\r\n"
            "aGVsbG8=\r\n"
            "--MIX--\r\n");
        const QByteArray pdf = makePdf({{"Contract", "number"}, {"Second page"}, {"Contract again"}});
        QByteArray lockedPdf = makePdf({{"Secret"}});
        lockedPdf.replace("/Root 1 0 R",
            "/Root 1 0 R /ID [<00112233445566778899AABBCCDDEEFF> <00112233445566778899AABBCCDDEEFF>]"
            " /Encrypt << /Filter /Standard /V 1 /R 2 /P -4 /O <"
                + QByteArray(64, 'A') + "> /U <" + QByteArray(64, 'B') + "> >>");
        const QByteArray bookPdf = makePdf({{"Book page"}, {"Book again"}});
        QVERIFY(writeZipFile(path,
            {{"a.docx", docxBytes()}, // 0
                {"b.xlsx", xlsxBytes()}, // 1
                {"c.eml", eml}, // 2
                {"d.html", QByteArrayLiteral("<html><head><title>Member Page</title></head>"
                                             "<body><h1>Member Heading</h1><p>member words</p></body></html>")}, // 3
                {"e.json", QByteArrayLiteral("{\"outer\": {\"inner\": [1, 2, 3]}}")}, // 4
                {"f.rtf", QByteArrayLiteral("{\\rtf1\\ansi\\pard member rtf words\\par}")}, // 5
                {"g.psd", psdBytes()}, // 6
                {"h.docx", QByteArray(static_cast<qsizetype>(extractproto::kMaxMemberBytes) + 1, '\0')}, // 7
                {"i.pdf", pdf}, // 8
                {"j.azw4", azw4Bytes(bookPdf, false)}, // 9: its PDF one stretch of the member
                {"k.azw4", azw4Bytes(bookPdf, true)}, // 10: its PDF spliced out of the records
                {"l.pdf", QByteArray(static_cast<qsizetype>(extractproto::kMaxMemberBytes) + 1, '\0')}, // 11
                {"m.pdf", lockedPdf}, // 12
                {"n.pdf", QByteArrayLiteral("not a PDF at all")}, // 13
                {"o.azw4", azw4Bytes(bookPdf, false, 2)}, // 14: DRM
                {"p.azw4", azw4Bytes(QByteArrayLiteral("<html>words</html>"), false)}})); // 15: no PDF in it
        const std::wstring native = QDir::toNativeSeparators(path).toStdWString();
        const auto ref = [](const char* name, std::uint32_t index) {
            DocExtractor::MemberChain chain;
            chain.refs[0] = {name, index};
            return chain;
        };
        const auto pageRef = [](const char* name, std::uint32_t index) {
            return DocExtractor::MemberRef {name, index}; // pages take a single ref
        };
        const auto blocksHold = [](const DocExtractor::StructResult& read, const QString& word) {
            for (const structproto::Block& block : read.document.blocks) {
                if (QString::fromUtf8(block.text).contains(word))
                    return true;
            }
            return false;
        };
        // A Word document's structure, and its text alone.
        const DocExtractor::StructResult doc = m_reader->structMemberFile(native, ref("a.docx", 0), {});
        QCOMPARE(doc.status, extractproto::Status::Ok);
        QVERIFY(blocksHold(doc, u"成员标题"_s));
        const DocExtractor::Result text = m_reader->extractMemberFile(native, ref("a.docx", 0), {});
        QCOMPARE(text.status, extractproto::Status::Ok);
        QVERIFY(QString::fromUtf8(text.text.text).contains(u"成员标题"_s));
        // A spreadsheet's cells.
        const DocExtractor::TableResult table = m_reader->extractTableMemberFile(native, ref("b.xlsx", 1), {});
        QCOMPARE(table.status, extractproto::Status::Ok);
        QVERIFY(!table.workbook.sheets.empty());
        bool cell = false;
        for (const tableproto::Row& row : table.workbook.sheets.front().rows) {
            for (const tableproto::Cell& c : row.cells)
                cell = cell || QString::fromUtf8(c.text) == u"华东科技"_s;
        }
        QVERIFY(cell);
        // A mail's headers, body and attachment list.
        const DocExtractor::MailResult mail = m_reader->mailMemberFile(native, ref("c.eml", 2), {});
        QCOMPARE(mail.status, extractproto::Status::Ok);
        QCOMPARE(QString::fromUtf8(mail.mail.subject), u"member mail"_s);
        QVERIFY(QString::fromUtf8(mail.mail.body).contains(u"member body"_s));
        QCOMPARE(mail.mail.attachments.size(), std::size_t {1});
        QCOMPARE(QString::fromUtf8(mail.mail.attachments[0].name), u"report.pdf"_s);
        // A web page's structure and an RTF's.
        const DocExtractor::StructResult page = m_reader->structMemberFile(native, ref("d.html", 3), {});
        QCOMPARE(page.status, extractproto::Status::Ok);
        QVERIFY(blocksHold(page, u"Member Heading"_s));
        const DocExtractor::StructResult rtf = m_reader->structMemberFile(native, ref("f.rtf", 5), {});
        QCOMPARE(rtf.status, extractproto::Status::Ok);
        QVERIFY(blocksHold(rtf, u"member rtf words"_s));
        // A tree's rows, whole: neither cut is claimed.
        const DocExtractor::RowsResult rows
            = m_reader->rowsMemberFile(native, ref("e.json", 4), rowsproto::Kind::Json, {});
        QCOMPARE(rows.status, extractproto::Status::Ok);
        QVERIFY(!rows.rows.rows.empty());
        QVERIFY(!rows.rows.inputCut && !rows.truncated);
        // A drawing as a picture.
        const DocExtractor::Rendered drawn = m_reader->renderMemberFile(native, ref("g.psd", 6), 4096, {});
        QCOMPARE(drawn.status, extractproto::Status::Ok);
        QCOMPARE(drawn.size.width, 2u);
        QCOMPARE(drawn.size.height, 2u);
        // Past the cap: TooLarge, and large with it.
        const DocExtractor::StructResult big = m_reader->structMemberFile(native, ref("h.docx", 7), {});
        QCOMPARE(big.status, extractproto::Status::TooLarge);
        QVERIFY(big.large);
        // A PDF's pages, kept open in the reader on the member's bytes:
        // drawn and searched after the answer that opened them, which
        // is where bytes not kept would be read after their end.
        const auto drawDark = [](DocExtractor::PageReader& reader, std::uint32_t pageAt) {
            const extractproto::PagePart part {pageAt, 400, 200, 0, 0, 400, 200};
            const auto pixels = reader.draw(part, {});
            if (!pixels)
                return false;
            const auto* bgra = static_cast<const unsigned char*>(pixels.get());
            for (std::size_t i = 0; i < std::size_t {400} * 200; ++i) {
                if (bgra[4 * i] < 100 && bgra[4 * i + 1] < 100 && bgra[4 * i + 2] < 100)
                    return true; // letters
            }
            return false;
        };
        DocExtractor::Opened pages = m_reader->openPagesMemberFile(native, pageRef("i.pdf", 8), {u"contract"}, {});
        QCOMPARE(pages.status, extractproto::Status::Ok);
        QVERIFY(pages.reader);
        QCOMPARE(pages.reader->sizes().size(), std::size_t {3});
        QCOMPARE(pages.reader->sizes()[1].width, 400.0f);
        QCOMPARE(pages.reader->sizes()[1].height, 200.0f);
        QVERIFY(drawDark(*pages.reader, 0));
        QVERIFY(drawDark(*pages.reader, 2));
        const auto here = pages.reader->find(0, std::chrono::seconds(5), {});
        QVERIFY(here && here->found);
        QCOMPARE(here->page, 0u);
        QCOMPARE(pages.reader->find(1, std::chrono::seconds(5), {})->page, 2u);
        pages.reader.reset(); // its process ends with it
        // A print-replica book's pages, both shapes of its PDF: read
        // where it lies in the member's bytes, and spliced out of them.
        for (const auto& [name, index] : {std::pair {"j.azw4", 9u}, std::pair {"k.azw4", 10u}}) {
            DocExtractor::Opened book = m_reader->openPagesMemberFile(native, pageRef(name, index), {}, {});
            QCOMPARE(book.status, extractproto::Status::Ok);
            QVERIFY(book.reader);
            QCOMPARE(book.reader->sizes().size(), std::size_t {2});
            QVERIFY(drawDark(*book.reader, 0));
            QVERIFY(drawDark(*book.reader, 1));
        }
        // Past the cap: TooLarge and large, and the good member after it
        // opens and draws -- the words behind the tail of the one that
        // could not be taken were dropped, and its process let go.
        const DocExtractor::Opened bigPdf = m_reader->openPagesMemberFile(native, pageRef("l.pdf", 11), {u"contract"}, {});
        QCOMPARE(bigPdf.status, extractproto::Status::TooLarge);
        QVERIFY(bigPdf.large);
        QVERIFY(!bigPdf.reader);
        DocExtractor::Opened again = m_reader->openPagesMemberFile(native, pageRef("i.pdf", 8), {}, {});
        QCOMPARE(again.status, extractproto::Status::Ok);
        QVERIFY(again.reader && drawDark(*again.reader, 0));
        again.reader.reset();
        // What cannot be opened says why, as a file's does.
        QCOMPARE(m_reader->openPagesMemberFile(native, pageRef("m.pdf", 12), {}, {}).status,
            extractproto::Status::Encrypted);
        QCOMPARE(m_reader->openPagesMemberFile(native, pageRef("n.pdf", 13), {}, {}).status, extractproto::Status::Broken);
        QCOMPARE(m_reader->openPagesMemberFile(native, pageRef("o.azw4", 14), {}, {}).status,
            extractproto::Status::Encrypted);
        QCOMPARE(m_reader->openPagesMemberFile(native, pageRef("p.azw4", 15), {}, {}).status,
            extractproto::Status::Unsupported);
        // And the same member opened once more, a process of its own again.
        DocExtractor::Opened reopened = m_reader->openPagesMemberFile(native, pageRef("i.pdf", 8), {}, {});
        QCOMPARE(reopened.status, extractproto::Status::Ok);
        QVERIFY(reopened.reader && drawDark(*reopened.reader, 1));
    }


    // An archive inside an archive, listed in the reader's process from
    // the member's bytes: a zip, a tar.gz and a 7z by their bytes (the
    // memory reader seeking in each), locked rows said so, names behind
    // a password, an empty one, a fake one, and one past the cap.
    void listsNestedMember()
    {
        const auto fixtureBytes = [](const QString& name) {
            QFile in(kFixtures + u'/' + name);
            return in.open(QIODevice::ReadOnly) ? in.readAll() : QByteArray();
        };
        const QByteArray inner = zipBytes(
            {{"dir/a.txt", QByteArrayLiteral("inner a")}, {"dir/b.txt", QByteArrayLiteral("inner b")},
                {"c.txt", QByteArrayLiteral("inner c")}});
        QTemporaryDir dir;
        const QString path = dir.filePath(u"outer.zip"_s);
        QVERIFY(writeZipFile(path,
            {{"inner.zip", inner}, // 0
                {"plain.txt", QByteArrayLiteral("plain")}, // 1
                {"locked.7z", fixtureBytes(u"locked-files.7z"_s)}, // 2
                {"files.tar.gz", fixtureBytes(u"files.tar.gz"_s)}, // 3
                {"files.7z", fixtureBytes(u"files.7z"_s)}, // 4
                {"locked-names.7z", fixtureBytes(u"locked-names.7z"_s)}, // 5
                {"empty.zip", zipBytes({})}, // 6
                {"fake.zip", QByteArrayLiteral("not an archive at all, just words")}, // 7
                {"big.zip", QByteArray(static_cast<qsizetype>(extractproto::kMaxMemberBytes) + 1, '\0')}})); // 8
        const std::wstring native = QDir::toNativeSeparators(path).toStdWString();
        const auto listMember = [&](const char* name, std::uint32_t index) {
            return m_reader->listArchiveMember(native, {name, index}, std::chrono::seconds(3), {});
        };
        const DocExtractor::Listed listed = listMember("inner.zip", 0);
        QCOMPARE(listed.status, extractproto::Status::Ok);
        QCOMPARE(listed.list.cut, archiveproto::Cut::None);
        QCOMPARE(filesOf(listed), (QStringList {u"c.txt"_s, u"dir\\a.txt"_s, u"dir\\b.txt"_s}));
        // The streamed and the seeked shapes, by their bytes in memory.
        const QStringList sample {u"notes\\Read Me.TXT"_s, u"notes\\会议纪要.md"_s,
            u"合同\\2026 年度采购合同.docx"_s, u"合同\\附件\\报价单.xlsx"_s};
        for (const auto& [name, index] : {std::pair {"files.tar.gz", 3u}, std::pair {"files.7z", 4u}}) {
            const DocExtractor::Listed shape = listMember(name, index);
            QCOMPARE(shape.status, extractproto::Status::Ok);
            QStringList sorted = sample;
            sorted.sort();
            QCOMPARE(filesOf(shape), sorted);
        }
        // Names in the clear, data behind a password.
        const DocExtractor::Listed locked = listMember("locked.7z", 2);
        QCOMPARE(locked.status, extractproto::Status::Ok);
        QVERIFY(!locked.list.members.empty());
        for (const archiveproto::Member& m : locked.list.members)
            QVERIFY2(m.locked || m.folder, m.path.c_str());
        QCOMPARE(listMember("locked-names.7z", 5).status, extractproto::Status::Encrypted);
        const DocExtractor::Listed empty = listMember("empty.zip", 6);
        QCOMPARE(empty.status, extractproto::Status::Ok);
        QVERIFY(empty.list.members.empty());
        QCOMPARE(empty.list.cut, archiveproto::Cut::None);
        QCOMPARE(listMember("fake.zip", 7).status, extractproto::Status::Unsupported);
        const DocExtractor::Listed big = listMember("big.zip", 8);
        QCOMPARE(big.status, extractproto::Status::TooLarge);
        QVERIFY(big.large);
    }

    // A member of an archive inside an archive, on the faces a member
    // takes: the inner archive is taken whole first, under its own cap,
    // and the member read from it under the face's -- a rows head and a
    // font of a large inner archive are the member's, not the archive's.
    void nestedMemberFaces()
    {
        // Stored, so the inner archive really is past a font's cap and a
        // rows head: deflated, its zeros would pack to nothing and the
        // caps would never be told apart.
        const QByteArray inner = zipBytesAt(
            {{"a.txt", QByteArrayLiteral("inner text\nsecond line\n")}, // 0
                {"b.docx", docxBytes()}, // 1
                {"c.xlsx", xlsxBytes()}, // 2
                {"d.json", QByteArrayLiteral("{\"outer\": {\"inner\": [1, 2, 3]}}")}, // 3
                {"e.psd", psdBytes()}, // 4
                {"pad.bin", QByteArray(33 * 1024 * 1024, '\0')}, // 5
                {"f.ttf", QByteArrayLiteral("not a font at all")}}, // 6
            MZ_NO_COMPRESSION);
        QVERIFY(inner.size() > 32 * 1024 * 1024);
        QVERIFY(inner.size() < static_cast<qsizetype>(extractproto::kMaxMemberBytes));
        const QByteArray bigInner = zipBytes(
            {{"big.docx", QByteArray(static_cast<qsizetype>(extractproto::kMaxMemberBytes) + 1, '\0')}});
        QTemporaryDir dir;
        const QString path = dir.filePath(u"outer.zip"_s);
        QVERIFY(writeZipFile(path, {{"inner.zip", inner}, {"big-inner.zip", bigInner}}));
        const std::wstring native = QDir::toNativeSeparators(path).toStdWString();
        const auto chain = [](const char* outer, std::uint32_t outerIndex, const char* name, std::uint32_t index) {
            DocExtractor::MemberChain made;
            made.refs[0] = {outer, outerIndex};
            made.refs[1] = {name, index};
            made.count = 2;
            return made;
        };
        const auto innerChain = [&](const char* name, std::uint32_t index) {
            return chain("inner.zip", 0, name, index);
        };
        // Its bytes, and a head of them.
        const DocExtractor::Member text = m_reader->readArchiveMember(native, innerChain("a.txt", 0), 0, false, {});
        QCOMPARE(text.status, extractproto::Status::Ok);
        QCOMPARE(text.bytes, std::string("inner text\nsecond line\n"));
        const DocExtractor::Member head = m_reader->readArchiveMember(native, innerChain("a.txt", 0), 5, true, {});
        QCOMPARE(head.status, extractproto::Status::Ok);
        QCOMPARE(head.bytes, std::string("inner"));
        QVERIFY(head.truncated);
        // A document's structure and text, a spreadsheet's cells, a drawing.
        const DocExtractor::StructResult doc = m_reader->structMemberFile(native, innerChain("b.docx", 1), {});
        QCOMPARE(doc.status, extractproto::Status::Ok);
        bool titled = false;
        for (const structproto::Block& block : doc.document.blocks)
            titled = titled || QString::fromUtf8(block.text).contains(u"成员标题"_s);
        QVERIFY(titled);
        const DocExtractor::Result words = m_reader->extractMemberFile(native, innerChain("b.docx", 1), {});
        QCOMPARE(words.status, extractproto::Status::Ok);
        QVERIFY(QString::fromUtf8(words.text.text).contains(u"成员标题"_s));
        const DocExtractor::TableResult table = m_reader->extractTableMemberFile(native, innerChain("c.xlsx", 2), {});
        QCOMPARE(table.status, extractproto::Status::Ok);
        QVERIFY(!table.workbook.sheets.empty());
        const DocExtractor::Rendered drawn = m_reader->renderMemberFile(native, innerChain("e.psd", 4), 4096, {});
        QCOMPARE(drawn.status, extractproto::Status::Ok);
        QCOMPARE(drawn.size.width, 2u);
        // Rows whole, though the archive they are in is past their head.
        const DocExtractor::RowsResult rows
            = m_reader->rowsMemberFile(native, innerChain("d.json", 3), rowsproto::Kind::Json, {});
        QCOMPARE(rows.status, extractproto::Status::Ok);
        QVERIFY(!rows.rows.rows.empty());
        QVERIFY(!rows.rows.inputCut && !rows.truncated);
        // A font that is not one, in an archive past a font's cap: refused
        // for what it is, not for the archive's size (large would say the
        // first level was clamped to the face's cap).
        const DocExtractor::FontResult font = m_reader->fontMemberFile(native, innerChain("f.ttf", 6), 0, {});
        QVERIFY(font.status != extractproto::Status::Ok);
        QVERIFY(font.status != extractproto::Status::TooLarge);
        QVERIFY(!font.large);
        // Past the face's cap at the second level.
        const DocExtractor::StructResult big
            = m_reader->structMemberFile(native, chain("big-inner.zip", 1, "big.docx", 0), {});
        QCOMPARE(big.status, extractproto::Status::TooLarge);
        QVERIFY(big.large);
        // Not there, and addressing that is wrong in itself: Broken, and
        // no request sent for it.
        QCOMPARE(m_reader->readArchiveMember(native, innerChain("gone.txt", 99), 0, false, {}).status,
            extractproto::Status::Broken);
        DocExtractor::MemberChain bad;
        bad.count = 0;
        QCOMPARE(m_reader->extractMemberFile(native, bad, {}).status, extractproto::Status::Broken);
        bad = innerChain("a.txt", 0);
        bad.count = 3;
        QCOMPARE(m_reader->extractMemberFile(native, bad, {}).status, extractproto::Status::Broken);
        bad = innerChain("a.txt", 0);
        bad.refs[0].path.clear();
        QCOMPARE(m_reader->extractMemberFile(native, bad, {}).status, extractproto::Status::Broken);
        bad = innerChain(std::string(extractproto::kMaxMemberPath + 1, 'a').c_str(), 0);
        QCOMPARE(m_reader->extractMemberFile(native, bad, {}).status, extractproto::Status::Broken);
    }

    // A head taken partial: exactly the limit is whole and says so, past
    // it the head and the cut. Rows keep their sentinel byte, so a member
    // of 1 MiB + 1 is cut in its rows but not in its taking.
    void memberHeadTruncation()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath(u"heads.zip"_s);
        const QByteArray line = QByteArrayLiteral("0123456789abcdef\n");
        const auto repeated = [&line](qsizetype bytes) {
            QByteArray out;
            while (out.size() < bytes)
                out += line;
            out.truncate(bytes);
            return out;
        };
        // YAML, not JSON: a cut JSON document is not parsed at all, so
        // its inputCut could not be seen in the answer; a YAML head is
        // parsed with its partial last line dropped. The lines are long
        // enough that a 1 MiB head holds ~10k rows, under the row cap.
        const auto yamlOf = [](qsizetype bytes) {
            const QByteArray line = QByteArrayLiteral("b: ") + QByteArray(100, 'x') + '\n';
            QByteArray out;
            while (bytes - out.size() > line.size())
                out += line;
            const qsizetype rest = bytes - out.size(); // the last line, sized to fit
            out += QByteArrayLiteral("b: ") + QByteArray(rest - 4, 'x') + '\n';
            return out;
        };
        constexpr qsizetype kMiB = 1024 * 1024;
        QVERIFY(writeZipFile(path,
            {{"big.txt", repeated(2 * kMiB)},
                {"exact.txt", repeated(kMiB)},
                {"exact.yaml", yamlOf(kMiB)},
                {"sentinel.yaml", yamlOf(kMiB + 1)},
                {"big.yaml", yamlOf(2 * kMiB)}}));
        const std::wstring native = QDir::toNativeSeparators(path).toStdWString();
        const DocExtractor::Member head
            = m_reader->readArchiveMember(native, "big.txt", 0, static_cast<std::uint64_t>(kMiB), true, {});
        QCOMPARE(head.status, extractproto::Status::Ok);
        QCOMPARE(head.bytes.size(), static_cast<std::size_t>(kMiB));
        QVERIFY(head.truncated);
        const DocExtractor::Member exact
            = m_reader->readArchiveMember(native, "exact.txt", 1, static_cast<std::uint64_t>(kMiB), true, {});
        QCOMPARE(exact.status, extractproto::Status::Ok);
        QCOMPARE(exact.bytes.size(), static_cast<std::size_t>(kMiB));
        QVERIFY(!exact.truncated);
        const auto rowsOf = [&](const char* name, std::uint32_t index) {
            DocExtractor::MemberChain chain;
            chain.refs[0] = {name, index};
            return m_reader->rowsMemberFile(native, chain, rowsproto::Kind::Yaml, {});
        };
        const DocExtractor::RowsResult whole = rowsOf("exact.yaml", 2);
        QCOMPARE(whole.status, extractproto::Status::Ok);
        QVERIFY(!whole.rows.inputCut && !whole.truncated);
        const DocExtractor::RowsResult sentinel = rowsOf("sentinel.yaml", 3);
        QCOMPARE(sentinel.status, extractproto::Status::Ok);
        QVERIFY(sentinel.rows.inputCut && !sentinel.truncated);
        const DocExtractor::RowsResult cut = rowsOf("big.yaml", 4);
        QCOMPARE(cut.status, extractproto::Status::Ok);
        QVERIFY(cut.rows.inputCut && cut.truncated);
    }

    void listsOldZipNamesInTheCodePageOfTheirPc()
    {
        // names-gbk.zip does not say its names are GBK: read as the code page of this PC.
        const DocExtractor::Listed listed = fixture(u"names-gbk.zip"_s);
        QCOMPARE(listed.status, extractproto::Status::Ok);
        if (GetACP() != 936)
            QSKIP("the names are GBK: they read right on a PC whose code page is 936");
        QVERIFY(filesOf(listed).contains(u"合同\\附件\\报价单.xlsx"_s));
    }

    void saysWhatItCannotList()
    {
        // The names behind a password.
        QCOMPARE(fixture(u"locked-names.7z"_s).status, extractproto::Status::Encrypted);
        QCOMPARE(fixture(u"locked-names.rar"_s).status, extractproto::Status::Encrypted);
        // A text file called .zip.
        QCOMPARE(fixture(u"not-an-archive.zip"_s).status, extractproto::Status::Unsupported);
        // A file that is not there; a folder.
        const DocExtractor::Listed missing = fixture(u"no-such-file.zip"_s);
        QCOMPARE(missing.status, extractproto::Status::Failed);
        QVERIFY(!missing.retry);
        QCOMPARE(list(kFixtures).status, extractproto::Status::Failed);
        // A download cut short: what can still be read, and said cut.
        const DocExtractor::Listed cut = fixture(u"cut-short.zip"_s);
        QCOMPARE(cut.status, extractproto::Status::Ok);
        QCOMPARE(cut.list.cut, archiveproto::Cut::Damaged);
        QVERIFY(!cut.list.members.empty());
    }

    void listsManyMembers_data()
    {
        QTest::addColumn<int>("members");
        QTest::addColumn<int>("listed");
        QTest::addColumn<bool>("whole");
        QTest::newRow("50,000") << 50'000 << 50'000 << true;
        // One more than the reader takes: the list is cut there, and says so.
        QTest::newRow("one more than it reads") << static_cast<int>(archiveproto::kMaxMembers + 1) << static_cast<int>(archiveproto::kMaxMembers) << false;
    }
    void listsManyMembers()
    {
        QFETCH(int, members);
        QFETCH(int, listed);
        QFETCH(bool, whole);
        QTemporaryDir dir;
        mz_zip_archive zip {};
        QVERIFY(mz_zip_writer_init_heap(&zip, 0, 0));
        for (int i = 0; i < members; ++i) {
            const QByteArray name = "folder" + QByteArray::number(i % 200) + "/sub/file" + QByteArray::number(i) + ".txt";
            QVERIFY(mz_zip_writer_add_mem(&zip, name.constData(), "x", 1, MZ_NO_COMPRESSION));
        }
        void* buffer = nullptr;
        size_t size = 0;
        QVERIFY(mz_zip_writer_finalize_heap_archive(&zip, &buffer, &size));
        QFile out(dir.filePath(u"many.zip"_s));
        QVERIFY(out.open(QIODevice::WriteOnly) && out.write(static_cast<const char*>(buffer), static_cast<qint64>(size)) == static_cast<qint64>(size));
        out.close();
        mz_zip_writer_end(&zip);
        std::free(buffer);

        QElapsedTimer timer;
        timer.start();
        const DocExtractor::Listed result = list(out.fileName());
        const qint64 ms = timer.elapsed();
        qInfo("the reader listed %zu of %d members of a %.1f MB zip: %lld ms; its process holds %.0f MB", result.list.members.size(), members,
            static_cast<double>(out.size()) / 1e6, ms, extractorPrivateMB());
        QCOMPARE(result.status, extractproto::Status::Ok);
        QCOMPARE(result.list.members.size(), static_cast<std::size_t>(listed));
        QCOMPARE(result.list.cut, whole ? archiveproto::Cut::None : archiveproto::Cut::Count);
        QVERIFY2(ms < 10000, qPrintable(QString::number(ms)));
    }
    // A .tar.gz is read from its start: the reader gives up when its time is
    // out, and says the list is cut, with what it has.
    void givesUpWhenItsTimeIsOut()
    {
        const QString path = largeTarGz();
        QVERIFY(!path.isEmpty());
        QElapsedTimer timer;
        timer.start();
        const DocExtractor::Listed listed = list(path, std::chrono::milliseconds(1));
        const qint64 ms = timer.elapsed();
        qInfo("a 400 MB .tar.gz (%.1f MB packed) with 1 ms: %lld ms, %zu members", static_cast<double>(QFileInfo(path).size()) / 1e6, ms,
            listed.list.members.size());
        QCOMPARE(listed.status, extractproto::Status::Ok);
        QCOMPARE(listed.list.cut, archiveproto::Cut::Time);
        QVERIFY(listed.list.members.size() <= 1); // big.bin at most: after.txt is past the time
        QVERIFY2(ms < 10000, qPrintable(QString::number(ms)));
        // Given the time, all of it.
        QElapsedTimer whole;
        whole.start();
        const DocExtractor::Listed all = list(path, std::chrono::seconds(20));
        qInfo("... and the whole of it with 20 s: %lld ms", whole.elapsed());
        QCOMPARE(all.status, extractproto::Status::Ok);
        QCOMPARE(all.list.cut, archiveproto::Cut::None);
        QCOMPARE(all.list.members.size(), std::size_t {2});
    }

    // Asked to stop in the middle of a read (the reader answers in a blink for
    // most: then it is the answer), the reader is ended, and the next list is
    // made by another.
    void aStoppedListLeavesTheNextOneAlone()
    {
        const QString path = largeTarGz();
        QVERIFY(!path.isEmpty());
        const DocExtractor::Listed stopped = list(path, std::chrono::seconds(20), [] { return true; });
        QVERIFY(stopped.retry || stopped.status == extractproto::Status::Ok);
        QVERIFY(stopped.retry == stopped.list.members.empty());
        QCOMPARE(fixture(u"files.7z"_s).status, extractproto::Status::Ok);
    }

    // GitHub #843: folder directory tree scan builds the same sorted tree,
    // respects depth/entry caps, and never descends into directory junctions.
    void listsFolderTreeBoundedWithoutFollowingJunctions()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        MadeLinks links;
        const QDir root(dir.path());
        QVERIFY(root.mkpath(u"sample/docs/deep/too-deep"_s));
        QVERIFY(root.mkpath(u"sample/src"_s));
        QVERIFY(root.mkpath(u"outside"_s));
        const auto touch = [](const QString& path, const QByteArray& bytes) {
            QFile f(path);
            QVERIFY(f.open(QIODevice::WriteOnly));
            QCOMPARE(f.write(bytes), bytes.size());
        };
        touch(root.filePath(u"sample/README.md"_s), "hello");
        touch(root.filePath(u"sample/docs/guide.txt"_s), "1234567890");
        touch(root.filePath(u"sample/docs/deep/too-deep/hidden.txt"_s), "deep");
        touch(root.filePath(u"outside/secret.txt"_s), "outside");
        QVERIFY(makeJunction(links << root.filePath(u"sample/link"_s), root.filePath(u"outside"_s)));

        archivetree::FolderScanOptions opts;
        opts.maxDepth = 3;
        opts.maxEntries = 100;
        const archivetree::FolderScan scan = archivetree::listFolder(
            QDir::toNativeSeparators(root.filePath(u"sample"_s)).toStdWString(), opts);
        QVERIFY(!scan.cutByTime);
        QVERIFY(!scan.cutByCount);
        QVERIFY(scan.cutByDepth);
        const archivetree::Tree tree = archivetree::build(scan.members, 100);
        const QStringList names = namesOf(tree);
        QVERIFY(names.contains(u"docs\\"_s));
        QVERIFY(names.contains(u"link\\"_s));
        QVERIFY(names.contains(u"README.md"_s));
        QVERIFY(names.contains(u"  guide.txt"_s));
        QVERIFY(!names.contains(u"  secret.txt"_s)); // junction was NOT followed
        QVERIFY(!names.contains(u"      hidden.txt"_s)); // depth cap respected
        QCOMPARE(tree.bytes, std::uint64_t {15});

        opts.maxEntries = 2;
        const archivetree::FolderScan capped = archivetree::listFolder(
            QDir::toNativeSeparators(root.filePath(u"sample"_s)).toStdWString(), opts);
        QVERIFY(capped.cutByCount);
        QCOMPARE(capped.members.size(), std::size_t {2});
    }

private:
    // The .tar.gz of givesUpWhenItsTimeIsOut, made once.
    QString largeTarGz()
    {
        if (!m_large.isValid())
            return {};
        const QString path = m_large.filePath(u"large.tar.gz"_s);
        if (!QFileInfo::exists(path))
            writeLargeTarGz(path, 400ll << 20);
        return QFileInfo::exists(path) ? path : QString();
    }
    QTemporaryDir m_large;
};

QTEST_GUILESS_MAIN(TestArchivePreview)
#include "tst_archivepreview.moc"
