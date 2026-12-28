#include "ContentDetails.h"
#include "ContentIndex.h"
#include "ContentIndexer.h"
#include "ContentReport.h"
#include "ContentScanner.h"
#include "DiagnosticLog.h"
#include "DocExtractor.h"
#include "Documents.h"
#include "Extract.h"
#include "FileIndex.h"
#include "ContentTable.h"
#include "ExcelDate.h"
#include "FileText.h"
#include "StructProtocol.h"
#include "TableProtocol.h"
#include "platform/ContentReportPrint.h"

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTest>
#include <QXmlStreamReader>
#include <miniz.h>

#include <cstring>
#include <initializer_list>
#include <numeric>
#include <utility>
#include <thread>

using namespace Qt::StringLiterals;
using namespace ws;
namespace cd = ws::contentdetails;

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
        // Too-large files stay clean, and non-legacy formats keep their
        // saved state: the state version stays at upstream's v9, so no
        // wholesale re-read happens on upgrade.
        QCOMPARE(needOf(upgraded, largeDoc), ContentIndex::Need::None);
        QCOMPARE(needOf(upgraded, liveDocx), ContentIndex::Need::None);
        QCOMPARE(needOf(upgraded, liveTxt), ContentIndex::Need::None);

        // Once re-saved as v9, restoring again does not dirty anything anew.
        QVERIFY(upgraded.add(liveDoc, gramsOf(u"合同"_s), false, 1, 0));
        QVERIFY(upgraded.add(emptyDoc, gramsOf(u"合同"_s), false, 2, 0));
        QVERIFY(upgraded.add(liveXls, gramsOf(u"表格"_s), false, 4, 0));
        QVERIFY(upgraded.add(emptyWps, gramsOf(u"文档"_s), false, 7, 0));
        QVERIFY(upgraded.add(liveDocx, gramsOf(u"报告"_s), false, 5, 0));
        QVERIFY(upgraded.add(liveTxt, gramsOf(u"笔记"_s), false, 6, 0));
        std::vector<std::uint64_t> segmentsV9;
        const std::vector<char> savedV9 = upgraded.serialize(ids, segmentsV9);
        ContentIndex again(dir.path());
        QVERIFY(again.restore(savedV9, files.slotCount(), &files));
        QVERIFY(!again.takeChanged());
        QCOMPARE(needOf(again, liveDoc), ContentIndex::Need::None);
        QCOMPARE(needOf(again, emptyDoc), ContentIndex::Need::None);
        QCOMPARE(needOf(again, liveXls), ContentIndex::Need::None);
        QCOMPARE(needOf(again, emptyWps), ContentIndex::Need::None);
        QCOMPARE(needOf(again, liveDocx), ContentIndex::Need::None);
        QCOMPARE(needOf(again, liveTxt), ContentIndex::Need::None);
    }
    // v9 stays v9 (same as upstream): restoring a v9 state keeps every
    // document's saved state, so extraction/encoding fixes reach existing
    // documents only when the file changes or the index is rebuilt.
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
        QVERIFY(!upgraded.takeChanged()); // same version: nothing to re-save
        const auto needOf = [](const ContentIndex& ci, EntryId id) {
            for (const auto& d : ci.documents()) {
                if (d.entry == id)
                    return d.need;
            }
            return ContentIndex::Need::None;
        };
        // Old-calibre data is kept as saved; no wholesale re-read.
        QCOMPARE(needOf(upgraded, liveTxt), ContentIndex::Need::None);
        QCOMPARE(needOf(upgraded, emptyTxt), ContentIndex::Need::None);
        QCOMPARE(needOf(upgraded, largeTxt), ContentIndex::Need::None);
        std::vector<std::uint64_t> segmentsV9;
        const std::vector<char> savedV9 = upgraded.serialize(ids, segmentsV9);
        QCOMPARE(int(savedV9[0]), 9);
        ContentIndex again(dir.path());
        QVERIFY(again.restore(savedV9, files.slotCount(), &files));
        QVERIFY(!again.takeChanged());
        QCOMPARE(needOf(again, liveTxt), ContentIndex::Need::None);
        QCOMPARE(needOf(again, emptyTxt), ContentIndex::Need::None);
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
    }
};
QTEST_GUILESS_MAIN(ContentDetailsTest)
#include "tst_contentdetails.moc"
