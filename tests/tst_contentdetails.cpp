#include "ContentDetails.h"
#include "ContentIndex.h"
#include "ContentIndexer.h"
#include "ContentReport.h"
#include "ContentScanner.h"
#include "DiagnosticLog.h"
#include "DocExtractor.h"
#include "Documents.h"
#include "Extract.h"
#include "Font.h"
#include "Formats.h"
#include "FileIndex.h"
#include "ContentTable.h"
#include "ExcelDate.h"
#include "FileText.h"
#include "StructProtocol.h"
#include "SyntaxSpans.h"
#include "TableProtocol.h"
#include "platform/ContentReportPrint.h"

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QScopeGuard>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <QTest>
#include <QXmlStreamReader>
#include <miniz.h>

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>
#include <initializer_list>
#include <numeric>
#include <utility>
#include <thread>

using namespace Qt::StringLiterals;
using namespace ws;
namespace cd = ws::contentdetails;

namespace {

// A minimal compound-file writer for synthetic samples: version 3,
// 512-byte sectors, mini stream for streams under 4,096 bytes, degenerate
// sibling chains (the reader walks left/right as a stack, so no red-black
// balancing is needed to be read back).

struct CfbNode {
    std::u16string name;
    std::uint8_t type = 2; // 1 storage, 2 stream
    std::string data; // a stream's bytes
    std::vector<CfbNode> children; // a storage's
};

std::string buildCfb(const std::vector<CfbNode>& rootChildren)
{
    struct Flat {
        const CfbNode* node = nullptr; // nullptr: the root
        std::vector<std::size_t> children;
        std::uint32_t start = 0xFFFFFFFE;
        std::uint64_t size = 0;
    };
    std::vector<Flat> flat(1);
    const auto add = [&](auto&& self, const CfbNode& node) -> std::size_t {
        const std::size_t at = flat.size();
        flat.push_back({&node, {}, 0xFFFFFFFE, node.type == 2 ? node.data.size() : 0});
        for (const CfbNode& child : node.children) {
            const std::size_t below = self(self, child);
            flat[at].children.push_back(below);
        }
        return at;
    };
    for (const CfbNode& child : rootChildren) {
        const std::size_t below = add(add, child);
        flat[0].children.push_back(below);
    }

    constexpr std::size_t kSector = 512;
    constexpr std::size_t kMini = 64;
    constexpr std::uint32_t kEnd = 0xFFFFFFFE;
    constexpr std::uint32_t kFree = 0xFFFFFFFF;

    // Mini stream: the small streams back to back, a mini FAT chain each.
    std::string miniStream;
    std::vector<std::uint32_t> miniFat;
    for (Flat& entry : flat) {
        if (!entry.node || entry.node->type != 2 || entry.size == 0 || entry.size >= 4096)
            continue;
        const std::size_t sectors = (entry.size + kMini - 1) / kMini;
        entry.start = static_cast<std::uint32_t>(miniFat.size());
        for (std::size_t i = 0; i < sectors; ++i)
            miniFat.push_back(i + 1 < sectors ? static_cast<std::uint32_t>(miniFat.size() + 1) : kEnd);
        miniStream += entry.node->data;
        miniStream.resize(miniFat.size() * kMini, '\0');
    }
    flat[0].size = miniStream.size();

    // Sector assignment: regular streams, the mini stream, the mini FAT,
    // the directory, then the FAT itself (sized by iteration).
    std::vector<std::pair<std::size_t, std::string>> placed; // entry (or npos), bytes
    const auto place = [&](const std::string& bytes) {
        const std::size_t sectors = (bytes.size() + kSector - 1) / kSector;
        placed.push_back({placed.size(), bytes});
        return sectors;
    };
    std::size_t dataSectors = 0;
    std::vector<std::pair<std::uint32_t, std::size_t>> chains; // first sector, sector count
    const auto assign = [&](const std::string& bytes) -> std::uint32_t {
        if (bytes.empty())
            return kEnd;
        const std::uint32_t first = static_cast<std::uint32_t>(dataSectors);
        const std::size_t sectors = place(bytes);
        chains.push_back({first, sectors});
        dataSectors += sectors;
        return first;
    };
    for (Flat& entry : flat) {
        if (entry.node && entry.node->type == 2 && entry.size >= 4096)
            entry.start = assign(entry.node->data);
    }
    if (!miniStream.empty())
        flat[0].start = assign(miniStream);
    std::string miniFatBytes(miniFat.size() * 4, '\0');
    if (!miniFat.empty())
        std::memcpy(miniFatBytes.data(), miniFat.data(), miniFatBytes.size());
    const std::uint32_t firstMiniFat = assign(miniFatBytes);
    const std::size_t miniFatSectors = (miniFatBytes.size() + kSector - 1) / kSector;

    const std::size_t directorySectors = (flat.size() * 128 + kSector - 1) / kSector;
    std::size_t fatSectors = 1;
    while ((dataSectors + directorySectors + fatSectors + 127) / 128 > fatSectors)
        ++fatSectors;
    const std::uint32_t firstDirectory = static_cast<std::uint32_t>(dataSectors);
    const std::uint32_t firstFat = firstDirectory + static_cast<std::uint32_t>(directorySectors);
    const std::size_t totalSectors = dataSectors + directorySectors + fatSectors;

    std::vector<std::uint32_t> fat(fatSectors * 128, kFree);
    for (const auto& [first, count] : chains) {
        for (std::size_t i = 0; i < count; ++i)
            fat[first + i] = i + 1 < count ? first + static_cast<std::uint32_t>(i + 1) : kEnd;
    }
    for (std::size_t i = 0; i < directorySectors; ++i)
        fat[firstDirectory + i] = i + 1 < directorySectors ? firstDirectory + static_cast<std::uint32_t>(i + 1) : kEnd;
    for (std::size_t i = 0; i < fatSectors; ++i)
        fat[firstFat + i] = 0xFFFFFFFD; // a FAT sector

    std::string out(kSector + totalSectors * kSector, '\0');
    const auto put16 = [&](std::size_t at, std::uint16_t v) { std::memcpy(&out[at], &v, 2); };
    const auto put32 = [&](std::size_t at, std::uint32_t v) { std::memcpy(&out[at], &v, 4); };
    const auto sectorAt = [&](std::uint32_t sector) { return kSector + std::size_t {sector} * kSector; };

    // Header.
    const unsigned char signature[8] = {0xD0, 0xCF, 0x11, 0xE0, 0xA1, 0xB1, 0x1A, 0xE1};
    std::memcpy(&out[0], signature, 8);
    put16(0x18, 0x003E); // minor
    put16(0x1A, 3); // major: 512-byte sectors
    put16(0x1C, 0xFFFE); // byte order
    put16(0x1E, 9); // sector shift
    put16(0x20, 6); // mini sector shift
    put32(0x28, 0); // directory sectors (version 3: none counted)
    put32(0x2C, static_cast<std::uint32_t>(fatSectors));
    put32(0x30, firstDirectory);
    put32(0x38, 4096); // mini cutoff
    put32(0x3C, firstMiniFat);
    put32(0x40, static_cast<std::uint32_t>(miniFatSectors));
    put32(0x44, kEnd); // first DIFAT
    put32(0x48, 0); // DIFAT sectors
    for (std::size_t i = 0; i < 109; ++i)
        put32(0x4C + 4 * i, i < fatSectors ? firstFat + static_cast<std::uint32_t>(i) : kFree);

    // Stream and mini-stream bytes at their chains.
    std::size_t chainAt = 0;
    for (const auto& [first, count] : chains) {
        (void)count;
        const std::string& bytes = placed[chainAt++].second;
        std::memcpy(&out[sectorAt(first)], bytes.data(), bytes.size());
    }
    // The FAT.
    std::memcpy(&out[sectorAt(firstFat)], fat.data(), fat.size() * 4);
    // The directory.
    for (std::size_t i = 0; i < flat.size(); ++i) {
        const std::size_t at = sectorAt(firstDirectory) + i * 128;
        const Flat& entry = flat[i];
        const std::u16string name = entry.node ? entry.node->name : std::u16string(u"Root Entry");
        for (std::size_t k = 0; k < name.size() && k < 31; ++k)
            put16(at + 2 * k, static_cast<std::uint16_t>(name[k]));
        put16(at + 0x40, static_cast<std::uint16_t>((std::min<std::size_t>(name.size(), 31) + 1) * 2));
        out[at + 0x42] = static_cast<char>(entry.node ? entry.node->type : 5);
        out[at + 0x43] = 1; // black
        // Siblings form a rightward chain; the parent points at the first.
        std::uint32_t right = kFree;
        // (filled below, once parents are known)
        put32(at + 0x44, kFree); // left
        put32(at + 0x48, right);
        put32(at + 0x4C, entry.children.empty() ? kFree : static_cast<std::uint32_t>(entry.children.front()));
        put32(at + 0x74, entry.start);
        put32(at + 0x78, static_cast<std::uint32_t>(entry.size));
        put32(at + 0x7C, static_cast<std::uint32_t>(entry.size >> 32));
    }
    for (const Flat& entry : flat) {
        for (std::size_t k = 0; k + 1 < entry.children.size(); ++k) {
            const std::size_t at = sectorAt(firstDirectory) + entry.children[k] * 128;
            put32(at + 0x48, static_cast<std::uint32_t>(entry.children[k + 1]));
        }
    }
    return out;
}

std::string utf16Bytes(const std::u16string& s)
{
    std::string out;
    for (const char16_t c : s) {
        out.push_back(static_cast<char>(c & 0xFF));
        out.push_back(static_cast<char>(c >> 8));
    }
    return out;
}

CfbNode cfbStream(const std::u16string& name, std::string data)
{
    return {name, 2, std::move(data), {}};
}

CfbNode cfbStorage(const std::u16string& name, std::vector<CfbNode> children)
{
    return {name, 1, {}, std::move(children)};
}

// A .msg string property's stream: UTF-16 with its terminating null.
std::string msgString(const std::u16string& value)
{
    return utf16Bytes(value + u'\0');
}

// The compressed RTF of a .msg body ([MS-OXRTFCP] LZFu), greedily: the
// inverse of the reader, for samples.
std::string compressRtf(const std::string& raw)
{
    static const char seed[] = "{\\rtf1\\ansi\\mac\\deff0\\deftab720{\\fonttbl;}{\\f0\\fnil \\froman \\fswiss "
        "\\fmodern \\fscript \\fdecor MS Sans SerifSymbolArialTimes New RomanCourier{\\colortbl\\red0\\green0\\blue0\r\n"
        "\\par \\pard\\plain\\f0\\fs24\\b\\i\\u\\tab\\tx";
    std::string dict(4096, '\0');
    std::memcpy(dict.data(), seed, sizeof seed - 1);
    std::size_t writeAt = sizeof seed - 1;
    std::string body;
    std::size_t at = 0;
    const auto putByte = [&](char c) {
        dict[writeAt] = c;
        writeAt = (writeAt + 1) % 4096;
    };
    while (at < raw.size()) {
        const std::size_t controlAt = body.size();
        body.push_back('\0');
        unsigned char control = 0;
        for (int bit = 0; bit < 8 && at < raw.size(); ++bit) {
            std::size_t bestAt = 0, bestLen = 0;
            const std::size_t written = std::min<std::size_t>(4096, (sizeof seed - 1) + at);
            for (std::size_t back = 1; back <= written; ++back) {
                const std::size_t start = (writeAt + 4096 - back) % 4096;
                if (start == writeAt)
                    continue;
                std::size_t len = 0;
                while (len < 17 && at + len < raw.size() && dict[(start + len) % 4096] == raw[at + len])
                    ++len;
                if (len > bestLen) {
                    bestLen = len;
                    bestAt = start;
                    if (len == 17)
                        break;
                }
            }
            if (bestLen >= 2) {
                control |= static_cast<unsigned char>(1 << bit);
                body.push_back(static_cast<char>(bestAt >> 4));
                body.push_back(static_cast<char>(((bestAt & 0xF) << 4) | (bestLen - 2)));
                for (std::size_t k = 0; k < bestLen; ++k)
                    putByte(raw[at + k]);
                at += bestLen;
            } else {
                body.push_back(raw[at]);
                putByte(raw[at]);
                ++at;
            }
        }
        body[controlAt] = static_cast<char>(control);
    }
    body.push_back(char(1)); // the end marker: a reference to the write position
    body.push_back(static_cast<char>(writeAt >> 4));
    body.push_back(static_cast<char>((writeAt & 0xF) << 4));
    std::string out(16, '\0');
    const auto put32 = [&](std::size_t off, std::uint32_t v) { std::memcpy(&out[off], &v, 4); };
    put32(0, static_cast<std::uint32_t>(body.size() + 12));
    put32(4, static_cast<std::uint32_t>(raw.size()));
    put32(8, 0x414C454D);
    return out + body;
}


// A 2x2 24-bit BMP, the picture the web-page and OpenDocument samples carry.
std::string bmpPicture()
{
    std::string out(54, '\0');
    out[0] = 'B';
    out[1] = 'M';
    const auto put32 = [&](std::size_t at, std::uint32_t v) { std::memcpy(&out[at], &v, 4); };
    const auto put16 = [&](std::size_t at, std::uint16_t v) { std::memcpy(&out[at], &v, 2); };
    put32(2, 54 + 16);
    put32(10, 54);
    put32(14, 40);
    put32(18, 2);
    put32(22, 2);
    put16(26, 1);
    put16(28, 24);
    out += std::string("\x00\x00\xFF\x00\xFF\x00\x00\x00", 8);
    out += std::string("\xFF\x00\x00\xFF\xFF\xFF\x00\x00", 8);
    return out;
}

std::string base64Of(std::string_view bytes)
{
    static constexpr char kDigits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    for (std::size_t i = 0; i < bytes.size(); i += 3) {
        const std::size_t n = std::min<std::size_t>(3, bytes.size() - i);
        std::uint32_t v = 0;
        for (std::size_t k = 0; k < 3; ++k)
            v = (v << 8) | (k < n ? static_cast<unsigned char>(bytes[i + k]) : 0);
        out.push_back(kDigits[(v >> 18) & 63]);
        out.push_back(kDigits[(v >> 12) & 63]);
        out.push_back(n > 1 ? kDigits[(v >> 6) & 63] : '=');
        out.push_back(n > 2 ? kDigits[v & 63] : '=');
    }
    return out;
}

std::string zipOf(const std::initializer_list<std::pair<const char*, std::string>>& parts)
{
    mz_zip_archive zip {};
    mz_zip_writer_init_heap(&zip, 0, 0);
    for (const auto& [name, bytes] : parts)
        mz_zip_writer_add_mem(&zip, name, bytes.data(), bytes.size(), MZ_BEST_SPEED);
    void* raw = nullptr;
    size_t len = 0;
    mz_zip_writer_finalize_heap_archive(&zip, &raw, &len);
    const std::string out(static_cast<const char*>(raw), len);
    mz_free(raw);
    mz_zip_writer_end(&zip);
    return out;
}

} // namespace

class ContentDetailsTest : public QObject {
    Q_OBJECT
private slots:
    void everyOccurrenceAndUnicodeOffsets()
    {
        doctext::DocText text;
        text.text = u"😀 needle NEEDLE\n中文报告 报告\nneedle\n"_s.toUtf8().toStdString();
        const auto found = cd::find(cd::document(text), {u"needle"_s, u"报告"_s, u"NEEDLE"_s});
        QCOMPARE(found.terms.size(), 2);
        QCOMPARE(found.counts, (std::vector<qint64>{3, 2}));
        QCOMPARE(found.items.front().start, 3);
        QCOMPARE(found.items.back().line, 2);
        const auto rows = cd::filter(found, {true, true}, {}, 1);
        QCOMPARE(rows.matches.size(), 5u);
        QCOMPARE(rows.lines, (std::vector<int>{0, 1, 2}));
    }
    void termsAcrossDifferentLinesRemainValid()
    {
        doctext::DocText text {"alpha\nbeta\nalpha alpha\n", {}, {}, false};
        const auto found = cd::find(cd::document(text), {u"alpha"_s, u"beta"_s});
        QCOMPARE(found.counts, (std::vector<qint64>{3, 1}));
        QCOMPARE(cd::filter(found, {false, true}, {}, 0).lines, (std::vector<int>{1}));
        QVERIFY(cd::filter(found, {false, false}, {}, 3).lines.empty());
    }
    // GitHub #295: what the search looked for, as it read it: either of some
    // words, expressions; each place of each counted.
    void needlesOfAPattern()
    {
        const auto doc = cd::document({"tel 13812345678\r\nTEL none\r\n13912345678 and 13712345678\r\n", {}, {}, false});
        const auto found = cd::find(doc, contentPattern(uR"(regex:1[3-9]\d{9} tel|none)"_s).needles);
        QCOMPARE(found.terms, (QStringList {uR"(1[3-9]\d{9})"_s, u"tel"_s, u"none"_s}));
        QCOMPARE(found.counts, (std::vector<qint64> {3, 2, 1}));
        QCOMPARE(found.items.front().start, 0); // "tel", then the number after it
        QCOMPARE(found.items[1].start, 4);
        QCOMPARE(found.items[1].length, 11);
        // A line at a time; an expression that matches nothing has no places.
        const auto ends = cd::find(doc, contentPattern(u"none$ ^tel x*"_s, true).needles);
        QCOMPARE(ends.counts, (std::vector<qint64> {1, 2, 0}));
    }
    void nonEmptyMatchesAfterEmoji()
    {
        const QString csv = u"标题,日期\n例会,📅2026\n"_s;
        const auto doc = cd::document({csv.toStdString(), {}, {}, false});
        const auto needles = contentPattern(uR"(regex:\d*)"_s).needles;
        const auto matches = std::make_shared<cd::Matches>(cd::find(doc, needles));
        QCOMPARE(matches->items.size(), 1u);
        QCOMPARE(matches->items.front().start, 5);
        QCOMPARE(matches->items.front().length, 4);

        const auto rows = cd::filter(*matches, {true}, {}, 0);
        ContentTableModel model;
        model.assign(contenttable::parseDelimited(csv, false, false), matches, rows.lines, rows.matches,
            needles, {true}, {}, -1, false, QColor(u"#0066CC"_s), true, {}, {});
        QCOMPARE(model.rowCount(), 1);
        QCOMPARE(model.firstMatchedColumnAt(0), 1); // no digits in the first column
        const auto cells = model.data(model.index(0), ContentTableModel::Cells).toList();
        QCOMPARE(cells.size(), 2);
        QVERIFY(cells.at(1).toMap().value(u"hit"_s).toBool());

        // A cell found by another spelling is located and highlighted as
        // the search recognised it; with the options off it is not.
        const QString variantCsv = u"名称,城市\ncafé,圖書館\n"_s;
        const auto variantDoc = cd::document({variantCsv.toStdString(), {}, {}, false});
        const auto variantNeedles = contentPattern(u"cafe 图书馆"_s).needles;
        const auto variantMatches = std::make_shared<cd::Matches>(
            cd::find(variantDoc, variantNeedles, {}, {true, true}));
        QCOMPARE(variantMatches->counts, (std::vector<qint64> {1, 1}));
        const auto variantRows = cd::filter(*variantMatches, {true, true}, {}, 0);
        ContentTableModel variantModel;
        variantModel.assign(contenttable::parseDelimited(variantCsv, false, false), variantMatches,
            variantRows.lines, variantRows.matches, variantNeedles, {true, true}, {}, -1, false,
            QColor(u"#0066CC"_s), true, {}, {}, {true, true});
        QCOMPARE(variantModel.rowCount(), 1);
        QCOMPARE(variantModel.firstMatchedColumnAt(0), 0); // café, found as cafe
        const auto variantCells = variantModel.data(variantModel.index(0), ContentTableModel::Cells).toList();
        QCOMPARE(variantCells.size(), 2);
        QVERIFY(variantCells.at(0).toMap().value(u"hit"_s).toBool());
        QVERIFY(variantCells.at(1).toMap().value(u"hit"_s).toBool());
        QVERIFY(variantCells.at(0).toMap().value(u"html"_s).toString().contains(u"<font"_s));
        ContentTableModel literalModel;
        literalModel.assign(contenttable::parseDelimited(variantCsv, false, false), variantMatches,
            variantRows.lines, variantRows.matches, variantNeedles, {true, true}, {}, -1, false,
            QColor(u"#0066CC"_s), true, {}, {});
        QCOMPARE(literalModel.firstMatchedColumnAt(0), -1);
    }
    void refinementIsIndependentOfContext()
    {
        const auto found = cd::find(cd::document({"Needle region\nneedle regional\nneedle other\nREGION\n", {}, {}, false}), {u"needle"_s});
        cd::Filter filter {u"region"_s, false, true, false};
        const auto rows = cd::filter(found, {true}, filter, 3);
        QCOMPARE(rows.matches.size(), 1u);
        QCOMPARE(rows.filterCount, 1);
        QVERIFY(rows.refinements && rows.refinements->size() == 1);
        QCOMPARE(cd::filter(found, {true}, filter, 0).matches, rows.matches);
        filter.enabled = false;
        QCOMPARE(cd::filter(found, {true}, filter, 0).matches.size(), 3u);
        filter.enabled = true;
        filter.matchCase = true;
        filter.text = u"Region"_s;
        QVERIFY(cd::filter(found, {true}, filter, 1).matches.empty());
        filter = {u"region(?:al)?$"_s, false, false, true};
        QCOMPARE(cd::filter(found, {true}, filter, 0).matches.size(), 2u);
        filter.text = u"["_s;
        QVERIFY(!cd::filter(found, {true}, filter, 0).error.isEmpty());
        filter.text = u"(?=needle)"_s;
        QCOMPARE(cd::filter(found, {true}, filter, 0).matches.size(), 3u); // zero-length regex terminates
    }
    void pageAndSparseSpreadsheetBoundaries()
    {
        doctext::DocText text {"needle\ncontext\nneedle\nneedle\nnext\nneedle\n", {
            {1, 7, 0, doctext::PlaceKind::Row}, {2, 50, 0, doctext::PlaceKind::Row},
            {3, 90, 0, doctext::PlaceKind::Row}, {4, 5, 1, doctext::PlaceKind::Row},
            {6, 4, doctext::Place::kNoSheet, doctext::PlaceKind::Page}}, {"North", "South"}, false};
        const auto found = cd::find(cd::document(text), {u"needle"_s});
        QCOMPARE(found.document->lines[0].number, 7u);
        QCOMPARE(found.document->lines[1].number, 50u);
        QCOMPARE(found.document->lines[3].number, 5u);
        const auto north = cd::filter(found, {true}, {}, 3, 0);
        QCOMPARE(north.matches.size(), 2u);
        QCOMPARE(north.lines, (std::vector<int>{0, 2})); // no invented contiguous row numbers
        const auto south = cd::filter(found, {true}, {}, 3, 1);
        QCOMPARE(south.lines, (std::vector<int>{3, 4}));
        QVERIFY(!cd::filter(found, {true}, {}, 3).lines.empty());
    }
    void partialAndCancellation()
    {
        doctext::DocText text {"needle\n", {}, {}, true};
        QVERIFY(cd::find(cd::document(text), {u"needle"_s}).truncated);
        QVERIFY(!cd::document(text, [] { return true; }));
        const auto doc = cd::document(text);
        QVERIFY(cd::find(doc, {u"needle"_s}, [] { return true; }).cancelled);
        text.text.assign(cd::kMaxMatches + 8, 'a');
        const auto many = cd::find(cd::document(text), {u"a"_s});
        QCOMPARE(many.items.size(), cd::kMaxMatches);
        QVERIFY(many.truncated);
        QVERIFY(cd::filter(many, {true}, {}, 0, -1, [] { return true; }).cancelled);
    }
    void fileDecodingAndReadErrors()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString original = u"中文 needle\r\n第2行 NEEDLE\n"_s;
        const auto check = [&](const QByteArray& bytes, const QString& name) {
            const QString path = dir.filePath(name);
            QFile file(path);
            if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size()) return false;
            file.close();
            const auto read = filetext::read(QDir::toNativeSeparators(path).toStdWString(), {}, 1ll << 20, {});
            if (read.status != filetext::Status::Ok) return false;
            const auto found = cd::find(cd::document({read.text.toUtf8().toStdString(), {}, {}, read.cut}), {u"needle"_s});
            return found.items.size() == 2 && found.items[1].line == 1;
        };
        QVERIFY(check(original.toUtf8(), u"utf8.txt"_s));
        QByteArray le("\xff\xfe", 2), be("\xfe\xff", 2);
        for (QChar c : original) {
            le.append(static_cast<char>(c.unicode() & 255)); le.append(static_cast<char>(c.unicode() >> 8));
            be.append(static_cast<char>(c.unicode() >> 8)); be.append(static_cast<char>(c.unicode() & 255));
        }
        QVERIFY(check(le, u"utf16le.txt"_s));
        QVERIFY(check(be, u"utf16be.txt"_s));
        bool large = true, unreadable = false;
        QVERIFY(!ContentScanner(u"needle"_s).scanFile(dir.filePath(u"gone.txt"_s).toStdWString(), 1000, {}, &large, &unreadable));
        QVERIFY(unreadable);
        QVERIFY(!large);
        const auto cancelled = filetext::read(QDir::toNativeSeparators(dir.filePath(u"utf8.txt"_s)).toStdWString(), {}, 1000, [] { return true; });
        QVERIFY(cancelled.status != filetext::Status::Ok);
    }
    void exportsKeepTextAndEscapeMarkup()
    {
        const contentreport::Report report {u"搜索 <test>"_s, {u"query: needle"_s}, {
            {u"Hits"_s, {u"File"_s, u"Text"_s}, {{u"中文.xlsx"_s, u"=SUM(1,2)"_s},
                {u"a,b\".txt"_s, u"<script>alert('x')</script>\nnext"_s}}}}};
        const QByteArray html = contentreport::render(report, contentreport::Format::Html);
        QVERIFY(!html.contains("<script>"));
        QVERIFY(html.contains("&lt;script&gt;"));
        const QByteArray csv = contentreport::render(report, contentreport::Format::Csv);
        QVERIFY(csv.startsWith(QByteArray("\xef\xbb\xbf", 3)));
        QVERIFY(csv.contains("'=SUM(1,2)"));
        QVERIFY(csv.contains("a,b\"\".txt"));
        QVERIFY(contentreport::render(report, contentreport::Format::Text).contains("query: needle"));
        const QByteArray workbook = contentreport::render(report, contentreport::Format::Excel);
        QVERIFY(workbook.startsWith("PK"));
        mz_zip_archive zip {};
        QVERIFY(mz_zip_reader_init_mem(&zip, workbook.constData(), static_cast<size_t>(workbook.size()), 0));
        QVERIFY(mz_zip_reader_locate_file(&zip, "[Content_Types].xml", nullptr, 0) >= 0);
        for (mz_uint i = 0; i < mz_zip_reader_get_num_files(&zip); ++i) {
            size_t length = 0;
            void* data = mz_zip_reader_extract_to_heap(&zip, i, &length, 0);
            QVERIFY(data);
            const QByteArray bytes(static_cast<const char*>(data), static_cast<qsizetype>(length));
            mz_free(data);
            QXmlStreamReader xml(bytes);
            while (!xml.atEnd()) xml.readNext();
            QVERIFY2(!xml.hasError(), qPrintable(xml.errorString()));
        }
        size_t length = 0;
        void* data = mz_zip_reader_extract_file_to_heap(&zip, "xl/worksheets/sheet2.xml", &length, 0);
        QVERIFY(data);
        const QByteArray sheet(static_cast<const char*>(data), static_cast<qsizetype>(length));
        mz_free(data);
        QVERIFY(sheet.contains("inlineStr"));
        QVERIFY(!sheet.contains("<f>"));
        QVERIFY(sheet.contains("=SUM(1,2)"));
        mz_zip_reader_end(&zip);
    }
    void realPrintToPdf()
    {
        QTemporaryDir dir;
        const HDC dc = ::CreateDCW(L"WINSPOOL", L"Microsoft Print to PDF", nullptr, nullptr);
        if (!dc) QSKIP("Microsoft Print to PDF is not installed");
        contentreport::Report report {u"WinShun search"_s, {u"Isolated test"_s}, {
            {u"Matches"_s, {u"File"_s, u"Text"_s}, {}}}};
        for (int i = 0; i < 250; ++i) report.tables[0].rows.push_back({u"report.txt"_s, u"中文 needle "_s.repeated(20)});
        const auto path = dir.filePath(u"report.pdf"_s).toStdWString();
        const auto result = reportprint::render(dc, report, path.c_str(), {});
        ::DeleteDC(dc);
        QCOMPARE(result, reportprint::Result::Printed);
        QFile file(QString::fromStdWString(path));
        QVERIFY(file.open(QIODevice::ReadOnly));
        QVERIFY(file.read(8).startsWith("%PDF-"));
        QVERIFY(file.size() > 1000);
    }
    void atomicReportFiles()
    {
        QTemporaryDir dir;
        const contentreport::Report report {u"Report"_s, {u"A snapshot"_s}, {{u"Hits"_s, {u"Text"_s}, {{u"中文 needle"_s}}}}};
        for (int i = 0; i < 4; ++i) {
            const auto format = static_cast<contentreport::Format>(i);
            const QString path = dir.filePath(u"报告 %1"_s.arg(i));
            QVERIFY(contentreport::save(report, format, path));
            QFile file(path);
            QVERIFY(file.open(QIODevice::ReadOnly));
            QCOMPARE(file.readAll(), contentreport::render(report, format));
        }
        QVERIFY(QDir(dir.path()).mkdir(u"existing"_s));
        const QString original = dir.filePath(u"existing/original.txt"_s);
        QFile file(original);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("preserve user data"); file.close();
        QVERIFY(!contentreport::save(report, contentreport::Format::Text, dir.filePath(u"existing"_s)));
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), QByteArray("preserve user data"));
    }
    void contentIndexLegacyDocUpgrade()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        FileIndex files;
        const EntryId root = files.add(kNoEntry, "C:", EntryFlag::Directory | EntryFlag::Root);
        const EntryId liveDoc = files.add(root, "a.doc", 0);
        const EntryId emptyDoc = files.add(root, "b.doc", 0);
        const EntryId largeDoc = files.add(root, "c.doc", 0);
        const EntryId liveXls = files.add(root, "d.xls", 0);
        const EntryId liveDocx = files.add(root, "e.docx", 0);
        const EntryId liveTxt = files.add(root, "f.txt", 0);
        const EntryId emptyWps = files.add(root, "g.wps", 0);

        ContentIndex index(dir.path());
        const auto gramsOf = [](const QString& s) { return grams::ofPhrase(s); };
        QVERIFY(index.add(liveDoc, gramsOf(u"合同"_s), false, 1, 0));
        QVERIFY(index.add(emptyDoc, {}, true, 2, 0));
        QVERIFY(index.add(largeDoc, {}, true, 3, 0, {}, true));
        QVERIFY(index.add(liveXls, gramsOf(u"表格"_s), false, 4, 0));
        QVERIFY(index.add(liveDocx, gramsOf(u"报告"_s), false, 5, 0));
        QVERIFY(index.add(liveTxt, gramsOf(u"笔记"_s), false, 6, 0));
        QVERIFY(index.add(emptyWps, {}, true, 7, 0));

        std::vector<EntryId> ids(files.slotCount());
        std::iota(ids.begin(), ids.end(), EntryId {0});
        std::vector<std::uint64_t> segments;
        std::vector<char> saved = index.serialize(ids, segments);
        saved[0] = 8; // v8 snapshot saved before the legacy .doc/.xls extractor fixes

        ContentIndex upgraded(dir.path());
        QVERIFY(upgraded.restore(saved, files.slotCount(), &files));
        QVERIFY(upgraded.takeChanged());
        const auto needOf = [](const ContentIndex& ci, EntryId id) {
            for (const auto& d : ci.documents()) {
                if (d.entry == id)
                    return d.need;
            }
            return ContentIndex::Need::None;
        };
        QCOMPARE(needOf(upgraded, liveDoc), ContentIndex::Need::Read);
        QCOMPARE(needOf(upgraded, emptyDoc), ContentIndex::Need::Read);
        QCOMPARE(needOf(upgraded, liveXls), ContentIndex::Need::Read);
        QCOMPARE(needOf(upgraded, emptyWps), ContentIndex::Need::Read);
        // The v11 upgrade reads every live document once (folded grams),
        // whatever its format; too-large files stay clean. None of these
        // kept a stored text, so none is confirmed from one.
        QCOMPARE(needOf(upgraded, largeDoc), ContentIndex::Need::None);
        QCOMPARE(needOf(upgraded, liveDocx), ContentIndex::Need::Read);
        QCOMPARE(needOf(upgraded, liveTxt), ContentIndex::Need::Read);
        for (const auto& d : upgraded.documents())
            QVERIFY(!d.storedCheck);

        // Once re-saved as v11, restoring again does not dirty anything anew.
        QVERIFY(upgraded.add(liveDoc, gramsOf(u"合同"_s), false, 1, 0));
        QVERIFY(upgraded.add(emptyDoc, gramsOf(u"合同"_s), false, 2, 0));
        QVERIFY(upgraded.add(liveXls, gramsOf(u"表格"_s), false, 4, 0));
        QVERIFY(upgraded.add(emptyWps, gramsOf(u"文档"_s), false, 7, 0));
        QVERIFY(upgraded.add(liveDocx, gramsOf(u"报告"_s), false, 5, 0));
        QVERIFY(upgraded.add(liveTxt, gramsOf(u"笔记"_s), false, 6, 0));
        std::vector<std::uint64_t> segmentsV11;
        const std::vector<char> savedV11 = upgraded.serialize(ids, segmentsV11);
        QCOMPARE(int(savedV11[0]), 11);
        ContentIndex again(dir.path());
        QVERIFY(again.restore(savedV11, files.slotCount(), &files));
        QVERIFY(!again.takeChanged());
        QCOMPARE(needOf(again, liveDoc), ContentIndex::Need::None);
        QCOMPARE(needOf(again, emptyDoc), ContentIndex::Need::None);
        QCOMPARE(needOf(again, liveXls), ContentIndex::Need::None);
        QCOMPARE(needOf(again, emptyWps), ContentIndex::Need::None);
        QCOMPARE(needOf(again, liveDocx), ContentIndex::Need::None);
        QCOMPARE(needOf(again, liveTxt), ContentIndex::Need::None);
    }
    // A v9 state upgrades to v11 once: live documents are read again for
    // the folded grams, empty and too-large ones stand, and the re-saved
    // state is v11 and restores clean.
    void contentIndexV9Upgrade()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        FileIndex files;
        const EntryId root = files.add(kNoEntry, "C:", EntryFlag::Directory | EntryFlag::Root);
        const EntryId liveTxt = files.add(root, "a.txt", 0);
        const EntryId emptyTxt = files.add(root, "b.txt", 0);
        const EntryId largeTxt = files.add(root, "c.txt", 0);
        ContentIndex index(dir.path());
        QVERIFY(index.add(liveTxt, grams::ofPhrase(u"笔记"_s), false, 1, 0));
        QVERIFY(index.add(emptyTxt, {}, true, 2, 0));
        QVERIFY(index.add(largeTxt, {}, true, 3, 0, {}, true));
        std::vector<EntryId> ids(files.slotCount());
        std::iota(ids.begin(), ids.end(), EntryId {0});
        std::vector<std::uint64_t> segments;
        std::vector<char> saved = index.serialize(ids, segments);
        saved[0] = 9; // v9 snapshot from before the extraction/encoding fixes
        ContentIndex upgraded(dir.path());
        QVERIFY(upgraded.restore(saved, files.slotCount(), &files));
        QVERIFY(upgraded.takeChanged()); // upgraded: saved anew as v11
        const auto needOf = [](const ContentIndex& ci, EntryId id) {
            for (const auto& d : ci.documents()) {
                if (d.entry == id)
                    return d.need;
            }
            return ContentIndex::Need::None;
        };
        QCOMPARE(needOf(upgraded, liveTxt), ContentIndex::Need::Read); // folded grams, read once
        QCOMPARE(needOf(upgraded, emptyTxt), ContentIndex::Need::None);
        QCOMPARE(needOf(upgraded, largeTxt), ContentIndex::Need::None);
        QVERIFY(upgraded.add(liveTxt, grams::ofPhrase(u"笔记"_s, true), false, 1, 0));
        std::vector<std::uint64_t> segmentsV11;
        const std::vector<char> savedV11 = upgraded.serialize(ids, segmentsV11);
        QCOMPARE(int(savedV11[0]), 11);
        ContentIndex again(dir.path());
        QVERIFY(again.restore(savedV11, files.slotCount(), &files));
        QVERIFY(!again.takeChanged());
        QCOMPARE(needOf(again, liveTxt), ContentIndex::Need::None);
        QCOMPARE(needOf(again, emptyTxt), ContentIndex::Need::None);
    }

    // A v9 state with stored texts upgrades to v11: live documents are
    // re-read, those with a stored text are confirmed from it where the
    // stamp stands (grams refolded, no file read), a truncated workbook is
    // read again for its tail, and the flag survives a restart until then.
    void contentIndexV11Upgrade()
    {
        QTemporaryDir dir;
        FileIndex files;
        const EntryId root = files.addRoot(dir.path().toStdString());
        const auto doc = [&](const char* name) {
            const QString path = dir.filePath(QString::fromLatin1(name));
            QFile file(path);
            if (!file.open(QIODevice::WriteOnly) || file.write("x") != 1)
                return kNoEntry;
            file.close();
            return files.add(root, name, 0);
        };
        const EntryId txt = doc("a.txt");
        const EntryId ascii = doc("b.docx");
        const EntryId trad = doc("c.docx");
        const EntryId sheet = doc("d.xlsx");
        const EntryId empty = doc("e.txt");
        const EntryId large = doc("f.txt");
        QVERIFY(txt != kNoEntry && ascii != kNoEntry && trad != kNoEntry && sheet != kNoEntry);
        QVERIFY(empty != kNoEntry && large != kNoEntry);
        const doctext::DocText asciiText {"quarterly report\n", {}, {}, false};
        const doctext::DocText tradText {u"圖書館\n"_s.toStdString(), {}, {}, false};
        doctext::DocText sheetText {u"圖書館\n"_s.toStdString(), {}, {}, true};
        sheetText.sheets.push_back("Sheet1");
        std::vector<EntryId> ids(files.slotCount());
        std::iota(ids.begin(), ids.end(), EntryId {0});
        std::vector<char> saved;
        {
            ContentIndex index(dir.path());
            QVERIFY(index.add(txt, grams::ofPhrase(u"笔记"_s), false, 1, 0));
            QVERIFY(index.add(ascii, grams::ofPhrase(u"quarterly"_s), false, 2, 0, ContentIndex::packText(asciiText)));
            QVERIFY(index.add(trad, grams::ofPhrase(u"圖書館"_s), false, 3, 0, ContentIndex::packText(tradText)));
            QVERIFY(index.add(sheet, grams::ofPhrase(u"圖書館"_s), false, 4, 0, ContentIndex::packText(sheetText)));
            QVERIFY(index.add(empty, {}, true, 5, 0));
            QVERIFY(index.add(large, {}, true, 6, 0, {}, true)); // empty, too large: stands
            std::vector<std::uint64_t> segments;
            saved = index.serialize(ids, segments);
            saved[0] = 9;
        } // one index at a time in a directory: its text file is not write-shared

        {
            ContentIndex upgraded(dir.path());
            QVERIFY(upgraded.restore(saved, files.slotCount(), &files));
            QVERIFY(upgraded.takeChanged());
            const auto needOf = [](const ContentIndex& c, EntryId id) {
                for (const auto& d : c.documents()) {
                    if (d.entry == id)
                        return d.need;
                }
                return ContentIndex::Need::None;
            };
            QCOMPARE(needOf(upgraded, txt), ContentIndex::Need::Read);
            QVERIFY(!upgraded.storedCheck(txt)); // no stored text to confirm from
            for (const EntryId id : {ascii, trad, sheet}) {
                QCOMPARE(needOf(upgraded, id), ContentIndex::Need::Read);
                QVERIFY(upgraded.storedCheck(id));
            }
            QCOMPARE(needOf(upgraded, empty), ContentIndex::Need::None);
            QCOMPARE(needOf(upgraded, large), ContentIndex::Need::None);
            // A flagged document is a forced candidate whatever its grams say.
            const ContentIndex::Lookup lookup = upgraded.lookup(u"图书馆"_s);
            QVERIFY(lookup.usable && !lookup.decisive);
            QCOMPARE(lookup.stale, (std::vector<EntryId> {ascii, trad, sheet})); // every flagged one
            QVERIFY(!upgraded.knows(trad));
            QCOMPARE(upgraded.docStamp(trad), std::optional<std::uint32_t> {3});
            const std::optional<doctext::DocText> kept = upgraded.textOf(trad);
            QVERIFY(kept && kept->text == tradText.text);

            upgraded.beginReads();
            const std::uint64_t sequence = upgraded.changeSequence();
            QVERIFY(upgraded.refoldStored(ascii, 2, sequence) == ContentIndex::StoredCheck::Confirmed);
            QVERIFY(upgraded.knows(ascii));
            QVERIFY(upgraded.refoldStored(trad, 99, sequence) == ContentIndex::StoredCheck::Changed);
            QVERIFY(upgraded.storedCheck(trad)); // still owed, at its own stamp
            QVERIFY(upgraded.refoldStored(trad, 3, sequence) == ContentIndex::StoredCheck::Refolded);
            QVERIFY(upgraded.knows(trad));
            // A workbook cut at the old cap is read again, not confirmed.
            QVERIFY(upgraded.refoldStored(sheet, 4, sequence) == ContentIndex::StoredCheck::NeedsRead);
            QVERIFY(upgraded.storedCheck(sheet));
            upgraded.endReads();
            // Refolded, the other spelling is found through the grams alone.
            QVERIFY(upgraded.lookup(u"图书馆"_s).stale == std::vector<EntryId> {sheet});
            const doctext::DocText full {u"圖書館\n尾部內容\n"_s.toStdString(), {}, {}, false};
            QVERIFY(upgraded.add(sheet, grams::ofPhrase(u"尾部內容"_s, true), false, 4, 0,
                ContentIndex::packText(full)));
            QVERIFY(!upgraded.storedCheck(sheet));
        }

        // The flag survives a restart: saved as v11 before its check, a
        // document comes back still flagged.
        std::vector<char> savedPending;
        {
            ContentIndex pending(dir.path());
            QVERIFY(pending.restore(saved, files.slotCount(), &files));
            std::vector<std::uint64_t> pendingSegments;
            savedPending = pending.serialize(ids, pendingSegments);
            QCOMPARE(int(savedPending[0]), 11);
        }
        {
            ContentIndex restarted(dir.path());
            QVERIFY(restarted.restore(savedPending, files.slotCount(), &files));
            QVERIFY(restarted.storedCheck(trad));
        }

        // A stored text lost from its file: the check gives the document
        // back to an ordinary read.
        QTemporaryDir lostDir;
        std::vector<char> lostSaved;
        {
            ContentIndex lost(lostDir.path());
            QVERIFY(lost.add(10, grams::ofPhrase(u"圖書館"_s), false, 7, 0, ContentIndex::packText(tradText)));
            std::vector<EntryId> lostIds(16);
            std::iota(lostIds.begin(), lostIds.end(), EntryId {0});
            std::vector<std::uint64_t> lostSegments;
            lostSaved = lost.serialize(lostIds, lostSegments);
            lostSaved[0] = 9;
        }
        for (const QFileInfo& info : QDir(lostDir.path()).entryInfoList(QDir::Files)) {
            if (!info.fileName().endsWith(u".texts"_s))
                continue;
            QFile file(info.filePath());
            QVERIFY(file.open(QIODevice::ReadWrite));
            QByteArray bytes = file.readAll();
            QVERIFY(bytes.size() > 16);
            bytes[bytes.size() - 1] = char(bytes[bytes.size() - 1] ^ 0x5A);
            file.seek(0);
            QCOMPARE(file.write(bytes), qsizetype(bytes.size()));
            file.close();
        }
        ContentIndex lostUpgraded(lostDir.path());
        QVERIFY(lostUpgraded.restore(lostSaved, 16));
        QVERIFY(lostUpgraded.storedCheck(10));
        lostUpgraded.beginReads();
        QVERIFY(lostUpgraded.refoldStored(10, 7, lostUpgraded.changeSequence())
            == ContentIndex::StoredCheck::TextLost);
        lostUpgraded.endReads();
        QVERIFY(!lostUpgraded.storedCheck(10));
        QVERIFY(!lostUpgraded.knows(10)); // still owed an ordinary read

        // The flag byte is v11's own: the same state claiming v9 is
        // refused. (Last: a refused restore deletes unreferenced files.)
        std::vector<char> refused = savedPending;
        refused[0] = 9;
        QVERIFY(std::find(refused.begin(), refused.end(), char(0x24)) != refused.end()); // kDirty|kStoredCheck
        ContentIndex refusedIndex(dir.path());
        QVERIFY(!refusedIndex.restore(refused, files.slotCount(), &files));
    }

    // An upstream v10 state (64 MiB workbooks, grams unfolded) upgrades the
    // same way, except a workbook whose text was kept whole is confirmed
    // from it, not read again.
    void contentIndexV10Upgrade()
    {
        QTemporaryDir dir;
        FileIndex files;
        const EntryId root = files.addRoot(dir.path().toStdString());
        const auto doc = [&](const char* name) {
            const QString path = dir.filePath(QString::fromLatin1(name));
            QFile file(path);
            if (!file.open(QIODevice::WriteOnly) || file.write("x") != 1)
                return kNoEntry;
            file.close();
            return files.add(root, name, 0);
        };
        const EntryId sheet = doc("book.xlsx");
        const EntryId ascii = doc("a.docx");
        const EntryId txt = doc("a.txt");
        QVERIFY(sheet != kNoEntry && ascii != kNoEntry && txt != kNoEntry);
        doctext::DocText sheetText {u"圖書館\n尾部\n"_s.toStdString(), {}, {}, false};
        sheetText.sheets.push_back("Sheet1");
        const doctext::DocText asciiText {"quarterly report\n", {}, {}, false};
        std::vector<EntryId> ids(files.slotCount());
        std::iota(ids.begin(), ids.end(), EntryId {0});
        std::vector<char> saved;
        {
            ContentIndex index(dir.path());
            QVERIFY(index.add(sheet, grams::ofPhrase(u"圖書館"_s), false, 4, 0, ContentIndex::packText(sheetText)));
            QVERIFY(index.add(ascii, grams::ofPhrase(u"quarterly"_s), false, 2, 0, ContentIndex::packText(asciiText)));
            QVERIFY(index.add(txt, grams::ofPhrase(u"笔记"_s), false, 1, 0));
            std::vector<std::uint64_t> segments;
            saved = index.serialize(ids, segments);
            saved[0] = 10;
        } // one index at a time in a directory: its text file is not write-shared

        ContentIndex upgraded(dir.path());
        QVERIFY(upgraded.restore(saved, files.slotCount(), &files));
        QVERIFY(upgraded.storedCheck(sheet));
        QVERIFY(upgraded.storedCheck(ascii));
        QVERIFY(!upgraded.storedCheck(txt));
        upgraded.beginReads();
        const std::uint64_t sequence = upgraded.changeSequence();
        QVERIFY(upgraded.refoldStored(sheet, 4, sequence) == ContentIndex::StoredCheck::Refolded);
        QVERIFY(upgraded.refoldStored(ascii, 2, sequence) == ContentIndex::StoredCheck::Confirmed);
        upgraded.endReads();
        const ContentIndex::Lookup lookup = upgraded.lookup(u"图书馆"_s);
        QVERIFY(lookup.stale.empty());
        bool found = false;
        for (const std::uint32_t k : lookup.known)
            found = found || (k & ~ContentIndex::Lookup::kMatch) == sheet;
        QVERIFY(found);
    }

    void contentIndexerDocumentDiagnostics()
    {
        if (!QFile::exists(QString::fromStdWString(DocExtractor::programPath())))
            QSKIP("WinShunExtract.exe is not built with this preset");
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        QTemporaryDir profile;
        QVERIFY(profile.isValid());
        diagnostics::initialize(profile.path());
        const auto disableLog = qScopeGuard([] { diagnostics::initialize({}); });

        const QString rootPath = QDir::toNativeSeparators(tmp.path());
        const std::string rootName = rootPath.toStdString();
        auto index = std::make_shared<FileIndex>();
        EntryId root = kNoEntry;
        {
            auto lock = index->writeLock();
            root = index->add(kNoEntry, rootName, EntryFlag::Directory | EntryFlag::Root);
        }
        const auto make = [&](const QString& name, const QByteArray& bytes) {
            QFile f(tmp.filePath(name));
            if (!f.open(QIODevice::WriteOnly) || f.write(bytes) != bytes.size())
                return kNoEntry;
            auto lock = index->writeLock();
            return index->add(root, name.toStdString(), 0);
        };
        // One readable RTF .doc, one unsupported binary .doc, one broken CFB .doc (truncated header).
        const EntryId good = make(u"secret_good_name.doc"_s,
            QByteArrayLiteral("{\\rtf1\\ansi\\ansicpg936\\pard \\'ba\\'cf\\'cd\\'ac\\par}"));
        const EntryId unsupported = make(u"secret_unsup_name.doc"_s, QByteArray("\x01\x02\x00\x04 binary", 11));
        const EntryId broken = make(u"secret_broken_name.doc"_s,
            QByteArray("\xD0\xCF\x11\xE0\xA1\xB1\x1A\xE1", 8) + QByteArray(64, '\0'));
        QVERIFY(good != kNoEntry && unsupported != kNoEntry && broken != kNoEntry);

        {
            DocExtractor extractor(1, DocExtractor::Priority::Normal);
            const ContentIndexer::FileText b = ContentIndexer::readFile(
                QDir::toNativeSeparators(tmp.filePath(u"secret_broken_name.doc"_s)).toStdWString(), 0, {}, &extractor);
            QCOMPARE(b.outcome, ContentIndexer::Outcome::Empty);
            QCOMPARE(b.extractStatus, extractproto::Status::Broken);
            const ContentIndexer::FileText u = ContentIndexer::readFile(
                QDir::toNativeSeparators(tmp.filePath(u"secret_unsup_name.doc"_s)).toStdWString(), 0, {}, &extractor);
            QCOMPARE(u.outcome, ContentIndexer::Outcome::Empty);
            QCOMPARE(u.extractStatus, extractproto::Status::Unsupported);
        }

        auto content = std::make_shared<ContentIndex>(tmp.filePath(u"content"_s));
        ContentIndexer::Source source;
        source.index = [&] { return index; };
        source.volumes = [&] { return std::vector<ContentIndexer::Volume> {{rootName, false}}; };
        source.ready = [] { return true; };
        ContentIndexer::Options options;
        options.extensions = {};
        options.documents = true;
        using namespace std::chrono_literals;
        ContentIndexer indexer(content, source, options, {0ms, 0ms, 1h, 0ms});
        indexer.wake();
        const auto waitFor = [](const auto& done) {
            for (int i = 0; i < 1000 && !done(); ++i)
                std::this_thread::sleep_for(10ms);
            return done();
        };
        QVERIFY(waitFor([&] {
            return content->knows(good) && content->knows(unsupported) && content->knows(broken) && !indexer.reading();
        }));
        QVERIFY(ws::diagnostics::flush());
        QJsonObject foundEvent;
        bool leakedName = false;
        for (const auto& file : diagnostics::current()->snapshot()) {
            if (file.bytes.contains("secret_good_name") || file.bytes.contains("secret_unsup_name")
                || file.bytes.contains("secret_broken_name"))
                leakedName = true;
            for (const QByteArray& line : file.bytes.split('\n')) {
                if (line.trimmed().isEmpty())
                    continue;
                const QJsonObject obj = QJsonDocument::fromJson(line).object();
                if (obj.value(u"event"_s).toString() == u"content-document-outcomes"_s)
                    foundEvent = obj;
            }
        }
        QVERIFY(!leakedName);
        QVERIFY(!foundEvent.isEmpty());
        const QJsonObject details = foundEvent.value(u"details"_s).toObject();
        QCOMPARE(details.value(u"non_ok"_s).toInt(), 2);
        const QJsonObject docStats = details.value(u"by_extension"_s).toObject().value(u"doc"_s).toObject();
        QCOMPARE(docStats.value(u"ok"_s).toInt(), 1);
        QCOMPARE(docStats.value(u"unsupported"_s).toInt(), 1);
        QCOMPARE(docStats.value(u"broken"_s).toInt(), 1);

        // Native .rtf files are first-class documents (size limit + WinShunExtract indexing).
        QVERIFY(isDocumentPath(L"D:\\Notes\\会议纪要.RTF"));
        QCOMPARE(ContentSizeLimits::kindOf("rtf"), ContentSizeLimits::Document);
        const EntryId rtfEntry = make(u"meeting.rtf"_s,
            QByteArrayLiteral("{\\rtf1\\ansi\\ansicpg936\\pard \\'bb\\'e1\\'d2\\'e9\\'bc\\'cd\\'d2\\'aa\\par}"));
        QVERIFY(rtfEntry != kNoEntry);
        {
            DocExtractor extractor(1, DocExtractor::Priority::Normal);
            const ContentIndexer::FileText rtfRead = ContentIndexer::readFile(
                QDir::toNativeSeparators(tmp.filePath(u"meeting.rtf"_s)).toStdWString(), 0, {}, &extractor);
            QCOMPARE(rtfRead.outcome, ContentIndexer::Outcome::Indexed);
            QCOMPARE(rtfRead.extractStatus, extractproto::Status::Ok);
            QVERIFY(rtfRead.document && QString::fromStdString(rtfRead.document->text).contains(u"会议纪要"_s));
        }
    }
    void tableProtocolRoundTripAndValidation()
    {
        tableproto::Workbook wb;
        wb.truncated = true;
        tableproto::Sheet s;
        s.name = "华东订单";
        s.maxCol = 27;
        s.rows.push_back({2, {{0, "订单号"}, {3, "金额"}, {26, "备注"}}});
        s.rows.push_back({10, {{0, "ORD-01"}, {26, "加急"}}});
        wb.sheets.push_back(std::move(s));

        const std::string bytes = tableproto::serialize(wb);
        const auto parsed = tableproto::parse(bytes);
        QVERIFY(parsed.has_value());
        QVERIFY(parsed->truncated);
        QCOMPARE(parsed->sheets.size(), 1u);
        QCOMPARE(parsed->sheets[0].name, std::string("华东订单"));
        QCOMPARE(parsed->sheets[0].maxCol, static_cast<std::uint16_t>(27));
        QCOMPARE(parsed->sheets[0].rows.size(), 2u);
        QCOMPARE(parsed->sheets[0].rows[0].cells[2].col, static_cast<std::uint16_t>(26));
        QCOMPARE(parsed->sheets[0].rows[1].cells[1].text, std::string("加急"));

        // Reject malformed inputs from untrusted child process.
        QVERIFY(!tableproto::parse(std::string_view(bytes).substr(0, bytes.size() - 1)).has_value());
        std::string extra = bytes + "x";
        QVERIFY(!tableproto::parse(extra).has_value());
        std::string badMagic = bytes;
        badMagic[0] = 'X';
        QVERIFY(!tableproto::parse(badMagic).has_value());
        tableproto::Workbook badCol;
        badCol.sheets.push_back({"S", 0, {{1, {{static_cast<std::uint16_t>(tableproto::kMaxCol + 1), "x"}}}}});
        QVERIFY(!tableproto::parse(tableproto::serialize(badCol)).has_value());
    }
    void structProtocolRoundTripAndValidation()
    {
        structproto::Document doc;
        doc.truncated = true;
        doc.blocks.push_back({structproto::Kind::Heading, 2, -1, "第二章 标题"});
        doc.blocks.push_back({structproto::Kind::Para, 0, -1, "正文 😀 一段"});
        doc.blocks.push_back({structproto::Kind::ListItem, 3, -1, "嵌套条目"});
        doc.blocks.push_back({structproto::Kind::Quote, 1, -1, "引文"});
        doc.blocks.push_back({structproto::Kind::Chapter, 0, -1, "第三章"});
        doc.blocks.push_back({structproto::Kind::Image, 0, -1, "插图说明"});
        const std::string bytes = structproto::serialize(doc);
        const auto parsed = structproto::parse(bytes);
        QVERIFY(parsed.has_value());
        QVERIFY(parsed->truncated);
        QCOMPARE(parsed->blocks.size(), 6u);
        QCOMPARE(parsed->blocks[0].kind, structproto::Kind::Heading);
        QCOMPARE(int(parsed->blocks[0].level), 2);
        QCOMPARE(parsed->blocks[1].text, std::string("正文 😀 一段"));
        QCOMPARE(int(parsed->blocks[2].level), 3);
        QCOMPARE(parsed->blocks[5].imageIndex, -1);

        // Reject malformed inputs from the untrusted child process: cut
        // short, trailing bytes, bad magic, an unknown kind, a heading
        // level out of range, a picture index on a paragraph, invalid
        // UTF-8, and a block past the character cap.
        QVERIFY(!structproto::parse(std::string_view(bytes).substr(0, bytes.size() - 1)).has_value());
        QVERIFY(!structproto::parse(bytes + "x").has_value());
        std::string bad = bytes;
        bad[0] = 'X';
        QVERIFY(!structproto::parse(bad).has_value());
        bad = bytes;
        bad[16] = 99; // the first block's kind
        QVERIFY(!structproto::parse(bad).has_value());
        bad = bytes;
        bad[17] = 0; // a heading's level
        QVERIFY(!structproto::parse(bad).has_value());
        bad = bytes;
        bad[17] = 7;
        QVERIFY(!structproto::parse(bad).has_value());
        structproto::Document badUtf8;
        badUtf8.blocks.push_back({structproto::Kind::Para, 0, -1, std::string("ok\xFF", 3)});
        // serialize cuts at the malformed byte; a hand-made payload with it
        // whole is refused.
        std::string payload = structproto::serialize(badUtf8);
        QCOMPARE(structproto::parse(payload)->blocks[0].text, std::string("ok"));
        payload += '\xFF';
        payload[24] = 3; // textBytes of the only block (header 16 + 8)
        QVERIFY(!structproto::parse(payload).has_value());

        // The caps: one block cut at 64K characters and said, the text
        // total and the block count held, whatever the builder is fed.
        structproto::Builder builder;
        QVERIFY(builder.add(structproto::Kind::Para, 0, std::string(structproto::kMaxBlockChars + 10, 'a')));
        QVERIFY(builder.document().truncated);
        QCOMPARE(builder.document().blocks[0].text.size(), structproto::kMaxBlockChars);
        structproto::Builder many;
        for (int i = 0; i < 300; ++i)
            many.add(structproto::Kind::Para, 0, std::string(60'000, 'b'));
        QVERIFY(many.document().truncated);
        std::size_t total = 0;
        for (const auto& block : many.document().blocks)
            total += block.text.size();
        QVERIFY(total <= structproto::kMaxTextBytes);
        QVERIFY(structproto::parse(structproto::serialize(many.document())).has_value());
    }
    void epubStructBlocks()
    {
        // A real .epub: two spine chapters, headings, a nested list, a
        // quote, a stylesheet that must not be read, and a manifest entry
        // climbing out with ../ that must be refused (its page is skipped,
        // the book still reads).
        mz_zip_archive zip {};
        QVERIFY(mz_zip_writer_init_heap(&zip, 0, 0));
        const auto put = [&](const char* name, const QByteArray& bytes) {
            return mz_zip_writer_add_mem(&zip, name, bytes.constData(), static_cast<size_t>(bytes.size()), MZ_BEST_SPEED);
        };
        QVERIFY(put("mimetype", "application/epub+zip"));
        QVERIFY(put("META-INF/container.xml",
            "<?xml version=\"1.0\"?><container><rootfiles>"
            "<rootfile full-path=\"OEBPS/content.opf\"/></rootfiles></container>"));
        QVERIFY(put("OEBPS/content.opf",
            u"<?xml version=\"1.0\"?><package><metadata><title>结构之书</title><creator>作者甲</creator></metadata>"
            "<manifest>"
            "<item id=\"c1\" href=\"Text/ch1.xhtml\" media-type=\"application/xhtml+xml\"/>"
            "<item id=\"c2\" href=\"Text/ch2.xhtml\" media-type=\"application/xhtml+xml\"/>"
            "<item id=\"evil\" href=\"../evil.xhtml\" media-type=\"application/xhtml+xml\"/>"
            "<item id=\"css\" href=\"Styles/book.css\" media-type=\"text/css\"/>"
            "</manifest><spine><itemref idref=\"c1\"/><itemref idref=\"evil\"/><itemref idref=\"c2\"/></spine></package>"_s.toUtf8()));
        QVERIFY(put("OEBPS/Styles/book.css", "p { content: 'CSSSECRET'; }"));
        QVERIFY(put("OEBPS/Text/ch1.xhtml",
            u"<html><head><title>第一章</title><style>.x{content:'STYLESECRET'}</style></head><body>"
            "<h1>第一章 起点</h1><p>第一段 &amp; 实体。</p><h2>小节</h2>"
            "<ul><li>条目一<ul><li>嵌套条目</li></ul></li><li>条目二</li></ul>"
            "<blockquote><p>引文一段</p></blockquote>"
            "<script>var s='SCRIPTSECRET';</script></body></html>"_s.toUtf8()));
        QVERIFY(put("evil.xhtml", u"<html><body><h1>EVILSECRET</h1></body></html>"_s.toUtf8()));
        QVERIFY(put("OEBPS/Text/ch2.xhtml",
            u"<html><body><p>第二章没有标题的第一段。</p><h3>深层标题</h3></body></html>"_s.toUtf8()));
        void* raw = nullptr;
        size_t len = 0;
        QVERIFY(mz_zip_writer_finalize_heap_archive(&zip, &raw, &len));
        const std::string epub(static_cast<const char*>(raw), len);
        mz_free(raw);
        mz_zip_writer_end(&zip);

        extract::MemorySource mem(epub);
        structproto::Document doc;
        QCOMPARE(extract::extractStruct(mem, 936, doc), extract::Status::Ok);
        const auto kindAt = [&](std::size_t i) { return doc.blocks.at(i).kind; };
        const auto textAt = [&](std::size_t i) { return doc.blocks.at(i).text; };
        // Title, author, chapter (named by its h1, not said twice), body.
        QCOMPARE(kindAt(0), structproto::Kind::Heading);
        QCOMPARE(textAt(0), std::string("结构之书"));
        QCOMPARE(textAt(1), std::string("作者甲"));
        QCOMPARE(kindAt(2), structproto::Kind::Chapter);
        QCOMPARE(textAt(2), std::string("第一章 起点"));
        QCOMPARE(kindAt(3), structproto::Kind::Para);
        QCOMPARE(textAt(3), std::string("第一段 & 实体。"));
        QCOMPARE(kindAt(4), structproto::Kind::Heading);
        QCOMPARE(int(doc.blocks.at(4).level), 2);
        QCOMPARE(kindAt(5), structproto::Kind::ListItem);
        QCOMPARE(int(doc.blocks.at(5).level), 1);
        QCOMPARE(kindAt(6), structproto::Kind::ListItem);
        QCOMPARE(int(doc.blocks.at(6).level), 2);
        QCOMPARE(textAt(6), std::string("嵌套条目"));
        QCOMPARE(kindAt(8), structproto::Kind::Quote);
        QCOMPARE(textAt(8), std::string("引文一段"));
        // The ../ entry is refused; the second chapter is numbered.
        QCOMPARE(kindAt(9), structproto::Kind::Chapter);
        QCOMPARE(textAt(9), std::string("第 2 章"));
        QCOMPARE(kindAt(10), structproto::Kind::Para);
        QCOMPARE(kindAt(11), structproto::Kind::Heading);
        QCOMPARE(int(doc.blocks.at(11).level), 3);
        QCOMPARE(doc.blocks.size(), 12u);
        for (const auto& block : doc.blocks) {
            QVERIFY(block.text.find("SECRET") == std::string::npos);
        }
        // And the whole document crosses the protocol.
        QVERIFY(structproto::parse(structproto::serialize(doc)).has_value());
        // Not an EPUB: no structured reader, the caller shows its text.
        extract::MemorySource plain("hello");
        structproto::Document none;
        QCOMPARE(extract::extractStruct(plain, 936, none), extract::Status::Unsupported);
    }
    void docxStructBlocks()
    {
        // A real .docx: a custom heading style based on a built-in one, a
        // direct outline level, a basedOn cycle and a chain past 32 hops
        // (both no heading), list levels from numPr and from a style, a
        // table, saved page breaks (hard and as laid out, counted once),
        // and footnotes, a comment, a header and a footer set after the
        // body, labelled. Deleted and field text is not the document's.
        QString deepStyles;
        for (int i = 0; i <= 40; ++i) {
            deepStyles += u"<w:style w:type=\"paragraph\" w:styleId=\"Deep%1\"><w:name w:val=\"deep %1\"/>"_s.arg(i);
            if (i < 40)
                deepStyles += u"<w:basedOn w:val=\"Deep%1\"/>"_s.arg(i + 1);
            else
                deepStyles += u"<w:pPr><w:outlineLvl w:val=\"0\"/></w:pPr>"_s;
            deepStyles += u"</w:style>"_s;
        }
        const auto makeZip = [](const std::initializer_list<std::pair<const char*, QByteArray>>& parts) {
            mz_zip_archive zip {};
            mz_zip_writer_init_heap(&zip, 0, 0);
            for (const auto& [name, bytes] : parts)
                mz_zip_writer_add_mem(&zip, name, bytes.constData(), static_cast<size_t>(bytes.size()), MZ_BEST_SPEED);
            void* raw = nullptr;
            size_t len = 0;
            mz_zip_writer_finalize_heap_archive(&zip, &raw, &len);
            const std::string out(static_cast<const char*>(raw), len);
            mz_free(raw);
            mz_zip_writer_end(&zip);
            return out;
        };
        const QByteArray relsHead = "<?xml version=\"1.0\"?>"
            "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">";
        const std::string docx = makeZip({
            {"_rels/.rels", relsHead
                + "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument\" Target=\"word/document.xml\"/>"
                  "</Relationships>"},
            {"word/_rels/document.xml.rels", relsHead
                + "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/styles\" Target=\"styles.xml\"/>"
                  "<Relationship Id=\"rId2\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/footnotes\" Target=\"footnotes.xml\"/>"
                  "<Relationship Id=\"rId3\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/comments\" Target=\"comments.xml\"/>"
                  "<Relationship Id=\"rId4\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/header\" Target=\"header1.xml\"/>"
                  "<Relationship Id=\"rId5\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/footer\" Target=\"footer1.xml\"/>"
                  "</Relationships>"},
            {"word/styles.xml", (u"<?xml version=\"1.0\"?><w:styles xmlns:w=\"urn:w\">"
                "<w:style w:type=\"paragraph\" w:styleId=\"Heading2\"><w:name w:val=\"heading 2\"/>"
                "<w:pPr><w:outlineLvl w:val=\"1\"/></w:pPr></w:style>"
                "<w:style w:type=\"paragraph\" w:styleId=\"BaseHead\"><w:name w:val=\"基础标题\"/>"
                "<w:basedOn w:val=\"Heading2\"/></w:style>"
                "<w:style w:type=\"paragraph\" w:styleId=\"MyHead\"><w:name w:val=\"我的标题\"/>"
                "<w:basedOn w:val=\"BaseHead\"/></w:style>"
                "<w:style w:type=\"paragraph\" w:styleId=\"CycleA\"><w:name w:val=\"cycle a\"/>"
                "<w:basedOn w:val=\"CycleB\"/></w:style>"
                "<w:style w:type=\"paragraph\" w:styleId=\"CycleB\"><w:name w:val=\"cycle b\"/>"
                "<w:basedOn w:val=\"CycleA\"/></w:style>"
                "<w:style w:type=\"paragraph\" w:styleId=\"ListStyle\"><w:name w:val=\"清单样式\"/>"
                "<w:pPr><w:numPr><w:ilvl w:val=\"2\"/></w:numPr></w:pPr></w:style>"_s
                + deepStyles + u"</w:styles>"_s).toUtf8()},
            {"word/document.xml", u"<?xml version=\"1.0\"?><w:document xmlns:w=\"urn:w\"><w:body>"
                "<w:p><w:pPr><w:pStyle w:val=\"MyHead\"/></w:pPr><w:r><w:t>自定义标题</w:t></w:r></w:p>"
                "<w:p><w:pPr><w:outlineLvl w:val=\"0\"/></w:pPr><w:r><w:t>直接大纲标题</w:t></w:r></w:p>"
                "<w:p><w:pPr><w:pStyle w:val=\"Heading3\"/></w:pPr><w:r><w:t>内置三级</w:t></w:r></w:p>"
                "<w:p><w:pPr><w:pStyle w:val=\"CycleA\"/></w:pPr><w:r><w:t>环样式段落</w:t></w:r></w:p>"
                "<w:p><w:pPr><w:pStyle w:val=\"Deep0\"/></w:pPr><w:r><w:t>深链段落</w:t></w:r></w:p>"
                "<w:p><w:pPr><w:pStyle w:val=\"Heading2\"/><w:outlineLvl w:val=\"9\"/></w:pPr>"
                "<w:r><w:t>大纲九级正文</w:t></w:r></w:p>"
                "<w:p><w:pPr><w:numPr><w:ilvl w:val=\"0\"/></w:numPr></w:pPr><w:r><w:t>条目一</w:t></w:r></w:p>"
                "<w:p><w:pPr><w:numPr><w:ilvl w:val=\"1\"/></w:numPr></w:pPr><w:r><w:t>条目二</w:t></w:r></w:p>"
                "<w:p><w:pPr><w:pStyle w:val=\"ListStyle\"/></w:pPr><w:r><w:t>样式条目</w:t></w:r></w:p>"
                "<w:tbl><w:tr><w:tc><w:p><w:r><w:t>甲一</w:t></w:r></w:p><w:p><w:r><w:t>甲二</w:t></w:r></w:p></w:tc>"
                "<w:tc><w:p><w:r><w:t>乙</w:t></w:r></w:p></w:tc></w:tr>"
                "<w:tr><w:tc><w:p><w:r><w:t>丙</w:t></w:r></w:p></w:tc><w:tc><w:p/></w:tc></w:tr></w:tbl>"
                "<w:p><w:r><w:t>第一页末</w:t></w:r><w:r><w:br w:type=\"page\"/></w:r>"
                "<w:r><w:lastRenderedPageBreak/></w:r></w:p>"
                "<w:p><w:r><w:t>第二页首</w:t></w:r><w:r><w:footnoteReference w:id=\"1\"/></w:r>"
                "<w:del><w:r><w:delText>DELETEDSECRET</w:delText></w:r></w:del>"
                "<w:r><w:instrText>FIELDSECRET</w:instrText></w:r></w:p>"
                "<w:p><w:pPr><w:pStyle w:val=\"Heading1\"/><w:pageBreakBefore/></w:pPr>"
                "<w:r><w:t>第三页标题</w:t></w:r></w:p>"
                "<w:p><w:r><w:br w:type=\"page\"/></w:r></w:p>"
                "</w:body></w:document>"_s.toUtf8()},
            {"word/footnotes.xml", u"<?xml version=\"1.0\"?><w:footnotes xmlns:w=\"urn:w\">"
                "<w:footnote w:type=\"separator\" w:id=\"0\"><w:p><w:r><w:separator/></w:r></w:p></w:footnote>"
                "<w:footnote w:id=\"1\"><w:p><w:r><w:t>脚注内容</w:t></w:r></w:p></w:footnote>"
                "</w:footnotes>"_s.toUtf8()},
            {"word/comments.xml", u"<?xml version=\"1.0\"?><w:comments xmlns:w=\"urn:w\">"
                "<w:comment w:id=\"0\" w:author=\"张三\"><w:p><w:r><w:t>批注内容</w:t></w:r></w:p></w:comment>"
                "</w:comments>"_s.toUtf8()},
            {"word/header1.xml", u"<?xml version=\"1.0\"?><w:hdr xmlns:w=\"urn:w\">"
                "<w:p><w:r><w:t>页眉内容</w:t></w:r></w:p></w:hdr>"_s.toUtf8()},
            {"word/footer1.xml", u"<?xml version=\"1.0\"?><w:ftr xmlns:w=\"urn:w\">"
                "<w:p><w:r><w:t>页脚内容</w:t></w:r></w:p></w:ftr>"_s.toUtf8()},
        });
        extract::MemorySource mem(docx);
        structproto::Document doc;
        QCOMPARE(extract::extractStruct(mem, 936, doc), extract::Status::Ok);
        const auto kindAt = [&](std::size_t i) { return doc.blocks.at(i).kind; };
        const auto textAt = [&](std::size_t i) { return doc.blocks.at(i).text; };
        const auto levelAt = [&](std::size_t i) { return int(doc.blocks.at(i).level); };
        QCOMPARE(doc.blocks.size(), 25u);
        QCOMPARE(kindAt(0), structproto::Kind::PageBreak);
        QCOMPARE(textAt(0), std::string("第 1 页（分页按文件保存时的标记）"));
        QCOMPARE(kindAt(1), structproto::Kind::Heading);
        QCOMPARE(levelAt(1), 2);
        QCOMPARE(textAt(1), std::string("自定义标题"));
        QCOMPARE(kindAt(2), structproto::Kind::Heading);
        QCOMPARE(levelAt(2), 1);
        QCOMPARE(kindAt(3), structproto::Kind::Heading);
        QCOMPARE(levelAt(3), 3);
        QCOMPARE(kindAt(4), structproto::Kind::Para); // the basedOn cycle
        QCOMPARE(kindAt(5), structproto::Kind::Para); // the chain past 32 hops
        QCOMPARE(kindAt(6), structproto::Kind::Para); // outlineLvl 9 is body text
        QCOMPARE(kindAt(7), structproto::Kind::ListItem);
        QCOMPARE(levelAt(7), 1);
        QCOMPARE(kindAt(8), structproto::Kind::ListItem);
        QCOMPARE(levelAt(8), 2);
        QCOMPARE(kindAt(9), structproto::Kind::ListItem);
        QCOMPARE(levelAt(9), 3);
        QCOMPARE(kindAt(10), structproto::Kind::TableRow);
        QCOMPARE(textAt(10), std::string("甲一 甲二\t乙"));
        QCOMPARE(kindAt(11), structproto::Kind::TableRow);
        QCOMPARE(textAt(11), std::string("丙\t"));
        QCOMPARE(textAt(12), std::string("第一页末"));
        QCOMPARE(kindAt(13), structproto::Kind::PageBreak); // hard and laid-out breaks counted once
        QCOMPARE(textAt(13), std::string("第 2 页"));
        QCOMPARE(textAt(14), std::string("第二页首"));
        QCOMPARE(kindAt(15), structproto::Kind::PageBreak);
        QCOMPARE(textAt(15), std::string("第 3 页"));
        QCOMPARE(kindAt(16), structproto::Kind::Heading);
        QCOMPARE(levelAt(16), 1);
        QCOMPARE(kindAt(17), structproto::Kind::Note);
        QCOMPARE(textAt(17), std::string("脚注："));
        QCOMPARE(textAt(18), std::string("[1] 脚注内容"));
        QCOMPARE(textAt(19), std::string("批注："));
        QCOMPARE(textAt(20), std::string("张三：批注内容"));
        QCOMPARE(textAt(21), std::string("页眉："));
        QCOMPARE(textAt(22), std::string("页眉内容"));
        QCOMPARE(textAt(23), std::string("页脚："));
        QCOMPARE(textAt(24), std::string("页脚内容"));
        for (const auto& block : doc.blocks)
            QVERIFY(block.text.find("SECRET") == std::string::npos);
        QVERIFY(structproto::parse(structproto::serialize(doc)).has_value());

        // No styles.xml and no page marks: built-in style names still
        // head, and no page is claimed.
        const std::string plain = makeZip({
            {"_rels/.rels", relsHead
                + "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument\" Target=\"word/document.xml\"/>"
                  "</Relationships>"},
            {"word/document.xml", u"<?xml version=\"1.0\"?><w:document xmlns:w=\"urn:w\"><w:body>"
                "<w:p><w:pPr><w:pStyle w:val=\"Heading1\"/></w:pPr><w:r><w:t>无样式标题</w:t></w:r></w:p>"
                "<w:p><w:r><w:t>正文一段</w:t></w:r></w:p></w:body></w:document>"_s.toUtf8()},
        });
        extract::MemorySource plainMem(plain);
        structproto::Document plainDoc;
        QCOMPARE(extract::extractStruct(plainMem, 936, plainDoc), extract::Status::Ok);
        QCOMPARE(plainDoc.blocks.size(), 2u);
        QCOMPARE(plainDoc.blocks[0].kind, structproto::Kind::Heading);
        QCOMPARE(int(plainDoc.blocks[0].level), 1);
        QCOMPARE(plainDoc.blocks[1].kind, structproto::Kind::Para);

        // A workbook has no structured reader: its table face is shown.
        const std::string book = makeZip({
            {"_rels/.rels", relsHead
                + "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument\" Target=\"xl/workbook.xml\"/>"
                  "</Relationships>"},
            {"xl/workbook.xml", QByteArray("<?xml version=\"1.0\"?><workbook/>")},
        });
        extract::MemorySource bookMem(book);
        structproto::Document bookDoc;
        QCOMPARE(extract::extractStruct(bookMem, 936, bookDoc), extract::Status::Unsupported);

        // A row of empty cells past the count cap, and a paragraph of
        // pictures with huge alt words: both gather capped (count and
        // bytes), show what fits, and say the cut.
        {
            std::string cells = "<w:tr><w:tc><w:p><w:r><w:t>x</w:t></w:r></w:p></w:tc>";
            for (int i = 0; i < 20'000; ++i)
                cells += "<w:tc><w:p/></w:tc>";
            cells += "</w:tr>";
            std::string pics;
            for (int i = 0; i < 2'000; ++i) {
                pics += "<w:r><w:drawing><wp:docPr descr=\"" + std::string(10'000, 'a')
                    + "\"/><a:blip r:link=\"rId9\"/></w:drawing></w:r>";
            }
            const std::string wide = makeZip({
                {"_rels/.rels", relsHead
                    + "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument\" Target=\"word/document.xml\"/>"
                      "</Relationships>"},
                {"word/document.xml", QByteArray("<?xml version=\"1.0\"?>"
                    "<w:document xmlns:w=\"urn:w\" xmlns:wp=\"urn:wp\" xmlns:a=\"urn:a\" "
                    "xmlns:r=\"urn:r\"><w:body><w:tbl>")
                    + QByteArray::fromStdString(cells)
                    + "</w:tbl><w:p>" + QByteArray::fromStdString(pics)
                    + "</w:p></w:body></w:document>"},
            });
            extract::MemorySource mem(wide);
            structproto::Document doc;
            QCOMPARE(extract::extractStruct(mem, 936, doc), extract::Status::Ok);
            QVERIFY(doc.truncated);
            QVERIFY(doc.blocks.size() <= structproto::kMaxBlocks);
            QCOMPARE(doc.blocks.at(0).kind, structproto::Kind::TableRow);
        }

        // Bare ampersands by the hundred thousand, in an attribute
        // (within the tag cap) and in text: entity decoding looks a
        // window ahead, not to the end of the string each time. The
        // boundary entities either side of the length cap.
        {
            const std::string attrDoc = makeZip({
                {"_rels/.rels", relsHead
                    + "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument\" Target=\"word/document.xml\"/>"
                      "</Relationships>"},
                {"word/document.xml", QByteArray("<?xml version=\"1.0\"?>"
                    "<w:document xmlns:w=\"urn:w\" xmlns:wp=\"urn:wp\" xmlns:a=\"urn:a\" "
                    "xmlns:r=\"urn:r\"><w:body><w:p><w:r><w:drawing><wp:docPr descr=\"")
                    + QByteArray(900 * 1024, '&')
                    + "\"/><a:blip r:link=\"rId9\"/></w:drawing></w:r></w:p></w:body></w:document>"},
            });
            extract::MemorySource attrMem(attrDoc);
            structproto::Document attrBlocks;
            QCOMPARE(extract::extractStruct(attrMem, 936, attrBlocks), extract::Status::Ok);
            QVERIFY(!attrBlocks.blocks.empty());
            QCOMPARE(attrBlocks.blocks.at(0).kind, structproto::Kind::Image);
            QVERIFY(attrBlocks.blocks.at(0).text.starts_with("&&&"));

            const std::string textDoc = makeZip({
                {"_rels/.rels", relsHead
                    + "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument\" Target=\"word/document.xml\"/>"
                      "</Relationships>"},
                {"word/document.xml", QByteArray("<?xml version=\"1.0\"?>"
                    "<w:document xmlns:w=\"urn:w\"><w:body><w:p><w:r><w:t>")
                    + QByteArray(1024 * 1024, '&')
                    + "</w:t></w:r></w:p>"
                    "<w:p><w:r><w:t>&#0000000065;&#00000000065;</w:t></w:r></w:p>"
                    "</w:body></w:document>"},
            });
            extract::MemorySource textMem(textDoc);
            structproto::Document textBlocks;
            QCOMPARE(extract::extractStruct(textMem, 936, textBlocks), extract::Status::Ok);
            QVERIFY(textBlocks.blocks.size() >= 2);
            QVERIFY(textBlocks.blocks.at(0).text.find('&') != std::string::npos);
            QCOMPARE(textBlocks.blocks.at(1).text, std::string("A&#00000000065;"));
        }
    }
    void rtfPptStructBlocks()
    {
        using Kind = structproto::Kind;
        const auto check = [](const structproto::Document& doc, std::size_t i, Kind kind, int level,
                                 const char* text) {
            return i < doc.blocks.size() && doc.blocks[i].kind == kind && doc.blocks[i].level == level
                && doc.blocks[i].text == text;
        };

        // RTF: a custom heading style based on heading 1, a direct outline
        // level (9 is body text over a heading style), list levels, a
        // table row, a page break, a footnote after its paragraph, a
        // header set after the body, and a picture that is no picture
        // (its bytes are not a PNG) left as a placeholder in place.
        const std::string rtf = "{\\rtf1\\ansi\\ansicpg936\\deff0"
            "{\\fonttbl{\\f0\\fnil\\fcharset134 SimSun;}}"
            "{\\stylesheet{\\s1\\sbasedon0\\snext0 heading 1;}"
            "{\\s2\\sbasedon1\\snext0 \\u25105\\u30340\\u26631\\u39064;}"
            "{\\*\\cs10 \\additive Default Paragraph Font;}"
            "{\\s3\\sbasedon0\\outlinelevel1 \\u23567\\u33410;}}"
            "{\\header \\pard\\plain \\u39029\\u30473\\u25991\\u23383\\par}"
            "\\pard\\plain \\s2 \\u31532\\u19968\\u31456\\u26631\\u39064\\par"
            "\\pard\\plain \\u27491\\u25991\\u19968\\u27573\\u12290{\\footnote \\pard\\plain \\u33050\\u27880\\u20869\\u23481\\par}\\par"
            "\\pard\\plain\\outlinelevel0 \\u30452\\u25509\\u22823\\u32434\\par"
            "\\pard\\plain\\outlinelevel9\\s1 \\u34987\\u21387\\u25104\\u27491\\u25991\\par"
            "\\pard\\plain\\ls1\\ilvl0 \\u26465\\u30446\\u19968\\par"
            "\\pard\\plain\\ls1\\ilvl1 \\u23884\\u22871\\u26465\\u30446\\par"
            "\\pard\\plain\\intbl \\u30002\\cell \\u20057\\cell\\row"
            "\\pard\\plain \\u31532\\u19968\\u39029\\u26411\\page"
            "\\pard\\plain \\u31532\\u20108\\u39029\\u27491\\u25991\\par"
            "{\\pict\\pngblip 010203SECRET}"
            "}";
        {
            extract::MemorySource mem(rtf);
            structproto::Document doc;
            QCOMPARE(extract::extractStruct(mem, 936, doc), extract::Status::Ok);
            QVERIFY(check(doc, 0, Kind::PageBreak, 0, "第 1 页（分页按文件保存时的标记）"));
            QVERIFY(check(doc, 1, Kind::Heading, 1, "第一章标题"));
            QVERIFY(check(doc, 2, Kind::Para, 0, "正文一段。"));
            QVERIFY(check(doc, 3, Kind::Note, 0, "脚注：脚注内容"));
            QVERIFY(check(doc, 4, Kind::Heading, 1, "直接大纲"));
            QVERIFY(check(doc, 5, Kind::Para, 0, "被压成正文"));
            QVERIFY(check(doc, 6, Kind::ListItem, 1, "条目一"));
            QVERIFY(check(doc, 7, Kind::ListItem, 2, "嵌套条目"));
            QVERIFY(check(doc, 8, Kind::TableRow, 0, "甲\t乙"));
            QVERIFY(check(doc, 9, Kind::Para, 0, "第一页末"));
            QVERIFY(check(doc, 10, Kind::PageBreak, 0, "第 2 页"));
            QVERIFY(check(doc, 11, Kind::Para, 0, "第二页正文"));
            QVERIFY(check(doc, 12, Kind::Image, 0, ""));
            QCOMPARE(doc.blocks[12].imageReason, structproto::ImageReason::Failed);
            QVERIFY(check(doc, 13, Kind::Note, 0, "页眉："));
            QVERIFY(check(doc, 14, Kind::Note, 0, "页眉文字"));
            QCOMPARE(doc.blocks.size(), 15u);
            QVERIFY(structproto::parse(structproto::serialize(doc)).has_value());
        }

        // A presentation (pptx): slides in show order (not part order),
        // title before body wherever its shape sits, body levels, a text
        // box, a table, a footer placeholder left out, notes labelled.
        {
            mz_zip_archive zip {};
            QVERIFY(mz_zip_writer_init_heap(&zip, 0, 0));
            const auto put = [&](const char* name, const std::string& bytes) {
                return mz_zip_writer_add_mem(&zip, name, bytes.data(), bytes.size(), MZ_BEST_SPEED);
            };
            const std::string relsHead = "<?xml version=\"1.0\"?>"
                "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">";
            QVERIFY(put("_rels/.rels", relsHead
                + "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument\" Target=\"ppt/presentation.xml\"/></Relationships>"));
            QVERIFY(put("ppt/_rels/presentation.xml.rels", relsHead
                + "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/slide\" Target=\"slides/slide1.xml\"/>"
                  "<Relationship Id=\"rId2\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/slide\" Target=\"slides/slide2.xml\"/></Relationships>"));
            QVERIFY(put("ppt/presentation.xml",
                "<?xml version=\"1.0\"?><p:presentation xmlns:p=\"urn:p\" xmlns:r=\"urn:r\">"
                "<p:sldIdLst><p:sldId id=\"256\" r:id=\"rId2\"/><p:sldId id=\"257\" r:id=\"rId1\"/></p:sldIdLst></p:presentation>"));
            const auto slide = [](const std::string& inner) {
                return "<?xml version=\"1.0\"?><p:sld xmlns:p=\"urn:p\" xmlns:a=\"urn:a\"><p:cSld><p:spTree>" + inner
                    + "</p:spTree></p:cSld></p:sld>";
            };
            const auto shape = [](const char* ph, const std::string& paras) {
                return std::string("<p:sp><p:nvSpPr><p:nvPr><p:ph type=\"") + ph + "\"/></p:nvPr></p:nvSpPr>"
                    + "<p:txBody>" + paras + "</p:txBody></p:sp>";
            };
            const auto para = [](int lvl, const std::string& text) {
                return "<a:p><a:pPr lvl=\"" + std::to_string(lvl) + "\"/><a:r><a:t>" + text + "</a:t></a:r></a:p>";
            };
            QVERIFY(put("ppt/slides/slide2.xml",
                slide(shape("ctrTitle", para(0, "封面标题")) + shape("subTitle", para(0, "副标题")))));
            QVERIFY(put("ppt/slides/slide1.xml",
                slide(shape("body", para(0, "要点一") + para(1, "子要点") + para(0, "要点二"))
                    + shape("title", para(0, "第二张标题")) + shape("ftr", para(0, "FOOTERSECRET"))
                    + "<p:sp><p:txBody>" + para(0, "文本框文字") + "</p:txBody></p:sp>"
                    + "<p:graphicFrame><a:graphic><a:graphicData><a:tbl>"
                      "<a:tr><a:tc><a:txBody>" + para(0, "甲") + "</a:txBody></a:tc>"
                      "<a:tc><a:txBody>" + para(0, "乙") + "</a:txBody></a:tc></a:tr>"
                      "</a:tbl></a:graphicData></a:graphic></p:graphicFrame>")));
            QVERIFY(put("ppt/slides/_rels/slide1.xml.rels", relsHead
                + "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/notesSlide\" Target=\"../notesSlides/notesSlide1.xml\"/></Relationships>"));
            QVERIFY(put("ppt/notesSlides/notesSlide1.xml",
                slide(shape("sldImg", "") + shape("body", para(0, "讲者备注一") + para(0, "备注二")))));
            void* raw = nullptr;
            size_t len = 0;
            QVERIFY(mz_zip_writer_finalize_heap_archive(&zip, &raw, &len));
            const std::string pptx(static_cast<const char*>(raw), len);
            mz_free(raw);
            mz_zip_writer_end(&zip);

            extract::MemorySource mem(pptx);
            structproto::Document doc;
            QCOMPARE(extract::extractStruct(mem, 936, doc), extract::Status::Ok);
            QVERIFY(check(doc, 0, Kind::Slide, 0, "幻灯片 1"));
            QVERIFY(check(doc, 1, Kind::Heading, 1, "封面标题"));
            QVERIFY(check(doc, 2, Kind::Heading, 2, "副标题"));
            QVERIFY(check(doc, 3, Kind::Slide, 0, "幻灯片 2"));
            QVERIFY(check(doc, 4, Kind::Heading, 1, "第二张标题"));
            QVERIFY(check(doc, 5, Kind::ListItem, 1, "要点一"));
            QVERIFY(check(doc, 6, Kind::ListItem, 2, "子要点"));
            QVERIFY(check(doc, 7, Kind::ListItem, 1, "要点二"));
            QVERIFY(check(doc, 8, Kind::Para, 0, "文本框文字"));
            QVERIFY(check(doc, 9, Kind::TableRow, 0, "甲\t乙"));
            QVERIFY(check(doc, 10, Kind::Note, 0, "备注：讲者备注一"));
            QVERIFY(check(doc, 11, Kind::Note, 0, "备注二"));
            QCOMPARE(doc.blocks.size(), 12u);
        }

        // PowerPoint 97-2003: the slide list's placeholder kinds, the
        // notes list aligned by slide, the masters' list not read.
        {
            const auto record = [](std::uint16_t verInst, std::uint16_t type, const std::string& body) {
                std::string out(8, '\0');
                std::memcpy(&out[0], &verInst, 2);
                std::memcpy(&out[2], &type, 2);
                const std::uint32_t length = static_cast<std::uint32_t>(body.size());
                std::memcpy(&out[4], &length, 4);
                return out + body;
            };
            const auto persist = [&]() { return record(0, 0x03F3, std::string(20, '\0')); };
            const auto header = [&](std::uint32_t type) {
                std::string body(4, '\0');
                std::memcpy(&body[0], &type, 4);
                return record(0, 0x0F9F, body);
            };
            const auto chars = [&](const std::u16string& text) { return record(0, 0x0FA0, utf16Bytes(text)); };
            const std::string slideList = record(0x000F, 0x0FF0,
                persist() + header(0) + chars(u"第一张标题") + header(1) + chars(u"要点一\r要点二")
                + persist() + header(6) + record(0, 0x0FA8, "Cover") + header(4) + chars(u"其他文字"));
            const std::string notesList = record(0x002F, 0x0FF0,
                persist() + header(2) + chars(u"备注甲") + persist() + header(2) + chars(u"备注乙"));
            const std::string masterList = record(0x001F, 0x0FF0, persist() + header(0) + chars(u"MASTERSECRET"));
            const std::string cfb = buildCfb(
                {cfbStream(u"PowerPoint Document", record(0x000F, 0x03E8, slideList + masterList + notesList))});
            extract::MemorySource mem(cfb);
            structproto::Document doc;
            QCOMPARE(extract::extractStruct(mem, 936, doc), extract::Status::Ok);
            QVERIFY(check(doc, 0, Kind::Slide, 0, "幻灯片 1"));
            QVERIFY(check(doc, 1, Kind::Heading, 1, "第一张标题"));
            QVERIFY(check(doc, 2, Kind::ListItem, 1, "要点一"));
            QVERIFY(check(doc, 3, Kind::ListItem, 1, "要点二"));
            QVERIFY(check(doc, 4, Kind::Note, 0, "备注：备注甲"));
            QVERIFY(check(doc, 5, Kind::Slide, 0, "幻灯片 2"));
            QVERIFY(check(doc, 6, Kind::Heading, 1, "Cover"));
            QVERIFY(check(doc, 7, Kind::Para, 0, "其他文字"));
            QVERIFY(check(doc, 8, Kind::Note, 0, "备注：备注乙"));
            QCOMPARE(doc.blocks.size(), 9u);
        }

        // Word 97-2003: headings from the style table (a custom style
        // based on heading 1, a heading by name), a table row, a page
        // break, and the footnote story as a note.
        {
            const std::u16string text = u"第一章标题\r正文一段。\r小节标题\r甲\x07乙\x07\x07\r\x0c第二页正文\r脚注文字\r";
            std::string word(0x1200, '\0');
            const auto w16 = [&](std::size_t at, std::uint16_t v) { std::memcpy(&word[at], &v, 2); };
            const auto w32 = [&](std::size_t at, std::uint32_t v) { std::memcpy(&word[at], &v, 4); };
            w16(0, 0xA5EC); // ident
            w16(2, 0x00D9); // nFib
            w16(0x06, 0x0804); // lid
            w16(0x0A, 0x0200); // fWhichTblStm: 1Table
            w16(0x20, 14); // csw
            const std::size_t lwAt = 0x22 + 28;
            w16(lwAt, 22); // cslw
            w32(lwAt + 2 + 3 * 4, static_cast<std::uint32_t>(text.find(u"脚注"))); // ccpText
            const std::size_t fcLcbAt = lwAt + 2 + 88;
            w16(fcLcbAt, 93);
            const std::size_t blob = fcLcbAt + 2;
            const std::string textBytes = utf16Bytes(text);
            std::memcpy(&word[0x800], textBytes.data(), textBytes.size());
            // One PAPX FKP page at 0x1000: six paragraph runs and styles.
            const std::uint32_t cps[] = {0, 6, 11, 16, 21, 22, static_cast<std::uint32_t>(text.size())};
            const int istds[] = {2, 0, 3, 0, 0, 0};
            const std::size_t crun = 6;
            char* fkp = &word[0x1000];
            for (std::size_t j = 0; j <= crun; ++j)
                std::memcpy(fkp + 4 * j, &cps[j], 4);
            std::size_t papxAt = (crun + 1) * 4 + crun * 13;
            if (papxAt % 2)
                ++papxAt;
            for (std::size_t j = 0; j < crun; ++j) {
                fkp[(crun + 1) * 4 + j * 13] = static_cast<char>(papxAt / 2);
                fkp[papxAt] = 2; // cb: the grpprl is 3 bytes
                const std::uint16_t istd = static_cast<std::uint16_t>(istds[j]);
                std::memcpy(fkp + papxAt + 1, &istd, 2);
                papxAt += 4;
            }
            fkp[511] = static_cast<char>(crun);
            // The table stream: STSH, PlcBtePapx, Clx.
            std::string table;
            const auto t16 = [&](std::string& s, std::uint16_t v) {
                s.append(reinterpret_cast<const char*>(&v), 2);
            };
            const auto t32 = [&](std::string& s, std::uint32_t v) {
                s.append(reinterpret_cast<const char*>(&v), 4);
            };
            const std::size_t stshAt = table.size();
            t16(table, 4); // cstd
            t16(table, 10); // cbSTDBaseInFile
            table.append(14, '\0'); // the rest of Stshif
            const auto style = [&](int sti, int basedOn, const std::u16string& name) {
                std::string std;
                t16(std, static_cast<std::uint16_t>(sti));
                t16(std, static_cast<std::uint16_t>(basedOn));
                std.append(6, '\0');
                t16(std, static_cast<std::uint16_t>(name.size()));
                std += utf16Bytes(name + u'\0');
                t16(table, static_cast<std::uint16_t>(std.size()));
                table += std;
            };
            style(0, 0x0FFF, u"Normal");
            style(1, 0, u"heading 1");
            style(0x0FFE, 1, u"My Head");
            style(0x0FFE, 0, u"标题 2");
            const std::size_t stshLen = table.size() - stshAt;
            const std::size_t papxPlcAt = table.size();
            t32(table, 0);
            t32(table, static_cast<std::uint32_t>(text.size()));
            t32(table, 0x1000 / 512); // the FKP page
            const std::size_t papxPlcLen = table.size() - papxPlcAt;
            const std::size_t clxAt = table.size();
            table.push_back(char(0x02));
            t32(table, 16); // PlcPcd bytes
            t32(table, 0);
            t32(table, static_cast<std::uint32_t>(text.size()));
            t16(table, 0);
            t32(table, 0x800); // the piece's fc (UTF-16)
            t16(table, 0);
            const std::size_t clxLen = table.size() - clxAt;
            const auto fcLcb = [&](std::size_t index, std::size_t fc, std::size_t lcb) {
                w32(blob + index * 8, static_cast<std::uint32_t>(fc));
                w32(blob + index * 8 + 4, static_cast<std::uint32_t>(lcb));
            };
            fcLcb(1, stshAt, stshLen);
            fcLcb(13, papxPlcAt, papxPlcLen);
            fcLcb(33, clxAt, clxLen);
            const std::string cfb = buildCfb({cfbStream(u"WordDocument", word), cfbStream(u"1Table", table)});
            extract::MemorySource mem(cfb);
            structproto::Document doc;
            QCOMPARE(extract::extractStruct(mem, 936, doc), extract::Status::Ok);
            QVERIFY(check(doc, 0, Kind::PageBreak, 0, "第 1 页（分页按文件保存时的标记）"));
            QVERIFY(check(doc, 1, Kind::Heading, 1, "第一章标题"));
            QVERIFY(check(doc, 2, Kind::Para, 0, "正文一段。"));
            QVERIFY(check(doc, 3, Kind::Heading, 2, "小节标题"));
            QVERIFY(check(doc, 4, Kind::TableRow, 0, "甲\t乙"));
            QVERIFY(check(doc, 5, Kind::PageBreak, 0, "第 2 页"));
            QVERIFY(check(doc, 6, Kind::Para, 0, "第二页正文"));
            QVERIFY(check(doc, 7, Kind::Note, 0, "脚注文字"));
            QCOMPARE(doc.blocks.size(), 8u);
        }

        // One slide of tiny paragraphs past the block cap: gathering
        // stops at the cap instead of piling up millions of blocks.
        {
            std::string paras;
            for (int i = 0; i < 210'000; ++i)
                paras += "<a:p><a:r><a:t>x</a:t></a:r></a:p>";
            const std::string slideXml = "<?xml version=\"1.0\"?><p:sld xmlns:p=\"urn:p\" "
                "xmlns:a=\"urn:a\"><p:cSld><p:spTree><p:sp><p:txBody>" + paras
                + "</p:txBody></p:sp></p:spTree></p:cSld></p:sld>";
            const std::string relsHead2 = "<?xml version=\"1.0\"?>"
                "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">";
            const std::string pptx = zipOf({
                {"_rels/.rels", relsHead2
                    + "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument\" Target=\"ppt/presentation.xml\"/></Relationships>"},
                {"ppt/presentation.xml", "<?xml version=\"1.0\"?><p:presentation xmlns:p=\"urn:p\" "
                    "xmlns:r=\"urn:r\"><p:sldIdLst><p:sldId r:id=\"rId2\"/></p:sldIdLst></p:presentation>"},
                {"ppt/_rels/presentation.xml.rels", relsHead2
                    + "<Relationship Id=\"rId2\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/slide\" Target=\"slides/slide1.xml\"/></Relationships>"},
                {"ppt/slides/slide1.xml", slideXml},
            });
            extract::MemorySource mem(pptx);
            structproto::Document doc;
            QCOMPARE(extract::extractStruct(mem, 936, doc), extract::Status::Ok);
            QVERIFY(doc.truncated);
            QVERIFY(doc.blocks.size() <= structproto::kMaxBlocks);
        }

        // PowerPoint 97-2003, one record of "a\r" repeated past the
        // block cap: same stop, said.
        {
            const auto record = [](std::uint16_t verInst, std::uint16_t type, const std::string& body) {
                std::string out(8, '\0');
                std::memcpy(&out[0], &verInst, 2);
                std::memcpy(&out[2], &type, 2);
                const std::uint32_t length = static_cast<std::uint32_t>(body.size());
                std::memcpy(&out[4], &length, 4);
                return out + body;
            };
            std::string text;
            for (int i = 0; i < 210'000; ++i)
                text += "a\r";
            std::string headerBody(4, '\0');
            const std::uint32_t bodyType = 1;
            std::memcpy(&headerBody[0], &bodyType, 4);
            const std::string slideList = record(0x000F, 0x0FF0,
                record(0, 0x03F3, std::string(20, '\0')) + record(0, 0x0F9F, headerBody)
                + record(0, 0x0FA8, text));
            const std::string cfb = buildCfb(
                {cfbStream(u"PowerPoint Document", record(0x000F, 0x03E8, slideList))});
            extract::MemorySource mem(cfb);
            structproto::Document doc;
            QCOMPARE(extract::extractStruct(mem, 936, doc), extract::Status::Ok);
            QVERIFY(doc.truncated);
            QVERIFY(doc.blocks.size() <= structproto::kMaxBlocks);
        }

        // Word 97-2003 pieces aliasing one picture mark: feeding stops
        // at its cap, placeholders at theirs, no counter runs away.
        {
            std::string word(0x100000, '\x01'); // every byte a picture mark
            const auto w16 = [&](std::size_t at, std::uint16_t v) { std::memcpy(&word[at], &v, 2); };
            const auto w32 = [&](std::size_t at, std::uint32_t v) { std::memcpy(&word[at], &v, 4); };
            w16(0, 0xA5EC);
            w16(2, 0x00D9);
            w16(0x0A, 0x0200); // 1Table
            w16(0x20, 14);
            const std::size_t lwAt = 0x22 + 28;
            w16(lwAt, 22);
            const std::size_t fcLcbAt = lwAt + 2 + 88;
            w16(fcLcbAt, 93);
            const std::size_t blob = fcLcbAt + 2;
            std::string table;
            const auto t32 = [&](std::uint32_t v) { table.append(reinterpret_cast<const char*>(&v), 4); };
            const auto t16 = [&](std::uint16_t v) { table.append(reinterpret_cast<const char*>(&v), 2); };
            const int pieces = 40;
            const std::uint32_t each = 1'000'000;
            table.push_back(char(0x02));
            t32(4 * (pieces + 1) + 8 * pieces); // PlcPcd bytes
            for (int i = 0; i <= pieces; ++i)
                t32(each * static_cast<std::uint32_t>(i));
            for (int i = 0; i < pieces; ++i) {
                t16(0);
                t32(0x40000000u | (0x800u * 2)); // compressed, same bytes every piece
                t16(0);
            }
            w32(blob + 33 * 8, 0);
            w32(blob + 33 * 8 + 4, static_cast<std::uint32_t>(table.size()));
            const std::string cfb = buildCfb({cfbStream(u"WordDocument", word), cfbStream(u"1Table", table)});
            extract::MemorySource mem(cfb);
            structproto::Document doc;
            QCOMPARE(extract::extractStruct(mem, 936, doc), extract::Status::Ok);
            QVERIFY(doc.truncated);
            QVERIFY(doc.blocks.size() <= structproto::kMaxBlocks);
            for (const auto& block : doc.blocks)
                QCOMPARE(block.kind, Kind::Image);
        }
    }
    void msgStructBlocks()
    {
        using Kind = structproto::Kind;
        const auto check = [](const structproto::Document& doc, std::size_t i, Kind kind, int level,
                                 const char* text) {
            return i < doc.blocks.size() && doc.blocks[i].kind == kind && doc.blocks[i].level == level
                && doc.blocks[i].text == text;
        };

        // A mail with a plain body: headers, body paragraphs, and the
        // attachment listed (name, size, type), never opened. The small
        // streams sit in the mini stream, the attachment's in a
        // sub-storage.
        {
            std::string props(32, '\0');
            const auto prop = [&](std::uint16_t id, std::uint16_t type, std::uint64_t value) {
                const std::uint32_t tag = (std::uint32_t {id} << 16) | type;
                props.append(reinterpret_cast<const char*>(&tag), 4);
                const std::uint32_t flags = 6;
                props.append(reinterpret_cast<const char*>(&flags), 4);
                props.append(reinterpret_cast<const char*>(&value), 8);
            };
            prop(0x3FFD, 0x0003, 936); // the message code page
            prop(0x0039, 0x0040, (1798439760ull + 11644473600ull) * 10000000ull); // 2026-12-28 06:36 UTC
            const std::string cfb = buildCfb({
                cfbStream(u"__properties_version1.0", props),
                cfbStream(u"__substg1.0_0037001F", msgString(u"会议纪要")),
                cfbStream(u"__substg1.0_0C1A001F", msgString(u"张三")),
                cfbStream(u"__substg1.0_0C1F001F", msgString(u"zhang@example.com")),
                cfbStream(u"__substg1.0_0E04001F", msgString(u"李四; 王五")),
                cfbStream(u"__substg1.0_0E03001F", msgString(u"赵六")),
                cfbStream(u"__substg1.0_1000001F", msgString(u"第一段正文。\r\n\r\n第二段\r\n续行。")),
                cfbStorage(u"__attach_version1.0_#00000000",
                    {cfbStream(u"__substg1.0_3707001F", msgString(u"报告.pdf")),
                        cfbStream(u"__substg1.0_370E001F", msgString(u"application/pdf")),
                        cfbStream(u"__substg1.0_37010102", std::string(2048, 'x'))}),
                cfbStorage(u"__recip_version1.0_#00000000",
                    {cfbStream(u"__substg1.0_3001001F", msgString(u"李四"))}),
            });
            extract::MemorySource mem(cfb);
            structproto::Document doc;
            QCOMPARE(extract::extractStruct(mem, 936, doc), extract::Status::Ok);
            QVERIFY(check(doc, 0, Kind::Heading, 1, "会议纪要"));
            QVERIFY(check(doc, 1, Kind::Para, 0, "发件人：张三 <zhang@example.com>"));
            QVERIFY(check(doc, 2, Kind::Para, 0, "收件人：李四; 王五"));
            QVERIFY(check(doc, 3, Kind::Para, 0, "抄送：赵六"));
            QVERIFY(check(doc, 4, Kind::Para, 0, "日期：2026-12-28 06:36 UTC"));
            QVERIFY(check(doc, 5, Kind::Para, 0, "第一段正文。"));
            QVERIFY(check(doc, 6, Kind::Para, 0, "第二段\n续行。"));
            QVERIFY(check(doc, 7, Kind::Note, 0, "附件（1 个，只列出不打开）"));
            QVERIFY(check(doc, 8, Kind::Note, 0, "报告.pdf（2.0 KB · application/pdf）"));
            QCOMPARE(doc.blocks.size(), 9u);
            QVERIFY(structproto::parse(structproto::serialize(doc)).has_value());
        }

        // An HTML body: its text as blocks, scripts not read.
        {
            const std::string cfb = buildCfb({
                cfbStream(u"__properties_version1.0", std::string(32, '\0')),
                cfbStream(u"__substg1.0_0037001F", msgString(u"HTML 邮件")),
                cfbStream(u"__substg1.0_10130102",
                    "<html><body><h1>标题</h1><p>HTML 正文。</p><script>SECRET</script></body></html>"),
            });
            extract::MemorySource mem(cfb);
            structproto::Document doc;
            QCOMPARE(extract::extractStruct(mem, 936, doc), extract::Status::Ok);
            QCOMPARE(doc.blocks.size(), 3u);
            QVERIFY(check(doc, 1, Kind::Heading, 1, "标题"));
            QVERIFY(check(doc, 2, Kind::Para, 0, "HTML 正文。"));
        }

        // A compressed-RTF body: decompressed (dictionary references and
        // all) and read for its structure.
        {
            const std::string rawRtf = "{\\rtf1\\ansi\\ansicpg936\\deff0{\\stylesheet{\\s1\\sbasedon0 heading 1;}}"
                "\\pard\\plain\\s1 \\u37038\\u20214\\u26631\\u39064\\par"
                "\\pard\\plain RTF \\u27491\\u25991\\u12290\\par}";
            const std::string cfb = buildCfb({
                cfbStream(u"__properties_version1.0", std::string(32, '\0')),
                cfbStream(u"__substg1.0_0037001F", msgString(u"RTF 邮件")),
                cfbStream(u"__substg1.0_10090102", compressRtf(rawRtf)),
            });
            extract::MemorySource mem(cfb);
            structproto::Document doc;
            QCOMPARE(extract::extractStruct(mem, 936, doc), extract::Status::Ok);
            QCOMPARE(doc.blocks.size(), 3u);
            QVERIFY(check(doc, 1, Kind::Heading, 1, "邮件标题"));
            QVERIFY(check(doc, 2, Kind::Para, 0, "RTF 正文。"));
        }

        // The decompression caps: a raw size past 16 MiB, and a dictionary
        // reference into never-written bytes, each fail that body; with
        // no other body the mail has no text to show.
        for (const int variant : {0, 1}) {
            std::string bad(16, '\0');
            const auto put32 = [&](std::size_t off, std::uint32_t v) { std::memcpy(&bad[off], &v, 4); };
            put32(8, 0x414C454D);
            if (variant == 0) {
                put32(4, 17u << 20);
            } else {
                put32(4, 100);
                bad.push_back(char(1)); // one reference
                bad.push_back(char(0xF0)); // offset 0xF00, far past the seed
                bad.push_back(char(0x00));
            }
            const std::string cfb = buildCfb({
                cfbStream(u"__properties_version1.0", std::string(32, '\0')),
                cfbStream(u"__substg1.0_10090102", bad),
            });
            extract::MemorySource mem(cfb);
            structproto::Document doc;
            QCOMPARE(extract::extractStruct(mem, 936, doc), extract::Status::NoText);
        }

        // The entry cap: 4,100 filler streams past the 4,096 walked; the
        // subject (first) still reads and the cut is said.
        {
            std::vector<CfbNode> children;
            children.push_back(cfbStream(u"__properties_version1.0", std::string(32, '\0')));
            children.push_back(cfbStream(u"__substg1.0_0037001F", msgString(u"很多条目")));
            for (int i = 0; i < 4100; ++i) {
                std::u16string name = u"filler";
                name += char16_t(u'0' + (i / 1000) % 10);
                name += char16_t(u'0' + (i / 100) % 10);
                name += char16_t(u'0' + (i / 10) % 10);
                name += char16_t(u'0' + i % 10);
                children.push_back(cfbStream(name, "x"));
            }
            const std::string cfb = buildCfb(children);
            extract::MemorySource mem(cfb);
            structproto::Document doc;
            QCOMPARE(extract::extractStruct(mem, 936, doc), extract::Status::Ok);
            QVERIFY(doc.truncated);
            QVERIFY(check(doc, 0, Kind::Heading, 1, "很多条目"));
        }

        // A compound file that is not a mail has no structured reader.
        {
            const std::string cfb = buildCfb({cfbStream(u"SomethingElse", "hello")});
            extract::MemorySource mem(cfb);
            structproto::Document doc;
            QCOMPARE(extract::extractStruct(mem, 936, doc), extract::Status::Unsupported);
        }
    }
    void structImageCaps()
    {
        using Kind = structproto::Kind;
        using Reason = structproto::ImageReason;
        // A 2x2 24-bit BMP, the one picture every sample below carries.
        const auto bmp = []() {
            std::string out(54, '\0');
            out[0] = 'B';
            out[1] = 'M';
            const auto put32 = [&](std::size_t at, std::uint32_t v) { std::memcpy(&out[at], &v, 4); };
            const auto put16 = [&](std::size_t at, std::uint16_t v) { std::memcpy(&out[at], &v, 2); };
            put32(2, 54 + 16);
            put32(10, 54);
            put32(14, 40);
            put32(18, 2);
            put32(22, 2);
            put16(26, 1);
            put16(28, 24);
            out += std::string("\x00\x00\xFF\x00\xFF\x00\x00\x00", 8); // bottom row: red, green
            out += std::string("\xFF\x00\x00\xFF\xFF\xFF\x00\x00", 8); // top row: blue, white
            return out;
        }();
        const std::string webp = std::string("RIFF\x10\x00\x00\x00WEBPVP8 ", 16) + std::string(16, '\0');
        const auto makeZip = [](const std::initializer_list<std::pair<const char*, std::string>>& parts) {
            mz_zip_archive zip {};
            mz_zip_writer_init_heap(&zip, 0, 0);
            for (const auto& [name, bytes] : parts)
                mz_zip_writer_add_mem(&zip, name, bytes.data(), bytes.size(), MZ_BEST_SPEED);
            void* raw = nullptr;
            size_t len = 0;
            mz_zip_writer_finalize_heap_archive(&zip, &raw, &len);
            const std::string out(static_cast<const char*>(raw), len);
            mz_free(raw);
            mz_zip_writer_end(&zip);
            return out;
        };
        const std::string relsHead = "<?xml version=\"1.0\"?>"
            "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">";
        const std::string imageType = "http://schemas.openxmlformats.org/officeDocument/2006/relationships/image";
        const auto imagesOf = [](const structproto::Document& doc) {
            std::vector<const structproto::Block*> out;
            for (const auto& block : doc.blocks)
                if (block.kind == Kind::Image)
                    out.push_back(&block);
            return out;
        };

        // The protocol: pictures cross with their pixels, malformed
        // counts/reasons/indexes are refused, and when the text (16 MiB)
        // and the pixels (44 MB) both reach their caps the pictures are
        // cut first and the text is whole.
        {
            structproto::Builder made;
            QVERIFY(made.add(Kind::Para, 0, "before"));
            const int first = made.addImage({2, 2, std::string(16, '\x7F')});
            QCOMPARE(first, 0);
            QVERIFY(made.add(Kind::Image, 0, "alt", first));
            QVERIFY(made.add(Kind::Image, 0, "", -1, Reason::Omitted));
            structproto::Document doc = made.take();
            const std::string wire = structproto::serialize(doc);
            const auto back = structproto::parse(wire);
            QVERIFY(back.has_value());
            QCOMPARE(back->images.size(), 1u);
            QCOMPARE(back->images[0].width, 2u);
            QCOMPARE(back->images[0].bgra.size(), 16u);
            QCOMPARE(back->blocks[2].imageReason, Reason::Omitted);
            std::string bad = wire;
            bad[12] = 65; // the image count, past the cap
            QVERIFY(!structproto::parse(bad).has_value());
            bad = wire;
            bad[16 + 2] = 9; // the first block's image reason
            QVERIFY(!structproto::parse(bad).has_value());
            bad = wire + "x"; // trailing bytes
            QVERIFY(!structproto::parse(bad).has_value());
        }
        {
            structproto::Builder made;
            for (int i = 0; i < 256; ++i)
                QVERIFY(made.add(Kind::Para, 0, std::string(64 * 1024, 'a')));
            for (int i = 0; i < 3; ++i) {
                const int index = made.addImage({1900, 1900, std::string(1900u * 1900u * 4u, '\x01')});
                QVERIFY(index >= 0);
                QVERIFY(made.add(Kind::Image, 0, "", index));
            }
            structproto::Document doc = made.take();
            const std::string wire = structproto::serialize(doc);
            QVERIFY(wire.size() <= structproto::kMaxPayload);
            const auto back = structproto::parse(wire);
            QVERIFY(back.has_value());
            QVERIFY(back->truncated);
            QCOMPARE(back->blocks.size(), 259u); // every text block kept
            QCOMPARE(back->images.size(), 2u); // the third picture cut
            QCOMPARE(back->blocks[258].imageReason, Reason::Omitted);
            // The count cap: a 65th picture is refused, marked truncated.
            structproto::Builder many;
            for (int i = 0; i < 64; ++i)
                QVERIFY(many.addImage({1, 1, std::string(4, '\0')}) >= 0);
            QCOMPARE(many.addImage({1, 1, std::string(4, '\0')}), -1);
            QVERIFY(many.document().truncated);
        }

        // docx: a blip shown in place with its alt, a WebP and a broken
        // PNG as placeholders, an external picture never fetched, a macro
        // part never read.
        {
            const std::string docx = makeZip({
                {"_rels/.rels", relsHead
                    + "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument\" Target=\"word/document.xml\"/></Relationships>"},
                {"word/_rels/document.xml.rels", relsHead
                    + "<Relationship Id=\"rId1\" Type=\"" + imageType + "\" Target=\"media/image1.bmp\"/>"
                      "<Relationship Id=\"rId2\" Type=\"" + imageType + "\" Target=\"media/image2.webp\"/>"
                      "<Relationship Id=\"rId3\" Type=\"" + imageType + "\" Target=\"media/image3.png\"/>"
                      "<Relationship Id=\"rId4\" Type=\"" + imageType + "\" Target=\"https://example.invalid/x.png\" TargetMode=\"External\"/>"
                      "<Relationship Id=\"rId5\" Type=\"http://schemas.microsoft.com/office/2006/relationships/vbaProject\" Target=\"vbaProject.bin\"/>"
                      "</Relationships>"},
                {"word/media/image1.bmp", bmp},
                {"word/media/image2.webp", webp},
                {"word/media/image3.png", std::string("\x89PNG\r\n\x1A\n", 8) + "broken"},
                {"word/vbaProject.bin", "MACROSECRET"},
                {"word/document.xml",
                    "<?xml version=\"1.0\"?><w:document xmlns:w=\"urn:w\" xmlns:a=\"urn:a\" xmlns:r=\"urn:r\" xmlns:wp=\"urn:wp\"><w:body>"
                    "<w:p><w:r><w:t>before</w:t></w:r></w:p>"
                    "<w:p><w:r><w:drawing><wp:inline><wp:docPr id=\"1\" name=\"p1\" descr=\"a picture\"/>"
                    "<a:graphic><a:graphicData><a:blip r:embed=\"rId1\"/></a:graphicData></a:graphic>"
                    "</wp:inline></w:drawing></w:r></w:p>"
                    "<w:p><w:r><w:drawing><a:blip r:embed=\"rId2\"/></w:drawing></w:r></w:p>"
                    "<w:p><w:r><w:drawing><a:blip r:embed=\"rId3\"/></w:drawing></w:r></w:p>"
                    "<w:p><w:r><w:drawing><a:blip r:embed=\"rId4\"/></w:drawing></w:r></w:p>"
                    "<w:p><w:r><w:drawing><a:blip r:embed=\"rId5\"/></w:drawing></w:r></w:p>"
                    "<w:p><w:r><w:t>after</w:t></w:r></w:p>"
                    "</w:body></w:document>"},
            });
            extract::MemorySource mem(docx);
            structproto::Document doc;
            QCOMPARE(extract::extractStruct(mem, 936, doc), extract::Status::Ok);
            const auto pictures = imagesOf(doc);
            QCOMPARE(pictures.size(), 5u);
            QVERIFY(pictures[0]->imageIndex >= 0);
            QCOMPARE(pictures[0]->text, std::string("a picture"));
            QCOMPARE(doc.images.size(), 1u);
            QCOMPARE(doc.images[0].width, 2u);
            QCOMPARE(doc.images[0].height, 2u);
            QCOMPARE(pictures[1]->imageReason, Reason::Unsupported); // WebP
            QCOMPARE(pictures[2]->imageReason, Reason::Failed); // broken PNG
            QCOMPARE(pictures[3]->imageReason, Reason::External);
            QCOMPARE(pictures[4]->imageReason, Reason::Unsupported); // the macro part
            QCOMPARE(doc.blocks.front().text, std::string("before"));
            QCOMPARE(doc.blocks.back().text, std::string("after"));
            for (const auto& block : doc.blocks)
                QVERIFY(block.text.find("MACROSECRET") == std::string::npos);
            QVERIFY(structproto::parse(structproto::serialize(doc)).has_value());
        }

        // pptx: a slide's picture under its title.
        {
            const std::string pptx = makeZip({
                {"_rels/.rels", relsHead
                    + "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument\" Target=\"ppt/presentation.xml\"/></Relationships>"},
                {"ppt/_rels/presentation.xml.rels", relsHead
                    + "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/slide\" Target=\"slides/slide1.xml\"/></Relationships>"},
                {"ppt/presentation.xml",
                    "<?xml version=\"1.0\"?><p:presentation xmlns:p=\"urn:p\" xmlns:r=\"urn:r\">"
                    "<p:sldIdLst><p:sldId id=\"256\" r:id=\"rId1\"/></p:sldIdLst></p:presentation>"},
                {"ppt/slides/slide1.xml",
                    "<?xml version=\"1.0\"?><p:sld xmlns:p=\"urn:p\" xmlns:a=\"urn:a\" xmlns:r=\"urn:r\"><p:cSld><p:spTree>"
                    "<p:sp><p:nvSpPr><p:nvPr><p:ph type=\"title\"/></p:nvPr></p:nvSpPr>"
                    "<p:txBody><a:p><a:r><a:t>Title</a:t></a:r></a:p></p:txBody></p:sp>"
                    "<p:pic><p:nvPicPr><p:cNvPr id=\"2\" name=\"p\" descr=\"slide picture\"/></p:nvPicPr>"
                    "<p:blipFill><a:blip r:embed=\"rId1\"/></p:blipFill></p:pic>"
                    "</p:spTree></p:cSld></p:sld>"},
                {"ppt/slides/_rels/slide1.xml.rels", relsHead
                    + "<Relationship Id=\"rId1\" Type=\"" + imageType + "\" Target=\"../media/image1.bmp\"/></Relationships>"},
                {"ppt/media/image1.bmp", bmp},
            });
            extract::MemorySource mem(pptx);
            structproto::Document doc;
            QCOMPARE(extract::extractStruct(mem, 936, doc), extract::Status::Ok);
            const auto pictures = imagesOf(doc);
            QCOMPARE(pictures.size(), 1u);
            QVERIFY(pictures[0]->imageIndex >= 0);
            QCOMPARE(pictures[0]->text, std::string("slide picture"));
            QCOMPARE(doc.images.size(), 1u);
        }

        // epub: an img resolved through the manifest, an SVG placeholder,
        // an external image not fetched.
        {
            const std::string epub = makeZip({
                {"mimetype", "application/epub+zip"},
                {"META-INF/container.xml",
                    "<?xml version=\"1.0\"?><container><rootfiles>"
                    "<rootfile full-path=\"OEBPS/content.opf\"/></rootfiles></container>"},
                {"OEBPS/content.opf",
                    "<?xml version=\"1.0\"?><package><metadata><title>Book</title></metadata><manifest>"
                    "<item id=\"c1\" href=\"Text/ch1.xhtml\" media-type=\"application/xhtml+xml\"/>"
                    "<item id=\"i1\" href=\"Images/pic.bmp\" media-type=\"image/bmp\"/>"
                    "<item id=\"i2\" href=\"Images/draw.svg\" media-type=\"image/svg+xml\"/>"
                    "</manifest><spine><itemref idref=\"c1\"/></spine></package>"},
                {"OEBPS/Text/ch1.xhtml",
                    "<html><body><h1>Chapter</h1><p>words</p>"
                    "<p><img src=\"../Images/pic.bmp\" alt=\"book picture\"/></p>"
                    "<p><img src=\"../Images/draw.svg\" alt=\"a drawing\"/></p>"
                    "<p><img src=\"https://example.invalid/x.png\" alt=\"remote\"/></p>"
                    "</body></html>"},
                {"OEBPS/Images/pic.bmp", bmp},
                {"OEBPS/Images/draw.svg", "<svg xmlns=\"http://www.w3.org/2000/svg\"></svg>"},
            });
            extract::MemorySource mem(epub);
            structproto::Document doc;
            QCOMPARE(extract::extractStruct(mem, 936, doc), extract::Status::Ok);
            const auto pictures = imagesOf(doc);
            QCOMPARE(pictures.size(), 3u);
            QVERIFY(pictures[0]->imageIndex >= 0);
            QCOMPARE(pictures[0]->text, std::string("book picture"));
            QCOMPARE(pictures[1]->imageReason, Reason::Unsupported); // SVG
            QCOMPARE(pictures[2]->imageReason, Reason::External);
            QCOMPARE(doc.images.size(), 1u);
        }

        // RTF: a \pict's hex decoded, an EMF placeholder, and the
        // \shppict/\nonshppict pair counted once.
        {
            std::string hex;
            for (const unsigned char byte : bmp) {
                hex += "0123456789abcdef"[byte >> 4];
                hex += "0123456789abcdef"[byte & 15];
            }
            const std::string rtf = "{\\rtf1\\ansi\\ansicpg936\\deff0"
                "\\pard\\plain before\\par"
                "{\\pict\\dibitmap " + hex + "}\\par"
                "{\\pict\\emfblip 01000000}\\par"
                "{\\*\\shppict{\\pict\\dibitmap " + hex + "}}"
                "{\\nonshppict{\\pict\\dibitmap " + hex + "}}\\par"
                "\\pard\\plain after\\par}";
            extract::MemorySource mem(rtf);
            structproto::Document doc;
            QCOMPARE(extract::extractStruct(mem, 936, doc), extract::Status::Ok);
            const auto pictures = imagesOf(doc);
            QCOMPARE(pictures.size(), 3u);
            QVERIFY(pictures[0]->imageIndex >= 0);
            QCOMPARE(pictures[1]->imageReason, Reason::Unsupported); // EMF
            QVERIFY(pictures[2]->imageIndex >= 0);
            QCOMPARE(doc.images.size(), 2u);
        }

        // msg: a picture attachment shown under its line, a WebP one a
        // placeholder.
        {
            const std::string cfb = buildCfb({
                cfbStream(u"__properties_version1.0", std::string(32, '\0')),
                cfbStream(u"__substg1.0_0037001F", msgString(u"Pictures")),
                cfbStream(u"__substg1.0_1000001F", msgString(u"body text")),
                cfbStorage(u"__attach_version1.0_#00000000",
                    {cfbStream(u"__substg1.0_3707001F", msgString(u"pic.bmp")),
                        cfbStream(u"__substg1.0_37010102", bmp)}),
                cfbStorage(u"__attach_version1.0_#00000001",
                    {cfbStream(u"__substg1.0_3707001F", msgString(u"pic.webp")),
                        cfbStream(u"__substg1.0_37010102", webp)}),
            });
            extract::MemorySource mem(cfb);
            structproto::Document doc;
            QCOMPARE(extract::extractStruct(mem, 936, doc), extract::Status::Ok);
            const auto pictures = imagesOf(doc);
            QCOMPARE(pictures.size(), 2u);
            QVERIFY(pictures[0]->imageIndex >= 0);
            QCOMPARE(pictures[0]->text, std::string("pic.bmp"));
            QCOMPARE(pictures[1]->imageReason, Reason::Unsupported);
            QCOMPARE(doc.images.size(), 1u);
        }

        // Old PowerPoint: its blips counted, placeholders after the
        // slides (the binary form's pictures are not decoded).
        {
            const auto record = [](std::uint16_t verInst, std::uint16_t type, const std::string& body) {
                std::string out(8, '\0');
                std::memcpy(&out[0], &verInst, 2);
                std::memcpy(&out[2], &type, 2);
                const std::uint32_t length = static_cast<std::uint32_t>(body.size());
                std::memcpy(&out[4], &length, 4);
                return out + body;
            };
            const std::string slideList = record(0x000F, 0x0FF0,
                record(0, 0x03F3, std::string(20, '\0'))
                + record(0, 0x0F9F, std::string(4, '\0'))
                + record(0, 0x0FA0, utf16Bytes(u"Title")));
            const std::string blips = record(0x002F, 0xF001,
                record(0, 0xF007, std::string(10, '\0')) + record(0, 0xF007, std::string(10, '\0')));
            const std::string cfb = buildCfb({cfbStream(u"PowerPoint Document",
                record(0x000F, 0x03E8, slideList + record(0x000F, 0xF000, blips)))});
            extract::MemorySource mem(cfb);
            structproto::Document doc;
            QCOMPARE(extract::extractStruct(mem, 936, doc), extract::Status::Ok);
            const auto pictures = imagesOf(doc);
            QCOMPARE(pictures.size(), 2u);
            QCOMPARE(pictures[0]->imageReason, Reason::Legacy);
            QCOMPARE(pictures[1]->imageReason, Reason::Legacy);
        }
    }
    void htmlStructBlocks()
    {
        using Kind = structproto::Kind;
        using Reason = structproto::ImageReason;
        const auto blocksOf = [](const std::string& page, structproto::Document& doc) {
            extract::MemorySource mem(page);
            return extract::extractStruct(mem, 936, doc);
        };
        // A page: its title the first heading, headings/paragraphs/lists/
        // a table row, a data: picture in place, local and remote
        // pictures external placeholders (never read or fetched), an
        // embedded frame a placeholder, script/style/form values unread.
        {
            const std::string page = u"<!DOCTYPE html><html><head><title>页面标题 &amp; 实体</title>"
                "<style>STYLESECRET</style></head><body>"
                "<h1>正文大标题</h1><p>第一段 <a href=\"https://example.com/x\">链接文字</a>。</p>"
                "<h2>小节</h2><ul><li>条目一<ul><li>嵌套条目</li></ul></li></ul>"
                "<table><tr><td>甲</td><td>乙</td></tr></table>"_s.toUtf8().toStdString()
                + "<p><img src=\"data:image/bmp;base64," + base64Of(bmpPicture()) + "\" alt=\""
                + u"内嵌图"_s.toUtf8().toStdString() + "\"></p>"
                + u"<img src=\"pic/local.png\" alt=\"本地图\">"
                "<img src=\"https://example.com/r.png\" alt=\"远程图\">"
                "<img alt=\"无源图\">"
                "<iframe src=\"https://example.com/frame\">框架回退</iframe>"
                "<script>SCRIPTSECRET</script>"
                "<form><label>名字</label><input value=\"SECRETVALUE\"></form>"
                "</body></html>"_s.toUtf8().toStdString();
            structproto::Document doc;
            QCOMPARE(blocksOf(page, doc), extract::Status::Ok);
            const auto kindAt = [&](std::size_t i) { return doc.blocks.at(i).kind; };
            const auto textAt = [&](std::size_t i) { return doc.blocks.at(i).text; };
            QCOMPARE(doc.blocks.size(), 13u);
            QCOMPARE(kindAt(0), Kind::Heading);
            QCOMPARE(int(doc.blocks.at(0).level), 1);
            QCOMPARE(textAt(0), std::string("页面标题 & 实体"));
            QCOMPARE(kindAt(1), Kind::Heading);
            QCOMPARE(textAt(1), std::string("正文大标题"));
            QCOMPARE(kindAt(2), Kind::Para);
            QCOMPARE(textAt(2), std::string("第一段 链接文字。"));
            QCOMPARE(kindAt(3), Kind::Heading);
            QCOMPARE(int(doc.blocks.at(3).level), 2);
            QCOMPARE(kindAt(4), Kind::ListItem);
            QCOMPARE(int(doc.blocks.at(4).level), 1);
            QCOMPARE(kindAt(5), Kind::ListItem);
            QCOMPARE(int(doc.blocks.at(5).level), 2);
            QCOMPARE(kindAt(6), Kind::TableRow);
            QCOMPARE(textAt(6), std::string("甲\t乙"));
            QCOMPARE(kindAt(7), Kind::Image);
            QCOMPARE(textAt(7), std::string("内嵌图"));
            QCOMPARE(doc.blocks.at(7).imageIndex, 0);
            QCOMPARE(doc.images.size(), 1u);
            QCOMPARE(kindAt(8), Kind::Image);
            QCOMPARE(doc.blocks.at(8).imageReason, Reason::External);
            QCOMPARE(textAt(8), std::string("本地图"));
            QCOMPARE(doc.blocks.at(9).imageReason, Reason::External);
            QCOMPARE(kindAt(10), Kind::Image);
            QCOMPARE(doc.blocks.at(10).imageReason, Reason::None);
            QCOMPARE(kindAt(11), Kind::Para);
            QCOMPARE(textAt(11), std::string("[内嵌内容未加载]"));
            QCOMPARE(kindAt(12), Kind::Para);
            QCOMPARE(textAt(12), std::string("名字"));
            for (const auto& block : doc.blocks)
                QVERIFY(block.text.find("SECRET") == std::string::npos);
            QVERIFY(structproto::parse(structproto::serialize(doc)).has_value());
        }
        // The title is not said twice when the first heading says it.
        {
            structproto::Document doc;
            QCOMPARE(blocksOf(u"<html><head><title>同名标题</title></head><body>"
                              "<h1>同名标题</h1><p>正文</p></body></html>"_s.toUtf8().toStdString(), doc),
                extract::Status::Ok);
            QCOMPARE(doc.blocks.size(), 2u);
            QCOMPARE(doc.blocks.at(0).kind, Kind::Heading);
            QCOMPARE(doc.blocks.at(0).text, std::string("同名标题"));
            QCOMPARE(doc.blocks.at(1).text, std::string("正文"));
        }
        // A GBK page by its meta charset: the title is not mojibake.
        {
            const std::string page = "<html><head><meta charset=\"gbk\"><title>"
                + std::string("\xD6\xD0\xCE\xC4\xB1\xEA\xCC\xE2", 8) // 中文标题 in GBK
                + "</title></head><body><p>" + std::string("\xD5\xFD\xCE\xC4", 4) // 正文
                + "</p></body></html>";
            structproto::Document doc;
            QCOMPARE(blocksOf(page, doc), extract::Status::Ok);
            QCOMPARE(doc.blocks.size(), 2u);
            QCOMPARE(doc.blocks.at(0).text, std::string("中文标题"));
            QCOMPARE(doc.blocks.at(1).text, std::string("正文"));
        }
        // A data: picture past the encoded cap is an Omitted placeholder,
        // not decoded; the words after it still show.
        {
            const std::string page = "<html><body><img src=\"data:image/png;base64,"
                + std::string(45'000'000, 'A') + "\" alt=\"big\"><p>after</p></body></html>";
            structproto::Document doc;
            QCOMPARE(blocksOf(page, doc), extract::Status::Ok);
            QCOMPARE(doc.blocks.size(), 2u);
            QCOMPARE(doc.blocks.at(0).kind, Kind::Image);
            QCOMPARE(doc.blocks.at(0).imageReason, Reason::Omitted);
            QCOMPARE(doc.blocks.at(1).text, std::string("after"));
        }
        // An EPUB chapter's head title stays out of its blocks (the
        // title-as-heading face is a web page's, not a chapter's).
        {
            const std::string epub = zipOf({
                {"mimetype", "application/epub+zip"},
                {"META-INF/container.xml",
                    "<?xml version=\"1.0\"?><container><rootfiles>"
                    "<rootfile full-path=\"content.opf\"/></rootfiles></container>"},
                {"content.opf",
                    u"<?xml version=\"1.0\"?><package><metadata><title>书名</title></metadata>"
                    "<manifest><item id=\"c1\" href=\"ch1.xhtml\" media-type=\"application/xhtml+xml\"/></manifest>"
                    "<spine><itemref idref=\"c1\"/></spine></package>"_s.toUtf8().toStdString()},
                {"ch1.xhtml",
                    u"<html><head><title>章节头标题</title></head><body>"
                    "<h1>章一</h1><p>正文</p></body></html>"_s.toUtf8().toStdString()},
            });
            structproto::Document doc;
            QCOMPARE(blocksOf(epub, doc), extract::Status::Ok);
            for (const auto& block : doc.blocks)
                QVERIFY(block.text.find("章节头标题") == std::string::npos);
        }

        // A page of bare '&' with no ';' anywhere: the entity lookahead
        // is windowed, so this returns at once with the '&'s as text;
        // real entities still decode.
        {
            const std::string page = "<html><body><p>" + std::string(100'000, '&')
                + "</p><p>&amp;&#x4E2D;</p></body></html>";
            structproto::Document doc;
            QCOMPARE(blocksOf(page, doc), extract::Status::Ok);
            QCOMPARE(doc.blocks.size(), 2u);
            QVERIFY(doc.blocks.at(0).text.find('&') != std::string::npos);
            QCOMPARE(doc.blocks.at(1).text, std::string("&\xE4\xB8\xAD"));
        }
        // Script/style are raw text: their '<'s and quotes are not markup.
        // A head script whose comparisons and an unmatched quote used to
        // pair up across the real close tag and swallow the whole page
        // (a jQuery-carrying results page); the title and the static
        // table after it still show, the script never does.
        {
            const auto hasText = [](const structproto::Document& doc, const std::string& want) {
                for (const auto& block : doc.blocks)
                    if (block.text.find(want) != std::string::npos)
                        return true;
                return false;
            };
            const auto noSecret = [&](const structproto::Document& doc) {
                for (const auto& block : doc.blocks)
                    QVERIFY(block.text.find("SECRET") == std::string::npos);
            };
            structproto::Document doc;
            QCOMPARE(blocksOf(u"<html><head><style>th{}</style><script>var ok=0<t&&t-1 in e; /* don't */"
                              "var re=/<script|<style|<link/i; SECRET</script>"
                              "<title>结果标题</title></head><body>"
                              "<table><tr><td>选手甲</td><td>满分</td></tr></table>"
                              "</body></html>"_s.toUtf8().toStdString(), doc),
                extract::Status::Ok);
            QVERIFY(hasText(doc, "结果标题"));
            QVERIFY(hasText(doc, "选手甲"));
            noSecret(doc);
            // A "<script>" string in a body script, a "<style>" string in
            // a body style: the words after them are not swallowed.
            QCOMPARE(blocksOf("<html><body><script>var s=\"<script>\"; SECRET</script>"
                              "<p>after script</p>"
                              "<style>a::before{content:\"<style>\"} SECRET</style>"
                              "<p>after style</p></body></html>", doc),
                extract::Status::Ok);
            QVERIFY(hasText(doc, "after script"));
            QVERIFY(hasText(doc, "after style"));
            noSecret(doc);
            // </scriptx> is not the close tag: what follows it inside the
            // script stays unread, the words after the real close show.
            QCOMPARE(blocksOf("<html><body><script></scriptx>SECRET</script>"
                              "<p>after close</p></body></html>", doc),
                extract::Status::Ok);
            QVERIFY(hasText(doc, "after close"));
            noSecret(doc);
            // A prefixed script closes at its prefixed close tag.
            QCOMPARE(blocksOf("<html><body><x:script>SECRET</x:script>"
                              "<p>after prefixed</p></body></html>", doc),
                extract::Status::Ok);
            QVERIFY(hasText(doc, "after prefixed"));
            noSecret(doc);
        }
    }
    void mhtmlStructBlocks()
    {
        using Kind = structproto::Kind;
        using Reason = structproto::ImageReason;
        const std::string bmp64 = base64Of(bmpPicture());
        const auto part = [](const std::string& headers, const std::string& body) {
            return "------=_NextPart_000\r\n" + headers + "\r\n\r\n" + body + "\r\n";
        };
        const std::string head = "MIME-Version: 1.0\r\n"
            "Content-Type: multipart/related; boundary=\"----=_NextPart_000\"\r\n\r\n";
        // The page and the parts its pictures name: the whole
        // Content-Location first, then its last segment (the first part
        // of that name), cid: to a Content-ID; a missing one external, an
        // unreferenced part and the stylesheet not shown.
        {
            const std::string page = u"<html><head><title>保存的页面</title></head><body><h1>标题一</h1>"
                "<img src=\"https://example.com/img/exact.bmp\" alt=\"全等图\">"
                "<img src=\"other/dup.bmp\" alt=\"尾段图\">"
                "<img src=\"cid:pic1\" alt=\"cid图\">"
                "<img src=\"https://example.com/img/missing.bmp\" alt=\"缺失图\">"
                "<p>正文段</p></body></html>"_s.toUtf8().toStdString();
            const std::string mhtml = head
                + part("Content-Type: text/html; charset=\"utf-8\"\r\nContent-Transfer-Encoding: 8bit\r\n"
                       "Content-Location: https://example.com/page.html",
                    page)
                + part("Content-Type: image/bmp\r\nContent-Transfer-Encoding: base64\r\n"
                       "Content-Location: https://example.com/img/exact.bmp",
                    bmp64)
                + part("Content-Type: image/bmp\r\nContent-Transfer-Encoding: base64\r\n"
                       "Content-Location: https://a.example.com/x/dup.bmp",
                    bmp64)
                + part("Content-Type: image/bmp\r\nContent-Transfer-Encoding: base64\r\n"
                       "Content-Location: https://b.example.com/y/dup.bmp",
                    base64Of("not a picture at all"))
                + part("Content-Type: image/bmp\r\nContent-Transfer-Encoding: base64\r\n"
                       "Content-ID: <pic1>",
                    bmp64)
                + part("Content-Type: image/bmp\r\nContent-Transfer-Encoding: base64\r\n"
                       "Content-Location: https://example.com/img/unused.bmp",
                    bmp64)
                + part("Content-Type: text/css\r\nContent-Location: https://example.com/style.css",
                    "p { content: 'CSSSECRET'; }")
                + "------=_NextPart_000--\r\n";
            extract::MemorySource mem(mhtml);
            structproto::Document doc;
            QCOMPARE(extract::extractStruct(mem, 936, doc), extract::Status::Ok);
            QCOMPARE(doc.blocks.size(), 7u);
            QCOMPARE(doc.blocks.at(0).kind, Kind::Heading);
            QCOMPARE(doc.blocks.at(0).text, std::string("保存的页面"));
            QCOMPARE(doc.blocks.at(1).text, std::string("标题一"));
            QCOMPARE(doc.blocks.at(2).kind, Kind::Image);
            QCOMPARE(doc.blocks.at(2).imageIndex, 0);
            QCOMPARE(doc.blocks.at(3).kind, Kind::Image);
            QVERIFY(doc.blocks.at(3).imageIndex >= 0); // the first dup.bmp, a real picture
            QCOMPARE(doc.blocks.at(4).kind, Kind::Image);
            QVERIFY(doc.blocks.at(4).imageIndex >= 0);
            QCOMPARE(doc.blocks.at(5).kind, Kind::Image);
            QCOMPARE(doc.blocks.at(5).imageReason, Reason::External);
            QCOMPARE(doc.blocks.at(6).kind, Kind::Para);
            QCOMPARE(doc.blocks.at(6).text, std::string("正文段"));
            QCOMPARE(doc.images.size(), 3u); // the unreferenced part is not shown
            for (const auto& block : doc.blocks)
                QVERIFY(block.text.find("SECRET") == std::string::npos);
            QVERIFY(structproto::parse(structproto::serialize(doc)).has_value());
        }
        // A second page part is counted and said, not shown; a picture
        // part past the cap is an Omitted placeholder, and said.
        {
            const std::string mhtml = head
                + part("Content-Type: text/html; charset=\"utf-8\"\r\nContent-Transfer-Encoding: 8bit",
                    u"<html><body><p>第一页</p><img src=\"big.bmp\" alt=\"大图\"></body></html>"_s.toUtf8().toStdString())
                + part("Content-Type: image/bmp\r\nContent-Transfer-Encoding: 8bit\r\n"
                       "Content-Location: https://example.com/big.bmp",
                    std::string(33u << 20, '\0'))
                + part("Content-Type: text/html; charset=\"utf-8\"\r\nContent-Transfer-Encoding: 8bit",
                    u"<html><body><p>第二页SECRET</p></body></html>"_s.toUtf8().toStdString())
                + "------=_NextPart_000--\r\n";
            extract::MemorySource mem(mhtml);
            structproto::Document doc;
            QCOMPARE(extract::extractStruct(mem, 936, doc), extract::Status::Ok);
            QCOMPARE(doc.blocks.size(), 3u);
            QCOMPARE(doc.blocks.at(0).text, std::string("第一页"));
            QCOMPARE(doc.blocks.at(1).kind, Kind::Image);
            QCOMPARE(doc.blocks.at(1).imageReason, Reason::Omitted);
            QCOMPARE(doc.blocks.at(2).kind, Kind::Note);
            QCOMPARE(doc.blocks.at(2).text, std::string("（另有网页部分未显示）"));
            QVERIFY(doc.truncated);
            for (const auto& block : doc.blocks)
                QVERIFY(block.text.find("SECRET") == std::string::npos);
        }
        // No page part: no structured reader, the caller shows its facts.
        {
            const std::string mhtml = head
                + part("Content-Type: text/plain; charset=\"utf-8\"", "just words")
                + "------=_NextPart_000--\r\n";
            extract::MemorySource mem(mhtml);
            structproto::Document doc;
            QCOMPARE(extract::extractStruct(mem, 936, doc), extract::Status::Unsupported);
        }
    }
    void odfStructBlocks()
    {
        using Kind = structproto::Kind;
        using Reason = structproto::ImageReason;
        const std::string manifest = "<?xml version=\"1.0\"?><manifest:manifest "
            "xmlns:manifest=\"urn:oasis:names:tc:opendocument:xmlns:manifest:1.0\">"
            "<manifest:file-entry manifest:full-path=\"/\" "
            "manifest:media-type=\"application/vnd.oasis.opendocument.text\"/></manifest:manifest>";
        const auto contentOf = [](const std::string& body) {
            return std::string("<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
                "<office:document-content "
                "xmlns:office=\"urn:oasis:names:tc:opendocument:xmlns:office:1.0\" "
                "xmlns:text=\"urn:oasis:names:tc:opendocument:xmlns:text:1.0\" "
                "xmlns:table=\"urn:oasis:names:tc:opendocument:xmlns:table:1.0\" "
                "xmlns:draw=\"urn:oasis:names:tc:opendocument:xmlns:drawing:1.0\" "
                "xmlns:presentation=\"urn:oasis:names:tc:opendocument:xmlns:presentation:1.0\" "
                "xmlns:xlink=\"http://www.w3.org/1999/xlink\">")
                + body + "</office:document-content>";
        };
        // A text document: headings by outline level, a footnote and an
        // annotation after their paragraph, nested lists, a table row
        // with a covered cell keeping its place, a package picture in
        // place, an external one a placeholder, tracked deletions and
        // styles unread.
        {
            const std::string content = contentOf(
                u"<office:automatic-styles><text:p>STYLESECRET</text:p></office:automatic-styles>"
                "<office:body><office:text>"
                "<text:tracked-changes><text:changed-region><text:deletion>"
                "<text:p>DELETEDSECRET</text:p></text:deletion></text:changed-region></text:tracked-changes>"
                "<text:h text:outline-level=\"1\">第一章</text:h>"
                "<text:p>正文<text:span>一段</text:span>，带"
                "<text:a xlink:href=\"https://example.com\">链接</text:a>与脚注"
                "<text:note><text:note-citation>1</text:note-citation>"
                "<text:note-body><text:p>脚注文字</text:p></text:note-body></text:note>。</text:p>"
                "<text:list><text:list-item><text:p>条目一</text:p>"
                "<text:list><text:list-item><text:p>嵌套条目</text:p></text:list-item></text:list>"
                "</text:list-item><text:list-item><text:p>条目二</text:p></text:list-item></text:list>"
                "<table:table><table:table-row>"
                "<table:table-cell><text:p>甲</text:p></table:table-cell>"
                "<table:covered-table-cell/>"
                "<table:table-cell><text:p>丙</text:p></table:table-cell>"
                "</table:table-row></table:table>"
                "<text:p>批注段<office:annotation><text:p>批注文字</text:p></office:annotation></text:p>"
                "<draw:frame draw:name=\"示意图\"><draw:image xlink:href=\"Pictures/pic.bmp\"/></draw:frame>"
                "<draw:frame><draw:image xlink:href=\"https://example.com/x.bmp\"/></draw:frame>"
                "<text:h text:outline-level=\"9\">深标题</text:h>"
                "</office:text></office:body>"_s.toUtf8().toStdString());
            const std::string odt = zipOf({
                {"mimetype", "application/vnd.oasis.opendocument.text"},
                {"META-INF/manifest.xml", manifest},
                {"content.xml", content},
                {"Pictures/pic.bmp", bmpPicture()},
            });
            extract::MemorySource mem(odt);
            structproto::Document doc;
            QCOMPARE(extract::extractStruct(mem, 936, doc), extract::Status::Ok);
            const auto kindAt = [&](std::size_t i) { return doc.blocks.at(i).kind; };
            const auto textAt = [&](std::size_t i) { return doc.blocks.at(i).text; };
            QCOMPARE(doc.blocks.size(), 12u);
            QCOMPARE(kindAt(0), Kind::Heading);
            QCOMPARE(int(doc.blocks.at(0).level), 1);
            QCOMPARE(textAt(0), std::string("第一章"));
            QCOMPARE(kindAt(1), Kind::Para);
            QCOMPARE(textAt(1), std::string("正文一段，带链接与脚注。"));
            QCOMPARE(kindAt(2), Kind::Note);
            QCOMPARE(textAt(2), std::string("脚注：脚注文字"));
            QCOMPARE(kindAt(3), Kind::ListItem);
            QCOMPARE(int(doc.blocks.at(3).level), 1);
            QCOMPARE(kindAt(4), Kind::ListItem);
            QCOMPARE(int(doc.blocks.at(4).level), 2);
            QCOMPARE(kindAt(5), Kind::ListItem);
            QCOMPARE(int(doc.blocks.at(5).level), 1);
            QCOMPARE(kindAt(6), Kind::TableRow);
            QCOMPARE(textAt(6), std::string("甲\t\t丙"));
            QCOMPARE(kindAt(7), Kind::Para);
            QCOMPARE(textAt(7), std::string("批注段"));
            QCOMPARE(kindAt(8), Kind::Note);
            QCOMPARE(textAt(8), std::string("批注：批注文字"));
            QCOMPARE(kindAt(9), Kind::Image);
            QCOMPARE(textAt(9), std::string("示意图"));
            QCOMPARE(doc.blocks.at(9).imageIndex, 0);
            QCOMPARE(doc.images.size(), 1u);
            QCOMPARE(kindAt(10), Kind::Image);
            QCOMPARE(doc.blocks.at(10).imageReason, Reason::External);
            QCOMPARE(kindAt(11), Kind::Heading);
            QCOMPARE(int(doc.blocks.at(11).level), 6); // past 6, clamped
            for (const auto& block : doc.blocks)
                QVERIFY(block.text.find("SECRET") == std::string::npos);
            QVERIFY(structproto::parse(structproto::serialize(doc)).has_value());
        }
        // A presentation: slides as cards named by draw:name (or
        // numbered), their words in order, the notes labelled.
        {
            const std::string content = contentOf(
                u"<office:body><office:presentation>"
                "<draw:page draw:name=\"封面\">"
                "<draw:frame><draw:text-box><text:p>演示标题</text:p><text:p>副标题行</text:p>"
                "</draw:text-box></draw:frame>"
                "<presentation:notes><draw:frame><draw:text-box>"
                "<text:p>备注一</text:p><text:p>备注二</text:p>"
                "</draw:text-box></draw:frame></presentation:notes>"
                "</draw:page>"
                "<draw:page><draw:frame><draw:text-box>"
                "<text:h text:outline-level=\"2\">第二页标题</text:h>"
                "</draw:text-box></draw:frame></draw:page>"
                "</office:presentation></office:body>"_s.toUtf8().toStdString());
            const std::string odp = zipOf({
                {"mimetype", "application/vnd.oasis.opendocument.presentation"},
                {"META-INF/manifest.xml", manifest},
                {"content.xml", content},
            });
            extract::MemorySource mem(odp);
            structproto::Document doc;
            QCOMPARE(extract::extractStruct(mem, 936, doc), extract::Status::Ok);
            QCOMPARE(doc.blocks.size(), 7u);
            QCOMPARE(doc.blocks.at(0).kind, Kind::Slide);
            QCOMPARE(doc.blocks.at(0).text, std::string("封面"));
            QCOMPARE(doc.blocks.at(1).kind, Kind::Para);
            QCOMPARE(doc.blocks.at(1).text, std::string("演示标题"));
            QCOMPARE(doc.blocks.at(2).text, std::string("副标题行"));
            QCOMPARE(doc.blocks.at(3).kind, Kind::Note);
            QCOMPARE(doc.blocks.at(3).text, std::string("备注：备注一"));
            QCOMPARE(doc.blocks.at(4).kind, Kind::Note);
            QCOMPARE(doc.blocks.at(4).text, std::string("备注二"));
            QCOMPARE(doc.blocks.at(5).kind, Kind::Slide);
            QCOMPARE(doc.blocks.at(5).text, std::string("幻灯片 2"));
            QCOMPARE(doc.blocks.at(6).kind, Kind::Heading);
            QCOMPARE(int(doc.blocks.at(6).level), 2);
        }
        // Past 2,000 slides: cut there, and said.
        {
            std::string pages;
            for (int i = 0; i < 2001; ++i)
                pages += "<draw:page/>";
            const std::string odp = zipOf({
                {"mimetype", "application/vnd.oasis.opendocument.presentation"},
                {"META-INF/manifest.xml", manifest},
                {"content.xml", contentOf("<office:body><office:presentation>" + pages
                    + "</office:presentation></office:body>")},
            });
            extract::MemorySource mem(odp);
            structproto::Document doc;
            QCOMPARE(extract::extractStruct(mem, 936, doc), extract::Status::Ok);
            QCOMPARE(doc.blocks.size(), 2001u);
            QCOMPARE(doc.blocks.back().kind, Kind::Note);
            QCOMPARE(doc.blocks.back().text, std::string("幻灯片超过上限，仅显示前 2,000 页"));
            QVERIFY(doc.truncated);
        }
        // Encrypted by its manifest, a spreadsheet body, and a
        // content.xml past the cap: each its own answer, none read.
        {
            const std::string encrypted = zipOf({
                {"mimetype", "application/vnd.oasis.opendocument.text"},
                {"META-INF/manifest.xml",
                    "<?xml version=\"1.0\"?><manifest:manifest "
                    "xmlns:manifest=\"urn:oasis:names:tc:opendocument:xmlns:manifest:1.0\">"
                    "<manifest:file-entry manifest:full-path=\"content.xml\">"
                    "<manifest:encryption-data/></manifest:file-entry></manifest:manifest>"},
                {"content.xml", contentOf("<office:body><office:text><text:p>x</text:p></office:text></office:body>")},
            });
            extract::MemorySource mem(encrypted);
            structproto::Document doc;
            QCOMPARE(extract::extractStruct(mem, 936, doc), extract::Status::Encrypted);

            const std::string sheet = zipOf({
                {"mimetype", "application/vnd.oasis.opendocument.spreadsheet"},
                {"META-INF/manifest.xml", manifest},
                {"content.xml", contentOf("<office:body><office:spreadsheet/></office:body>")},
            });
            extract::MemorySource sheetMem(sheet);
            QCOMPARE(extract::extractStruct(sheetMem, 936, doc), extract::Status::Unsupported);

            const std::string huge = zipOf({
                {"mimetype", "application/vnd.oasis.opendocument.text"},
                {"META-INF/manifest.xml", manifest},
                {"content.xml", std::string(64u << 20, ' ') + "x"},
            });
            extract::MemorySource hugeMem(huge);
            QCOMPARE(extract::extractStruct(hugeMem, 936, doc), extract::Status::Unsupported);
        }

        // A repeated huge cell: materialising every copy would gather
        // gigabytes; the row's bytes cap first, the row still shows
        // (cut by the block caps) and the cut is said.
        {
            const std::string content = contentOf(
                "<office:body><office:text><table:table>"
                "<table:table-row table:number-rows-repeated=\"2\">"
                "<table:table-cell table:number-columns-repeated=\"10000\"><text:p>"
                + std::string(200'000, 'x')
                + "</text:p></table:table-cell></table:table-row>"
                "</table:table></office:text></office:body>");
            const std::string odt = zipOf({
                {"mimetype", "application/vnd.oasis.opendocument.text"},
                {"META-INF/manifest.xml", manifest},
                {"content.xml", content},
            });
            extract::MemorySource mem(odt);
            structproto::Document doc;
            QCOMPARE(extract::extractStruct(mem, 936, doc), extract::Status::Ok);
            QVERIFY(doc.truncated);
            QVERIFY(!doc.blocks.empty());
            QCOMPARE(doc.blocks.at(0).kind, Kind::TableRow);
        }

        // Nested tables share one pending-row budget: the outer row
        // fills it, so the inner table (inside the outer cell) cannot
        // materialise its repeated cell and its row stays absent.
        // Sequential tables release the budget between rows.
        {
            const std::string bigCell = std::string(200'000, 'x');
            const std::string nested = contentOf(
                "<office:body><office:text><table:table><table:table-row>"
                "<table:table-cell table:number-columns-repeated=\"10000\"><text:p>"
                + bigCell
                + "</text:p></table:table-cell><table:table-cell>"
                  "<table:table><table:table-row>"
                  "<table:table-cell table:number-columns-repeated=\"10000\"><text:p>"
                + bigCell
                + "</text:p></table:table-cell></table:table-row></table:table>"
                  "</table:table-cell></table:table-row></table:table>"
                  "</office:text></office:body>");
            const std::string odt = zipOf({
                {"mimetype", "application/vnd.oasis.opendocument.text"},
                {"META-INF/manifest.xml", manifest},
                {"content.xml", nested},
            });
            extract::MemorySource mem(odt);
            structproto::Document doc;
            QCOMPARE(extract::extractStruct(mem, 936, doc), extract::Status::Ok);
            QVERIFY(doc.truncated);
            int rows = 0;
            for (const auto& block : doc.blocks)
                rows += block.kind == Kind::TableRow ? 1 : 0;
            QCOMPARE(rows, 1);

            const std::string sequential = contentOf(
                "<office:body><office:text>"
                "<table:table><table:table-row>"
                "<table:table-cell table:number-columns-repeated=\"10000\"><text:p>"
                + bigCell
                + "</text:p></table:table-cell></table:table-row></table:table>"
                  "<table:table><table:table-row>"
                  "<table:table-cell table:number-columns-repeated=\"10000\"><text:p>"
                + bigCell
                + "</text:p></table:table-cell></table:table-row></table:table>"
                  "</office:text></office:body>");
            const std::string odt2 = zipOf({
                {"mimetype", "application/vnd.oasis.opendocument.text"},
                {"META-INF/manifest.xml", manifest},
                {"content.xml", sequential},
            });
            extract::MemorySource mem2(odt2);
            structproto::Document doc2;
            QCOMPARE(extract::extractStruct(mem2, 936, doc2), extract::Status::Ok);
            int rows2 = 0;
            for (const auto& block : doc2.blocks)
                rows2 += block.kind == Kind::TableRow ? 1 : 0;
            QCOMPARE(rows2, 2);
        }
    }
    void odsTableBlocks()
    {
        const std::string manifest = "<?xml version=\"1.0\"?><manifest:manifest "
            "xmlns:manifest=\"urn:oasis:names:tc:opendocument:xmlns:manifest:1.0\">"
            "<manifest:file-entry manifest:full-path=\"/\" "
            "manifest:media-type=\"application/vnd.oasis.opendocument.spreadsheet\"/></manifest:manifest>";
        const auto contentOf = [](const std::string& body) {
            return std::string("<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
                "<office:document-content "
                "xmlns:office=\"urn:oasis:names:tc:opendocument:xmlns:office:1.0\" "
                "xmlns:text=\"urn:oasis:names:tc:opendocument:xmlns:text:1.0\" "
                "xmlns:table=\"urn:oasis:names:tc:opendocument:xmlns:table:1.0\">")
                + body + "</office:document-content>";
        };
        // Two sheets: formatted text wins, a formula shows its cached
        // result, typed values without text show raw, a covered cell
        // keeps its place, repeated cells and rows materialise, empty
        // rows between content keep their numbers, and a million-row
        // empty tail is not counted.
        {
            const std::string content = contentOf(
                u"<office:body><office:spreadsheet>"
                "<table:table table:name=\"销售\">"
                "<table:table-row>"
                "<table:table-cell office:value-type=\"string\"><text:p>订单号</text:p></table:table-cell>"
                "<table:covered-table-cell/>"
                "<table:table-cell office:value-type=\"string\"><text:p>金额</text:p></table:table-cell>"
                "</table:table-row>"
                "<table:table-row table:number-rows-repeated=\"2\">"
                "<table:table-cell table:number-columns-repeated=\"16384\"/>"
                "</table:table-row>"
                "<table:table-row>"
                "<table:table-cell office:value-type=\"string\"><text:p>ORD-1</text:p></table:table-cell>"
                "<table:table-cell table:formula=\"of:=SUM(A1:A2)\" office:value-type=\"float\" "
                "office:value=\"1234.5\"><text:p>1,234.50</text:p></table:table-cell>"
                "<table:table-cell office:value-type=\"date\" office:date-value=\"2026-01-01\"/>"
                "<table:table-cell office:value-type=\"boolean\" office:boolean-value=\"true\"/>"
                "<table:table-cell office:value-type=\"float\" office:value=\"42\"/>"
                "<table:table-cell table:number-columns-repeated=\"2\" office:value-type=\"string\">"
                "<text:p>重</text:p></table:table-cell>"
                "</table:table-row>"
                "<table:table-row table:number-rows-repeated=\"2\">"
                "<table:table-cell office:value-type=\"string\"><text:p>重复行</text:p></table:table-cell>"
                "</table:table-row>"
                "<table:table-row table:number-rows-repeated=\"1048576\">"
                "<table:table-cell table:number-columns-repeated=\"16384\"/>"
                "</table:table-row>"
                "</table:table>"
                "<table:table table:name=\"第二表\">"
                "<table:table-row><table:table-cell office:value-type=\"string\">"
                "<text:p>乙表</text:p></table:table-cell></table:table-row>"
                "</table:table>"
                "</office:spreadsheet></office:body>"_s.toUtf8().toStdString());
            const std::string ods = zipOf({
                {"mimetype", "application/vnd.oasis.opendocument.spreadsheet"},
                {"META-INF/manifest.xml", manifest},
                {"content.xml", content},
            });
            extract::MemorySource mem(ods);
            tableproto::Workbook wb;
            QCOMPARE(extract::extractTable(mem, {}, wb), extract::Status::Ok);
            QVERIFY(!wb.truncated);
            QCOMPARE(wb.sheets.size(), 2u);
            QCOMPARE(wb.sheets[0].name, std::string("销售"));
            QCOMPARE(wb.sheets[0].maxCol, static_cast<std::uint16_t>(7));
            QCOMPARE(wb.sheets[0].rows.size(), 6u); // 1 + 2 empty + 1 + 2 repeated, no tail
            QCOMPARE(wb.sheets[0].rows[0].number, 1u);
            QCOMPARE(wb.sheets[0].rows[0].cells.size(), 2u);
            QCOMPARE(wb.sheets[0].rows[0].cells[1].col, static_cast<std::uint16_t>(2));
            QCOMPARE(wb.sheets[0].rows[1].number, 2u);
            QVERIFY(wb.sheets[0].rows[1].cells.empty());
            QCOMPARE(wb.sheets[0].rows[2].number, 3u);
            const auto& data = wb.sheets[0].rows[3];
            QCOMPARE(data.number, 4u);
            QCOMPARE(data.cells.size(), 7u); // 5 single + the repeated cell twice
            QCOMPARE(data.cells[1].text, std::string("1,234.50")); // cached, formatted
            QCOMPARE(data.cells[2].text, std::string("2026-01-01"));
            QCOMPARE(data.cells[3].text, std::string("true"));
            QCOMPARE(data.cells[4].text, std::string("42"));
            QCOMPARE(data.cells[4].col, static_cast<std::uint16_t>(4));
            QCOMPARE(data.cells[5].col, static_cast<std::uint16_t>(5));
            QCOMPARE(data.cells[6].col, static_cast<std::uint16_t>(6));
            QCOMPARE(data.cells[6].text, std::string("重"));
            QCOMPARE(wb.sheets[0].rows[4].number, 5u);
            QCOMPARE(wb.sheets[0].rows[5].number, 6u);
            QCOMPARE(wb.sheets[1].name, std::string("第二表"));
            QCOMPARE(wb.sheets[1].rows.size(), 1u);
            QVERIFY(tableproto::parse(tableproto::serialize(wb)).has_value());
        }
        // Past the column cap and past 256 sheets: cut there, and said.
        {
            std::string tables = "<table:table table:name=\"宽\">"
                "<table:table-row><table:table-cell table:number-columns-repeated=\"20000\" "
                "office:value-type=\"string\"><text:p>宽</text:p></table:table-cell></table:table-row>"
                "</table:table>";
            for (int i = 0; i < 256; ++i)
                tables += "<table:table table:name=\"S" + std::to_string(i) + "\"/>";
            const std::string ods = zipOf({
                {"mimetype", "application/vnd.oasis.opendocument.spreadsheet"},
                {"META-INF/manifest.xml", manifest},
                {"content.xml", contentOf("<office:body><office:spreadsheet>" + tables
                    + "</office:spreadsheet></office:body>")},
            });
            extract::MemorySource mem(ods);
            tableproto::Workbook wb;
            QCOMPARE(extract::extractTable(mem, {}, wb), extract::Status::Ok);
            QVERIFY(wb.truncated);
            QCOMPARE(wb.sheets.size(), 256u);
            QCOMPARE(wb.sheets[0].maxCol, static_cast<std::uint16_t>(16384));
            QVERIFY(tableproto::parse(tableproto::serialize(wb)).has_value());
        }
        // Encrypted by its manifest, and a text body: each its own
        // answer, neither read as a sheet.
        {
            const std::string encrypted = zipOf({
                {"mimetype", "application/vnd.oasis.opendocument.spreadsheet"},
                {"META-INF/manifest.xml",
                    "<?xml version=\"1.0\"?><manifest:manifest "
                    "xmlns:manifest=\"urn:oasis:names:tc:opendocument:xmlns:manifest:1.0\">"
                    "<manifest:file-entry manifest:full-path=\"content.xml\">"
                    "<manifest:encryption-data/></manifest:file-entry></manifest:manifest>"},
                {"content.xml", contentOf("<office:body><office:spreadsheet/></office:body>")},
            });
            extract::MemorySource mem(encrypted);
            tableproto::Workbook wb;
            QCOMPARE(extract::extractTable(mem, {}, wb), extract::Status::Encrypted);

            const std::string text = zipOf({
                {"mimetype", "application/vnd.oasis.opendocument.text"},
                {"META-INF/manifest.xml", manifest},
                {"content.xml", contentOf("<office:body><office:text/></office:body>")},
            });
            extract::MemorySource textMem(text);
            QCOMPARE(extract::extractTable(textMem, {}, wb), extract::Status::Unsupported);
        }
    }
    void excelDateRecognitionAndFormatting()
    {
        QCOMPARE(extract::builtInExcelDateKind(14), extract::ExcelDateKind::Date);
        QCOMPARE(extract::builtInExcelDateKind(22), extract::ExcelDateKind::DateTime);
        QCOMPARE(extract::builtInExcelDateKind(18), extract::ExcelDateKind::Time);
        QCOMPARE(extract::builtInExcelDateKind(31), extract::ExcelDateKind::Date);
        QCOMPARE(extract::builtInExcelDateKind(0), extract::ExcelDateKind::None);

        QCOMPARE(extract::excelDateKindForFormat("yyyy-mm-dd"), extract::ExcelDateKind::Date);
        QCOMPARE(extract::excelDateKindForFormat("yyyy\"年\"m\"月\"d\"日\""), extract::ExcelDateKind::Date);
        QCOMPARE(extract::excelDateKindForFormat("yyyy/mm/dd hh:mm"), extract::ExcelDateKind::DateTime);
        QCOMPARE(extract::excelDateKindForFormat("#,##0.00"), extract::ExcelDateKind::None);

        // 2026-01-01 = serial 46023 in 1900 epoch; 46023.5 = 2026-01-01 12:00.
        QCOMPARE(extract::formatExcelDate(46023.0, false, extract::ExcelDateKind::Date), std::optional<std::string>("2026-01-01"));
        QCOMPARE(extract::formatExcelDate(46023.5, false, extract::ExcelDateKind::DateTime), std::optional<std::string>("2026-01-01 12:00"));
        QCOMPARE(extract::formatExcelDate(60.0, false, extract::ExcelDateKind::Date), std::optional<std::string>("1900-02-29"));
        QCOMPARE(extract::formatExcelDate(0.25, false, extract::ExcelDateKind::Time), std::optional<std::string>("06:00"));
        QCOMPARE(extract::formatExcelDate(0.0, true, extract::ExcelDateKind::Date), std::optional<std::string>("1904-01-01"));
    }
    void extractTableOoxmlAndMarkup()
    {
        // Build a real .xlsx with styles (built-in date + custom CJK date), sharedStrings,
        // banner row, header row, empty middle column B, and column AA.
        mz_zip_archive zip {};
        QVERIFY(mz_zip_writer_init_heap(&zip, 0, 0));
        const auto put = [&](const char* name, const QByteArray& bytes) {
            return mz_zip_writer_add_mem(&zip, name, bytes.constData(), static_cast<size_t>(bytes.size()), MZ_BEST_SPEED);
        };
        QVERIFY(put("_rels/.rels",
            "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
            "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument\" Target=\"xl/workbook.xml\"/></Relationships>"));
        QVERIFY(put("xl/workbook.xml",
            u"<workbook xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\" xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\">"
            "<sheets><sheet name=\"销售\" sheetId=\"1\" r:id=\"rId1\"/></sheets></workbook>"_s.toUtf8()));
        QVERIFY(put("xl/_rels/workbook.xml.rels",
            "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
            "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/worksheet\" Target=\"worksheets/sheet1.xml\"/>"
            "<Relationship Id=\"rId2\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/styles\" Target=\"styles.xml\"/>"
            "<Relationship Id=\"rId3\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/sharedStrings\" Target=\"sharedStrings.xml\"/></Relationships>"));
        QVERIFY(put("xl/styles.xml",
            u"<styleSheet xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\">"
            "<numFmts count=\"1\"><numFmt numFmtId=\"164\" formatCode=\"yyyy&quot;年&quot;m&quot;月&quot;d&quot;日&quot;\"/></numFmts>"
            "<cellXfs count=\"3\"><xf numFmtId=\"0\"/><xf numFmtId=\"14\"/><xf numFmtId=\"164\"/></cellXfs></styleSheet>"_s.toUtf8()));
        QVERIFY(put("xl/sharedStrings.xml",
            u"<sst xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\">"
            "<si><t>2026年销售总表</t></si><si><t>订单号</t></si><si><t>日期</t></si><si><t>客户</t></si><si><t>远列备注</t></si></sst>"_s.toUtf8()));
        QVERIFY(put("xl/worksheets/sheet1.xml",
            u"<worksheet xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\"><sheetData>"
            "<row r=\"1\"><c r=\"A1\" t=\"s\"><v>0</v></c></row>"
            "<row r=\"2\"><c r=\"A2\" t=\"s\"><v>1</v></c><c r=\"C2\" t=\"s\"><v>2</v></c><c r=\"D2\" t=\"s\"><v>3</v></c><c r=\"AA2\" t=\"s\"><v>4</v></c></row>"
            "<row r=\"3\"><c r=\"A3\" t=\"inlineStr\"><is><t>ORD-101</t></is></c><c r=\"C3\" s=\"1\"><v>46023</v></c><c r=\"D3\" t=\"inlineStr\"><is><t>华东科技</t></is></c><c r=\"AA3\" t=\"inlineStr\"><is><t>重点</t></is></c></row>"
            "<row r=\"4\"><c r=\"A4\" t=\"inlineStr\"><is><t>ORD-102</t></is></c><c r=\"C4\" s=\"2\"><v>46095</v></c><c r=\"D4\" t=\"inlineStr\"><is><t>华南贸易</t></is></c></row>"
            "</sheetData></worksheet>"_s.toUtf8()));
        void* raw = nullptr;
        size_t len = 0;
        QVERIFY(mz_zip_writer_finalize_heap_archive(&zip, &raw, &len));
        const std::string xlsx(static_cast<const char*>(raw), len);
        mz_free(raw);
        mz_zip_writer_end(&zip);

        extract::MemorySource mem(xlsx);
        tableproto::Workbook wb;
        QCOMPARE(extract::extractTable(mem, {}, wb), extract::Status::Ok);
        QCOMPARE(wb.sheets.size(), 1u);
        QCOMPARE(wb.sheets[0].name, std::string("销售"));
        QCOMPARE(wb.sheets[0].maxCol, static_cast<std::uint16_t>(27));
        QCOMPARE(wb.sheets[0].rows.size(), 4u);
        QCOMPARE(wb.sheets[0].rows[2].cells[1].col, static_cast<std::uint16_t>(2));
        QCOMPARE(wb.sheets[0].rows[2].cells[1].text, std::string("2026-01-01"));
        QCOMPARE(wb.sheets[0].rows[2].cells[3].col, static_cast<std::uint16_t>(26));
        QCOMPARE(wb.sheets[0].rows[3].cells[1].text, std::string("2026-03-14"));
        // Smart header skips Row 1 single-cell banner and picks Row 2.
        QCOMPARE(contenttable::detectHeaderRow(wb.sheets[0]), 2u);

        // HTML table exported as .xls (with colspan + entity).
        const QByteArray htmlXls = u"<html><meta charset=\"utf-8\"><table>"
            "<tr><th>单号</th><th colspan=\"2\">客户 &amp; 区域</th><th>金额</th></tr>"
            "<tr><td>H-1</td><td>星辰</td><td>华东</td><td>8800</td></tr></table></html>"_s.toUtf8();
        extract::MemorySource htmlMem(std::string_view(htmlXls.constData(), static_cast<std::size_t>(htmlXls.size())));
        tableproto::Workbook htmlWb;
        QCOMPARE(extract::extractTable(htmlMem, {}, htmlWb), extract::Status::Ok);
        QCOMPARE(htmlWb.sheets.size(), 1u);
        QCOMPARE(htmlWb.sheets[0].rows.size(), 2u);
        QCOMPARE(htmlWb.sheets[0].rows[0].cells[1].text, std::string("客户 & 区域"));
        QCOMPARE(htmlWb.sheets[0].rows[0].cells[2].col, static_cast<std::uint16_t>(3)); // after colspan=2
        QCOMPARE(htmlWb.sheets[0].rows[1].cells[3].text, std::string("8800"));

        // SpreadsheetML (Excel 2003 XML).
        const QByteArray xmlXls = u"<?xml version=\"1.0\"?><Workbook><Worksheet ss:Name=\"明细\"><Table>"
            "<Row><Cell><Data>A</Data></Cell><Cell ss:Index=\"4\"><Data>D</Data></Cell></Row>"
            "</Table></Worksheet></Workbook>"_s.toUtf8();
        extract::MemorySource xmlMem(std::string_view(xmlXls.constData(), static_cast<std::size_t>(xmlXls.size())));
        tableproto::Workbook xmlWb;
        QCOMPARE(extract::extractTable(xmlMem, {}, xmlWb), extract::Status::Ok);
        QCOMPARE(xmlWb.sheets[0].name, std::string("明细"));
        QCOMPARE(xmlWb.sheets[0].rows[0].cells[1].col, static_cast<std::uint16_t>(3));
    }
    void csvTsvParsingAndTableModel()
    {
        QCOMPARE(contenttable::excelColumnName(0), u"A"_s);
        QCOMPARE(contenttable::excelColumnName(25), u"Z"_s);
        QCOMPARE(contenttable::excelColumnName(26), u"AA"_s);

        const QString csv = u"订单,客户,,备注\n"
                             "1001,\"华东, 上海\",,\"含\"\"引号\"\"与\n换行\"\n"
                             "1002,华南,,普通\n"_s;
        const auto wb = contenttable::parseDelimited(csv, false, false);
        QVERIFY(wb && wb->sheets.size() == 1);
        QCOMPARE(wb->sheets[0].rows.size(), 3u);
        QCOMPARE(wb->sheets[0].rows[1].cells.size(), 3u); // col 2 is empty and omitted sparsely
        QCOMPARE(wb->sheets[0].rows[1].cells[1].text, std::string("华东, 上海"));
        QCOMPARE(wb->sheets[0].rows[1].cells[2].col, static_cast<std::uint16_t>(3));
        QCOMPARE(wb->sheets[0].rows[1].cells[2].text, std::string("含\"引号\"与 换行"));
        QCOMPARE(contenttable::detectHeaderRow(wb->sheets[0]), 1u);
        QVERIFY(!wb->truncated);
        // The head-cut flag passes through, and the row cap sets it too:
        // both drive the table face's truncation disclosure.
        const auto cutWb = contenttable::parseDelimited(csv, false, true);
        QVERIFY(cutWb && cutWb->truncated);
        // A head cut drops the pending last row (it may be half a row);
        // the same text uncut keeps it.
        const auto cutRowWb = contenttable::parseDelimited(u"a,b\nc,d"_s, false, true);
        QVERIFY(cutRowWb && cutRowWb->truncated && cutRowWb->sheets.size() == 1);
        QCOMPARE(cutRowWb->sheets[0].rows.size(), 1u);
        const auto wholeRowWb = contenttable::parseDelimited(u"a,b\nc,d"_s, false, false);
        QVERIFY(wholeRowWb && !wholeRowWb->truncated && wholeRowWb->sheets.size() == 1);
        QCOMPARE(wholeRowWb->sheets[0].rows.size(), 2u);
        QString manyRows;
        manyRows.reserve(4 * 100001);
        for (int i = 0; i < 100001; ++i)
            manyRows += u"a,b\n"_s;
        const auto cappedWb = contenttable::parseDelimited(manyRows, false, false);
        QVERIFY(cappedWb && cappedWb->truncated);
        QCOMPARE(cappedWb->sheets[0].rows.size(), 100000u);
        // The cap also stops a last row that only finishes at EOF.
        const auto cappedEofWb = contenttable::parseDelimited(manyRows.left(400000) + u"c,d"_s, false, false);
        QVERIFY(cappedEofWb && cappedEofWb->truncated && cappedEofWb->sheets.size() == 1);
        QCOMPARE(cappedEofWb->sheets[0].rows.size(), 100000u);
        // A non-empty cell past the last column is dropped and disclosed;
        // empty ones past it are not a truncation.
        QString wideRow;
        wideRow.reserve(2 * 16385);
        for (int i = 0; i < 16385; ++i)
            wideRow += i ? u",a"_s : u"a"_s;
        const auto wideWb = contenttable::parseDelimited(wideRow, false, false);
        QVERIFY(wideWb && wideWb->truncated);
        QCOMPARE(wideWb->sheets[0].rows[0].cells.size(), 16384u);
        const auto wideEmptyWb = contenttable::parseDelimited(wideRow + u",,"_s, false, false);
        QVERIFY(wideEmptyWb && wideEmptyWb->truncated); // the 16385th cell still drops
        QCOMPARE(wideEmptyWb->sheets[0].rows[0].cells.size(), 16384u); // the row itself survives
        const auto wideThenNarrowWb = contenttable::parseDelimited(wideRow + u"\nx,y"_s, false, false);
        QVERIFY(wideThenNarrowWb && wideThenNarrowWb->truncated);
        QCOMPARE(wideThenNarrowWb->sheets[0].rows.size(), 2u); // a narrow last row is kept too
        QString wideBlank;
        wideBlank.reserve(2 * 16384 + 4);
        for (int i = 0; i < 16384; ++i)
            wideBlank += i ? u",a"_s : u"a"_s;
        wideBlank += u",,"_s;
        const auto wideBlankWb = contenttable::parseDelimited(wideBlank, false, false);
        QVERIFY(wideBlankWb && !wideBlankWb->truncated);

        // Build matching Document & verify ContentTableModel pruning, match col, and lossless TSV copy.
        doctext::DocText dt;
        dt.text = csv.toUtf8().toStdString();
        const auto doc = cd::document(dt);
        const auto needles = contentPattern(u"上海"_s, false).needles;
        const auto matches = std::make_shared<cd::Matches>(cd::find(doc, needles));
        const auto rows = cd::filter(*matches, {true}, {}, 0);

        ContentTableModel model;
        model.assign(wb, matches, rows.lines, rows.matches, needles, {true}, {}, -1, false,
            QColor(u"#0066CC"_s), true, {}, {});
        QCOMPARE(model.headerRowNumber(), 1);
        // Column C (index 2) is completely empty and pruned; active cols are A (0), B (1), D (3).
        QCOMPARE(model.columns().size(), 3);
        QCOMPARE(model.columns()[0].toMap().value(u"letter"_s).toString(), u"A"_s);
        QCOMPARE(model.columns()[1].toMap().value(u"letter"_s).toString(), u"B"_s);
        QCOMPARE(model.columns()[2].toMap().value(u"letter"_s).toString(), u"D"_s);
        QCOMPARE(model.columns()[1].toMap().value(u"title"_s).toString(), u"客户"_s);
        QVERIFY(model.columns()[1].toMap().value(u"hasMatch"_s).toBool());
        QVERIFY(!model.columns()[0].toMap().value(u"hasMatch"_s).toBool());
        QCOMPARE(model.rowCount(), 1);
        QCOMPARE(model.firstMatchedColumnAt(0), 1);

        int copiedRows = 0;
        const QString tsvWithHeader = model.formatTsv(true, -1, &copiedRows);
        QCOMPARE(copiedRows, 1);
        QCOMPARE(tsvWithHeader, u"订单\t客户\t备注\n1001\t华东, 上海\t含\"引号\"与 换行\n"_s);
        const QString tsvNoHeader = model.formatTsv(false, -1, &copiedRows);
        QCOMPARE(tsvNoHeader, u"1001\t华东, 上海\t含\"引号\"与 换行\n"_s);

        int colItems = 0;
        QCOMPARE(model.formatColumnValues(1, &colItems), u"华东, 上海\n"_s);
        QCOMPARE(colItems, 1);

        // The preview table-mode guard: a contradictory result is
        // corrected, the table error face keeps its way back.
        QCOMPARE(contenttable::tableModeGuard(false, false, true, false, false), 1); // text under 文本预览
        QCOMPARE(contenttable::tableModeGuard(false, true, true, true, false), 0); // error face
        QCOMPARE(contenttable::tableModeGuard(false, true, true, false, false), 1); // blank message
        QCOMPARE(contenttable::tableModeGuard(true, false, true, false, false), 2); // table, no workbook
        QCOMPARE(contenttable::tableModeGuard(true, false, true, false, true), 0); // normal table
        QCOMPARE(contenttable::tableModeGuard(false, false, false, false, false), 0); // normal text
    }
    void jsonYamlTreeRows()
    {
        const auto rowsOf = [](rowsproto::Kind kind, const std::string& text, rowsproto::Rows& rows) {
            extract::MemorySource mem(text);
            return extract::extractRows(mem, kind, 936, rows);
        };
        rowsproto::Rows rows;
        QCOMPARE(rowsOf(rowsproto::Kind::Json,
                     R"({"a":[1,{"b":"x"},"s"],"c":{},"d":true})", rows),
            extract::Status::Ok);
        QCOMPARE(rows.rows.size(), 8u);
        QCOMPARE(rows.rows[0].value, rowsproto::Value::Object);
        QCOMPARE(rows.rows[0].children, 3u);
        QCOMPARE(rows.rows[1].key, std::string("a"));
        QCOMPARE(rows.rows[1].value, rowsproto::Value::Array);
        QCOMPARE(rows.rows[2].key, std::string("[0]"));
        QCOMPARE(rows.rows[2].text, std::string("1"));
        QCOMPARE(rows.rows[4].level, std::uint8_t {3});
        QCOMPARE(rows.rows[4].text, std::string("\"x\""));
        QCOMPARE(rows.rows[6].children, 0u); // an empty object
        // The protocol round-trips, and refuses a lying child count, a
        // level jump, and a row count past the cap.
        const std::string bytes = rowsproto::serialize(rows);
        QVERIFY(rowsproto::parse(bytes).has_value());
        rowsproto::Rows lying = rows;
        lying.rows[0].children = 2;
        QVERIFY(!rowsproto::parse(rowsproto::serialize(lying)).has_value());
        lying = rows;
        lying.rows[1].level = 3;
        QVERIFY(!rowsproto::parse(rowsproto::serialize(lying)).has_value());
        QVERIFY(!rowsproto::parse(std::string_view(bytes).substr(0, bytes.size() - 1)).has_value());
        QVERIFY(!rowsproto::parse(bytes + "x").has_value());

        // Damaged, trailing, and over-cap JSON falls to the text face.
        QCOMPARE(rowsOf(rowsproto::Kind::Json, R"({"a":})", rows), extract::Status::Unsupported);
        QCOMPARE(rowsOf(rowsproto::Kind::Json, "{} {}", rows), extract::Status::Unsupported);
        QCOMPARE(rowsOf(rowsproto::Kind::Json, std::string(64, '[') + std::string(64, ']'), rows),
            extract::Status::Ok); // depth 64 exactly
        QCOMPARE(rowsOf(rowsproto::Kind::Json, std::string(65, '[') + std::string(65, ']'), rows),
            extract::Status::Unsupported); // depth past 64
        std::string many = "[";
        for (int i = 0; i < 50'000; ++i)
            many += i ? ",0" : "0";
        many += "]";
        QCOMPARE(rowsOf(rowsproto::Kind::Json, many, rows), extract::Status::Unsupported); // nodes past 50,000
        // A long string is a capped preview, said truncated.
        QCOMPARE(rowsOf(rowsproto::Kind::Json, "[\"" + std::string(300, 'a') + "\"]", rows), extract::Status::Ok);
        QVERIFY(rows.truncated);
        QVERIFY(rowsproto::detail::utf8Chars(rows.rows[1].text) <= rowsproto::kMaxPreviewChars);
        // A JSON file longer than the 1 MiB head is not parsed at all.
        QCOMPARE(rowsOf(rowsproto::Kind::Json, "[\"" + std::string(1u << 20, 'a') + "\"]", rows),
            extract::Status::Unsupported);

        // JSONC: comments and trailing commas stripped, strings untouched;
        // an unterminated comment falls to text.
        QCOMPARE(rowsOf(rowsproto::Kind::Jsonc,
                     "{ // note\n \"a\": [1, 2,], /* x */ \"b\": \"//not a comment\", }", rows),
            extract::Status::Ok);
        QCOMPARE(rows.rows.size(), 5u);
        QCOMPARE(rows.rows[4].text, std::string("\"//not a comment\""));
        QCOMPARE(rowsOf(rowsproto::Kind::Jsonc, "{\"a\": 1 /* open", rows), extract::Status::Unsupported);

        // YAML by indentation: maps, lists (indentless too), a list of
        // maps, nested lists, a block scalar as text, null for empty.
        QCOMPARE(rowsOf(rowsproto::Kind::Yaml,
                     "name: test\nlist:\n  - one\n  - key: val\n    other: 2\nseq:\n- a\n- b\nempty:\n"
                     "block: |\n  line1\n  line2\n",
                     rows),
            extract::Status::Ok);
        QCOMPARE(rows.rows.size(), 11u);
        QCOMPARE(rows.rows[1].value, rowsproto::Value::Array);
        QCOMPARE(rows.rows[1].children, 2u);
        QCOMPARE(rows.rows[3].value, rowsproto::Value::Object);
        QCOMPARE(rows.rows[3].children, 2u);
        QCOMPARE(rows.rows[6].value, rowsproto::Value::Array); // the indentless sequence
        QCOMPARE(rows.rows[9].text, std::string("null"));
        QCOMPARE(rows.rows[10].text, std::string("line1\nline2"));
        QVERIFY(rowsproto::parse(rowsproto::serialize(rows)).has_value());
        // Anchors, flow collections and a second document are declined
        // as low confidence: no rows, the text face says why.
        for (const std::string& text : {std::string("a: &x 1\nb: *x\n"), std::string("a: [1, 2]\n"),
                 std::string("a: 1\n---\nb: 2\n"), std::string("a: !!str x\n")}) {
            QCOMPARE(rowsOf(rowsproto::Kind::Yaml, text, rows), extract::Status::Ok);
            QVERIFY(rows.lowConfidence);
            QVERIFY(rows.rows.empty());
        }
        // A YAML file past the head: rows of its start, inputCut said,
        // the partial last line dropped. Lines are long enough that the
        // 1 MiB head holds ~10k rows, under the 50,000 row cap.
        std::string bigYaml = "a: 1\n";
        const std::string longLine = "b: " + std::string(100, 'x') + "\n";
        while (bigYaml.size() <= (1u << 20))
            bigYaml += longLine;
        QCOMPARE(rowsOf(rowsproto::Kind::Yaml, bigYaml, rows), extract::Status::Ok);
        QVERIFY(rows.inputCut);
        // Past the row cap the tree is declined whole, like JSON nodes.
        std::string manyYaml;
        for (int i = 0; i < 50'001; ++i)
            manyYaml += "b: 2\n";
        QCOMPARE(rowsOf(rowsproto::Kind::Yaml, manyYaml, rows), extract::Status::Unsupported);
        // UTF-16 with a byte order mark decodes in the sandbox.
        std::string utf16 = "\xFF\xFE";
        for (const char c : std::string("a: 1\n")) {
            utf16 += c;
            utf16 += '\0';
        }
        QCOMPARE(rowsOf(rowsproto::Kind::Yaml, utf16, rows), extract::Status::Ok);
        QCOMPARE(rows.rows[0].key, std::string("a"));
        // Lone surrogates: utf16ToUtf8 already maps each unpaired one
        // to one U+FFFD (appendUtf8CodePoint's guard), so two in a row
        // show two, not one per CESU byte.
        std::string lone = "\xFF\xFE";
        const auto put16 = [&lone](std::uint16_t unit) {
            lone += static_cast<char>(unit);
            lone += static_cast<char>(unit >> 8);
        };
        for (const char c : std::string("a: "))
            put16(static_cast<unsigned char>(c));
        put16(0xD800);
        put16(0xD800);
        put16('x');
        put16('\n');
        QCOMPARE(rowsOf(rowsproto::Kind::Yaml, lone, rows), extract::Status::Ok);
        QCOMPARE(rows.rows[0].text, std::string("\xEF\xBF\xBD\xEF\xBF\xBDx"));
        // A head full of lone surrogates stays linear and truncated.
        std::string manyLone = "\xFF\xFE";
        const auto put16Many = [&manyLone](std::uint16_t unit) {
            manyLone += static_cast<char>(unit);
            manyLone += static_cast<char>(unit >> 8);
        };
        for (const char c : std::string("a: "))
            put16Many(static_cast<unsigned char>(c));
        for (int i = 0; i < 200'000; ++i)
            put16Many(0xD800);
        put16Many('\n');
        QCOMPARE(rowsOf(rowsproto::Kind::Yaml, manyLone, rows), extract::Status::Ok);
        QVERIFY(rows.rows[0].text.starts_with("\xEF\xBF\xBD"));
        QVERIFY(rows.truncated);
    }

    void subtitleTimelineRows()
    {
        const auto rowsOf = [](rowsproto::Kind kind, const std::string& text, rowsproto::Rows& rows) {
            extract::MemorySource mem(text);
            return extract::extractRows(mem, kind, 936, rows);
        };
        rowsproto::Rows rows;
        QCOMPARE(rowsOf(rowsproto::Kind::Srt,
                     "1\n00:00:01,000 --> 00:00:03,500\n<i>Hello</i> world\nsecond line\n\n"
                     "bad block\n\n2\n00:00:04,000 --> 00:00:05,000\nBye\n",
                     rows),
            extract::Status::Ok);
        QCOMPARE(rows.rows.size(), 2u);
        QCOMPARE(rows.rows[0].key, std::string("0:00:01.000 \xE2\x86\x92 0:00:03.500"));
        QCOMPARE(rows.rows[0].text, std::string("Hello world\nsecond line"));
        QVERIFY(rowsproto::parse(rowsproto::serialize(rows)).has_value());
        // A GBK subtitle decodes by the legacy code page in the sandbox.
        QCOMPARE(rowsOf(rowsproto::Kind::Srt,
                     "1\n00:00:01,000 --> 00:00:02,000\n\xD6\xD0\xCE\xC4\n", rows),
            extract::Status::Ok);
        QCOMPARE(rows.rows[0].text, std::string("\xE4\xB8\xAD\xE6\x96\x87"));

        QCOMPARE(rowsOf(rowsproto::Kind::Vtt,
                     "WEBVTT\n\nNOTE a comment\nmore\n\ncue1\n00:01.000 --> 00:03.000 align:start\n<c>Hi</c>\n",
                     rows),
            extract::Status::Ok);
        QCOMPARE(rows.rows.size(), 1u);
        QCOMPARE(rows.rows[0].key, std::string("00:01.000 \xE2\x86\x92 00:03.000"));
        QCOMPARE(rows.rows[0].text, std::string("Hi"));
        QCOMPARE(rowsOf(rowsproto::Kind::Vtt, "00:01.000 --> 00:03.000\nHi\n", rows),
            extract::Status::Unsupported); // no WEBVTT header

        // ASS: Dialogue fields by the Format line (reordered here), the
        // style tags stripped, commas in the words kept, Comment skipped.
        QCOMPARE(rowsOf(rowsproto::Kind::Ass,
                     "[Events]\nFormat: Start, End, Layer, Style, Text\n"
                     "Dialogue: 0:00:01.00,0:00:03.50,0,Default,{\\an8}Hello, world\\Nnext\n"
                     "Comment: 0:00:01.00,0:00:02.00,0,Default,hidden\n",
                     rows),
            extract::Status::Ok);
        QCOMPARE(rows.rows.size(), 1u);
        QCOMPARE(rows.rows[0].text, std::string("Hello, world\nnext"));

        QCOMPARE(rowsOf(rowsproto::Kind::Lrc, "[ti:Song]\n[00:01.50]first\n[00:03][00:05.25]again\nbad\n", rows),
            extract::Status::Ok);
        QCOMPARE(rows.rows.size(), 3u);
        QCOMPARE(rows.rows[1].key, std::string("00:03.000"));
        QCOMPARE(rows.rows[2].text, std::string("again"));

        // No timed entry: the text face. One entry's words are capped,
        // and the entries are capped, both said truncated.
        QCOMPARE(rowsOf(rowsproto::Kind::Srt, "just words\nmore words\n", rows), extract::Status::Unsupported);
        QCOMPARE(rowsOf(rowsproto::Kind::Lrc, "[ti:Song]\nno times\n", rows), extract::Status::Unsupported);
        QCOMPARE(rowsOf(rowsproto::Kind::Srt,
                     "1\n00:00:01,000 --> 00:00:02,000\n" + std::string(1500, 'a') + "\n", rows),
            extract::Status::Ok);
        QVERIFY(rows.truncated);
        QVERIFY(rowsproto::detail::utf8Chars(rows.rows[0].text) <= rowsproto::kMaxSubtitleChars);
        std::string many;
        for (int i = 0; i < 20'001; ++i)
            many += "[00:01.00]line\n";
        QCOMPARE(rowsOf(rowsproto::Kind::Lrc, many, rows), extract::Status::Ok);
        QCOMPARE(rows.rows.size(), 20'000u);
        QVERIFY(rows.truncated);
        QVERIFY(rowsproto::parse(rowsproto::serialize(rows)).has_value());

        // Words with no tag close at all stay words, a head of them
        // read in one pass (no tail rescan per '<' or '{\').
        QCOMPARE(rowsOf(rowsproto::Kind::Srt,
                     "1\n00:00:01,000 --> 00:00:02,000\n" + std::string(900'000, '<') + "\n", rows),
            extract::Status::Ok);
        QVERIFY(rows.rows[0].text.starts_with("<<<"));
        QVERIFY(rows.truncated);
        std::string braces;
        for (int i = 0; i < 300'000; ++i)
            braces += "{\\";
        QCOMPARE(rowsOf(rowsproto::Kind::Srt,
                     "1\n00:00:01,000 --> 00:00:02,000\n" + braces + "\n", rows),
            extract::Status::Ok);
        QVERIFY(rows.rows[0].text.starts_with("{\\{\\"));
        QVERIFY(rows.truncated);
        // ASS escapes in one pass, the overlap kept: \\N is a kept
        // backslash then the break, \h a hard space.
        QCOMPARE(rowsOf(rowsproto::Kind::Ass,
                     "[Events]\nFormat: Start, End, Text\n"
                     "Dialogue: 0:00:01.00,0:00:02.00,a\\\\Nb\\hc\n",
                     rows),
            extract::Status::Ok);
        QCOMPARE(rows.rows[0].text, std::string("a\\\nb c"));
        std::string breaks;
        for (int i = 0; i < 200'000; ++i)
            breaks += "x\\N";
        QCOMPARE(rowsOf(rowsproto::Kind::Ass,
                     "[Events]\nFormat: Start, End, Text\nDialogue: 0:00:01.00,0:00:02.00," + breaks + "\n",
                     rows),
            extract::Status::Ok);
        QVERIFY(rows.rows[0].text.starts_with("x\nx\n"));
        QVERIFY(rows.truncated);
    }
    void logDiffLineRoles()
    {
        using syntax::LineRole;
        // Log levels: a word in the first 64 characters, any case;
        // INFO plain, a level buried in prose or past 64 not dyed,
        // and only .log files take log roles.
        QCOMPARE(syntax::lineRoleFor(u"app.log", u"2026-12-29 ERROR disk full"), LineRole::LogError);
        QCOMPARE(syntax::lineRoleFor(u"app.log", u"[fatal] boom"), LineRole::LogError);
        QCOMPARE(syntax::lineRoleFor(u"app.log", u"WARN: slow"), LineRole::LogWarn);
        QCOMPARE(syntax::lineRoleFor(u"app.log", u"warning: slow"), LineRole::LogWarn);
        QCOMPARE(syntax::lineRoleFor(u"app.log", u"DEBUG cache hit"), LineRole::LogDebug);
        QCOMPARE(syntax::lineRoleFor(u"app.log", u"TRACE enter"), LineRole::LogDebug);
        QCOMPARE(syntax::lineRoleFor(u"app.log", u"INFO started"), LineRole::None);
        QCOMPARE(syntax::lineRoleFor(u"app.log", u"errors were counted"), LineRole::None);
        QCOMPARE(syntax::lineRoleFor(u"app.log", QString(70, u'x') + u" ERROR late"), LineRole::None);
        QCOMPARE(syntax::lineRoleFor(u"notes.txt", u"ERROR disk full"), LineRole::None);
        // Diff: added/removed grounds, hunk and file headers their
        // own kinds (---/+++ are headers, not removed/added), a
        // binary patch section is header + plain, never decoded.
        QCOMPARE(syntax::lineRoleFor(u"x.diff", u"+added"), LineRole::DiffAdd);
        QCOMPARE(syntax::lineRoleFor(u"x.patch", u"-removed"), LineRole::DiffRemove);
        QCOMPARE(syntax::lineRoleFor(u"x.diff", u"@@ -1,3 +1,4 @@"), LineRole::DiffHunk);
        QCOMPARE(syntax::lineRoleFor(u"x.diff", u"diff --git a/x b/x"), LineRole::DiffHeader);
        QCOMPARE(syntax::lineRoleFor(u"x.diff", u"--- a/x"), LineRole::DiffHeader);
        QCOMPARE(syntax::lineRoleFor(u"x.diff", u"+++ b/x"), LineRole::DiffHeader);
        QCOMPARE(syntax::lineRoleFor(u"x.diff", u"Index: x"), LineRole::DiffHeader);
        QCOMPARE(syntax::lineRoleFor(u"x.diff", u"GIT binary patch"), LineRole::DiffHeader);
        QCOMPARE(syntax::lineRoleFor(u"x.diff", u"literal 3"), LineRole::None);
        QCOMPARE(syntax::lineRoleFor(u"x.diff", u" context"), LineRole::None);
        QCOMPARE(syntax::lineRoleFor(u"x.cpp", u"+added"), LineRole::None);
    }

    void codeSymbolOutline()
    {
        // C++: a type, a free function, a method; calls, control
        // flow and declarations are not symbols.
        const auto cpp = syntax::symbolsFor(u"x.cpp"_s,
            {u"namespace ws {"_s, u"class Preview {"_s, u"    void show(int row) {"_s, u"        if (row) {"_s,
             u"            hide();"_s, u"        }"_s, u"    }"_s, u"    void hide();"_s, u"};"_s,
             u"int main() {"_s, u"    return run();"_s, u"}"_s});
        QCOMPARE(cpp.size(), 4u);
        QCOMPARE(cpp[0].title, u"namespace ws");
        QCOMPARE(cpp[1].title, u"class Preview");
        QCOMPARE(cpp[1].level, 0);
        QCOMPARE(cpp[2].line, 2);
        QCOMPARE(cpp[2].level, 1);
        QCOMPARE(cpp[3].title, u"int main()");
        // Python by indentation, async included; Go receiver methods,
        // Rust fn/impl, JS arrow consts, QML ids and functions.
        const auto py = syntax::symbolsFor(u"x.py"_s,
            {u"class A:"_s, u"    def run(self):"_s, u"        pass"_s, u"async def main():"_s, u"    pass"_s});
        QCOMPARE(py.size(), 3u);
        QCOMPARE(py[1].level, 1);
        QCOMPARE(py[2].level, 0);
        const auto go = syntax::symbolsFor(u"x.go"_s,
            {u"type Server struct {"_s, u"}"_s, u"func (s *Server) Start() error {"_s, u"}"_s});
        QCOMPARE(go.size(), 2u);
        QCOMPARE(go[1].level, 1);
        const auto rs = syntax::symbolsFor(u"x.rs"_s,
            {u"struct Point {"_s, u"}"_s, u"impl Point {"_s, u"    fn new() -> Self {"_s, u"    }"_s, u"}"_s});
        QCOMPARE(rs.size(), 3u);
        const auto js = syntax::symbolsFor(u"x.ts"_s,
            {u"export class App {"_s, u"  run() {"_s, u"  }"_s, u"}"_s, u"const helper = (x) => x + 1;"_s});
        QCOMPARE(js.size(), 3u);
        const auto qml = syntax::symbolsFor(u"x.qml"_s,
            {u"Item {"_s, u"    id: root"_s, u"    function jump() {"_s, u"    }"_s, u"}"_s});
        QCOMPARE(qml.size(), 2u);
        // Not code, and the cap.
        QVERIFY(syntax::symbolsFor(u"x.txt"_s, {u"class A {"_s}).empty());
        QVERIFY(syntax::symbolsFor(u"x.md"_s, {u"# Title"_s}).empty());
        QStringList many;
        for (int i = 0; i < 2100; ++i)
            many.append(u"void f%1() {"_s.arg(i));
        QCOMPARE(syntax::symbolsFor(u"x.cpp", many).size(), syntax::kMostSymbols);
    }

    void csvHeaderFreezeDecision()
    {
        const auto freeze = [](const QString& csv) {
            const auto wb = contenttable::parseDelimited(csv, false, false);
            return wb && !wb->sheets.empty() && contenttable::csvHeaderFreezeDefault(wb->sheets[0]);
        };
        // A text first row over numbers or dates: a type difference.
        QVERIFY(freeze(u"name,amount,when\napple,12,2026-12-29\npear,3,2026-12-30\n"_s));
        // Text over text, distinct short labels.
        QVERIFY(freeze(u"name,city\napple,Osaka\npear,Kyoto\n"_s));
        // Fewer than two rows; an empty, numeric or date first-row cell.
        QVERIFY(!freeze(u"name,city\n"_s));
        QVERIFY(!freeze(u"name,,city\napple,x,Osaka\n"_s));
        QVERIFY(!freeze(u"2026,amount\n2027,12\n"_s));
        QVERIFY(!freeze(u"2026-12-29,amount\n2026-12-30,12\n"_s));
        // Repeated or long first-row cells over a text second row.
        QVERIFY(!freeze(u"name,name\napple,pear\n"_s));
        QVERIFY(!freeze(u"Name,name\napple,pear\n"_s));
        QVERIFY(!freeze(QString(u"%1,city\napple,Osaka\n"_s).arg(QString(65, u'x'))));
        QVERIFY(freeze(QString(u"%1,city\napple,Osaka\n"_s).arg(QString(64, u'x'))));
        // The type difference wins even with repeated labels (the table's
        // order); a second row with an empty cell is not all text.
        QVERIFY(freeze(u"name,name\napple,12\n"_s));
        QVERIFY(!freeze(u"name,city\napple,\n"_s));
        // The model: a delimited preview carries the default and the
        // toggle flips it for this preview; a plain assign never freezes.
        const auto wb = contenttable::parseDelimited(u"name,amount\napple,12\n"_s, false, false);
        ContentTableModel model;
        model.previewSheet(wb, 0, true);
        QVERIFY(model.headerFreezeAvailable());
        QVERIFY(model.headerFrozen());
        QCOMPARE(model.frozenRowNumber(), 1);
        QCOMPARE(model.frozenCells().size(), 2);
        QCOMPARE(model.frozenCells()[0].toString(), u"name"_s);
        model.toggleHeaderFrozen();
        QVERIFY(!model.headerFrozen());
        model.previewSheet(wb, 0, false);
        QVERIFY(!model.headerFreezeAvailable());
        QVERIFY(!model.headerFrozen());
        model.toggleHeaderFrozen();
        QVERIFY(!model.headerFrozen());
    }
    void fontFaceAndWoff()
    {
        // The specimen protocol carries the face drawn and the faces'
        // names, and refuses a face past the count or names past the cap.
        fontproto::Specimen specimen;
        specimen.family = "Test Sans";
        specimen.faces = 3;
        specimen.faceIndex = 1;
        specimen.faceNames = {"Test Sans", "Test Serif", ""};
        specimen.width = 2;
        specimen.height = 1;
        specimen.bgra = std::string(8, '\x7f');
        const auto back = fontproto::parse(fontproto::serialize(specimen));
        QVERIFY(back && back->faceIndex == 1 && back->faceNames.size() == 3
            && back->faceNames[1] == "Test Serif" && back->bgra.size() == 8);
        fontproto::Specimen lying = specimen;
        lying.faceIndex = 3;
        QVERIFY(!fontproto::parse(fontproto::serialize(lying)));
        lying = specimen;
        lying.faceNames.assign(fontproto::kMaxFaceNames + 1, "x");
        const auto capped = fontproto::parse(fontproto::serialize(lying));
        QVERIFY(capped && capped->faceNames.size() == fontproto::kMaxFaceNames);

        // A WOFF rebuilt into its sfnt: one stored table, one deflated.
        const auto be16 = [](std::string& out, std::uint16_t v) {
            out += static_cast<char>(v >> 8);
            out += static_cast<char>(v);
        };
        const auto be32 = [](std::string& out, std::uint32_t v) {
            out += static_cast<char>(v >> 24);
            out += static_cast<char>(v >> 16);
            out += static_cast<char>(v >> 8);
            out += static_cast<char>(v);
        };
        const std::string head(54, '\x01');
        const std::string name(400, 'n'); // deflates well under its size
        std::string deflated(mz_compressBound(static_cast<mz_ulong>(name.size())), '\0');
        mz_ulong deflatedSize = static_cast<mz_ulong>(deflated.size());
        QCOMPARE(mz_compress(reinterpret_cast<unsigned char*>(deflated.data()), &deflatedSize,
                     reinterpret_cast<const unsigned char*>(name.data()),
                     static_cast<mz_ulong>(name.size())),
            MZ_OK);
        deflated.resize(deflatedSize);
        QVERIFY(deflated.size() < name.size());
        const std::uint32_t totalSfnt = 12 + 2 * 16 + 54 + 2 + 400; // tables padded to 4
        std::string woff = "wOFF";
        be32(woff, 0x00010000);
        be32(woff, 0); // length, filled below
        be16(woff, 2);
        be16(woff, 0);
        be32(woff, totalSfnt);
        be16(woff, 1);
        be16(woff, 0);
        be32(woff, 0);
        be32(woff, 0);
        be32(woff, 0);
        be32(woff, 0);
        be32(woff, 0);
        QCOMPARE(woff.size(), 44u);
        const std::uint32_t headAt = 44 + 2 * 20;
        const std::uint32_t nameAt = headAt + static_cast<std::uint32_t>(head.size());
        const auto entry = [&](const char* tag, std::uint32_t at, std::uint32_t comp, std::uint32_t orig) {
            woff.append(tag, 4);
            be32(woff, at);
            be32(woff, comp);
            be32(woff, orig);
            be32(woff, 0x12345678);
        };
        entry("head", headAt, static_cast<std::uint32_t>(head.size()),
            static_cast<std::uint32_t>(head.size()));
        entry("name", nameAt, static_cast<std::uint32_t>(deflated.size()),
            static_cast<std::uint32_t>(name.size()));
        woff += head;
        woff += deflated;
        woff[8] = static_cast<char>(woff.size() >> 24);
        woff[9] = static_cast<char>(woff.size() >> 16);
        woff[10] = static_cast<char>(woff.size() >> 8);
        woff[11] = static_cast<char>(woff.size());
        std::string sfnt;
        QVERIFY(extract::woffToSfnt(woff, sfnt));
        QCOMPARE(sfnt.size(), static_cast<std::size_t>(totalSfnt));
        QCOMPARE(sfnt.substr(0, 4), std::string("\x00\x01\x00\x00", 4));
        QCOMPARE(sfnt.substr(12, 4), std::string("head"));
        QCOMPARE(sfnt.substr(28, 4), std::string("name"));
        QCOMPARE(sfnt.substr(12 + 2 * 16, 54), head);
        QCOMPARE(sfnt.substr(12 + 2 * 16 + 56, 400), name);
        // Bounds: a bomb's declared size, too many tables, a table past
        // the file, compressed past original, a lying total, not a WOFF.
        std::string bomb = woff;
        bomb[16] = bomb[17] = bomb[18] = bomb[19] = '\x7f';
        QVERIFY(!extract::woffToSfnt(bomb, sfnt));
        std::string many = woff;
        many[12] = 1;
        many[13] = 1; // 257 tables
        QVERIFY(!extract::woffToSfnt(many, sfnt));
        std::string past = woff;
        past[44 + 4] = past[44 + 5] = past[44 + 6] = past[44 + 7] = '\x7f';
        QVERIFY(!extract::woffToSfnt(past, sfnt));
        std::string grown = woff;
        grown[44 + 20 + 8] = grown[44 + 20 + 9] = grown[44 + 20 + 10] = grown[44 + 20 + 11] = '\x7f';
        QVERIFY(!extract::woffToSfnt(grown, sfnt));
        std::string lyingTotal = woff;
        lyingTotal[18] = lyingTotal[19] = 0; // totalSfntSize far under the tables
        QVERIFY(!extract::woffToSfnt(lyingTotal, sfnt));
        QVERIFY(!extract::woffToSfnt("wOF2" + woff.substr(4), sfnt));
        QVERIFY(!extract::woffToSfnt(woff.substr(0, 43), sfnt));
        // renderFont: WOFF2 is Unsupported, a damaged WOFF is Broken
        // (its facts, never loaded here).
        const auto render = [](const std::string& bytes, std::uint32_t face) {
            fontproto::Specimen out;
            extract::MemorySource source(bytes);
            return extract::renderFont(source, face, out);
        };
        QCOMPARE(render("wOF2" + std::string(64, '\0'), 0), extract::Status::Unsupported);
        QCOMPARE(render("wOFF" + std::string(64, '\0'), 0), extract::Status::Broken);
        QCOMPARE(render(std::string(64, 'x'), 0), extract::Status::Unsupported);
        // A real system font renders a specimen with ink, not a blank
        // picture: NATURAL analysis with an ALIASED_1x1 texture used to
        // succeed with zeroed bounds on every line and still return Ok.
        const QString windir = qEnvironmentVariable("WINDIR");
        QByteArray fontBytes;
        for (const QString& fontName : {u"arial.ttf"_s, u"segoeui.ttf"_s, u"msyh.ttc"_s}) {
            QFile font(windir + u"/Fonts/"_s + fontName);
            if (font.open(QIODevice::ReadOnly)) {
                fontBytes = font.readAll();
                break;
            }
        }
        QVERIFY(!fontBytes.isEmpty());
        fontproto::Specimen rendered;
        const std::string fontData = fontBytes.toStdString();
        extract::MemorySource fontSource(fontData);
        QCOMPARE(extract::renderFont(fontSource, 0, rendered), extract::Status::Ok);
        QCOMPARE(rendered.width, 1280u);
        QCOMPARE(rendered.height, 880u);
        bool ink = false;
        for (const char byte : rendered.bgra) {
            if (static_cast<unsigned char>(byte) != 255) {
                ink = true;
                break;
            }
        }
        QVERIFY(ink);
    }
    void mobiStructBlocks()
    {
        // Mobipocket stays out of the content index: its suffixes are
        // the preview's own.
        QVERIFY(!isDocumentExtension("mobi"));
        QVERIFY(!isDocumentExtension("azw"));
        QVERIFY(!isTextDocumentExtension("mobi"));
        QVERIFY(!isTextDocumentExtension("azw"));

        using Kind = structproto::Kind;
        using Reason = structproto::ImageReason;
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
        // A 2x2 24-bit BMP of one colour, so two picture records differ.
        const auto bmp = [&](char blue, char green, char red) {
            std::string out(54, '\0');
            out[0] = 'B';
            out[1] = 'M';
            const auto put32 = [&](std::size_t at, std::uint32_t v) { std::memcpy(&out[at], &v, 4); };
            const auto put16 = [&](std::size_t at, std::uint16_t v) { std::memcpy(&out[at], &v, 2); };
            put32(2, 54 + 16);
            put32(10, 54);
            put32(14, 40);
            put32(18, 2);
            put32(22, 2);
            put16(26, 1);
            put16(28, 24);
            for (int i = 0; i < 4; ++i)
                out += std::string {blue, green, red, '\0'};
            return out;
        };
        // PalmDOC literal encoding only: bytes 9..127 as themselves,
        // anything else in a literal run of up to eight.
        const auto palmDoc = [](std::string_view plain) {
            std::string out;
            std::size_t i = 0;
            const auto single = [](unsigned char c) { return c >= 9 && c < 128; };
            while (i < plain.size()) {
                if (single(static_cast<unsigned char>(plain[i]))) {
                    out.push_back(plain[i++]);
                    continue;
                }
                std::size_t run = 0;
                while (i + run < plain.size() && run < 8
                    && !single(static_cast<unsigned char>(plain[i + run])))
                    ++run;
                out.push_back(static_cast<char>(run));
                out.append(plain.substr(i, run));
                i += run;
            }
            return out;
        };
        struct Book {
            std::uint16_t compression = 2;
            std::uint16_t encryption = 0;
            std::uint32_t encoding = 65001;
            std::uint32_t version = 6;
            std::uint32_t type = 2;
            std::uint16_t textRecords = 1;
            std::uint32_t firstImage = 0xFFFFFFFFu;
            std::uint32_t extraFlags = 0;
            std::uint32_t headerLength = 232;
            std::string title = "A Book";
            std::string palmName = "TestBook";
            std::vector<std::pair<std::uint32_t, std::string>> exth;
        };
        // Record 0 by the MOBI field offsets (PalmDOC header, then the
        // MOBI header at 16, EXTH after it, the full name last).
        const auto record0 = [&](const Book& book) {
            std::string exth;
            if (!book.exth.empty()) {
                exth = "EXTH";
                exth.resize(12, '\0');
                for (const auto& [type, data] : book.exth) {
                    std::string entry(8, '\0');
                    putBe32(entry, 0, type);
                    const std::size_t padded = (data.size() + 3) / 4 * 4;
                    putBe32(entry, 4, static_cast<std::uint32_t>(8 + padded));
                    entry += data;
                    entry.resize(8 + padded, '\0');
                    exth += entry;
                }
                putBe32(exth, 4, static_cast<std::uint32_t>(exth.size()));
                putBe32(exth, 8, static_cast<std::uint32_t>(book.exth.size()));
            }
            std::string out(std::max<std::size_t>(248, 16 + book.headerLength), '\0');
            putBe16(out, 0, book.compression);
            putBe16(out, 8, book.textRecords);
            putBe16(out, 10, 4096);
            putBe16(out, 12, book.encryption);
            out.replace(16, 4, "MOBI");
            putBe32(out, 20, book.headerLength);
            putBe32(out, 24, book.type);
            putBe32(out, 28, book.encoding);
            putBe32(out, 36, book.version);
            putBe32(out, 104, 6);
            putBe32(out, 108, book.firstImage);
            putBe32(out, 128, book.exth.empty() ? 0 : 0x40);
            putBe32(out, 240, book.extraFlags);
            out += exth;
            putBe32(out, 84, book.title.empty() ? 0 : static_cast<std::uint32_t>(out.size()));
            putBe32(out, 88, static_cast<std::uint32_t>(book.title.size()));
            out += book.title;
            return out;
        };
        const auto assemble = [&](const Book& book, const std::vector<std::string>& rest) {
            std::vector<std::string> records {record0(book)};
            records.insert(records.end(), rest.begin(), rest.end());
            std::string out(78 + 8 * records.size() + 2, '\0');
            out.replace(0, std::min<std::size_t>(book.palmName.size(), 32), book.palmName);
            out.replace(60, 8, "BOOKMOBI");
            putBe16(out, 76, static_cast<std::uint16_t>(records.size()));
            std::size_t at = out.size();
            for (std::size_t i = 0; i < records.size(); ++i) {
                putBe32(out, 78 + 8 * i, static_cast<std::uint32_t>(at));
                at += records[i].size();
            }
            for (const std::string& record : records)
                out += record;
            return out;
        };
        const auto read = [](const std::string& bytes, structproto::Document& doc) {
            extract::MemorySource mem(bytes);
            return extract::extractStruct(mem, 936, doc);
        };
        const auto textAt = [](const structproto::Document& doc, std::size_t i) {
            const std::string& text = doc.blocks.at(i).text;
            return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size()));
        };

        // The whole book: two text records with trailing data (a
        // multibyte overlap and an index entry, extra flags 3), filler
        // records, then the pictures from record 5 -- so the picture
        // bases are pinned against a first image index that is not 1.
        {
            Book book;
            book.textRecords = 2;
            book.firstImage = 5;
            book.extraFlags = 3;
            book.title = u"结构之书"_s.toUtf8().toStdString();
            const auto cover = std::string("\0\0\0\0", 4);
            book.exth = {
                {100, u"作者甲"_s.toUtf8().toStdString()},
                {100, "Second Author"},
                {101, "A Publisher"},
                {103, "<p>A <b>fine</b> book &amp; more</p>"},
                {201, cover}, // cover offset 0: record 5, as recindex="1"
            };
            const std::string trailing("\x00\x01\x01\x02\x03\x04\x85", 7);
            const std::string html1 = u"<html><head><title>Not The Title</title>"
                "<meta charset=\"gbk\"></head><body><h1>第一章</h1><p>正文 &amp; 实体</p>"
                "<p><img recindex=\"00001\" alt=\"first\"/><img recindex=\"2\" alt=\"second\"/>"
                "<img recindex=\"0\"/><img recindex=\"99\"/>"
                "<img src=\"http://example.invalid/x.jpg\"/>"
                "<img src=\"kindle:embed:0002?mime=image/bmp\"/>"
                "<img recindex=\"3\"/><img recindex=\"4\"/></p>"_s.toUtf8().toStdString();
            const std::string html2 = u"<mbp:pagebreak/><h2>第二节</h2>"
                u"<ul><li>条目一</li></ul><p>caf\xE9</p></body></html>"_s.toUtf8().toStdString();
            const std::string webp = std::string("RIFF\x10\0\0\0WEBPVP8 ", 16) + std::string(16, '\0');
            const std::string bytes = assemble(book,
                {palmDoc(html1) + trailing, palmDoc(html2) + trailing, "GUIDE", "NCX",
                    bmp(0, 0, '\xFF'), bmp(0, '\xFF', 0), webp, ""});
            structproto::Document doc;
            QCOMPARE(read(bytes, doc), extract::Status::Ok);
            QCOMPARE(doc.blocks.at(0).kind, Kind::Heading);
            QCOMPARE(textAt(doc, 0), u"结构之书"_s);
            QCOMPARE(doc.blocks.at(1).kind, Kind::Image); // the cover
            QCOMPARE(textAt(doc, 2), u"作者甲"_s);
            QCOMPARE(textAt(doc, 3), u"Second Author"_s);
            QCOMPARE(textAt(doc, 4), u"A Publisher"_s);
            QCOMPARE(textAt(doc, 5), u"A fine book & more"_s);
            QCOMPARE(doc.blocks.at(6).kind, Kind::Heading);
            QCOMPARE(textAt(doc, 6), u"第一章"_s);
            QCOMPARE(textAt(doc, 7), u"正文 & 实体"_s);
            std::vector<const structproto::Block*> pictures;
            for (const auto& block : doc.blocks) {
                if (block.kind == Kind::Image)
                    pictures.push_back(&block);
            }
            QCOMPARE(pictures.size(), 9u); // cover, then the body's eight
            QVERIFY(pictures[0]->imageIndex >= 0);
            QCOMPARE(pictures[1]->imageIndex, pictures[0]->imageIndex); // recindex 1 is the cover record
            QVERIFY(pictures[2]->imageIndex >= 0);
            QVERIFY(pictures[2]->imageIndex != pictures[0]->imageIndex); // recindex 2, the next record
            QCOMPARE(pictures[6]->imageIndex, pictures[2]->imageIndex); // kindle:embed 0002 likewise
            QCOMPARE(pictures[3]->imageReason, Reason::Failed); // recindex 0
            QCOMPARE(pictures[4]->imageReason, Reason::Failed); // past the records
            QCOMPARE(pictures[5]->imageReason, Reason::External); // http, never fetched
            QCOMPARE(pictures[7]->imageReason, Reason::Unsupported); // WebP record
            QCOMPARE(pictures[8]->imageReason, Reason::Failed); // empty record
            QCOMPARE(doc.images.size(), 2u); // each picture decoded once
            QVERIFY(doc.images[0].bgra != doc.images[1].bgra);
            // The page break is a scene break, then the second section.
            const std::size_t scene = doc.blocks.size() - 4;
            QCOMPARE(textAt(doc, scene), u"———"_s);
            QCOMPARE(doc.blocks.at(scene + 1).kind, Kind::Heading);
            QCOMPARE(textAt(doc, scene + 1), u"第二节"_s);
            QCOMPARE(doc.blocks.at(scene + 2).kind, Kind::ListItem);
            QCOMPARE(textAt(doc, scene + 3), u"caf\xE9"_s);
            QVERIFY(!doc.truncated);
            QVERIFY(structproto::parse(structproto::serialize(doc)).has_value());
        }

        // PalmDOC's own shapes, hand-made: a literal run (with a NUL),
        // a space-and-character byte, a back-reference.
        {
            std::string record = "<p>";
            record += std::string("\x04" "a\0" "bc", 5);
            record.push_back('\xE4'); // space + 'd'
            record += std::string("\x80\x33", 2); // distance 6, length 6: "abc d" again
            record += "</p>";
            structproto::Document doc;
            QCOMPARE(read(assemble(Book {}, {record}), doc), extract::Status::Ok);
            QCOMPARE(textAt(doc, 1), u"abc dabc d"_s);
            // A distance before the record's start, a literal run past
            // its end, trailing data larger than the record: Broken.
            std::string bad = "<p>x";
            bad += std::string("\x83\x20", 2); // distance 100
            bad += "</p>";
            QCOMPARE(read(assemble(Book {}, {bad}), doc), extract::Status::Broken);
            QCOMPARE(read(assemble(Book {}, {std::string("<p>\x08" "ab", 6)}), doc),
                extract::Status::Broken);
            Book trailing;
            trailing.extraFlags = 2;
            QCOMPARE(read(assemble(trailing, {palmDoc("<p>x</p>") + std::string("\xE4", 1)}), doc),
                extract::Status::Broken);
            // A trailing entry whose size needs two backwards bytes
            // (300 = 2*128 + 44, the first of them marked).
            std::string big = palmDoc("<p>kept</p>") + std::string(298, 'z');
            big += std::string("\x82\x2C", 2);
            QCOMPARE(read(assemble(trailing, {big}), doc), extract::Status::Ok);
            QCOMPARE(textAt(doc, 1), u"kept"_s);
        }

        // No compression, CP1252 (its meta charset saying otherwise is
        // not applied over the book's encoding), the PalmDB name when
        // there is no full name.
        {
            Book book;
            book.compression = 1;
            book.encoding = 1252;
            book.title.clear();
            book.palmName = "PALMNAME";
            const std::string html = "<meta charset=\"utf-8\"><p>caf\xE9 \x93quoted\x94</p>";
            structproto::Document doc;
            QCOMPARE(read(assemble(book, {html}), doc), extract::Status::Ok);
            QCOMPARE(textAt(doc, 0), u"PALMNAME"_s);
            QCOMPARE(textAt(doc, 1), u"caf\xE9 \u201Cquoted\u201D"_s);
        }

        // The facts forms: DRM (either encryption), HUFF/CDIC, an
        // unknown compression, a renamed non-book, a record
        // table going backwards or past the file, no MOBI header, text
        // records that are not there, a book with no words.
        {
            structproto::Document doc;
            const std::string html = palmDoc("<p>words</p>");
            Book book;
            book.encryption = 1;
            QCOMPARE(read(assemble(book, {html}), doc), extract::Status::Encrypted);
            book.encryption = 2;
            QCOMPARE(read(assemble(book, {html}), doc), extract::Status::Encrypted);
            book = Book {};
            book.compression = 17480;
            QCOMPARE(read(assemble(book, {html}), doc), extract::Status::Unsupported);
            // A KF8 header with no FDST/INDX to splice by reads in
            // raw order and says so (the splicing itself is
            // kf8StructBlocks).
            book = Book {};
            book.version = 8;
            QCOMPARE(read(assemble(book, {html}), doc), extract::Status::Ok);
            book = Book {};
            book.type = 248;
            QCOMPARE(read(assemble(book, {html}), doc), extract::Status::Ok);
            book = Book {};
            book.compression = 3;
            QCOMPARE(read(assemble(book, {html}), doc), extract::Status::Broken);
            std::string renamed = assemble(Book {}, {html});
            renamed.replace(60, 8, "TEXtREAd");
            QCOMPARE(read(renamed, doc), extract::Status::Unsupported);
            std::string backwards = assemble(Book {}, {html, "x"});
            putBe32(backwards, 78 + 8, 90); // record 1 before record 0
            QCOMPARE(read(backwards, doc), extract::Status::Broken);
            std::string past = assemble(Book {}, {html});
            putBe32(past, 78, 0xFFFFFFF0u);
            QCOMPARE(read(past, doc), extract::Status::Broken);
            std::string noHeader = assemble(Book {}, {html});
            const std::size_t record0At = 78 + 16 + 2;
            noHeader.replace(record0At + 16, 4, "XXXX");
            QCOMPARE(read(noHeader, doc), extract::Status::Broken);
            book = Book {};
            book.textRecords = 3;
            QCOMPARE(read(assemble(book, {html}), doc), extract::Status::Broken);
            QCOMPARE(read(assemble(Book {}, {palmDoc("<html><body></body></html>")}), doc),
                extract::Status::NoText);
        }

        // A short MOBI header: the fields past it (EXTH flag, extra
        // data flags) are absent, not read from the bytes that lie
        // there. Caps: a record decompressing past 1 MiB is cut and
        // said; a long full name and description are cut at theirs; an
        // EXTH past the entry cap is skipped whole.
        {
            structproto::Document doc;
            Book book;
            book.headerLength = 100;
            book.extraFlags = 3;
            book.exth = {{100, "Hidden Author"}};
            QCOMPARE(read(assemble(book, {palmDoc("<p>words</p>")}), doc), extract::Status::Ok);
            QCOMPARE(doc.blocks.size(), 2u); // title and the paragraph, no author note

            std::string bomb = "<p>abcdefghij";
            for (int i = 0; i < 120'000; ++i)
                bomb += std::string("\x80\x57", 2); // distance 10, length 10
            bomb += "</p>";
            QCOMPARE(read(assemble(Book {}, {bomb}), doc), extract::Status::Ok);
            QVERIFY(doc.truncated);

            book = Book {};
            book.title = std::string(5000, 't');
            book.exth = {{103, std::string(70'000, 'd')}};
            QCOMPARE(read(assemble(book, {palmDoc("<p>words</p>")}), doc), extract::Status::Ok);
            QCOMPARE(doc.blocks.at(0).text.size(), 4096u);
            QCOMPARE(doc.blocks.at(1).kind, Kind::Note);
            QCOMPARE(doc.blocks.at(1).text.size(), structproto::kMaxBlockChars);
            QVERIFY(doc.truncated);

            book = Book {};
            book.exth.assign(1025, {100, "Author"});
            QCOMPARE(read(assemble(book, {palmDoc("<p>words</p>")}), doc), extract::Status::Ok);
            QCOMPARE(doc.blocks.size(), 2u);
        }
    }
    void kf8StructBlocks()
    {
        QVERIFY(!isDocumentExtension("azw3"));
        QVERIFY(!isTextDocumentExtension("azw3"));

        using Kind = structproto::Kind;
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
        const auto bmp = [&](char blue, char green, char red) {
            std::string out(54, '\0');
            out[0] = 'B';
            out[1] = 'M';
            const auto put32 = [&](std::size_t at, std::uint32_t v) { std::memcpy(&out[at], &v, 4); };
            const auto put16 = [&](std::size_t at, std::uint16_t v) { std::memcpy(&out[at], &v, 2); };
            put32(2, 54 + 16);
            put32(10, 54);
            put32(14, 40);
            put32(18, 2);
            put32(22, 2);
            put16(26, 1);
            put16(28, 24);
            for (int i = 0; i < 4; ++i)
                out += std::string {blue, green, red, '\0'};
            return out;
        };
        // Forward variable-width integers: seven bits a byte, most
        // significant first, the high bit set on the last byte.
        const auto encint = [](std::uint64_t v) {
            std::string out;
            do {
                out.push_back(static_cast<char>(v & 0x7F));
                v >>= 7;
            } while (v != 0);
            std::reverse(out.begin(), out.end());
            out.back() = static_cast<char>(out.back() | 0x80);
            return out;
        };
        struct TagDef {
            int tag;
            int valuesPerEntry;
            int mask;
        };
        // One INDX table as its two records: the meta record (192-byte
        // header, TAGX at 192) and one entry record (header, entries,
        // IDXT). A tag whose mask has two bits is written in the
        // byte-count form, as a real writer does when the count does
        // not fit the mask.
        const auto indx = [&](const std::vector<TagDef>& defs,
                              const std::vector<std::pair<std::string,
                                  std::vector<std::pair<int, std::vector<std::uint64_t>>>>>& entries) {
            std::string tagx = "TAGX";
            tagx.resize(12, '\0');
            for (const TagDef& def : defs) {
                tagx.push_back(static_cast<char>(def.tag));
                tagx.push_back(static_cast<char>(def.valuesPerEntry));
                tagx.push_back(static_cast<char>(def.mask));
                tagx.push_back('\0');
            }
            tagx += std::string("\0\0\0\x01", 4); // end of control byte
            putBe32(tagx, 4, static_cast<std::uint32_t>(tagx.size()));
            putBe32(tagx, 8, 1); // one control byte
            std::string meta(192, '\0');
            meta.replace(0, 4, "INDX");
            putBe32(meta, 4, 192);
            putBe32(meta, 24, 1); // one entry record follows
            putBe32(meta, 28, 65001);
            putBe32(meta, 36, static_cast<std::uint32_t>(entries.size()));
            putBe32(meta, 180, 192); // TAGX offset
            meta += tagx;

            std::string body;
            std::vector<std::uint16_t> starts;
            for (const auto& [key, tags] : entries) {
                starts.push_back(static_cast<std::uint16_t>(192 + body.size()));
                body.push_back(static_cast<char>(key.size()));
                body += key;
                int control = 0;
                for (const auto& [tag, values] : tags) {
                    for (const TagDef& def : defs) {
                        if (def.tag != tag)
                            continue;
                        const std::size_t count = values.size() / def.valuesPerEntry;
                        if ((def.mask & (def.mask - 1)) != 0) {
                            control |= def.mask; // byte-count form
                        } else {
                            int shift = 0;
                            while (((def.mask >> shift) & 1) == 0)
                                ++shift;
                            control |= static_cast<int>(count) << shift;
                        }
                    }
                }
                body.push_back(static_cast<char>(control));
                for (const TagDef& def : defs) {
                    for (const auto& [tag, values] : tags) {
                        if (tag != def.tag)
                            continue;
                        std::string coded;
                        for (const std::uint64_t value : values)
                            coded += encint(value);
                        if ((def.mask & (def.mask - 1)) != 0)
                            body += encint(coded.size());
                        body += coded;
                    }
                }
            }
            std::string record(192, '\0');
            record.replace(0, 4, "INDX");
            putBe32(record, 4, 192);
            putBe32(record, 20, static_cast<std::uint32_t>(192 + body.size()));
            putBe32(record, 24, static_cast<std::uint32_t>(entries.size()));
            putBe32(record, 28, 65001);
            record += body;
            record += "IDXT";
            for (const std::uint16_t start : starts) {
                std::string at(2, '\0');
                putBe16(at, 0, start);
                record += at;
            }
            return std::pair {meta, record};
        };
        struct Half {
            std::uint16_t encryption = 0;
            std::uint32_t version = 8;
            std::uint32_t type = 248;
            std::uint16_t textRecords = 2;
            std::uint32_t firstImage = 0xFFFFFFFFu;
            std::uint32_t fdst = 0xFFFFFFFFu;
            std::uint32_t fragmentIndex = 0xFFFFFFFFu;
            std::uint32_t skeletonIndex = 0xFFFFFFFFu;
            std::string title;
            std::vector<std::pair<std::uint32_t, std::string>> exth;
        };
        const auto record0 = [&](const Half& half) {
            std::string exth;
            if (!half.exth.empty()) {
                exth = "EXTH";
                exth.resize(12, '\0');
                for (const auto& [type, data] : half.exth) {
                    std::string entry(8, '\0');
                    putBe32(entry, 0, type);
                    const std::size_t padded = (data.size() + 3) / 4 * 4;
                    putBe32(entry, 4, static_cast<std::uint32_t>(8 + padded));
                    entry += data;
                    entry.resize(8 + padded, '\0');
                    exth += entry;
                }
                putBe32(exth, 4, static_cast<std::uint32_t>(exth.size()));
                putBe32(exth, 8, static_cast<std::uint32_t>(half.exth.size()));
            }
            std::string out(16 + 264, '\0'); // header long enough for the KF8 fields
            putBe16(out, 0, 1); // no compression
            putBe16(out, 8, half.textRecords);
            putBe16(out, 10, 4096);
            putBe16(out, 12, half.encryption);
            out.replace(16, 4, "MOBI");
            putBe32(out, 20, 264);
            putBe32(out, 24, half.type);
            putBe32(out, 28, 65001);
            putBe32(out, 36, half.version);
            putBe32(out, 108, half.firstImage);
            putBe32(out, 128, half.exth.empty() ? 0 : 0x40);
            putBe32(out, 192, half.fdst);
            putBe32(out, 248, half.fragmentIndex);
            putBe32(out, 252, half.skeletonIndex);
            out += exth;
            putBe32(out, 84, half.title.empty() ? 0 : static_cast<std::uint32_t>(out.size()));
            putBe32(out, 88, static_cast<std::uint32_t>(half.title.size()));
            out += half.title;
            return out;
        };
        const auto assemble = [&](const std::vector<std::string>& records) {
            std::string out(78 + 8 * records.size() + 2, '\0');
            out.replace(0, 8, "KF8BOOK");
            out.replace(60, 8, "BOOKMOBI");
            putBe16(out, 76, static_cast<std::uint16_t>(records.size()));
            std::size_t at = out.size();
            for (std::size_t i = 0; i < records.size(); ++i) {
                putBe32(out, 78 + 8 * i, static_cast<std::uint32_t>(at));
                at += records[i].size();
            }
            for (const std::string& record : records)
                out += record;
            return out;
        };
        const auto read = [](const std::string& bytes, structproto::Document& doc) {
            extract::MemorySource mem(bytes);
            return extract::extractStruct(mem, 936, doc);
        };
        const auto texts = [](const structproto::Document& doc) {
            QStringList out;
            for (const auto& block : doc.blocks) {
                if (!block.text.empty())
                    out.append(QString::fromUtf8(block.text.data(),
                        static_cast<qsizetype>(block.text.size())));
            }
            return out;
        };

        // A pure KF8 book: two skeletons in flow 0, the first with two
        // fragments stored after it, a style sheet as flow 1 (not
        // read), pictures by kindle:embed from the first image record.
        // Records: 0 header, 1-2 text, 3 FDST, 4-5 skeleton INDX,
        // 6-7 fragment INDX, 8-9 pictures.
        const std::string skelA = u"<html><body><h1>第一章</h1></body></html>"_s.toUtf8().toStdString();
        const std::string fragA1 = u"<p>甲段 <img src=\"kindle:embed:0001?mime=image/bmp\"/></p>"_s.toUtf8().toStdString();
        const std::string fragA2 = u"<p>乙段</p>"_s.toUtf8().toStdString();
        const std::string skelB = u"<html><body><h1>第二章</h1><p><img src=\"kindle:embed:0002\"/></p></body></html>"_s.toUtf8().toStdString();
        const std::string flow0 = skelA + fragA1 + fragA2 + skelB;
        const std::string css = "p { color: red; }";
        const std::string raw = flow0 + css;
        const std::size_t insertAt = skelA.find("</body>");
        const auto kf8Records = [&](const Half& half) {
            std::string fdst(12, '\0');
            fdst.replace(0, 4, "FDST");
            putBe32(fdst, 4, 12);
            putBe32(fdst, 8, 2);
            const auto pair = [&](std::uint32_t start, std::uint32_t end) {
                std::string at(8, '\0');
                putBe32(at, 0, start);
                putBe32(at, 4, end);
                return at;
            };
            fdst += pair(0, static_cast<std::uint32_t>(flow0.size()));
            fdst += pair(static_cast<std::uint32_t>(flow0.size()),
                static_cast<std::uint32_t>(raw.size()));
            const auto skel = indx({{1, 1, 1}, {6, 2, 2}},
                {{"SKEL0000000000", {{1, {2}}, {6, {0, skelA.size()}}}},
                    {"SKEL0000000001",
                        {{1, {0}},
                            {6, {skelA.size() + fragA1.size() + fragA2.size(), skelB.size()}}}}});
            const auto frag = indx({{2, 1, 1}, {3, 1, 2}, {4, 1, 4}, {6, 2, 0x18}},
                {{std::to_string(insertAt),
                     {{2, {0}}, {3, {0}}, {4, {0}}, {6, {skelA.size(), fragA1.size()}}}},
                    {std::to_string(insertAt),
                        {{2, {16}},
                            {3, {0}},
                            {4, {1}},
                            {6, {skelA.size() + fragA1.size(), fragA2.size()}}}}});
            return std::vector<std::string> {record0(half),
                raw.substr(0, raw.size() / 2), raw.substr(raw.size() / 2), fdst,
                skel.first, skel.second, frag.first, frag.second,
                bmp(0, 0, '\xFF'), bmp(0, '\xFF', 0)};
        };
        const auto kf8Half = [&] {
            Half half;
            half.firstImage = 8;
            half.fdst = 3;
            half.skeletonIndex = 4;
            half.fragmentIndex = 6;
            half.title = u"KF8 之书"_s.toUtf8().toStdString();
            half.exth = {{100, u"作者乙"_s.toUtf8().toStdString()},
                {201, std::string("\0\0\0\0", 4)}}; // cover: first picture record
            return half;
        };
        {
            structproto::Document doc;
            QCOMPARE(read(assemble(kf8Records(kf8Half())), doc), extract::Status::Ok);
            QCOMPARE(texts(doc),
                QStringList({u"KF8 之书"_s, u"作者乙"_s, u"第一章"_s, u"甲段"_s,
                    u"乙段"_s, u"第二章"_s}));
            std::vector<const structproto::Block*> pictures;
            for (const auto& block : doc.blocks) {
                if (block.kind == Kind::Image)
                    pictures.push_back(&block);
            }
            QCOMPARE(pictures.size(), 3u); // cover, then the body's two
            QCOMPARE(pictures[1]->imageIndex, pictures[0]->imageIndex); // embed 0001 is the cover record
            QVERIFY(pictures[2]->imageIndex >= 0);
            QVERIFY(pictures[2]->imageIndex != pictures[0]->imageIndex);
            QCOMPARE(doc.images.size(), 2u);
            QVERIFY(!doc.truncated);
            QVERIFY(structproto::parse(structproto::serialize(doc)).has_value());
        }

        // A combined file: a MOBI 7 half, a BOUNDARY record, then the
        // KF8 half, whose record numbers count from its own record 0
        // and whose metadata wins. The boundary value pointing
        // straight at the KF8 record 0 reads the same.
        const auto combined = [&](bool marker, std::uint16_t kf8Encryption) {
            Half front;
            front.version = 6;
            front.type = 2;
            front.textRecords = 1;
            front.title = u"旧半书名"_s.toUtf8().toStdString();
            const std::uint32_t boundary = marker ? 2 : 2;
            front.exth = {{121, std::string("\0\0\0", 3) + static_cast<char>(boundary)}};
            Half kf8 = kf8Half();
            kf8.encryption = kf8Encryption;
            std::vector<std::string> records {record0(front),
                u"<html><body><p>旧半正文</p></body></html>"_s.toUtf8().toStdString()};
            if (marker)
                records.push_back("BOUNDARY");
            const std::vector<std::string> rest = kf8Records(kf8);
            records.insert(records.end(), rest.begin(), rest.end());
            return assemble(records);
        };
        {
            structproto::Document doc;
            QCOMPARE(read(combined(true, 0), doc), extract::Status::Ok);
            QCOMPARE(texts(doc).first(), u"KF8 之书"_s);
            QVERIFY(texts(doc).contains(u"甲段"_s));
            QVERIFY(!texts(doc).contains(u"旧半正文"_s));
            QCOMPARE(read(combined(false, 0), doc), extract::Status::Ok);
            QVERIFY(texts(doc).contains(u"甲段"_s));
            // The KF8 half's DRM is the book's: no silent fall back to
            // the MOBI 7 half.
            QCOMPARE(read(combined(true, 2), doc), extract::Status::Encrypted);
        }

        // A boundary that leads nowhere: the MOBI 7 half, said among
        // the front matter.
        {
            Half front;
            front.version = 6;
            front.type = 2;
            front.textRecords = 1;
            front.title = u"旧半书名"_s.toUtf8().toStdString();
            front.exth = {{121, std::string("\0\0\0\x63", 4)}}; // record 99: not there
            structproto::Document doc;
            QCOMPARE(read(assemble({record0(front),
                              u"<html><body><p>旧半正文</p></body></html>"_s.toUtf8().toStdString()}),
                         doc),
                extract::Status::Ok);
            QCOMPARE(texts(doc),
                QStringList({u"旧半书名"_s, u"未读出 KF8 部分，按 MOBI 格式显示"_s,
                    u"旧半正文"_s}));
        }

        // A skeleton index that is not an index: the raw order, said,
        // the words still there.
        {
            std::vector<std::string> records = kf8Records(kf8Half());
            records[4] = "XXXX not an index";
            structproto::Document doc;
            QCOMPARE(read(assemble(records), doc), extract::Status::Ok);
            QVERIFY(texts(doc).contains(u"结构重构失败，按原始顺序显示"_s));
            QVERIFY(texts(doc).contains(u"第一章"_s));
            QVERIFY(texts(doc).contains(u"甲段"_s));
        }

        // An IDXT offset near UINT32_MAX: bounds-checked and degraded
        // to the raw order, not wrapped past the check into a throw.
        {
            std::vector<std::string> records = kf8Records(kf8Half());
            putBe32(records[5], 20, 0xFFFFFFFEu);
            structproto::Document doc;
            QCOMPARE(read(assemble(records), doc), extract::Status::Ok);
            QVERIFY(texts(doc).contains(u"结构重构失败，按原始顺序显示"_s));
            QVERIFY(texts(doc).contains(u"第一章"_s));
        }

        // A TAGX offset near UINT32_MAX: the named-offset check must
        // not wrap past the bounds into a throw; the index is refused
        // and the raw order shown (header length 184 leaves no TAGX
        // at the fallback place either).
        {
            std::vector<std::string> records = kf8Records(kf8Half());
            putBe32(records[4], 4, 184);
            putBe32(records[4], 180, 0xFFFFFFF8u);
            structproto::Document doc;
            QCOMPARE(read(assemble(records), doc), extract::Status::Ok);
            QVERIFY(texts(doc).contains(u"结构重构失败，按原始顺序显示"_s));
            QVERIFY(texts(doc).contains(u"第一章"_s));
        }

        // Skeletons overlapping one 1 MiB flow, thirty-three of them:
        // the assembled total passes the 32 MiB cap (the newline after
        // each skeleton counted), so reconstruction fails whole and
        // the raw order is shown instead of an unbounded splice.
        {
            Half half;
            half.textRecords = 1;
            half.fdst = 2;
            half.skeletonIndex = 3;
            half.fragmentIndex = 5;
            const std::string flow(1u << 20, 'a');
            std::string fdst(20, '\0');
            fdst.replace(0, 4, "FDST");
            putBe32(fdst, 4, 12);
            putBe32(fdst, 8, 1);
            putBe32(fdst, 12, 0);
            putBe32(fdst, 16, static_cast<std::uint32_t>(flow.size()));
            std::vector<std::pair<std::string,
                std::vector<std::pair<int, std::vector<std::uint64_t>>>>> skelEntries;
            for (int i = 0; i < 33; ++i) {
                skelEntries.push_back({"SKEL" + std::to_string(i),
                    {{1, {i == 0 ? 1u : 0u}}, {6, {0, flow.size()}}}});
            }
            const auto skel = indx({{1, 1, 1}, {6, 2, 2}}, skelEntries);
            const auto frag = indx({{3, 1, 1}, {4, 1, 2}, {6, 2, 4}},
                {{"0", {{3, {0}}, {4, {0}}, {6, {0, 0}}}}});
            structproto::Document doc;
            QCOMPARE(read(assemble({record0(half), flow, fdst, skel.first,
                              skel.second, frag.first, frag.second}),
                         doc),
                extract::Status::Ok);
            QVERIFY(texts(doc).contains(u"结构重构失败，按原始顺序显示"_s));
        }
    }
    void azw4PdfLocate()
    {
        // A print-replica book stays out of the content index, as the
        // other e-book suffixes do.
        QVERIFY(!isDocumentExtension("azw4"));
        QVERIFY(!isTextDocumentExtension("azw4"));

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
        // Record 0 as the MOBI offset table lays it out (the sample is
        // built from the table, not from the reader): compression,
        // encryption, the MOBI identifier and header length, extra
        // data flags at 240.
        const auto record0 = [&](std::uint16_t encryption, std::uint32_t extraFlags) {
            std::string out(256, '\0');
            putBe16(out, 0, 1); // no compression
            putBe16(out, 12, encryption);
            out.replace(16, 4, "MOBI");
            putBe32(out, 20, 232); // header length, from the identifier
            putBe32(out, 240, extraFlags);
            return out;
        };
        const auto assemble = [&](const std::vector<std::string>& records) {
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
            return out;
        };
        const auto locate = [](const std::string& bytes, extract::Azw4Pdf& pdf) {
            extract::MemorySource mem(bytes);
            return extract::locateAzw4Pdf(mem, pdf);
        };
        const std::string pdf = "%PDF-1.4\n1 0 obj\n<<>>\nendobj\n%%EOF";

        // Whole records: the PDF is one stretch of the file, located
        // in place; what follows it in the container is not its.
        {
            const std::string bytes = assemble({record0(0, 0), "GUIDE", pdf, "NCX"});
            extract::Azw4Pdf found;
            QCOMPARE(locate(bytes, found), extract::Status::Ok);
            QVERIFY(found.bytes.empty());
            QCOMPARE(found.length, pdf.size());
            QCOMPARE(bytes.substr(static_cast<std::size_t>(found.offset),
                         static_cast<std::size_t>(found.length)),
                pdf);
            // And read through an OffsetSource, clamped to its range.
            extract::MemorySource mem(bytes);
            extract::OffsetSource range(mem, found.offset, found.length);
            QCOMPARE(range.size(), pdf.size());
            std::string read(pdf.size() + 8, '\0');
            QCOMPARE(range.read(0, read.data(), read.size()), pdf.size());
            QCOMPARE(read.substr(0, pdf.size()), pdf);
            QCOMPARE(range.read(pdf.size(), read.data(), 8), std::size_t {0});
        }
        // Shares with trailing data (extra flags bit 0: the last byte
        // counts the overlap): stripped and spliced, the %%EOF
        // itself straddling two shares.
        {
            const std::string trailing("\xAA\x01", 2); // two bytes of it
            const std::size_t split = pdf.size() - 2; // "%%EO" | "F"
            const std::string bytes = assemble({record0(0, 1),
                pdf.substr(0, split) + trailing, pdf.substr(split) + trailing, "NCX"});
            extract::Azw4Pdf found;
            QCOMPARE(locate(bytes, found), extract::Status::Ok);
            QCOMPARE(found.bytes, pdf);
        }
        // DRM is Encrypted, whatever PDF-shaped bytes follow; no PDF
        // in the records, and not a Mobipocket book at all, are
        // Unsupported; a PDF with no end is Broken.
        {
            extract::Azw4Pdf found;
            QCOMPARE(locate(assemble({record0(2, 0), pdf}), found),
                extract::Status::Encrypted);
            QCOMPARE(locate(assemble({record0(0, 0), "<html>words</html>"}), found),
                extract::Status::Unsupported);
            std::string renamed = assemble({record0(0, 0), pdf});
            renamed.replace(60, 8, "BOOKXXXX");
            QCOMPARE(locate(renamed, found), extract::Status::Unsupported);
            QCOMPARE(locate(assemble({record0(0, 0), "%PDF-1.4\nno end here"}), found),
                extract::Status::Broken);
        }
    }
    void sqliteTableBlocks()
    {
        // SQLite stays out of the content index: its suffixes are the
        // preview's own, not the spreadsheet set the index reads.
        QVERIFY(!contenttable::isSpreadsheetSuffix(u"db"));
        QVERIFY(!contenttable::isSpreadsheetSuffix(u"sqlite"));
        QVERIFY(!contenttable::isSpreadsheetSuffix(u"sqlite3"));
        QVERIFY(!contenttable::isSpreadsheetSuffix(u"db3"));

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        int made = 0;
        const auto makeDb = [&](const QStringList& statements) {
            const QString path = dir.filePath(u"db%1.db"_s.arg(++made));
            const QString name = u"sqlite-preview-%1"_s.arg(made);
            {
                QSqlDatabase db = QSqlDatabase::addDatabase(u"QSQLITE"_s, name);
                db.setDatabaseName(path);
                if (!db.open())
                    return std::string();
                QSqlQuery query(db);
                bool ok = true;
                for (const QString& statement : statements)
                    ok = query.exec(statement) && ok;
                db.close();
                if (!ok) {
                    QSqlDatabase::removeDatabase(name);
                    return std::string();
                }
            }
            QSqlDatabase::removeDatabase(name);
            QFile file(path);
            if (!file.open(QIODevice::ReadOnly))
                return std::string();
            const QByteArray bytes = file.readAll();
            return std::string(bytes.constData(), static_cast<std::size_t>(bytes.size()));
        };
        const auto tableOf = [](const std::string& bytes, tableproto::Workbook& wb) {
            extract::MemorySource source(bytes);
            return extract::extractTable(source, {}, wb);
        };
        const auto cell = [](const tableproto::Sheet& sheet, std::size_t row, std::uint16_t col) {
            if (row >= sheet.rows.size())
                return std::string("<no row>");
            for (const tableproto::Cell& c : sheet.rows[row].cells)
                if (c.col == col)
                    return c.text;
            return std::string();
        };
        const auto sheetNamed = [](const tableproto::Workbook& wb, const std::string& name) {
            for (const tableproto::Sheet& sheet : wb.sheets)
                if (sheet.name == name)
                    return &sheet;
            return static_cast<const tableproto::Sheet*>(nullptr);
        };

        // Tables as sheets: the INTEGER PRIMARY KEY alias filled from the
        // rowid (no extra rowid column), other tables with one, the
        // internal table labelled, the view listed by name, blob/NULL/Inf
        // as shown.
        tableproto::Workbook wb;
        const std::string basic = makeDb({
            u"CREATE TABLE users(id INTEGER PRIMARY KEY, name TEXT, score REAL, data BLOB)"_s,
            u"INSERT INTO users VALUES(1, 'alice', 1.5, x'0102'), (2, NULL, 9e999, NULL), (-3, 'bob', 2.0, zeroblob(10))"_s,
            u"CREATE TABLE logs(msg TEXT, n INT PRIMARY KEY)"_s,
            u"INSERT INTO logs VALUES('a', 10), ('b', 20)"_s,
            u"CREATE TABLE auto(id INTEGER PRIMARY KEY AUTOINCREMENT, v TEXT)"_s,
            u"INSERT INTO auto(v) VALUES('x')"_s,
            u"CREATE VIEW v_users AS SELECT id FROM users"_s,
        });
        QVERIFY(!basic.empty());
        QCOMPARE(tableOf(basic, wb), extract::Status::Ok);
        QVERIFY(tableproto::parse(tableproto::serialize(wb)).has_value());
        const tableproto::Sheet* users = sheetNamed(wb, "users");
        QVERIFY(users);
        QCOMPARE(users->maxCol, std::uint16_t(4));
        QCOMPARE(cell(*users, 0, 0), std::string("id"));
        QCOMPARE(cell(*users, 1, 0), std::string("-3")); // rowid order
        QCOMPARE(cell(*users, 2, 1), std::string("alice"));
        QCOMPARE(cell(*users, 2, 3), std::string("[blob 2 \xE5\xAD\x97\xE8\x8A\x82]"));
        QCOMPARE(cell(*users, 3, 2), std::string("inf"));
        QCOMPARE(cell(*users, 3, 1), std::string()); // NULL is empty
        const tableproto::Sheet* logs = sheetNamed(wb, "logs");
        QVERIFY(logs);
        QCOMPARE(cell(*logs, 0, 0), std::string("rowid")); // INT PRIMARY KEY is no alias
        QCOMPARE(cell(*logs, 1, 0), std::string("1"));
        QCOMPARE(cell(*logs, 1, 2), std::string("10"));
        QVERIFY(sheetNamed(wb, "sqlite_sequence\xEF\xBC\x88\xE5\x86\x85\xE9\x83\xA8\xE8\xA1\xA8\xEF\xBC\x89"));
        const tableproto::Sheet* views = sheetNamed(wb,
            "\xE8\xA7\x86\xE5\x9B\xBE\xEF\xBC\x88\xE4\xBB\x85\xE5\x88\x97\xE5\x90\x8D\xEF\xBC\x89");
        QVERIFY(views);
        QCOMPARE(cell(*views, 1, 0), std::string("v_users"));

        // DESC and a table-level key are no alias either; a column added
        // later pads old rows with its literal default.
        const std::string shapes = makeDb({
            u"CREATE TABLE descpk(id INTEGER PRIMARY KEY DESC, v TEXT)"_s,
            u"INSERT INTO descpk VALUES(7, 'seven')"_s,
            u"CREATE TABLE tblpk(id INTEGER, v TEXT, PRIMARY KEY(id))"_s,
            u"INSERT INTO tblpk VALUES(8, 'eight')"_s,
            u"CREATE TABLE grown(id INTEGER PRIMARY KEY, a TEXT)"_s,
            u"INSERT INTO grown VALUES(1, 'old')"_s,
            u"ALTER TABLE grown ADD COLUMN b TEXT DEFAULT 'dflt'"_s,
            u"INSERT INTO grown VALUES(2, 'new', 'set')"_s,
        });
        QCOMPARE(tableOf(shapes, wb), extract::Status::Ok);
        const tableproto::Sheet* descpk = sheetNamed(wb, "descpk");
        QVERIFY(descpk);
        QCOMPARE(cell(*descpk, 0, 0), std::string("rowid"));
        QCOMPARE(cell(*descpk, 1, 1), std::string("7"));
        const tableproto::Sheet* grown = sheetNamed(wb, "grown");
        QVERIFY(grown);
        QCOMPARE(cell(*grown, 1, 2), std::string("dflt"));
        QCOMPARE(cell(*grown, 2, 2), std::string("set"));

        // Overflow pages, a UTF-16 database, and the 1,000-row cap said.
        const std::string overflow = makeDb({
            u"PRAGMA page_size=512"_s,
            u"CREATE TABLE big(id INTEGER PRIMARY KEY, body TEXT)"_s,
            u"INSERT INTO big VALUES(1, printf('%.*c', 5000, 'x')), (2, 'short')"_s,
        });
        QCOMPARE(tableOf(overflow, wb), extract::Status::Ok);
        QCOMPARE(wb.sheets.size(), 1u);
        QVERIFY(cell(wb.sheets[0], 1, 1).size() > 512); // cut at 512 chars, ellipsis added
        QCOMPARE(cell(wb.sheets[0], 2, 1), std::string("short"));
        const std::string utf16 = makeDb({
            u"PRAGMA encoding='UTF-16le'"_s,
            u"CREATE TABLE t(id INTEGER PRIMARY KEY, name TEXT)"_s,
            u"INSERT INTO t VALUES(1, '中文')"_s,
        });
        QCOMPARE(tableOf(utf16, wb), extract::Status::Ok);
        QCOMPARE(cell(wb.sheets[0], 1, 1), std::string("\xE4\xB8\xAD\xE6\x96\x87"));
        QStringList many = {u"CREATE TABLE t(id INTEGER PRIMARY KEY, v TEXT)"_s, u"BEGIN"_s};
        for (int i = 0; i < 1500; ++i)
            many.append(u"INSERT INTO t VALUES(%1, 'v%1')"_s.arg(i));
        many.append(u"COMMIT"_s);
        QCOMPARE(tableOf(makeDb(many), wb), extract::Status::Ok);
        QCOMPARE(wb.sheets[0].rows.size(), 1002u); // header, 1,000 rows, the note
        QVERIFY(cell(wb.sheets[0], 1001, 0).find("1,000") != std::string::npos);

        // WITHOUT ROWID and a virtual table say so instead of rows; the
        // FTS5 shadow tables are listed, labelled (when this SQLite has
        // FTS5 at all).
        const std::string misc = makeDb({
            u"CREATE TABLE wr(k TEXT PRIMARY KEY, v TEXT) WITHOUT ROWID"_s,
            u"INSERT INTO wr VALUES('a', '1')"_s,
        });
        QCOMPARE(tableOf(misc, wb), extract::Status::Ok);
        QVERIFY(cell(wb.sheets[0], 1, 0).find("WITHOUT ROWID") != std::string::npos);
        const std::string fts = makeDb({
            u"CREATE VIRTUAL TABLE ft USING fts5(body)"_s,
            u"INSERT INTO ft VALUES('hello world')"_s,
        });
        if (!fts.empty() && tableOf(fts, wb) == extract::Status::Ok) {
            const tableproto::Sheet* ft = sheetNamed(wb, "ft");
            QVERIFY(ft);
            QVERIFY(cell(*ft, 1, 0).find("\xE8\x99\x9A\xE6\x8B\x9F\xE8\xA1\xA8") != std::string::npos);
            QVERIFY(sheetNamed(wb, "ft_content\xEF\xBC\x88\xE5\xBD\xB1\xE5\xAD\x90\xE8\xA1\xA8\xEF\xBC\x89"));
        }

        // Quoted words are not keywords: a DEFAULT 'primary key' makes
        // no alias, a table named "create virtual table" shows its
        // rows, a column named generated keeps its name, and a CHECK
        // literal naming a default pads nothing. The author's own
        // spacing still reads: GENERATED and PRIMARY KEY across lines.
        // Comments in the column list itself (t11-t16) split and hide
        // nothing: no phantom column, no dropped or unaliased id, and
        // a parenthesised literal default pads past a comment.
        const std::string quoted = makeDb({
            u"CREATE TABLE t1(id INTEGER DEFAULT 'primary key', v TEXT)"_s,
            u"INSERT INTO t1 VALUES(NULL, 'x')"_s,
            u"CREATE TABLE \"create virtual table\"(v TEXT)"_s,
            u"INSERT INTO \"create virtual table\" VALUES('shown')"_s,
            u"CREATE TABLE t3(generated TEXT, v TEXT)"_s,
            u"INSERT INTO t3 VALUES('g', 'v')"_s,
            u"CREATE TABLE t4(a INTEGER, b INTEGER GENERATED\n  ALWAYS AS (a + 1), c TEXT)"_s,
            u"INSERT INTO t4(a, c) VALUES(1, 'x')"_s,
            u"CREATE TABLE t5(id INTEGER PRIMARY\n KEY, v TEXT)"_s,
            u"INSERT INTO t5 VALUES(NULL, 'x')"_s,
            u"CREATE TABLE t6(id INTEGER /* primary key */, v TEXT)"_s,
            u"INSERT INTO t6 VALUES(NULL, 'x')"_s,
            u"CREATE TABLE t7(a INTEGER, b INTEGER GENERATED /*x*/ ALWAYS AS (a + 1), c TEXT)"_s,
            u"INSERT INTO t7(a, c) VALUES(1, 'x')"_s,
            u"CREATE TABLE t8(id INTEGER -- primary key\n, v TEXT)"_s,
            u"INSERT INTO t8 VALUES(NULL, 'x')"_s,
            u"CREATE TABLE t9(id INTEGER PRIMARY /*x*/ KEY, v TEXT)"_s,
            u"INSERT INTO t9 VALUES(NULL, 'x')"_s,
            u"CREATE TABLE t10(id INTEGER PRIMARY KEY /*x*/ DESC, v TEXT)"_s,
            u"INSERT INTO t10 VALUES(NULL, 'x')"_s,
            u"CREATE TABLE t11(id INTEGER /* primary key, see docs */, v TEXT)"_s,
            u"INSERT INTO t11 VALUES(7, 'x')"_s,
            u"CREATE TABLE t12(/*c*/ id INTEGER PRIMARY KEY, v TEXT)"_s,
            u"INSERT INTO t12 VALUES(NULL, 'x')"_s,
            u"CREATE TABLE t13(id /*c*/ INTEGER PRIMARY KEY, v TEXT)"_s,
            u"INSERT INTO t13 VALUES(NULL, 'x')"_s,
            u"CREATE TABLE t14 /* ( */ (id INTEGER PRIMARY KEY, v TEXT)"_s,
            u"INSERT INTO t14 VALUES(NULL, 'x')"_s,
            u"CREATE TABLE t15(a TEXT)"_s,
            u"INSERT INTO t15 VALUES('old')"_s,
            u"ALTER TABLE t15 ADD COLUMN b TEXT DEFAULT (/* ) */ 'pad')"_s,
            u"INSERT INTO t15 VALUES('new', 'p2')"_s,
            u"CREATE TABLE t16(id INTEGER -- a, b\n, v TEXT)"_s,
            u"INSERT INTO t16 VALUES(7, 'x')"_s,
            u"CREATE TABLE g(a TEXT)"_s,
            u"INSERT INTO g VALUES('old')"_s,
            u"ALTER TABLE g ADD COLUMN b TEXT CHECK(b IS NULL OR b = 'default 5')"_s,
            u"INSERT INTO g VALUES('new', 'default 5')"_s,
        });
        QVERIFY(!quoted.empty());
        QCOMPARE(tableOf(quoted, wb), extract::Status::Ok);
        const tableproto::Sheet* t1 = sheetNamed(wb, "t1");
        QVERIFY(t1);
        QCOMPARE(cell(*t1, 0, 0), std::string("rowid")); // no alias from a literal
        QCOMPARE(cell(*t1, 1, 1), std::string()); // the NULL id stays empty
        const tableproto::Sheet* named = sheetNamed(wb, "create virtual table");
        QVERIFY(named);
        QCOMPARE(cell(*named, 1, 1), std::string("shown")); // rows, not the virtual note
        const tableproto::Sheet* t3 = sheetNamed(wb, "t3");
        QVERIFY(t3);
        QCOMPARE(cell(*t3, 0, 1), std::string("generated"));
        const tableproto::Sheet* t4 = sheetNamed(wb, "t4");
        QVERIFY(t4);
        QCOMPARE(t4->maxCol, std::uint16_t(3)); // rowid and the two stored columns
        QCOMPARE(cell(*t4, 1, 2), std::string("x"));
        const tableproto::Sheet* t5 = sheetNamed(wb, "t5");
        QVERIFY(t5);
        QCOMPARE(cell(*t5, 0, 0), std::string("id")); // the alias, across the line break
        QCOMPARE(cell(*t5, 1, 0), std::string("1"));
        const tableproto::Sheet* t6 = sheetNamed(wb, "t6");
        QVERIFY(t6);
        QCOMPARE(cell(*t6, 0, 0), std::string("rowid")); // a comment is not a key
        QCOMPARE(cell(*t6, 1, 1), std::string());
        const tableproto::Sheet* t7 = sheetNamed(wb, "t7");
        QVERIFY(t7);
        QCOMPARE(t7->maxCol, std::uint16_t(3)); // generated across a comment
        QCOMPARE(cell(*t7, 1, 2), std::string("x"));
        const tableproto::Sheet* t8 = sheetNamed(wb, "t8");
        QVERIFY(t8);
        QCOMPARE(cell(*t8, 0, 0), std::string("rowid")); // a line comment neither
        QCOMPARE(cell(*t8, 1, 1), std::string());
        const tableproto::Sheet* t9 = sheetNamed(wb, "t9");
        QVERIFY(t9);
        QCOMPARE(cell(*t9, 0, 0), std::string("id")); // the alias, across a comment
        QCOMPARE(cell(*t9, 1, 0), std::string("1"));
        const tableproto::Sheet* t10 = sheetNamed(wb, "t10");
        QVERIFY(t10);
        QCOMPARE(cell(*t10, 0, 0), std::string("rowid")); // DESC across a comment
        const tableproto::Sheet* t11 = sheetNamed(wb, "t11");
        QVERIFY(t11);
        QCOMPARE(t11->maxCol, std::uint16_t(3)); // no phantom column from the comment
        QCOMPARE(cell(*t11, 0, 0), std::string("rowid"));
        QCOMPARE(cell(*t11, 0, 1), std::string("id"));
        QCOMPARE(cell(*t11, 0, 2), std::string("v"));
        QCOMPARE(cell(*t11, 1, 0), std::string("1"));
        QCOMPARE(cell(*t11, 1, 1), std::string("7"));
        QCOMPARE(cell(*t11, 1, 2), std::string("x"));
        const tableproto::Sheet* t12 = sheetNamed(wb, "t12");
        QVERIFY(t12);
        QCOMPARE(cell(*t12, 0, 0), std::string("id")); // a head comment hides no column
        QCOMPARE(cell(*t12, 0, 1), std::string("v"));
        QCOMPARE(cell(*t12, 1, 0), std::string("1"));
        QCOMPARE(cell(*t12, 1, 1), std::string("x"));
        const tableproto::Sheet* t13 = sheetNamed(wb, "t13");
        QVERIFY(t13);
        QCOMPARE(cell(*t13, 0, 0), std::string("id")); // the alias, past a name comment
        QCOMPARE(cell(*t13, 0, 1), std::string("v"));
        QCOMPARE(cell(*t13, 1, 0), std::string("1"));
        QCOMPARE(cell(*t13, 1, 1), std::string("x"));
        const tableproto::Sheet* t14 = sheetNamed(wb, "t14");
        QVERIFY(t14);
        QCOMPARE(cell(*t14, 0, 0), std::string("id")); // a '(' in a comment opens nothing
        QCOMPARE(cell(*t14, 0, 1), std::string("v"));
        QCOMPARE(cell(*t14, 1, 0), std::string("1"));
        QCOMPARE(cell(*t14, 1, 1), std::string("x"));
        const tableproto::Sheet* t15 = sheetNamed(wb, "t15");
        QVERIFY(t15);
        QCOMPARE(cell(*t15, 1, 2), std::string("pad")); // a ')' in a comment closes nothing
        QCOMPARE(cell(*t15, 2, 2), std::string("p2"));
        const tableproto::Sheet* t16 = sheetNamed(wb, "t16");
        QVERIFY(t16);
        QCOMPARE(t16->maxCol, std::uint16_t(3)); // a line comment's comma splits nothing
        QCOMPARE(cell(*t16, 0, 1), std::string("id"));
        QCOMPARE(cell(*t16, 0, 2), std::string("v"));
        QCOMPARE(cell(*t16, 1, 1), std::string("7"));
        QCOMPARE(cell(*t16, 1, 2), std::string("x"));
        const tableproto::Sheet* g = sheetNamed(wb, "g");
        QVERIFY(g);
        QCOMPARE(cell(*g, 1, 2), std::string()); // no pad from a CHECK literal
        QCOMPARE(cell(*g, 2, 2), std::string("default 5"));

        // The schema sql kept together is budgeted: past it a table's
        // columns read colN and the workbook says truncated, while a
        // virtual table past the budget still says virtual (its
        // verdict was taken before its sql was let go).
        const QString bigDefault = QString(60'000, u'x');
        QStringList schemaMany;
        for (int i = 0; i < 150; ++i)
            schemaMany.append(u"CREATE TABLE t%1(a TEXT DEFAULT '%2')"_s.arg(i).arg(bigDefault));
        QCOMPARE(tableOf(makeDb(schemaMany), wb), extract::Status::Ok);
        QVERIFY(wb.truncated);
        const tableproto::Sheet* first = sheetNamed(wb, "t0");
        QVERIFY(first);
        QCOMPARE(cell(*first, 0, 1), std::string("a"));
        const tableproto::Sheet* last = sheetNamed(wb, "t149");
        QVERIFY(last);
        QCOMPARE(cell(*last, 0, 1), std::string("col1"));
        QStringList schemaVirtual = schemaMany;
        schemaVirtual.append(u"CREATE TABLE filler(a TEXT DEFAULT '%1')"_s.arg(QString(43'660, u'y')));
        schemaVirtual.append(u"CREATE VIRTUAL TABLE ft USING fts5(body)"_s);
        const std::string virtualPast = makeDb(schemaVirtual);
        if (!virtualPast.empty() && tableOf(virtualPast, wb) == extract::Status::Ok) {
            const tableproto::Sheet* ft = sheetNamed(wb, "ft");
            QVERIFY(ft);
            QVERIFY(cell(*ft, 1, 0).find("\xE8\x99\x9A\xE6\x8B\x9F\xE8\xA1\xA8") != std::string::npos);
            QCOMPARE(cell(*ft, 0, 0), std::string("col1")); // its sql truly let go
        }

        // The buffered rows' text together is budgeted at the
        // workbook's text cap: a wide table stops at part of its rows
        // and says so, rather than materialising past the cap.
        QStringList wideCols;
        QStringList wideExprs;
        for (int i = 0; i < 256; ++i) {
            wideCols.append(u"c%1 TEXT"_s.arg(i));
            wideExprs.append(u"printf('%.*c', 4000, 'x')"_s);
        }
        const std::string wide = makeDb({
            u"CREATE TABLE wide(%1)"_s.arg(wideCols.join(u", "_s)),
            u"WITH RECURSIVE s(n) AS (SELECT 1 UNION ALL SELECT n + 1 FROM s WHERE n < 30) "
            u"INSERT INTO wide SELECT %1 FROM s"_s.arg(wideExprs.join(u", "_s)),
        });
        QVERIFY(!wide.empty());
        QCOMPARE(tableOf(wide, wb), extract::Status::Ok);
        QVERIFY(wb.truncated);
        QCOMPARE(wb.sheets[0].rows.size(), 26u); // header, 24 rows within the cap, the note
        QVERIFY(cell(wb.sheets[0], 25, 0).find("\xE9\x83\xA8\xE5\x88\x86\xE8\xA1\x8C")
            != std::string::npos); // 部分行

        // The facts forms: WAL, no table, not a database, damaged.
        const std::string wal = makeDb({
            u"PRAGMA journal_mode=WAL"_s,
            u"CREATE TABLE t(id INTEGER PRIMARY KEY)"_s,
            u"INSERT INTO t VALUES(1)"_s,
        });
        QCOMPARE(tableOf(wal, wb), extract::Status::Wal);
        const std::string viewOnly = makeDb({u"CREATE VIEW only_v AS SELECT 1 AS x"_s});
        QCOMPARE(tableOf(viewOnly, wb), extract::Status::NoText);
        QCOMPARE(tableOf(std::string("not a database at all, just words"), wb),
            extract::Status::Unsupported);
        std::string damaged = basic;
        damaged.resize(damaged.size() - 100); // no longer whole pages
        QCOMPARE(tableOf(damaged, wb), extract::Status::Broken);
    }
    void chmContainerLzxBlocks()
    {
        // A help file stays out of the content index this round.
        QVERIFY(!isDocumentExtension("chm"));
        QVERIFY(!isTextDocumentExtension("chm"));

        // Synthetic samples built from the plan's offset tables, not
        // from the reader: ITSF header, ITSP directory of PMGL
        // chunks, encint entries, plain entries laid in the content
        // area, compressed entries naming stretches of the stream.
        const auto put16 = [](std::string& at, std::size_t offset, std::uint16_t v) {
            at[offset] = static_cast<char>(v);
            at[offset + 1] = static_cast<char>(v >> 8);
        };
        const auto put32 = [](std::string& at, std::size_t offset, std::uint32_t v) {
            for (int i = 0; i < 4; ++i)
                at[offset + i] = static_cast<char>(v >> (8 * i));
        };
        const auto put64 = [](std::string& at, std::size_t offset, std::uint64_t v) {
            for (int i = 0; i < 8; ++i)
                at[offset + i] = static_cast<char>(v >> (8 * i));
        };
        const auto encint = [](std::uint64_t v) {
            std::string out;
            char groups[9];
            int count = 0;
            do {
                groups[count++] = static_cast<char>(v & 0x7F);
                v >>= 7;
            } while (v != 0);
            for (int i = count - 1; i >= 0; --i)
                out.push_back(static_cast<char>(groups[i] | (i == 0 ? 0 : 0x80)));
            return out;
        };
        struct Part {
            std::string name;
            int section = 0;
            std::string bytes; // plain section: laid in the content area
            std::uint64_t offset = 0; // compressed section: in the stream
            std::uint64_t length = 0;
            std::uint64_t declaredLength = 0; // plain section: overrides bytes.size() when set
        };
        const auto assemble = [&](const std::vector<Part>& parts, std::uint32_t language = 0x409) {
            std::string content;
            std::vector<std::string> entries;
            for (const Part& part : parts) {
                std::uint64_t offset = part.offset;
                std::uint64_t length = part.length;
                if (part.section == 0) {
                    offset = content.size();
                    length = part.declaredLength != 0 ? part.declaredLength : part.bytes.size();
                    content += part.bytes;
                }
                std::string entry = encint(part.name.size());
                entry += part.name;
                entry += encint(static_cast<std::uint64_t>(part.section));
                entry += encint(offset);
                entry += encint(length);
                entries.push_back(entry);
            }
            // Entries are packed whole into PMGL chunks, never split
            // across one, the rest of a chunk its free space.
            const std::size_t chunkSize = 4096;
            std::vector<std::string> packed {std::string()};
            for (const std::string& entry : entries) {
                if (packed.back().size() + entry.size() > chunkSize - 20)
                    packed.push_back(std::string());
                packed.back() += entry;
            }
            const std::size_t chunks = packed.size();
            std::string directory(84, '\0');
            directory.replace(0, 4, "ITSP");
            put32(directory, 4, 1);
            put32(directory, 8, 84);
            put32(directory, 12, 10);
            put32(directory, 16, static_cast<std::uint32_t>(chunkSize));
            put32(directory, 20, 2);
            put32(directory, 24, 1);
            put32(directory, 28, 0);
            put32(directory, 32, 0);
            put32(directory, 36, static_cast<std::uint32_t>(chunks - 1));
            put32(directory, 40, 0xFFFFFFFF);
            put32(directory, 44, static_cast<std::uint32_t>(chunks));
            for (std::size_t chunk = 0; chunk < chunks; ++chunk) {
                std::string made(chunkSize, '\0');
                made.replace(0, 4, "PMGL");
                const std::size_t take = packed[chunk].size();
                made.replace(20, take, packed[chunk]);
                put32(made, 4, static_cast<std::uint32_t>(chunkSize - 20 - take));
                put32(made, 12, chunk == 0 ? 0xFFFFFFFF : static_cast<std::uint32_t>(chunk - 1));
                put32(made, 16, chunk + 1 == chunks ? 0xFFFFFFFF : static_cast<std::uint32_t>(chunk + 1));
                directory += made;
            }
            std::string out(120, '\0');
            out.replace(0, 4, "ITSF");
            put32(out, 4, 3);
            put32(out, 8, 96);
            put32(out, 20, language);
            put64(out, 56, 96);
            put64(out, 64, 24);
            put64(out, 72, 120);
            put64(out, 80, directory.size());
            put64(out, 88, 120 + directory.size());
            out += directory;
            out += content;
            return out;
        };
        const auto nameList = [&](const std::vector<std::string>& names) {
            std::string out(4, '\0');
            put16(out, 2, static_cast<std::uint16_t>(names.size()));
            for (const std::string& name : names) {
                std::string made(2, '\0');
                put16(made, 0, static_cast<std::uint16_t>(name.size()));
                for (const char c : name) {
                    made.push_back(c);
                    made.push_back('\0');
                }
                made += std::string(2, '\0');
                out += made;
            }
            put16(out, 0, static_cast<std::uint16_t>(out.size() / 2));
            return out;
        };
        const auto systemFile = [&](const std::string& title, const std::string& defaultPage) {
            std::string out(4, '\0');
            put16(out, 0, 3);
            const auto add = [&](std::uint16_t code, const std::string& value) {
                std::string made(4, '\0');
                put16(made, 0, code);
                put16(made, 2, static_cast<std::uint16_t>(value.size() + 1));
                made += value;
                made.push_back('\0');
                out += made;
            };
            if (!defaultPage.empty())
                add(2, defaultPage);
            if (!title.empty())
                add(3, title);
            return out;
        };
        const auto structOf = [](const std::string& bytes, structproto::Document& doc,
                                  unsigned page = 1252) {
            extract::MemorySource mem(bytes);
            return extract::extractStruct(mem, page, doc);
        };
        const auto chapters = [](const structproto::Document& doc) {
            std::vector<std::string> out;
            for (const structproto::Block& block : doc.blocks) {
                if (block.kind == structproto::Kind::Chapter)
                    out.push_back(block.text);
            }
            return out;
        };
        const auto anyText = [](const structproto::Document& doc, const std::string& needle) {
            for (const structproto::Block& block : doc.blocks) {
                if (block.text.find(needle) != std::string::npos)
                    return true;
            }
            return false;
        };

        // Plain pages: the title heads it, the default page first,
        // directory order after, a repeated name's first entry only,
        // internal entries never pages, a picture a placeholder.
        {
            const std::string bytes = assemble({
                {"::DataSpace/NameList", 0, nameList({"Uncompressed"})},
                {"/#SYSTEM", 0, systemFile("My Help", "b.html")},
                {"/a.html", 0, "<html><head><title>Page A</title></head><body>"
                               "<h1>Alpha</h1><p>First page.</p><img src=\"x.gif\" alt=\"pic\">"
                               "</body></html>"},
                {"/b.html", 0, "<html><body><h1>Beta</h1><p>Second page.</p></body></html>"},
                {"/a.html", 0, "<html><body><p>Duplicate, never shown.</p></body></html>"},
                {"/#TOPICS.htm", 0, "<html><body><p>Internal.</p></body></html>"},
            });
            structproto::Document doc;
            QCOMPARE(structOf(bytes, doc), extract::Status::Ok);
            QVERIFY(chapters(doc) == (std::vector<std::string> {"b.html", "a.html"}));
            QVERIFY(!doc.blocks.empty());
            QCOMPARE(doc.blocks.front().kind, structproto::Kind::Heading);
            QCOMPARE(doc.blocks.front().text, std::string("My Help"));
            QVERIFY(anyText(doc, "Beta"));
            QVERIFY(anyText(doc, "Alpha"));
            QVERIFY(!anyText(doc, "Duplicate"));
            QVERIFY(!anyText(doc, "Internal"));
            bool picture = false;
            for (const structproto::Block& block : doc.blocks)
                picture = picture || block.kind == structproto::Kind::Image;
            QVERIFY(picture);
        }

        // The directory is scanned whole, not walked by its chain:
        // a generator shape whose header names chunk 1 first while
        // chunk 0 (prev -1, next -1 here) carries the NameList and
        // the title, the page in chunk 1 whose next link loops.
        // Walking the chain would miss chunk 0 and loop; scanning
        // every PMGL chunk reads the help whole.
        {
            std::vector<Part> parts;
            parts.push_back({"::DataSpace/NameList", 0, nameList({"Uncompressed"})});
            parts.push_back({"/#SYSTEM", 0, systemFile("Scanned Help", "page.html")});
            for (int i = 0; i < 300; ++i)
                parts.push_back({"/dummy" + std::to_string(i) + ".txt", 0, "x"});
            parts.push_back({"/page.html", 0, "<html><body><p>Scanned page.</p></body></html>"});
            std::string bytes = assemble(parts);
            put32(bytes, 120 + 32, 1); // first PMGL: chunk 1
            put32(bytes, 120 + 84 + 16, 0xFFFFFFFF); // chunk 0's next: none
            put32(bytes, 120 + 84 + 4096 + 16, 1); // chunk 1's next: itself
            structproto::Document doc;
            QCOMPARE(structOf(bytes, doc), extract::Status::Ok);
            QVERIFY(chapters(doc) == (std::vector<std::string> {"page.html"}));
            QVERIFY(anyText(doc, "Scanned Help"));
            QVERIFY(anyText(doc, "Scanned page."));
        }

        // The language names the code page: a Chinese help's ANSI
        // entry name and title read as GBK on a 1252 machine.
        {
            const std::string bytes = assemble(
                {
                    {"::DataSpace/NameList", 0, nameList({"Uncompressed"})},
                    {"/#SYSTEM", 0, systemFile("\xD6\xD0\xCE\xC4\xB1\xEA\xCC\xE2", "")},
                    {"/\xD6\xD0\xCE\xC4.html", 0, "<html><body><p>Page.</p></body></html>"},
                },
                0x0804); // zh-CN
            structproto::Document doc;
            QCOMPARE(structOf(bytes, doc, 1252), extract::Status::Ok);
            QVERIFY(chapters(doc)
                == (std::vector<std::string> {"\xE4\xB8\xAD\xE6\x96\x87.html"}));
            QVERIFY(anyText(doc, "\xE4\xB8\xAD\xE6\x96\x87\xE6\xA0\x87\xE9\xA2\x98"));
        }

        // An LZX stream built by hand from the format: 16-bit
        // little-endian words, bits from the top.
        struct Bits {
            std::string bytes;
            std::uint32_t word = 0;
            int filled = 0;
            void write(std::uint32_t value, int count)
            {
                for (int i = count - 1; i >= 0; --i) {
                    word = (word << 1) | ((value >> i) & 1);
                    if (++filled == 16) {
                        bytes.push_back(static_cast<char>(word));
                        bytes.push_back(static_cast<char>(word >> 8));
                        word = 0;
                        filled = 0;
                    }
                }
            }
            void align()
            {
                if (filled != 0)
                    write(0, 16 - filled);
            }
            std::string finish()
            {
                align();
                return bytes;
            }
        };
        const auto codesOf = [](const std::vector<std::uint8_t>& lengths) {
            std::vector<std::pair<std::uint32_t, int>> codes(lengths.size(), {0, 0});
            std::array<int, 17> per {};
            for (const std::uint8_t length : lengths) {
                if (length != 0)
                    ++per[length];
            }
            std::array<std::uint32_t, 17> next {};
            std::uint32_t code = 0;
            for (int length = 1; length <= 16; ++length) {
                code = (code + static_cast<std::uint32_t>(per[length - 1])) << 1;
                next[length] = code;
            }
            for (std::size_t i = 0; i < lengths.size(); ++i) {
                if (lengths[i] != 0)
                    codes[i] = {next[lengths[i]]++, lengths[i]};
            }
            return codes;
        };
        // One tree's lengths from zero, through a pretree whose
        // lengths are given: zero runs, shared-difference runs and
        // single differences, as the format writes them.
        const auto writeLengths = [&](Bits& bits, const std::vector<std::uint8_t>& lengths,
                                      const std::vector<std::uint8_t>& pretreeLengths) {
            for (int i = 0; i < 20; ++i)
                bits.write(pretreeLengths[static_cast<std::size_t>(i)], 4);
            const auto codes = codesOf(pretreeLengths);
            const auto symbol = [&](int at) {
                bits.write(codes[static_cast<std::size_t>(at)].first,
                    codes[static_cast<std::size_t>(at)].second);
            };
            std::size_t at = 0;
            while (at < lengths.size()) {
                if (lengths[at] == 0) {
                    std::size_t run = 0;
                    while (at + run < lengths.size() && lengths[at + run] == 0)
                        ++run;
                    while (run >= 20) {
                        const std::size_t take = std::min<std::size_t>(51, run);
                        if (run - take != 0 && run - take < 4) {
                            symbol(18);
                            bits.write(static_cast<std::uint32_t>(run - 4 - 20), 5);
                            symbol(17);
                            bits.write(0, 4);
                            at += run;
                            run = 0;
                            break;
                        }
                        symbol(18);
                        bits.write(static_cast<std::uint32_t>(take - 20), 5);
                        at += take;
                        run -= take;
                    }
                    if (run >= 4) {
                        symbol(17);
                        bits.write(static_cast<std::uint32_t>(run - 4), 4);
                        at += run;
                    } else {
                        for (std::size_t i = 0; i < run; ++i)
                            symbol(0);
                        at += run;
                    }
                    continue;
                }
                const std::uint8_t delta = static_cast<std::uint8_t>((17 - lengths[at]) % 17);
                std::size_t run = 0;
                while (at + run < lengths.size() && lengths[at + run] == lengths[at])
                    ++run;
                while (run >= 4) {
                    const std::size_t take = run == 6 ? 4 : std::min<std::size_t>(5, run);
                    symbol(19);
                    bits.write(static_cast<std::uint32_t>(take - 4), 1);
                    symbol(delta);
                    at += take;
                    run -= take;
                }
                for (std::size_t i = 0; i < run; ++i)
                    symbol(delta);
                at += run;
            }
        };
        const auto pretreeFor = [](std::initializer_list<std::pair<int, int>> held) {
            std::vector<std::uint8_t> lengths(20, 0);
            for (const auto& [symbol, length] : held)
                lengths[static_cast<std::size_t>(symbol)] = static_cast<std::uint8_t>(length);
            return lengths;
        };
        // A verbatim block of literals only: every literal eight
        // bits, no match symbols, an empty length tree.
        const auto literalBlock = [&](Bits& bits, const std::string& text) {
            bits.write(1, 3);
            bits.write(static_cast<std::uint32_t>(text.size()) >> 8, 16);
            bits.write(static_cast<std::uint32_t>(text.size()) & 0xFF, 8);
            writeLengths(bits, std::vector<std::uint8_t>(256, 8),
                pretreeFor({{9, 1}, {18, 2}, {19, 2}}));
            writeLengths(bits, std::vector<std::uint8_t>(256, 0),
                pretreeFor({{17, 1}, {18, 1}}));
            writeLengths(bits, std::vector<std::uint8_t>(249, 0),
                pretreeFor({{17, 1}, {18, 1}}));
            for (const char c : text)
                bits.write(static_cast<unsigned char>(c), 8);
        };
        const auto controlData = [&](std::uint32_t reset, std::uint32_t window) {
            std::string out(28, '\0');
            put32(out, 0, 6);
            out.replace(4, 4, "LZXC");
            put32(out, 8, 2);
            put32(out, 12, reset);
            put32(out, 16, window);
            put32(out, 20, 1);
            return out;
        };
        const auto compressedHelp = [&](const std::string& stream, std::uint64_t span,
                                        std::uint32_t reset = 2, std::uint32_t window = 2) {
            std::string spanBytes(8, '\0');
            put64(spanBytes, 0, span);
            return assemble({
                {"::DataSpace/NameList", 0, nameList({"Uncompressed", "MSCompressed"})},
                {"::DataSpace/Storage/MSCompressed/Content", 0, stream},
                {"::DataSpace/Storage/MSCompressed/ControlData", 0, controlData(reset, window)},
                {"::DataSpace/Storage/MSCompressed/SpanInfo", 0, spanBytes},
                {"/page.html", 1, "", 0, span},
            });
        };
        const auto compressedOk = [&](const std::string& stream, std::uint64_t span,
                                      std::uint32_t reset = 2) {
            structproto::Document doc;
            QCOMPARE(structOf(compressedHelp(stream, span, reset), doc), extract::Status::Ok);
            QVERIFY(chapters(doc) == (std::vector<std::string> {"page.html"}));
        };

        // Verbatim literals, a match through a recent offset, an
        // aligned-offset match, an uncompressed block, and a reset
        // frame carrying the Intel header again: each stream
        // decompresses whole to its SpanInfo, the page a note for
        // now.
        {
            Bits bits;
            bits.write(0, 1); // no Intel translation
            literalBlock(bits, "<html><body><p>Compressed.</p></body></html>");
            compressedOk(bits.finish(), 44);
        }
        {
            // A=0, B=10, the match (slot 3, length 7) = 11: "AB" and
            // seven more B's through offset 1.
            Bits bits;
            bits.write(0, 1);
            bits.write(1, 3);
            bits.write(0, 16);
            bits.write(9, 8);
            std::vector<std::uint8_t> first(256, 0);
            first['A'] = 1;
            first['B'] = 2;
            writeLengths(bits, first, pretreeFor({{15, 2}, {16, 2}, {17, 2}, {18, 2}}));
            std::vector<std::uint8_t> second(256, 0);
            second[3 * 8 + 5] = 2;
            writeLengths(bits, second, pretreeFor({{15, 2}, {16, 2}, {17, 2}, {18, 2}}));
            writeLengths(bits, std::vector<std::uint8_t>(249, 0),
                pretreeFor({{17, 1}, {18, 1}}));
            bits.write(0, 1); // A
            bits.write(2, 2); // B
            bits.write(3, 2); // the match, slot 3: no footer bits
            compressedOk(bits.finish(), 9);
            // The same stream ending at SpanInfo 5: the match runs
            // past the span as a compressor's tail padding does, and
            // is copied only to the span.
            compressedOk(bits.finish(), 5);
        }
        {
            // Aligned: A=0, the match (slot 8, length 2) = 1, its
            // three footer bits through the aligned tree (symbol 2,
            // offset 16): twenty A's and two more.
            Bits bits;
            bits.write(0, 1);
            bits.write(2, 3);
            bits.write(0, 16);
            bits.write(22, 8);
            for (int i = 0; i < 8; ++i)
                bits.write(3, 3);
            std::vector<std::uint8_t> first(256, 0);
            first['A'] = 1;
            writeLengths(bits, first, pretreeFor({{16, 1}, {17, 2}, {18, 2}}));
            std::vector<std::uint8_t> second(256, 0);
            second[8 * 8] = 1;
            writeLengths(bits, second, pretreeFor({{16, 1}, {17, 2}, {18, 2}}));
            writeLengths(bits, std::vector<std::uint8_t>(249, 0),
                pretreeFor({{17, 1}, {18, 1}}));
            for (int i = 0; i < 20; ++i)
                bits.write(0, 1);
            bits.write(1, 1);
            bits.write(2, 3); // aligned symbol 2
            compressedOk(bits.finish(), 22);
        }
        {
            Bits bits;
            bits.write(0, 1);
            bits.write(3, 3);
            bits.write(0, 16);
            bits.write(5, 8);
            bits.align(); // 1-16 zero bits to a word boundary
            std::string stream = bits.bytes;
            std::string recent(12, '\0');
            put32(recent, 0, 1);
            put32(recent, 4, 1);
            put32(recent, 8, 1);
            stream += recent;
            stream += "HELLO";
            stream.push_back('\0'); // the odd block's pad byte
            compressedOk(stream, 5);
        }
        {
            // An uncompressed block whose header ends exactly on a
            // word boundary: one whole zero word of padding, then the
            // recent offsets and raw bytes. The verbatim block before
            // it (two one-bit A's) lands the header there; dropping
            // two words instead of one would shift the raw bytes and
            // break the stream.
            Bits bits;
            bits.write(0, 1); // no Intel translation
            bits.write(1, 3);
            bits.write(0, 16);
            bits.write(2, 8);
            std::vector<std::uint8_t> first(256, 0);
            first['A'] = 1;
            first['B'] = 2;
            writeLengths(bits, first, pretreeFor({{15, 2}, {16, 2}, {17, 2}, {18, 2}}));
            std::vector<std::uint8_t> second(256, 0);
            second[3 * 8 + 5] = 2;
            writeLengths(bits, second, pretreeFor({{15, 2}, {16, 2}, {17, 2}, {18, 2}}));
            writeLengths(bits, std::vector<std::uint8_t>(249, 0),
                pretreeFor({{17, 1}, {18, 1}}));
            bits.write(0, 1); // A
            bits.write(0, 1); // A
            bits.write(3, 3); // uncompressed, header ends word-aligned
            bits.write(0, 16);
            bits.write(5, 8);
            QCOMPARE(bits.filled, 0);
            std::string stream = bits.bytes;
            stream += std::string(2, '\0'); // the padding word
            std::string recent(12, '\0');
            put32(recent, 0, 1);
            put32(recent, 4, 1);
            put32(recent, 8, 1);
            stream += recent;
            stream += "HELLO";
            stream.push_back('\0'); // the odd block's pad byte
            compressedOk(stream, 7);
        }
        {
            // One frame a reset: the second frame reads the Intel
            // header (set, with its size) and a fresh block.
            Bits bits;
            bits.write(0, 1);
            literalBlock(bits, std::string(32768, 'A'));
            bits.align();
            bits.write(1, 1);
            bits.write(0, 16);
            bits.write(32778, 16);
            literalBlock(bits, std::string(10, 'B'));
            compressedOk(bits.finish(), 32778, 1);
        }
        {
            // A main-tree code of length 16, as a real help's tree
            // carries: A at length 1 (code 0), B at length 16 (code
            // 1 followed by fifteen zeroes), "AB" out.
            Bits bits;
            bits.write(0, 1);
            bits.write(1, 3);
            bits.write(0, 16);
            bits.write(2, 8);
            std::vector<std::uint8_t> first(256, 0);
            first['A'] = 1;
            first['B'] = 16;
            writeLengths(bits, first, pretreeFor({{1, 2}, {16, 2}, {17, 2}, {18, 2}}));
            writeLengths(bits, std::vector<std::uint8_t>(256, 0),
                pretreeFor({{17, 1}, {18, 1}}));
            writeLengths(bits, std::vector<std::uint8_t>(249, 0),
                pretreeFor({{17, 1}, {18, 1}}));
            bits.write(0, 1); // A
            bits.write(1u << 15, 16); // B
            compressedOk(bits.finish(), 2);
        }

        // The failure forms.
        {
            structproto::Document doc;
            QCOMPARE(structOf("not a help file at all, just words", doc),
                extract::Status::Unsupported);
            std::string bytes = assemble({
                {"::DataSpace/NameList", 0, nameList({"Uncompressed"})},
                {"/a.html", 0, "<html><body><p>Page.</p></body></html>"},
            });
            std::string versioned = bytes;
            put32(versioned, 4, 9);
            QCOMPARE(structOf(versioned, doc), extract::Status::Unsupported);
            std::string chunked = bytes;
            put32(chunked, 120 + 16, 3000); // not a power of two
            QCOMPARE(structOf(chunked, doc), extract::Status::Broken);
            std::string leafless = bytes;
            leafless.replace(120 + 84, 4, "PMGX"); // no PMGL chunk: no NameList
            QCOMPARE(structOf(leafless, doc), extract::Status::Broken);
            QCOMPARE(structOf(assemble({
                         {"/a.html", 0, "<html><body><p>Page.</p></body></html>"},
                     }),
                         doc),
                extract::Status::Broken); // no NameList
            QCOMPARE(structOf(assemble({
                         {"::DataSpace/NameList", 0, nameList({"Uncompressed"})},
                         {"/a.txt", 0, "words"},
                     }),
                         doc),
                extract::Status::NoText); // no HTML page
            QCOMPARE(structOf(assemble({
                         {"::DataSpace/NameList", 0, nameList({"Uncompressed"})},
                         {"/a.html", 5, "", 0, 10},
                     }),
                         doc),
                extract::Status::Broken); // a page in no section there is
        }
        {
            // ControlData in the compressed section is not read:
            // the parameters never come from the stream itself.
            std::string spanBytes(8, '\0');
            put64(spanBytes, 0, 5);
            structproto::Document doc;
            QCOMPARE(structOf(assemble({
                         {"::DataSpace/NameList", 0, nameList({"Uncompressed", "MSCompressed"})},
                         {"::DataSpace/Storage/MSCompressed/Content", 0, "12345"},
                         {"::DataSpace/Storage/MSCompressed/ControlData", 1, "", 0, 28},
                         {"::DataSpace/Storage/MSCompressed/SpanInfo", 0, spanBytes},
                         {"/page.html", 1, "", 0, 5},
                     }),
                         doc),
                extract::Status::Broken);
            // A SpanInfo past the cap is Unsupported, unread.
            Bits bits;
            bits.write(0, 1);
            literalBlock(bits, "HELLO");
            QCOMPARE(structOf(compressedHelp(bits.finish(), 129ull << 20), doc),
                extract::Status::Unsupported);
            // Output short of the SpanInfo is Broken.
            Bits shortBits;
            shortBits.write(0, 1);
            literalBlock(shortBits, "HELLO");
            QCOMPARE(structOf(compressedHelp(shortBits.finish(), 6), doc),
                extract::Status::Broken);
            // Content declared past the file's end is Broken, not
            // clamped to what is there: the stream itself is whole
            // and would decode, its declared length two bytes more
            // than the file holds.
            Bits wholeBits;
            wholeBits.write(0, 1);
            literalBlock(wholeBits, "HELLO");
            const std::string stream = wholeBits.finish();
            std::string spanFive(8, '\0');
            put64(spanFive, 0, 5);
            QCOMPARE(structOf(assemble({
                         {"::DataSpace/NameList", 0, nameList({"Uncompressed", "MSCompressed"})},
                         {"::DataSpace/Storage/MSCompressed/ControlData", 0, controlData(2, 2)},
                         {"::DataSpace/Storage/MSCompressed/SpanInfo", 0, spanFive},
                         {"::DataSpace/Storage/MSCompressed/Content", 0, stream, 0, 0,
                             static_cast<std::uint64_t>(stream.size()) + 2},
                         {"/page.html", 1, "", 0, 5},
                     }),
                         doc),
                extract::Status::Broken);
        }
        {
            // A match before anything is output, and an
            // oversubscribed main tree, are Broken whole.
            Bits bits;
            bits.write(0, 1);
            bits.write(1, 3);
            bits.write(0, 16);
            bits.write(7, 8);
            std::vector<std::uint8_t> first(256, 0);
            first['A'] = 1;
            first['B'] = 2;
            writeLengths(bits, first, pretreeFor({{15, 2}, {16, 2}, {17, 2}, {18, 2}}));
            std::vector<std::uint8_t> second(256, 0);
            second[3 * 8 + 5] = 2;
            writeLengths(bits, second, pretreeFor({{15, 2}, {16, 2}, {17, 2}, {18, 2}}));
            writeLengths(bits, std::vector<std::uint8_t>(249, 0),
                pretreeFor({{17, 1}, {18, 1}}));
            bits.write(3, 2); // the match first: offset 1, nothing output
            structproto::Document doc;
            QCOMPARE(structOf(compressedHelp(bits.finish(), 7), doc), extract::Status::Broken);

            Bits over;
            over.write(0, 1);
            over.write(1, 3);
            over.write(0, 16);
            over.write(1, 8);
            for (int i = 0; i < 20; ++i)
                over.write(i == 16 ? 1 : 0, 4);
            for (int i = 0; i < 256; ++i)
                over.write(0, 1); // every literal length 1: oversubscribed
            writeLengths(over, std::vector<std::uint8_t>(256, 0),
                pretreeFor({{17, 1}, {18, 1}}));
            writeLengths(over, std::vector<std::uint8_t>(249, 0),
                pretreeFor({{17, 1}, {18, 1}}));
            QCOMPARE(structOf(compressedHelp(over.finish(), 1), doc), extract::Status::Broken);
        }
    }
    void chmStructBlocks()
    {
        // The C1b face: compressed pages' bodies, a compressed
        // #SYSTEM, and pictures resolved inside the container.
        // Samples built from the plan's offset tables as in
        // chmContainerLzxBlocks, the stream a hand-built literal
        // block (every byte an eight-bit code).
        const auto put16 = [](std::string& at, std::size_t offset, std::uint16_t v) {
            at[offset] = static_cast<char>(v);
            at[offset + 1] = static_cast<char>(v >> 8);
        };
        const auto put32 = [](std::string& at, std::size_t offset, std::uint32_t v) {
            for (int i = 0; i < 4; ++i)
                at[offset + i] = static_cast<char>(v >> (8 * i));
        };
        const auto put64 = [](std::string& at, std::size_t offset, std::uint64_t v) {
            for (int i = 0; i < 8; ++i)
                at[offset + i] = static_cast<char>(v >> (8 * i));
        };
        const auto encint = [](std::uint64_t v) {
            std::string out;
            char groups[9];
            int count = 0;
            do {
                groups[count++] = static_cast<char>(v & 0x7F);
                v >>= 7;
            } while (v != 0);
            for (int i = count - 1; i >= 0; --i)
                out.push_back(static_cast<char>(groups[i] | (i == 0 ? 0 : 0x80)));
            return out;
        };
        struct Part {
            std::string name;
            std::uint64_t section = 0;
            std::string bytes; // plain section
            std::uint64_t offset = 0; // compressed section
            std::uint64_t length = 0;
        };
        const auto assemble = [&](const std::vector<Part>& parts) {
            std::string content;
            std::vector<std::string> entries;
            for (const Part& part : parts) {
                std::uint64_t offset = part.offset;
                std::uint64_t length = part.length;
                if (part.section == 0) {
                    offset = content.size();
                    length = part.bytes.size();
                    content += part.bytes;
                }
                std::string entry = encint(part.name.size());
                entry += part.name;
                entry += encint(part.section);
                entry += encint(offset);
                entry += encint(length);
                entries.push_back(entry);
            }
            const std::size_t chunkSize = 4096;
            std::vector<std::string> packed {std::string()};
            for (const std::string& entry : entries) {
                if (packed.back().size() + entry.size() > chunkSize - 20)
                    packed.push_back(std::string());
                packed.back() += entry;
            }
            std::string directory(84, '\0');
            directory.replace(0, 4, "ITSP");
            put32(directory, 4, 1);
            put32(directory, 8, 84);
            put32(directory, 16, static_cast<std::uint32_t>(chunkSize));
            put32(directory, 20, 2);
            put32(directory, 24, 1);
            put32(directory, 32, 0);
            put32(directory, 36, static_cast<std::uint32_t>(packed.size() - 1));
            put32(directory, 40, 0xFFFFFFFF);
            put32(directory, 44, static_cast<std::uint32_t>(packed.size()));
            for (std::size_t chunk = 0; chunk < packed.size(); ++chunk) {
                std::string made(chunkSize, '\0');
                made.replace(0, 4, "PMGL");
                made.replace(20, packed[chunk].size(), packed[chunk]);
                put32(made, 4, static_cast<std::uint32_t>(chunkSize - 20 - packed[chunk].size()));
                put32(made, 12, chunk == 0 ? 0xFFFFFFFF : static_cast<std::uint32_t>(chunk - 1));
                put32(made, 16,
                    chunk + 1 == packed.size() ? 0xFFFFFFFF : static_cast<std::uint32_t>(chunk + 1));
                directory += made;
            }
            std::string out(120, '\0');
            out.replace(0, 4, "ITSF");
            put32(out, 4, 3);
            put32(out, 8, 96);
            put32(out, 20, 0x409);
            put64(out, 56, 96);
            put64(out, 64, 24);
            put64(out, 72, 120);
            put64(out, 80, directory.size());
            put64(out, 88, 120 + directory.size());
            out += directory;
            out += content;
            return out;
        };
        const auto nameList = [&](const std::vector<std::string>& names) {
            std::string out(4, '\0');
            put16(out, 2, static_cast<std::uint16_t>(names.size()));
            for (const std::string& name : names) {
                std::string made(2, '\0');
                put16(made, 0, static_cast<std::uint16_t>(name.size()));
                for (const char c : name) {
                    made.push_back(c);
                    made.push_back('\0');
                }
                made += std::string(2, '\0');
                out += made;
            }
            put16(out, 0, static_cast<std::uint16_t>(out.size() / 2));
            return out;
        };
        const auto systemFile = [&](const std::string& title, const std::string& defaultPage) {
            std::string out(4, '\0');
            put16(out, 0, 3);
            const auto add = [&](std::uint16_t code, const std::string& value) {
                std::string made(4, '\0');
                put16(made, 0, code);
                put16(made, 2, static_cast<std::uint16_t>(value.size() + 1));
                made += value;
                made.push_back('\0');
                out += made;
            };
            if (!defaultPage.empty())
                add(2, defaultPage);
            if (!title.empty())
                add(3, title);
            return out;
        };
        // A literal-only LZX stream of `plain` (one verbatim block,
        // no Intel translation), as chmContainerLzxBlocks builds.
        const auto literalStream = [](const std::string& plain) {
            std::string bytes;
            std::uint32_t word = 0;
            int filled = 0;
            const auto write = [&](std::uint32_t value, int count) {
                for (int i = count - 1; i >= 0; --i) {
                    word = (word << 1) | ((value >> i) & 1);
                    if (++filled == 16) {
                        bytes.push_back(static_cast<char>(word));
                        bytes.push_back(static_cast<char>(word >> 8));
                        word = 0;
                        filled = 0;
                    }
                }
            };
            const auto lengths = [&](const std::vector<std::uint8_t>& held,
                                     const std::vector<std::uint8_t>& pretree) {
                for (int i = 0; i < 20; ++i)
                    write(pretree[static_cast<std::size_t>(i)], 4);
                // Canonical pretree codes.
                std::array<int, 17> per {};
                for (const std::uint8_t length : pretree) {
                    if (length != 0)
                        ++per[length];
                }
                std::array<std::uint32_t, 17> next {};
                std::uint32_t code = 0;
                for (int length = 1; length <= 16; ++length) {
                    code = (code + static_cast<std::uint32_t>(per[length - 1])) << 1;
                    next[length] = code;
                }
                std::vector<std::pair<std::uint32_t, int>> codes(20, {0, 0});
                for (std::size_t i = 0; i < pretree.size(); ++i) {
                    if (pretree[i] != 0)
                        codes[i] = {next[pretree[i]]++, pretree[i]};
                }
                const auto symbol = [&](int at) {
                    write(codes[static_cast<std::size_t>(at)].first,
                        codes[static_cast<std::size_t>(at)].second);
                };
                std::size_t at = 0;
                while (at < held.size()) {
                    if (held[at] == 0) {
                        std::size_t run = 0;
                        while (at + run < held.size() && held[at + run] == 0)
                            ++run;
                        while (run >= 20) {
                            const std::size_t take = std::min<std::size_t>(51, run);
                            if (run - take != 0 && run - take < 4) {
                                symbol(18);
                                write(static_cast<std::uint32_t>(run - 24), 5);
                                symbol(17);
                                write(0, 4);
                                at += run;
                                run = 0;
                                break;
                            }
                            symbol(18);
                            write(static_cast<std::uint32_t>(take - 20), 5);
                            at += take;
                            run -= take;
                        }
                        if (run >= 4) {
                            symbol(17);
                            write(static_cast<std::uint32_t>(run - 4), 4);
                            at += run;
                        } else {
                            for (std::size_t i = 0; i < run; ++i)
                                symbol(0);
                            at += run;
                        }
                        continue;
                    }
                    const int delta = (17 - held[at]) % 17;
                    std::size_t run = 0;
                    while (at + run < held.size() && held[at + run] == held[at])
                        ++run;
                    while (run >= 4) {
                        const std::size_t take = run == 6 ? 4 : std::min<std::size_t>(5, run);
                        symbol(19);
                        write(static_cast<std::uint32_t>(take - 4), 1);
                        symbol(delta);
                        at += take;
                        run -= take;
                    }
                    for (std::size_t i = 0; i < run; ++i)
                        symbol(delta);
                    at += run;
                }
            };
            const auto pretreeFor = [](std::initializer_list<std::pair<int, int>> held) {
                std::vector<std::uint8_t> made(20, 0);
                for (const auto& [symbol, length] : held)
                    made[static_cast<std::size_t>(symbol)] = static_cast<std::uint8_t>(length);
                return made;
            };
            write(0, 1); // no Intel translation
            write(1, 3); // verbatim
            write(static_cast<std::uint32_t>(plain.size()) >> 8, 16);
            write(static_cast<std::uint32_t>(plain.size()) & 0xFF, 8);
            lengths(std::vector<std::uint8_t>(256, 8), pretreeFor({{9, 1}, {18, 2}, {19, 2}}));
            lengths(std::vector<std::uint8_t>(256, 0), pretreeFor({{17, 1}, {18, 1}}));
            lengths(std::vector<std::uint8_t>(249, 0), pretreeFor({{17, 1}, {18, 1}}));
            for (const char c : plain)
                write(static_cast<unsigned char>(c), 8);
            if (filled != 0)
                write(0, 16 - filled);
            return bytes;
        };
        const auto controlData = [&] {
            std::string out(28, '\0');
            put32(out, 0, 6);
            out.replace(4, 4, "LZXC");
            put32(out, 8, 2);
            put32(out, 12, 2);
            put32(out, 16, 2);
            put32(out, 20, 1);
            return out;
        };
        const auto structOf = [](const std::string& bytes, structproto::Document& doc) {
            extract::MemorySource mem(bytes);
            return extract::extractStruct(mem, 1252, doc);
        };
        const auto anyText = [](const structproto::Document& doc, const std::string& needle) {
            for (const structproto::Block& block : doc.blocks) {
                if (block.text.find(needle) != std::string::npos)
                    return true;
            }
            return false;
        };
        // A 2x2 24-bit BMP, as structImageCaps carries.
        const std::string bmp = [] {
            std::string out(54, '\0');
            out[0] = 'B';
            out[1] = 'M';
            const auto put = [&](std::size_t at, std::uint32_t v) { std::memcpy(&out[at], &v, 4); };
            put(2, 70);
            put(10, 54);
            put(14, 40);
            put(18, 2);
            put(22, 2);
            out[26] = 1;
            out[28] = 24;
            out += std::string("\x00\x00\xFF\x00\xFF\x00\x00\x00", 8);
            out += std::string("\xFF\x00\x00\xFF\xFF\xFF\x00\x00", 8);
            return out;
        }();

        // A compressed help whole: #SYSTEM, the default page and its
        // picture all in the stream, a plain page after it. The
        // picture resolves relative, through .., from the root with
        // a query, and %XX-decoded -- one decode, one index; out of
        // the root and a scheme are external, a missing, internal
        // or out-of-span picture failed, a data: picture in place.
        {
            const std::string system = systemFile("Compressed Help", "docs/page.html");
            const std::string page = "<html><head><title>Deep</title></head><body>"
                "<h1>Deep page</h1><p>Compressed body.</p>"
                "<img src=\"pic.bmp\" alt=\"one\">"
                "<img src=\"../docs/pic.bmp\" alt=\"two\">"
                "<img src=\"/DOCS/PIC.BMP?x=1#frag\" alt=\"three\">"
                "<img src=\"%70ic.bmp\" alt=\"four\">"
                "<img src=\"../../etc.bmp\" alt=\"escape\">"
                "<img src=\"https://example.invalid/x.bmp\" alt=\"remote\">"
                "<img src=\"missing.bmp\" alt=\"missing\">"
                "<img src=\"/#SYSTEM\" alt=\"internal\">"
                "<img src=\"gone.bmp\" alt=\"gone\">"
                "<img src=\"data:image/bmp;base64,"
                "Qk1GAAAAAAAAADYAAAAoAAAAAgAAAAIAAAABABgAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAD/AP8AAAD/AAD///8AAA==\""
                " alt=\"data\">"
                "</body></html>";
            const std::string plain = system + page + bmp;
            const std::string stream = literalStream(plain);
            std::string spanBytes(8, '\0');
            put64(spanBytes, 0, plain.size());
            const std::string bytes = assemble({
                {"::DataSpace/NameList", 0, nameList({"Uncompressed", "MSCompressed"})},
                {"::DataSpace/Storage/MSCompressed/Content", 0, stream},
                {"::DataSpace/Storage/MSCompressed/ControlData", 0, controlData()},
                {"::DataSpace/Storage/MSCompressed/SpanInfo", 0, spanBytes},
                {"/plain.html", 0,
                    "<html><body><p>Plain page.</p><img src=\"plain.bmp\" alt=\"plain\"></body></html>"},
                {"/plain.bmp", 0, bmp},
                {"/#SYSTEM", 1, "", 0, system.size()},
                {"/docs/page.html", 1, "", system.size(), page.size()},
                {"/docs/pic.bmp", 1, "", system.size() + page.size(), bmp.size()},
                {"/docs/gone.bmp", 1, "", plain.size() + 10, 10}, // past SpanInfo
            });
            structproto::Document doc;
            QCOMPARE(structOf(bytes, doc), extract::Status::Ok);
            QVERIFY(!doc.blocks.empty());
            QCOMPARE(doc.blocks.front().text, std::string("Compressed Help"));
            std::vector<std::string> chapters;
            std::vector<const structproto::Block*> pictures;
            for (const structproto::Block& block : doc.blocks) {
                if (block.kind == structproto::Kind::Chapter)
                    chapters.push_back(block.text);
                if (block.kind == structproto::Kind::Image)
                    pictures.push_back(&block);
            }
            // The compressed default page first, the plain page after.
            QVERIFY(chapters == (std::vector<std::string> {"docs/page.html", "plain.html"}));
            QVERIFY(anyText(doc, "Compressed body."));
            QVERIFY(anyText(doc, "Plain page."));
            QCOMPARE(pictures.size(), 11u);
            using Reason = structproto::ImageReason;
            QVERIFY(pictures[0]->imageIndex >= 0); // pic.bmp, decoded
            QCOMPARE(pictures[1]->imageIndex, pictures[0]->imageIndex); // ../docs: same
            QCOMPARE(pictures[2]->imageIndex, pictures[0]->imageIndex); // root+query, folded
            QCOMPARE(pictures[3]->imageIndex, pictures[0]->imageIndex); // %70 = p
            QCOMPARE(pictures[4]->imageReason, Reason::External); // out of the root
            QCOMPARE(pictures[5]->imageReason, Reason::External); // https
            QCOMPARE(pictures[6]->imageReason, Reason::Failed); // missing
            QCOMPARE(pictures[7]->imageReason, Reason::Failed); // internal
            QCOMPARE(pictures[8]->imageReason, Reason::Failed); // past SpanInfo
            QVERIFY(pictures[9]->imageIndex >= 0); // data:, in place
            QVERIFY(pictures[10]->imageIndex >= 0); // the plain page's plain picture
            // Three decodes: the stream picture, the data: one, the plain one.
            QCOMPARE(doc.images.size(), 3u);
        }

        // A compressed page past SpanInfo is a note beside a readable
        // page; every page unreadable is Broken whole. A page in a
        // section number past the table -- or past an int -- is
        // unreadable, never narrowed onto the plain section.
        {
            const std::string plain = "<html><body><p>Only page.</p></body></html>";
            const std::string stream = literalStream(plain);
            std::string spanBytes(8, '\0');
            put64(spanBytes, 0, plain.size());
            const std::vector<Part> head = {
                {"::DataSpace/NameList", 0, nameList({"Uncompressed", "MSCompressed"})},
                {"::DataSpace/Storage/MSCompressed/Content", 0, stream},
                {"::DataSpace/Storage/MSCompressed/ControlData", 0, controlData()},
                {"::DataSpace/Storage/MSCompressed/SpanInfo", 0, spanBytes},
            };
            structproto::Document doc;
            std::vector<Part> parts = head;
            parts.push_back({"/lost.html", 1, "", plain.size() + 4, 10});
            parts.push_back({"/only.html", 1, "", 0, plain.size()});
            QCOMPARE(structOf(assemble(parts), doc), extract::Status::Ok);
            QVERIFY(anyText(doc, "Only page."));
            QVERIFY(anyText(doc, "\xE6\xB2\xA1\xE8\x83\xBD\xE8\xAF\xBB\xE5\x87\xBA")); // 没能读出
            parts = head;
            parts.push_back({"/lost.html", 1, "", plain.size() + 4, 10});
            QCOMPARE(structOf(assemble(parts), doc), extract::Status::Broken);
            QCOMPARE(structOf(assemble({
                         {"::DataSpace/NameList", 0, nameList({"Uncompressed"})},
                         {"/a.html", 0x100000000ull, "", 0, 10},
                     }),
                         doc),
                extract::Status::Broken);
        }

        // Pages with nothing in them are NoText, title or none; a
        // #SYSTEM in no section it may lie in does not shadow the
        // plain one behind it.
        {
            structproto::Document doc;
            QCOMPARE(structOf(assemble({
                         {"::DataSpace/NameList", 0, nameList({"Uncompressed"})},
                         {"/#SYSTEM", 0, systemFile("Empty Help", "")},
                         {"/a.html", 0, "<html><body></body></html>"},
                     }),
                         doc),
                extract::Status::NoText);
            QCOMPARE(structOf(assemble({
                         {"::DataSpace/NameList", 0, nameList({"Uncompressed"})},
                         {"/#SYSTEM", 7, "", 0, 10},
                         {"/#SYSTEM", 0, systemFile("Shadowed Help", "")},
                         {"/a.html", 0, "<html><body><p>Page.</p></body></html>"},
                     }),
                         doc),
                extract::Status::Ok);
            QVERIFY(anyText(doc, "Shadowed Help"));
        }
    }
    void chmTocBlocks()
    {
        // The C2 face: the .hhc sitemap's order and nesting. Plain
        // section only -- the compressed shape is C1b's pin; samples
        // built from the plan's offset tables as there.
        const auto put16 = [](std::string& at, std::size_t offset, std::uint16_t v) {
            at[offset] = static_cast<char>(v);
            at[offset + 1] = static_cast<char>(v >> 8);
        };
        const auto put32 = [](std::string& at, std::size_t offset, std::uint32_t v) {
            for (int i = 0; i < 4; ++i)
                at[offset + i] = static_cast<char>(v >> (8 * i));
        };
        const auto put64 = [](std::string& at, std::size_t offset, std::uint64_t v) {
            for (int i = 0; i < 8; ++i)
                at[offset + i] = static_cast<char>(v >> (8 * i));
        };
        const auto encint = [](std::uint64_t v) {
            std::string out;
            char groups[9];
            int count = 0;
            do {
                groups[count++] = static_cast<char>(v & 0x7F);
                v >>= 7;
            } while (v != 0);
            for (int i = count - 1; i >= 0; --i)
                out.push_back(static_cast<char>(groups[i] | (i == 0 ? 0 : 0x80)));
            return out;
        };
        using Part = std::pair<std::string, std::string>; // name, plain bytes
        const auto assemble = [&](const std::vector<Part>& parts) {
            std::string content;
            std::vector<std::string> entries;
            for (const auto& [name, bytes] : parts) {
                std::string entry = encint(name.size());
                entry += name;
                entry += encint(0);
                entry += encint(content.size());
                entry += encint(bytes.size());
                entries.push_back(entry);
                content += bytes;
            }
            const std::size_t chunkSize = 4096;
            std::vector<std::string> packed {std::string()};
            for (const std::string& entry : entries) {
                if (packed.back().size() + entry.size() > chunkSize - 20)
                    packed.push_back(std::string());
                packed.back() += entry;
            }
            std::string directory(84, '\0');
            directory.replace(0, 4, "ITSP");
            put32(directory, 4, 1);
            put32(directory, 8, 84);
            put32(directory, 16, static_cast<std::uint32_t>(chunkSize));
            put32(directory, 20, 2);
            put32(directory, 24, 1);
            put32(directory, 32, 0);
            put32(directory, 36, static_cast<std::uint32_t>(packed.size() - 1));
            put32(directory, 40, 0xFFFFFFFF);
            put32(directory, 44, static_cast<std::uint32_t>(packed.size()));
            for (std::size_t chunk = 0; chunk < packed.size(); ++chunk) {
                std::string made(chunkSize, '\0');
                made.replace(0, 4, "PMGL");
                made.replace(20, packed[chunk].size(), packed[chunk]);
                put32(made, 4, static_cast<std::uint32_t>(chunkSize - 20 - packed[chunk].size()));
                put32(made, 12, chunk == 0 ? 0xFFFFFFFF : static_cast<std::uint32_t>(chunk - 1));
                put32(made, 16,
                    chunk + 1 == packed.size() ? 0xFFFFFFFF : static_cast<std::uint32_t>(chunk + 1));
                directory += made;
            }
            std::string out(120, '\0');
            out.replace(0, 4, "ITSF");
            put32(out, 4, 3);
            put32(out, 8, 96);
            put32(out, 20, 0x409);
            put64(out, 56, 96);
            put64(out, 64, 24);
            put64(out, 72, 120);
            put64(out, 80, directory.size());
            put64(out, 88, 120 + directory.size());
            out += directory;
            out += content;
            return out;
        };
        const auto nameList = [&] {
            std::string out(4, '\0');
            put16(out, 2, 1);
            std::string made(2, '\0');
            put16(made, 0, 12);
            for (const char c : std::string("Uncompressed")) {
                made.push_back(c);
                made.push_back('\0');
            }
            made += std::string(2, '\0');
            out += made;
            put16(out, 0, static_cast<std::uint16_t>(out.size() / 2));
            return out;
        };
        const auto systemFile = [&](const std::string& toc, const std::string& title,
                                    const std::string& defaultPage) {
            std::string out(4, '\0');
            put16(out, 0, 3);
            const auto add = [&](std::uint16_t code, const std::string& value) {
                std::string made(4, '\0');
                put16(made, 0, code);
                put16(made, 2, static_cast<std::uint16_t>(value.size() + 1));
                made += value;
                made.push_back('\0');
                out += made;
            };
            if (!toc.empty())
                add(0, toc);
            if (!defaultPage.empty())
                add(2, defaultPage);
            if (!title.empty())
                add(3, title);
            return out;
        };
        const auto structOf = [](const std::string& bytes, structproto::Document& doc) {
            extract::MemorySource mem(bytes);
            return extract::extractStruct(mem, 1252, doc);
        };
        const auto page = [](const std::string& title, const std::string& body) {
            return "<html><head><title>" + title + "</title></head><body><h1>" + title
                + " head</h1><p>" + body + "</p></body></html>";
        };
        const auto outline = [](const structproto::Document& doc) {
            std::vector<std::string> made;
            for (const structproto::Block& block : doc.blocks) {
                if (block.kind == structproto::Kind::Heading)
                    made.push_back("H" + std::to_string(block.level) + ":" + block.text);
                else if (block.kind == structproto::Kind::Chapter)
                    made.push_back("C:" + block.text);
                else if (block.kind == structproto::Kind::Note)
                    made.push_back("N:" + block.text);
            }
            return made;
        };

        // Contents order and nesting whole: a folder heading, pages
        // under their contents names at their levels (the page title
        // not repeated, its own h1 kept), an anchor entry not showing
        // its page twice, a missing page counted in a note, and the
        // unlisted page after under its chapter path. Entities read,
        // params in either order, single quotes.
        {
            const std::string toc = "<html><body><ul>"
                "<li><object type=\"text/sitemap\">"
                "<param name=\"Name\" value=\"Guide &amp; Reference\"></object>"
                "<ul>"
                "<li><object type=\"text/sitemap\">"
                "<param name=\"Local\" value=\"b.html\">"
                "<param name=\"Name\" value=\"Bee\"></object>"
                "<li><object type=\"text/sitemap\">"
                "<param name='Name' value='Ay &#8212; one'>"
                "<param name='Local' value='docs/a.html#part'></object>"
                "<li><object type=\"text/sitemap\">"
                "<param name=\"Name\" value=\"Ay again\">"
                "<param name=\"Local\" value=\"docs/a.html#other\"></object>"
                "<li><object type=\"text/sitemap\">"
                "<param name=\"Name\" value=\"Gone\">"
                "<param name=\"Local\" value=\"gone.html\"></object>"
                "</ul>"
                "<li><object type=\"text/sitemap\">"
                "<param name=\"Name\" value=\"Top\">"
                "<param name=\"Local\" value=\"top.html\"></object>"
                "</ul></body></html>";
            structproto::Document doc;
            QCOMPARE(structOf(assemble({
                         {"::DataSpace/NameList", nameList()},
                         {"/#SYSTEM", systemFile("help.hhc", "Toc Help", "top.html")},
                         {"/help.hhc", toc},
                         {"/top.html", page("Top", "Top body.")},
                         {"/docs/a.html", page("Ay", "Ay body.")},
                         {"/b.html", page("Bee", "Bee body.")},
                         {"/extra.html", page("Extra", "Extra body.")},
                     }),
                         doc),
                extract::Status::Ok);
            const std::vector<std::string> wanted = {
                "H1:Toc Help",
                "H1:Guide & Reference",
                "H2:Bee",
                "H1:Bee head",
                "H2:Ay \xE2\x80\x94 one",
                "H1:Ay head",
                "H1:Top",
                "H1:Top head",
                "N:\xEF\xBC\x88\xE7\x9B\xAE\xE5\xBD\x95\xE4\xB8\xAD\xE6\x9C\x89 1 "
                "\xE9\xA1\xB5\xE4\xB8\x8D\xE5\x9C\xA8\xE6\x96\x87\xE4\xBB\xB6\xE4\xB8\xAD"
                "\xEF\xBC\x8C\xE5\xB7\xB2\xE8\xB7\xB3\xE8\xBF\x87\xEF\xBC\x89",
                "C:extra.html",
                "H1:Extra",
                "H1:Extra head",
            };
            QVERIFY(outline(doc) == wanted);
        }

        // #SYSTEM code 0 names the contents over an earlier .hhc;
        // without it the first .hhc in directory order stands. A
        // contents in a subdirectory resolves its locals against
        // itself, .. included. Nesting past six clamps the heading.
        {
            const auto tocFor = [](const std::string& name, const std::string& local) {
                return "<ul><li><object type=\"text/sitemap\">"
                    "<param name=\"Name\" value=\"" + name + "\">"
                    "<param name=\"Local\" value=\"" + local + "\"></object></ul>";
            };
            structproto::Document doc;
            QCOMPARE(structOf(assemble({
                         {"::DataSpace/NameList", nameList()},
                         {"/#SYSTEM", systemFile("docs/real.hhc", "", "")},
                         {"/aaa.hhc", tocFor("Wrong", "b.html")},
                         {"/docs/real.hhc", tocFor("Right", "../a.html")},
                         {"/a.html", page("Ay", "Ay body.")},
                         {"/b.html", page("Bee", "Bee body.")},
                     }),
                         doc),
                extract::Status::Ok);
            QVERIFY(outline(doc) == (std::vector<std::string> {
                        "H1:Right", "H1:Ay head", "C:b.html", "H1:Bee", "H1:Bee head"}));
            QCOMPARE(structOf(assemble({
                         {"::DataSpace/NameList", nameList()},
                         {"/aaa.hhc", tocFor("First", "b.html")},
                         {"/zzz.hhc", tocFor("Second", "a.html")},
                         {"/a.html", page("Ay", "Ay body.")},
                         {"/b.html", page("Bee", "Bee body.")},
                     }),
                         doc),
                extract::Status::Ok);
            QVERIFY(outline(doc) == (std::vector<std::string> {
                        "H1:First", "H1:Bee head", "C:a.html", "H1:Ay", "H1:Ay head"}));
            std::string deep;
            for (int i = 0; i < 8; ++i)
                deep += "<ul><li>";
            deep += "<object type=\"text/sitemap\">"
                "<param name=\"Name\" value=\"Deep\">"
                "<param name=\"Local\" value=\"a.html\"></object>";
            QCOMPARE(structOf(assemble({
                         {"::DataSpace/NameList", nameList()},
                         {"/help.hhc", deep},
                         {"/a.html", page("Ay", "Ay body.")},
                     }),
                         doc),
                extract::Status::Ok);
            QVERIFY(outline(doc) == (std::vector<std::string> {"H6:Deep", "H1:Ay head"}));
        }

        // No contents, a contents that will not parse, and one
        // listing no page in the help all fall back to the plain
        // order: the default page first, chapters, titles heading.
        {
            structproto::Document doc;
            const std::vector<Part> pages = {
                {"/a.html", page("Ay", "Ay body.")},
                {"/b.html", page("Bee", "Bee body.")},
            };
            const std::vector<std::string> plain = {
                "C:b.html", "H1:Bee", "H1:Bee head", "C:a.html", "H1:Ay", "H1:Ay head"};
            std::vector<Part> parts = {
                {"::DataSpace/NameList", nameList()},
                {"/#SYSTEM", systemFile("", "", "b.html")},
            };
            parts.insert(parts.end(), pages.begin(), pages.end());
            QCOMPARE(structOf(assemble(parts), doc), extract::Status::Ok);
            QVERIFY(outline(doc) == plain);
            parts.insert(parts.begin() + 2, {"/help.hhc", "<html><body>no sitemap</body></html>"});
            QCOMPARE(structOf(assemble(parts), doc), extract::Status::Ok);
            QVERIFY(outline(doc) == plain);
            parts[2] = {"/help.hhc",
                "<ul><li><object type=\"text/sitemap\">"
                "<param name=\"Name\" value=\"Gone\">"
                "<param name=\"Local\" value=\"gone.html\"></object></ul>"};
            QCOMPARE(structOf(assemble(parts), doc), extract::Status::Ok);
            QVERIFY(outline(doc) == plain);
        }
    }

};

QTEST_GUILESS_MAIN(ContentDetailsTest)
#include "tst_contentdetails.moc"
