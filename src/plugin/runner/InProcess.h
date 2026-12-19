#pragma once

// The plugin that comes with Win顺 and runs inside the plugin host instead
// of a process of its own (fewer rows in Task Manager): winshun.tools (no
// Qt, built in). Win顺 says so with the start message's "inProcess", for
// the copy installed with it. It speaks the plugin protocol over pipes as
// it would over stdin and stdout, on a thread of its own; the host cannot
// end a thread, so a plugin that will not stop ends the host (Win顺 starts
// it again).

#include "Lite.h"

#include <windows.h>

#include <atomic>
#include <memory>
#include <string>

namespace ws::plugin::inprocess {

// One run: set when it has returned (its ends closed), and what it returned.
struct Run {
    lite::Handle done {::CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    std::atomic<DWORD> code {STILL_ACTIVE};
};

// Starts `kind` ("tools") over `in` (it reads), `out` and `err` (it
// writes), which it closes when it returns. Null, with a reason and
// Windows' error code (0 when there is none), when it cannot; the ends
// are closed then too.
std::shared_ptr<Run> start(const std::string& kind, HANDLE in, HANDLE out, HANDLE err, std::string* problem,
    unsigned long* error);

} // namespace ws::plugin::inprocess
