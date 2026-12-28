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
#include "FileText.h"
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
#include <numeric>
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

        // The upstream table-model half of this case rides with the
        // spreadsheet table base (not in lean yet); the match offsets
        // above are the search-correctness part.
        const auto rows = cd::filter(*matches, {true}, {}, 0);
        QCOMPARE(rows.lines, (std::vector<int>{1}));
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
        // Too-large files stay clean; v10 re-reads every other extracted
        // document once, whatever its format.
        QCOMPARE(needOf(upgraded, largeDoc), ContentIndex::Need::None);
        QCOMPARE(needOf(upgraded, liveDocx), ContentIndex::Need::Read);
        QCOMPARE(needOf(upgraded, liveTxt), ContentIndex::Need::Read);

        // Once re-saved as v10, restoring again does not dirty anything anew.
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
    // v9 -> v10: the search-correctness extraction/encoding fixes re-read
    // every extracted document once; too-large ones stay clean, and a
    // re-saved v10 state restores clean.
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
        QVERIFY(upgraded.takeChanged());
        const auto needOf = [](const ContentIndex& ci, EntryId id) {
            for (const auto& d : ci.documents()) {
                if (d.entry == id)
                    return d.need;
            }
            return ContentIndex::Need::None;
        };
        QCOMPARE(needOf(upgraded, liveTxt), ContentIndex::Need::Read);
        QCOMPARE(needOf(upgraded, emptyTxt), ContentIndex::Need::Read);
        QCOMPARE(needOf(upgraded, largeTxt), ContentIndex::Need::None);
        QVERIFY(upgraded.add(liveTxt, grams::ofPhrase(u"笔记"_s), false, 1, 0));
        QVERIFY(upgraded.add(emptyTxt, grams::ofPhrase(u"合同"_s), false, 2, 0));
        std::vector<std::uint64_t> segmentsV10;
        const std::vector<char> savedV10 = upgraded.serialize(ids, segmentsV10);
        ContentIndex again(dir.path());
        QVERIFY(again.restore(savedV10, files.slotCount(), &files));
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
};
QTEST_GUILESS_MAIN(ContentDetailsTest)
#include "tst_contentdetails.moc"
