#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <exception>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace ws {

// A small fixed set of threads for CPU-bound parallel loops (the name scan).
// Unlike std::execution::par, which grows the system thread pool to one
// thread per core, this keeps the thread count bounded and predictable.
class WorkerPool {
public:
    explicit WorkerPool(int threads);
    ~WorkerPool();

    WorkerPool(const WorkerPool&) = delete;
    WorkerPool& operator=(const WorkerPool&) = delete;

    int size() const noexcept { return m_targetThreads; }

    // Calls fn(i) for every i in [0, count), spread over the pool and the
    // calling thread, and returns when all calls finished. One loop at a time.
    // If fn throws, the remaining items are skipped, every worker still
    // checks in, and the first exception is rethrown to the caller once the
    // round is drained; the pool stays usable for the next loop.
    void parallelFor(std::size_t count, const std::function<void(std::size_t)>& fn);

    static int defaultThreadCount();
    // Process-wide shared pool for name searches across Launcher, DialogBar,
    // and MCP SearchEngines (avoids spawning 15 permanent threads per engine).
    static WorkerPool& sharedNamesPool();

    // How long parallelFor() kept the calling thread waiting so far, in all:
    // for another caller's loop to end, and for the pool's threads to check in
    // after the work ran out (a thread the system ran late holds the loop up).
    // Per calling thread, for a search's log line.
    struct Waits {
        std::chrono::steady_clock::duration forTurn {};
        std::chrono::steady_clock::duration forThreads {};
    };
    static Waits waits() noexcept;

private:
    void ensureStarted(std::size_t count);
    void work(std::size_t seen);
    void drain() noexcept;

    int m_targetThreads = 1;
    std::vector<std::jthread> m_threads;
    std::mutex m_mutex;
    std::condition_variable m_wake;
    std::condition_variable m_done;
    const std::function<void(std::size_t)>* m_fn = nullptr;
    std::size_t m_count = 0;
    std::atomic<std::size_t> m_next {0};
    std::size_t m_generation = 0;
    std::size_t m_finished = 0; // workers done with the current round
    std::exception_ptr m_exception; // first fn exception of the round, under m_mutex
    std::atomic<bool> m_failed {false}; // set before m_exception is stored; drain skips fn
    bool m_stopping = false;
    std::mutex m_callMutex; // serialises parallelFor() callers
};

} // namespace ws
