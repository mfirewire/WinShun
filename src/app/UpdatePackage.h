#pragma once

#include <QString>

#include <chrono>
#include <cstdint>
#include <optional>

namespace ws::update {

// A copy made by Setup (for all users or this one) is installed.
bool setupInstalled();

// An update helper an earlier version left running holds the mutex Local\WinShun.Updating
// from its start to its end (each version's helper since 0.16).
bool helperRunning();

// Whether the copy that started an update ran as administrator (GitHub #363):
// Setup starts the new version with the user's own rights (runasoriginaluser,
// #21), so a copy raised by hand ("以管理员身份重新启动 Win顺") came back
// without them. Kept in update.ini in the data folder as the update starts;
// the new version raises itself once more after it (App::elevateOnceUpdated).
void rememberElevation(const QString& dataDir, bool elevated);
bool elevatedBeforeUpdate(const QString& dataDir);

// What that copy does about it, asked once a second (GitHub #400). It waits
// for the helper (it watches this copy come up, and would start another one
// while this one is between its end and its elevated start), at most
// kHelperGiven from its start. Then, with no window of ours open, it
// restarts as administrator; while one is open it waits for it to be put
// away (and kSettled more: an Enter that hid the launcher is still pasting
// or opening), but no longer than kWindowsGiven after the helper ended:
// someone at work in Win顺 is asked (a notification) rather than kept
// waiting, unaware, with normal rights.
enum class ElevationStep : std::uint8_t { Wait, Restart, Ask, Done };
struct ElevationWait {
    using Clock = std::chrono::steady_clock;
    static constexpr std::chrono::seconds kHelperGiven {600};
    static constexpr std::chrono::seconds kWindowsGiven {60};
    static constexpr std::chrono::seconds kSettled {2};

    Clock::time_point started; // the copy's start
    std::optional<Clock::time_point> helperEnded;
    std::optional<Clock::time_point> windowSeen; // last time one was open, after the helper ended

    // `wanted`: administrator before the update (or 管理员直读) and not now,
    // and the user may be. Done: not wanted, or the helper still at work
    // after kHelperGiven (it is left as it is).
    ElevationStep next(Clock::time_point now, bool helper, bool wanted, bool windowOpen);
};

} // namespace ws::update
