#include "FileIndex.h"
#include "NameSearch.h"
#include "Query.h"
#include "SearchAccel.h"

#include <QTest>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <new>
#include <string>
#include <thread>
#include <vector>

using namespace ws;
using namespace Qt::StringLiterals;

class SearchAccelTest : public QObject {
    Q_OBJECT

private slots:
    void searchAccelLazySections()
    {
        // buildSearchAccel fills only the always-needed name lookup core; the
        // Han and program name tables, the extension index and the NameId ->
        // EntryId CSR are built by the first query that needs each of them.
        FileIndex index;
        const EntryId root = index.addRoot("C:");
        const EntryId dir = index.add(root, "资料", EntryFlag::Directory);
        index.add(dir, "报告.txt", 0);
        index.add(dir, "a_1.md", 0);
        index.add(dir, "setup.exe", 0);
        WorkerPool pool(4);

        QVERIFY(ws::warmSearchAccel(index, pool));
        std::vector<EntryId> moved;
        std::uint64_t epoch = 0;
        const auto accel = index.cachedSearchAccel(moved, epoch);
        QVERIFY(accel);
        QCOMPARE(accel->lazyBuilt.load(std::memory_order_acquire), std::uint8_t {0});
        QVERIFY(accel->hanNames.empty() && accel->programNames.empty());
        QVERIFY(accel->extTable.empty() && accel->nameEntryStart.empty() && accel->nameEntries.empty());
        QVERIFY(accel->entriesOf(0).empty());
        QVERIFY(accel->entriesOf(SearchAccel::kNoName).empty());

        // Plain numeric literal query: only the postings are needed.
        const auto plain = searchNames(index, NameMatcher(ws::parseQuery(u"a_1"_s)), {.limit = 10}, pool, {});
        QCOMPARE(plain.totalMatches, std::size_t {1});
        QCOMPARE(accel->lazyBuilt.load(std::memory_order_acquire), SearchAccel::kLazyEntries);
        QCOMPARE(accel->nameEntryStart.size(), static_cast<std::size_t>(accel->distinctNames + 1));
        QVERIFY(!accel->nameEntries.empty());
        QVERIFY(accel->extTable.empty());

        // ext: query: the extension index is made on first use.
        const auto ext = searchNames(index, NameMatcher(ws::parseQuery(u"ext:md"_s)), {.limit = 10}, pool, {});
        QCOMPARE(ext.totalMatches, std::size_t {1});
        QCOMPARE(accel->lazyBuilt.load(std::memory_order_acquire),
            static_cast<std::uint8_t>(SearchAccel::kLazyEntries | SearchAccel::kLazyExt));
        QVERIFY(!accel->extTable.empty());

        // Pinyin query: the Han name table is made on first use.
        const auto pinyin = searchNames(index, NameMatcher(ws::parseQuery(u"baogao"_s)), {.limit = 10}, pool, {});
        QCOMPARE(pinyin.totalMatches, std::size_t {1});
        QCOMPARE(accel->lazyBuilt.load(std::memory_order_acquire),
            static_cast<std::uint8_t>(SearchAccel::kLazyEntries | SearchAccel::kLazyExt | SearchAccel::kLazyNames));
        QVERIFY(!accel->hanNames.empty());

        // Repeated queries still work and never rebuild anything.
        const auto again = searchNames(index, NameMatcher(ws::parseQuery(u"ext:md"_s)), {.limit = 10}, pool, {});
        QCOMPARE(again.totalMatches, std::size_t {1});
        QCOMPARE(accel->lazyBuilt.load(std::memory_order_acquire),
            static_cast<std::uint8_t>(SearchAccel::kLazyEntries | SearchAccel::kLazyExt | SearchAccel::kLazyNames));
    }

    void searchAccelEntriesAcrossSlicesAndChunks()
    {
        // The lazy EntryId CSR is built in 16,384-slot slices.  Keep matches
        // on both slice and 64K chunk boundaries so the direct EntryScan
        // second pass cannot silently skip a boundary or use the wrong chunk.
        FileIndex index;
        const EntryId root = index.addRoot("C:");
        std::vector<EntryId> expected;
        for (std::size_t i = 1; i <= 70000; ++i) {
            const bool boundary = i == 1 || i == 16384 || i == 32768 || i == 65536 || i == 69999;
            const std::string name = boundary ? "boundary.txt" : "filler_" + std::to_string(i) + ".txt";
            const EntryId id = index.add(root, name, 0);
            if (boundary)
                expected.push_back(id);
        }

        WorkerPool pool(4);
        QVERIFY(ws::warmSearchAccel(index, pool));
        const auto out = searchNames(index, NameMatcher(ws::parseQuery(u"boundary.txt"_s)), {.limit = 100}, pool, {});
        QVERIFY(!out.cancelled);
        QCOMPARE(out.totalMatches, expected.size());
        QCOMPARE(out.hits.size(), expected.size());

        std::vector<EntryId> actual;
        actual.reserve(out.hits.size());
        for (const auto& hit : out.hits)
            actual.push_back(hit.id);
        std::sort(actual.begin(), actual.end());
        std::sort(expected.begin(), expected.end());
        QCOMPARE(actual, expected);
    }

    void searchAccelLazyAfterLiveMutations()
    {
        // Regression test: live mutations (new names appended to the active name
        // chunk, tail entries reusing an existing name, renames) between
        // warmSearchAccel() and the first lazy build of Names / Ext / Entries
        // must never read past chunkUsedBytes/nameOffsets or duplicate tail hits.
        FileIndex index;
        index.setInterning(true);
        const EntryId root = index.addRoot("C:");
        const EntryId dir = index.add(root, "资料", EntryFlag::Directory);
        const EntryId dir2 = index.add(root, "备份", EntryFlag::Directory);
        const EntryId report1 = index.add(dir, "报告.txt", 0);
        const EntryId md1 = index.add(dir, "a_1.md", 0);
        index.add(dir, "setup.exe", 0);
        WorkerPool pool(4);

        QVERIFY(ws::warmSearchAccel(index, pool));
        std::vector<EntryId> moved;
        std::uint64_t epoch = 0;
        const auto accel = index.cachedSearchAccel(moved, epoch);
        QVERIFY(accel);
        QCOMPARE(accel->lazyBuilt.load(std::memory_order_acquire), std::uint8_t {0});

        // Mutate while SearchAccel is cached with all lazy sections unbuilt:
        // 1) Tail entry reusing an already-interned name ("报告.txt") -> must not appear twice.
        const EntryId report2 = index.add(dir2, "报告.txt", 0);
        // 2) Brand-new Han name, new extension, and new program name appended past chunkUsedBytes.
        const EntryId hanTail = index.add(dir, "新增报告.docx", 0);
        const EntryId progTail = index.add(dir, "new_tool.exe", 0);
        // 3) Rename an indexed entry to a brand-new extension/name.
        QVERIFY(index.move(md1, dir, "renamed_tail.pdf"));

        // Confirm the cached SearchAccel is still in use (not invalidated).
        QCOMPARE(index.cachedSearchAccel(moved, epoch).get(), accel.get());

        // Entries CSR must cover only [0, indexedSlots), never duplicating report2.
        const auto dupCheck = searchNames(index, NameMatcher(ws::parseQuery(u"报告.txt"_s)), {.limit = 10}, pool, {});
        QCOMPARE(dupCheck.totalMatches, std::size_t {2});
        QCOMPARE(dupCheck.hits.size(), std::size_t {2});
        QVERIFY(dupCheck.hits[0].id != dupCheck.hits[1].id);
        QVERIFY((dupCheck.hits[0].id == report1 && dupCheck.hits[1].id == report2)
            || (dupCheck.hits[0].id == report2 && dupCheck.hits[1].id == report1));

        // Relative path lookup must also never duplicate report2.
        const auto relHits = ws::findRelativePath(index, {"备份", "报告.txt"}, false, 10, pool, {});
        QCOMPARE(relHits.size(), std::size_t {1});
        QCOMPARE(relHits[0], report2);

        // Extension lazy build must stop at chunkUsedBytes (never index newly appended names with OOB nid).
        const auto extTxt = searchNames(index, NameMatcher(ws::parseQuery(u"ext:txt"_s)), {.limit = 10}, pool, {});
        QCOMPARE(extTxt.totalMatches, std::size_t {2});
        const auto extDocx = searchNames(index, NameMatcher(ws::parseQuery(u"ext:docx"_s)), {.limit = 10}, pool, {});
        QCOMPARE(extDocx.totalMatches, std::size_t {1});
        QCOMPARE(extDocx.hits[0].id, hanTail);
        const auto extPdf = searchNames(index, NameMatcher(ws::parseQuery(u"ext:pdf"_s)), {.limit = 10}, pool, {});
        QCOMPARE(extPdf.totalMatches, std::size_t {1});
        QCOMPARE(extPdf.hits[0].id, md1);

        // Names lazy build (Han pinyin + program initials) must stop at chunkUsedBytes.
        const auto pyOldAndNew = searchNames(index, NameMatcher(ws::parseQuery(u"baogao"_s)), {.limit = 10}, pool, {});
        QCOMPARE(pyOldAndNew.totalMatches, std::size_t {3});
        const auto pyTailOnly = searchNames(index, NameMatcher(ws::parseQuery(u"xzbg"_s)), {.limit = 10}, pool, {});
        QCOMPARE(pyTailOnly.totalMatches, std::size_t {1});
        QCOMPARE(pyTailOnly.hits[0].id, hanTail);
        const auto initTail = searchNames(index, NameMatcher(ws::parseQuery(u"nt"_s)), {.limit = 10}, pool, {});
        QCOMPARE(initTail.totalMatches, std::size_t {1});
        QCOMPARE(initTail.hits[0].id, progTail);

        // Non-chunk-stream query and findRelativePath miss must not eagerly build unused sections.
        index.trimCaches();
        QVERIFY(ws::warmSearchAccel(index, pool));
        const auto accel2 = index.cachedSearchAccel(moved, epoch);
        QVERIFY(accel2);
        const auto relMiss = ws::findRelativePath(index, {"资料", "no_such_item"}, false, 10, pool, {});
        QVERIFY(relMiss.empty());
        QCOMPARE(accel2->lazyBuilt.load(std::memory_order_acquire), std::uint8_t {0});
        const auto shortMulti = searchNames(index, NameMatcher(ws::parseQuery(u"z baogao"_s)), {.limit = 10}, pool, {});
        QCOMPARE(shortMulti.totalMatches, std::size_t {0});
        QCOMPARE(accel2->lazyBuilt.load(std::memory_order_acquire) & SearchAccel::kLazyNames, 0);

        // Concurrent lazy initialization across multiple readers under readLock().
        index.trimCaches();
        QVERIFY(ws::warmSearchAccel(index, pool));
        {
            std::atomic<bool> ok {true};
            std::vector<std::thread> readers;
            for (int t = 0; t < 4; ++t) {
                readers.emplace_back([&, t] {
                    const auto lock = index.readLock();
                    if (t == 0) {
                        if (searchNames(index, NameMatcher(ws::parseQuery(u"ext:docx"_s)), {.limit = 10}, pool, {}).totalMatches != 1)
                            ok.store(false);
                    } else if (t == 1) {
                        if (searchNames(index, NameMatcher(ws::parseQuery(u"baogao"_s)), {.limit = 10}, pool, {}).totalMatches != 3)
                            ok.store(false);
                    } else if (t == 2) {
                        if (searchNames(index, NameMatcher(ws::parseQuery(u"报告.txt"_s)), {.limit = 10}, pool, {}).totalMatches != 2)
                            ok.store(false);
                    } else {
                        if (ws::findRelativePath(index, {"资料", "报告.txt"}, false, 10, pool, {}).size() != 1)
                            ok.store(false);
                    }
                });
            }
            for (auto& th : readers)
                th.join();
            QVERIFY(ok.load());
        }
    }

    void searchAccelLazyCancellationAndGuards()
    {
        // SA2: a cancelled ensure publishes nothing (not even an empty
        // section) and the next query retries; the accessors' empty guards
        // downgrade a missed ensure to a silent empty result; the three
        // segment locks let the three ensures run concurrently.
        FileIndex index;
        const EntryId root = index.addRoot("C:");
        const EntryId dir = index.add(root, "资料", EntryFlag::Directory);
        index.add(dir, "报告.txt", 0);
        index.add(dir, "a_1.md", 0);
        index.add(dir, "setup.exe", 0);
        WorkerPool pool(4);

        QVERIFY(ws::warmSearchAccel(index, pool));
        std::vector<EntryId> moved;
        std::uint64_t epoch = 0;
        const auto accel = index.cachedSearchAccel(moved, epoch);
        QVERIFY(accel);
        QCOMPARE(accel->lazyBuilt.load(std::memory_order_acquire), std::uint8_t {0});
        // Ext section unbuilt although a .txt name exists: the guard reads empty.
        QVERIFY(accel->namesWithExtension(index, "txt").empty());

        const auto alwaysCancelled = [] { return true; };
        {
            const auto lock = index.readLock();
            QVERIFY(!ws::ensureSearchAccelNames(index, *accel, pool, alwaysCancelled));
            QVERIFY(!ws::ensureSearchAccelExt(index, *accel, pool, alwaysCancelled));
            QVERIFY(!ws::ensureSearchAccelEntries(index, *accel, pool, alwaysCancelled));
        }
        QCOMPARE(accel->lazyBuilt.load(std::memory_order_acquire), std::uint8_t {0});
        QVERIFY(accel->hanNames.empty() && accel->programNames.empty());
        QVERIFY(accel->extTable.empty() && accel->extNameIds.empty());
        QVERIFY(accel->nameEntryStart.empty() && accel->nameEntries.empty());

        {
            const auto lock = index.readLock();
            QVERIFY(ws::ensureSearchAccelNames(index, *accel, pool, {}));
            QVERIFY(ws::ensureSearchAccelExt(index, *accel, pool, {}));
            QVERIFY(ws::ensureSearchAccelEntries(index, *accel, pool, {}));
        }
        QCOMPARE(accel->lazyBuilt.load(std::memory_order_acquire),
            static_cast<std::uint8_t>(SearchAccel::kLazyNames | SearchAccel::kLazyExt | SearchAccel::kLazyEntries));
        QVERIFY(!accel->hanNames.empty() && !accel->programNames.empty());
        QVERIFY(!accel->extTable.empty() && !accel->extNameIds.empty());
        QVERIFY(!accel->nameEntryStart.empty() && !accel->nameEntries.empty());
        QCOMPARE(accel->namesWithExtension(index, "txt").size(), std::size_t {1});

        // Fresh accel, three threads ensuring three different segments at
        // once: no deadlock, all publish. (Small fixture: this pins the
        // locking, not a segment-parallelism speedup.)
        index.trimCaches();
        QVERIFY(ws::warmSearchAccel(index, pool));
        const auto accel2 = index.cachedSearchAccel(moved, epoch);
        QVERIFY(accel2);
        QCOMPARE(accel2->lazyBuilt.load(std::memory_order_acquire), std::uint8_t {0});
        std::atomic<bool> ok {true};
        std::vector<std::thread> builders;
        for (int t = 0; t < 3; ++t) {
            builders.emplace_back([&, t] {
                const auto lock = index.readLock();
                const bool built = t == 0 ? ws::ensureSearchAccelNames(index, *accel2, pool, {})
                    : t == 1 ? ws::ensureSearchAccelExt(index, *accel2, pool, {})
                             : ws::ensureSearchAccelEntries(index, *accel2, pool, {});
                if (!built)
                    ok.store(false);
            });
        }
        for (auto& th : builders)
            th.join();
        QVERIFY(ok.load());
        QCOMPARE(accel2->lazyBuilt.load(std::memory_order_acquire),
            static_cast<std::uint8_t>(SearchAccel::kLazyNames | SearchAccel::kLazyExt | SearchAccel::kLazyEntries));
        QVERIFY(!accel2->hanNames.empty() && !accel2->programNames.empty());
        QVERIFY(!accel2->extTable.empty() && !accel2->extNameIds.empty());
        QVERIFY(!accel2->nameEntryStart.empty() && !accel2->nameEntries.empty());
    }

    void workerPoolExceptionPropagates()
    {
        // SA2: an exception inside parallelFor (e.g. bad_alloc in a lazy
        // build's worker) must reach the caller instead of hanging the round,
        // and the pool must run the next loop in full.
        WorkerPool pool(4);
        bool caught = false;
        try {
            pool.parallelFor(64, [](std::size_t i) {
                if (i == 7)
                    throw std::bad_alloc();
            });
        } catch (const std::bad_alloc&) {
            caught = true;
        }
        QVERIFY(caught);
        std::atomic<int> second {0};
        pool.parallelFor(64, [&](std::size_t) { second.fetch_add(1); });
        QCOMPARE(second.load(), 64);

        WorkerPool single(1);
        bool singleCaught = false;
        try {
            single.parallelFor(64, [](std::size_t i) {
                if (i == 3)
                    throw std::bad_alloc();
            });
        } catch (const std::bad_alloc&) {
            singleCaught = true;
        }
        QVERIFY(singleCaught);
        std::atomic<int> singleSecond {0};
        single.parallelFor(64, [&](std::size_t) { singleSecond.fetch_add(1); });
        QCOMPARE(singleSecond.load(), 64);
    }
};

QTEST_GUILESS_MAIN(SearchAccelTest)
#include "tst_searchaccel.moc"
