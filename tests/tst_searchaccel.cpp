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
#include <unordered_map>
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
        // EntryId table are built by the first query that needs each of them.
        FileIndex index;
        const EntryId root = index.addRoot("C:");
        const EntryId dir = index.add(root, "资料", EntryFlag::Directory);
        index.add(dir, "报告.txt", 0);
        index.add(dir, "a_1.md", 0);
        index.add(dir, "setup.exe", 0);
        const EntryId numbered = index.add(dir, "1_2.exe", 0);
        WorkerPool pool(4);

        QVERIFY(ws::warmSearchAccel(index, pool));
        std::vector<EntryId> moved;
        std::uint64_t epoch = 0;
        const auto accel = index.cachedSearchAccel(moved, epoch);
        QVERIFY(accel);
        QCOMPARE(accel->lazyBuilt.load(std::memory_order_acquire), std::uint8_t {0});
        QVERIFY(accel->hanNames.empty() && accel->programNames.empty());
        QVERIFY(accel->extTable.empty() && accel->nameEntry.empty() && accel->nameEntries.empty());
        QVERIFY(accel->entriesOf(0).empty());
        QVERIFY(accel->entriesOf(SearchAccel::kNoName).empty());

        // Plain numeric literal query: only the postings are needed.
        const auto plain = searchNames(index, NameMatcher(ws::parseQuery(u"a_1"_s)), {.limit = 10}, pool, {});
        QCOMPARE(plain.totalMatches, std::size_t {1});
        QCOMPARE(accel->lazyBuilt.load(std::memory_order_acquire), SearchAccel::kLazyEntries);
        QCOMPARE(accel->nameEntry.size(), static_cast<std::size_t>(accel->distinctNames));
        QVERIFY(accel->nameEntries.empty()); // every name here has one entry
        QVERIFY(accel->extTable.empty());

        // ext: query: the extension index is made on first use.
        const auto ext = searchNames(index, NameMatcher(ws::parseQuery(u"ext:md"_s)), {.limit = 10}, pool, {});
        QCOMPARE(ext.totalMatches, std::size_t {1});
        QCOMPARE(accel->lazyBuilt.load(std::memory_order_acquire),
            static_cast<std::uint8_t>(SearchAccel::kLazyEntries | SearchAccel::kLazyExt));
        QVERIFY(!accel->extTable.empty());

        // Digits can be the initials of a program, but never need pinyin masks.
        const auto digits = searchNames(index, NameMatcher(ws::parseQuery(u"12"_s)), {.limit = 10}, pool, {});
        QCOMPARE(digits.totalMatches, std::size_t {1});
        QCOMPARE(digits.hits.front().id, numbered);
        QCOMPARE(accel->lazyBuilt.load(std::memory_order_acquire),
            static_cast<std::uint8_t>(SearchAccel::kLazyEntries | SearchAccel::kLazyExt | SearchAccel::kLazyPrograms));
        QVERIFY(!accel->programNames.empty());
        QVERIFY(accel->hanNames.empty());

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

    void searchAccelOverlappingMatches()
    {
        // A name matching both literally and by pinyin is held once.
        FileIndex index;
        const auto root = index.addRoot("D:");
        index.add(root, "报告_bg.txt", 0); // both literal and pinyin
        index.add(root, "报告.pdf", 0);
        index.add(root, "Budget Guide.exe", 0);
        WorkerPool pool(4);
        for (const auto& text : {u"bg"_s, u"bg bg"_s}) {
            const NameMatcher matcher(parseQuery(text));
            const auto out = searchNames(index, matcher, {}, pool, {});
            QCOMPARE(out.totalMatches, std::size_t {3});
            QCOMPARE(out.hits.size(), std::size_t {3});
        }
    }

    void chineseVariantsAreLazy()
    {
        FileIndex index;
        const auto root = index.addRoot("T:");
        index.add(root, "圖書館H₂O", 0);
        index.add(root, "图书馆H2O", 0);
        WorkerPool pool(2);
        QVERIFY(warmSearchAccel(index, pool));
        std::vector<EntryId> moved;
        std::uint64_t epoch = 0;
        const auto accel = index.cachedSearchAccel(moved, epoch);
        QVERIFY(accel);
        // lean has no matchDistinctNamesAccelForTest helper; count through
        // the public searchNames path instead (one entry per name here, so
        // totalMatches is the distinct-name count upstream asserted).
        const auto count = [&](const QString& text, bool chinese) {
            const NameMatcher matcher(parseQuery(text), false, NameMatcher::spellingFor(chinese));
            return searchNames(index, matcher, {.limit = 10}, pool, {}).totalMatches;
        };
        QCOMPARE(count(u"图书馆h"_s, false), std::size_t {1});
        QCOMPARE(count(u"h2o"_s, true), std::size_t {2});
        QCOMPARE(count(u"\"图书馆\""_s, true), std::size_t {1});
        QVERIFY(accel->chineseNames.empty());
        QCOMPARE(count(u"图书馆h2o"_s, true), std::size_t {2});
        QVERIFY(!accel->chineseNames.empty());
        QCOMPARE(count(u"图书馆h2o"_s, false), std::size_t {1});
        QCOMPARE(count(u"圖書館h2o"_s, true), std::size_t {2});
    }

    void searchWhileTrimming()
    {
        FileIndex index;
        const auto root = index.addRoot("D:");
        const auto id = index.add(root, "record-9277.txt", 0);
        const NameMatcher matcher(parseQuery(u"record-9277"_s));
        WorkerPool pool(1);
        // IdleTrim drops the index's reference, even while a reader is
        // getting or publishing its prefix cache. The query must keep its own.
        std::atomic<bool> failed = false;
        std::jthread trim([&](std::stop_token stop) {
            try {
                while (!stop.stop_requested()) {
                    index.trimCaches();
                    std::this_thread::yield();
                }
            } catch (...) {
                failed = true;
            }
        });
        for (int i = 0; i < 4000; ++i) {
            const auto lock = index.readLock();
            const auto out = searchNames(index, matcher, {}, pool, {});
            QCOMPARE(out.totalMatches, std::size_t {1});
            QCOMPARE(out.hits.front().id, id);
        }
        trim.request_stop();
        trim.join();
        QVERIFY(!failed);
    }

    void searchAccelSharedNames()
    {
        // Names are stored before their entries and reused across slices.
        // Exercise both sides of the short-list limit, including empty
        // records and a shared name which becomes unique before the build.
        FileIndex index;
        const EntryId root = index.addRoot("D:");
        const auto shared = index.storeName("shared.txt");
        const auto pair = index.storeName("pair.txt");
        const auto medium = index.storeName("medium.txt");
        const auto longer = index.storeName("longer.txt");
        const auto other = index.storeName("other.txt");
        const auto unused = index.storeName("unused.txt");
        std::vector<EntryId> expected;
        for (int i = 0; i < 66000; ++i) {
            const auto dir = index.add(root, "dir_" + std::to_string(i), EntryFlag::Directory);
            expected.push_back(index.addStored(dir, shared, 0));
            if (i < 2)
                index.addStored(dir, pair, 0);
            if (i < 254)
                index.addStored(dir, medium, 0);
            if (i < 255)
                index.addStored(dir, longer, 0);
        }
        const auto only = index.addStored(root, other, 0);
        const auto removed = index.addStored(index.parent(expected.front()), other, 0);
        WorkerPool pool(4);
        QVERIFY(warmSearchAccel(index, pool));
        QVERIFY(index.remove(removed));
        std::vector<EntryId> moved;
        std::uint64_t epoch = 0;
        const auto accel = index.cachedSearchAccel(moved, epoch);
        QVERIFY(accel);
        const auto before = accel->memoryBytes();
        const NameMatcher matcher(parseQuery(u"shared.txt"_s));
        const auto out = searchNames(index, matcher, {.limit = 20}, pool, {});
        QCOMPARE(out.totalMatches, expected.size());
        QCOMPARE(out.hits.size(), std::size_t {20});
        for (std::size_t i = 0; i < out.hits.size(); ++i)
            QCOMPARE(out.hits[i].id, expected[i]);
        const auto entries = [&](std::uint32_t offset) { return accel->entriesOf(accel->locateExactOffset(offset)); };
        const auto hits = entries(shared);
        std::vector<EntryId> actual(hits.begin(), hits.end());
        std::sort(actual.begin(), actual.end());
        QCOMPARE(actual, expected);
        QCOMPARE(entries(pair).size(), std::size_t {2});
        QCOMPARE(entries(medium).size(), std::size_t {254});
        QCOMPARE(entries(longer).size(), std::size_t {255});
        QCOMPARE(entries(other).size(), std::size_t {1});
        QCOMPARE(entries(other).front(), only);
        QVERIFY(entries(unused).empty());
        QVERIFY(entries(index.scan(root).nameOffset).empty());
        // One word per name, with a separate list only for shared names.
        QVERIFY(accel->memoryBytes() - before < (accel->distinctNames + expected.size() + 1000) * sizeof(EntryId));

        // A cache hit on a single name may still have a long list to rank:
        // cancellation is still polled while ranking it.
        std::atomic<int> polls = 0;
        // Lean polls cancellation once per Pass-2 part, so trip on the first.
        const auto cancelled = searchNames(index, matcher, {.limit = 20}, pool, [&] { return ++polls >= 1; });
        QVERIFY(cancelled.cancelled);
        QVERIFY(cancelled.hits.empty());
    }

    void searchAccelEntriesAcrossSlicesAndChunks()
    {
        // The lazy EntryId table is built in 16,384-slot slices.  Keep matches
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

        // Entries table must cover only [0, indexedSlots), never duplicating report2.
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
            QVERIFY(!ws::ensureSearchAccelNames(index, *accel, pool, true, true, false, alwaysCancelled));
            QVERIFY(!ws::ensureSearchAccelExt(index, *accel, pool, alwaysCancelled));
            QVERIFY(!ws::ensureSearchAccelEntries(index, *accel, pool, alwaysCancelled));
        }
        QCOMPARE(accel->lazyBuilt.load(std::memory_order_acquire), std::uint8_t {0});
        QVERIFY(accel->hanNames.empty() && accel->programNames.empty());
        QVERIFY(accel->extTable.empty() && accel->extNameIds.empty());
        QVERIFY(accel->nameEntry.empty() && accel->nameEntries.empty());

        {
            const auto lock = index.readLock();
            QVERIFY(ws::ensureSearchAccelNames(index, *accel, pool, true, true, false, {}));
            QVERIFY(ws::ensureSearchAccelExt(index, *accel, pool, {}));
            QVERIFY(ws::ensureSearchAccelEntries(index, *accel, pool, {}));
        }
        QCOMPARE(accel->lazyBuilt.load(std::memory_order_acquire),
            static_cast<std::uint8_t>(SearchAccel::kLazyNames | SearchAccel::kLazyExt | SearchAccel::kLazyEntries));
        QVERIFY(!accel->hanNames.empty() && !accel->programNames.empty());
        QVERIFY(!accel->extTable.empty() && !accel->extNameIds.empty());
        QVERIFY(!accel->nameEntry.empty()); // all single-entry names: no shared lists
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
                const bool built = t == 0 ? ws::ensureSearchAccelNames(index, *accel2, pool, true, true, false, {})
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
        QVERIFY(!accel2->nameEntry.empty());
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

    // GitHub #842: CSR accelerated path and linear scan path must produce
    // identical top-K hits and scores when recencyNow is active across mixed
    // ages, depths, flags, and preferred extensions.
    void searchAccelParityWithRecency()
    {
        constexpr FileTime kNow = 1'798'000'000u;
        constexpr FileTime kUntil = kNow + 86'400u;
        FileIndex csrIndex;
        FileIndex linearIndex(0); // budget 0 -> accelEligible() == false, forces linear scan
        QVERIFY(!linearIndex.accelEligible());

        const auto populate = [&](FileIndex& idx) {
            const EntryId drive = idx.addRoot("D:");
            const EntryId work = idx.add(drive, "Work", EntryFlag::Directory);
            const EntryId deep = idx.add(idx.add(work, "2026", EntryFlag::Directory), "Q4", EntryFlag::Directory);
            const EntryId sys = idx.add(drive, "ProgramData", static_cast<std::uint8_t>(EntryFlag::Directory | EntryFlag::LowPriority));
            for (int i = 0; i < 6000; ++i) {
                const EntryId parent = (i % 5 == 0) ? deep : (i % 7 == 0) ? sys : work;
                const std::uint8_t flags = (parent == sys) ? EntryFlag::LowPriority
                    : (i % 13 == 0) ? EntryFlag::Hidden : std::uint8_t {0};
                const std::string ext = (i % 11 == 0) ? ".exe" : (i % 3 == 0) ? ".pdf" : ".html";
                const std::string prefix = (i % 4 == 0) ? "2026_doc_" : (i % 4 == 1) ? "doc_item_" : "other_";
                const EntryId id = idx.add(parent, prefix + std::to_string(i) + ext, flags);
                const FileTime age = static_cast<FileTime>((i % 6) * 20 * 86'400);
                idx.setModified(id, kNow - age - static_cast<FileTime>(i % 3600));
            }
            idx.setModified(idx.add(work, "unique_old.pdf", 0), kNow - 365u * 86'400u);
            idx.setModified(idx.add(deep, "2026-12-24_unique_final.pdf", 0), kNow - 60u);
        };
        populate(csrIndex);
        populate(linearIndex);
        QVERIFY(csrIndex.accelEligible());
        QVERIFY(!linearIndex.accelEligible());

        WorkerPool pool(4);
        QVERIFY(ws::warmSearchAccel(csrIndex, pool));
        const PreferredTypes programs({"exe"});
        for (const QString& q : {u"doc"_s, u"d"_s, u"2026 doc"_s, u"ext:pdf doc"_s, u"unique"_s}) {
            const NameMatcher matcher(ws::parseQuery(q));
            const NameSearchOptions opts {.limit = 40, .kindsApart = true, .trustedUntil = kUntil,
                .recencyNow = kNow, .preferred = programs};
            const NameSearchOutput csr = searchNames(csrIndex, matcher, opts, pool, {});
            const NameSearchOutput lin = searchNames(linearIndex, matcher, opts, pool, {});
            QCOMPARE(csr.totalMatches, lin.totalMatches);
            QCOMPARE(csr.hits.size(), lin.hits.size());
            for (std::size_t i = 0; i < csr.hits.size(); ++i) {
                QCOMPARE(csr.hits[i].id, lin.hits[i].id);
                QCOMPARE(csr.hits[i].score, lin.hits[i].score);
                QCOMPARE(csr.hits[i].modified, lin.hits[i].modified);
            }
            if (q == u"unique") {
                QCOMPARE(csr.hits.size(), std::size_t {2});
                QCOMPARE(csrIndex.name(csr.hits[0].id), std::string_view("2026-12-24_unique_final.pdf"));
                QCOMPARE(csrIndex.name(csr.hits[1].id), std::string_view("unique_old.pdf"));
            }
        }
    }
    // GitHub #842 (trimmed port from upstream tst_preferred, which lean
    // does not carry: tiers/exclusions/exact deltas only; the upstream
    // SearchEngine/AppCatalog end-to-end segment is dropped and covered
    // by device spot-checks instead): in Best Match, ordinary user files receive a bounded recency
    // boost so recently edited/downloaded documents rise above stale near-equal
    // matches, while installed apps, exact matches, and preferred programs stay
    // governed by match quality and LowPriority/Hidden/dirs/future dates are not
    // boosted.
    void documentRecencyBoostInBestMatch()
    {
        constexpr FileTime kNow = 1'798'000'000u;
        constexpr FileTime kUntil = kNow + 86'400u;

        // Unit-level decay tiers and guardrails.
        QCOMPARE(recencyBonus(kNow - 3600u, kNow, kUntil), 22);
        QCOMPARE(recencyBonus(kNow - 86'400u, kNow, kUntil), 22);
        QCOMPARE(recencyBonus(kNow - 3u * 86'400u, kNow, kUntil), 16);
        QCOMPARE(recencyBonus(kNow - 15u * 86'400u, kNow, kUntil), 10);
        QCOMPARE(recencyBonus(kNow - 60u * 86'400u, kNow, kUntil), 5);
        QCOMPARE(recencyBonus(kNow - 180u * 86'400u, kNow, kUntil), 0);
        QCOMPARE(recencyBonus(kNow + 3600u, kNow, kUntil), 22); // minor clock skew within trustedUntil
        QCOMPARE(recencyBonus(kUntil + 1u, kNow, kUntil), 0); // bogus future timestamp
        QCOMPARE(recencyBonus(0, kNow, kUntil), 0);
        QCOMPARE(recencyBonus(kNow - 60u, 0, kUntil), 0); // disabled when recencyNow == 0

        FileIndex index;
        const EntryId d = index.addRoot("D:");
        const EntryId archive = index.add(d, "Archive", EntryFlag::Directory);
        const EntryId work = index.add(d, "Work", EntryFlag::Directory);
        const EntryId q4 = index.add(index.add(work, "2026", EntryFlag::Directory), "Q4", EntryFlag::Directory);
        const EntryId cache = index.add(d, "AppData", static_cast<std::uint8_t>(EntryFlag::Directory | EntryFlag::LowPriority));
        const EntryId dirToday = index.add(work, "report_folder", EntryFlag::Directory);
        index.setModified(dirToday, kNow - 60u);

        const EntryId oldExact = index.add(archive, "report.pdf", 0);
        index.setModified(oldExact, kNow - 400u * 86'400u);
        const EntryId oldShallow = index.add(d, "report_v1.pdf", 0);
        index.setModified(oldShallow, kNow - 400u * 86'400u);
        const EntryId todayDatePrefixed = index.add(work, "2026-12-24_report.pdf", 0);
        index.setModified(todayDatePrefixed, kNow - 120u);
        const EntryId todayDeep = index.add(q4, "report_2026_12_24_final.pdf", 0);
        index.setModified(todayDeep, kNow - 300u);
        const EntryId weekDoc = index.add(work, "report_2026_12_20.pdf", 0);
        index.setModified(weekDoc, kNow - 4u * 86'400u);
        const EntryId weakToday = index.add(work, "myautoreport_log_12345.txt", 0);
        index.setModified(weakToday, kNow - 60u);
        const EntryId lowPriToday = index.add(cache, "report_cache.log", EntryFlag::LowPriority);
        index.setModified(lowPriToday, kNow - 30u);
        const EntryId hiddenToday = index.add(work, "report_hidden.txt", EntryFlag::Hidden);
        index.setModified(hiddenToday, kNow - 30u);
        const EntryId futureBogus = index.add(work, "report_future_2076.pdf", 0);
        index.setModified(futureBogus, kUntil + 86'400u * 365u);
        const EntryId exeToday = index.add(work, "report_tool.exe", 0);
        index.setModified(exeToday, kNow - 30u);

        WorkerPool pool(4);
        const NameMatcher matcher(ws::parseQuery(u"report"_s));
        const PreferredTypes programs({"exe", "bat", "cmd", "ps1", "msi"});
        const auto scores = [&](const NameSearchOptions& opts) {
            std::unordered_map<EntryId, int> out;
            for (const NameHit& hit : searchNames(index, matcher, opts, pool, {}).hits)
                out[hit.id] = hit.score;
            return out;
        };

        const auto withoutRecency = scores({.limit = 50, .trustedUntil = kUntil, .recencyNow = 0, .preferred = programs});
        const auto withRecency = scores({.limit = 50, .trustedUntil = kUntil, .recencyNow = kNow, .preferred = programs});

        // Today's deep and date-prefixed documents beat the old shallow document.
        QVERIFY(withRecency.at(todayDeep) > withRecency.at(oldShallow));
        QVERIFY(withRecency.at(todayDatePrefixed) > withRecency.at(oldShallow));
        QVERIFY(withRecency.at(weekDoc) > withRecency.at(oldShallow));
        // Exact old document still beats non-exact today's documents.
        QVERIFY(withRecency.at(oldExact) > withRecency.at(todayDeep));
        // Weak mid-word match edited today does NOT beat an old prefix match.
        QVERIFY(withRecency.at(oldShallow) > withRecency.at(weakToday));
        // Exact deltas verify eligible vs ineligible entries.
        QCOMPARE(withRecency.at(todayDeep), withoutRecency.at(todayDeep) + 22);
        QCOMPARE(withRecency.at(weekDoc), withoutRecency.at(weekDoc) + 16);
        QCOMPARE(withRecency.at(oldShallow), withoutRecency.at(oldShallow));
        QCOMPARE(withRecency.at(lowPriToday), withoutRecency.at(lowPriToday));
        QCOMPARE(withRecency.at(hiddenToday), withoutRecency.at(hiddenToday));
        QCOMPARE(withRecency.at(dirToday), withoutRecency.at(dirToday));
        QCOMPARE(withRecency.at(exeToday), withoutRecency.at(exeToday));
        QCOMPARE(withRecency.at(futureBogus), withoutRecency.at(futureBogus));
    }

};

QTEST_GUILESS_MAIN(SearchAccelTest)
#include "tst_searchaccel.moc"
