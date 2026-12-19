#include "InProcess.h"

#include "Tools.h"

#include <thread>

namespace ws::plugin::inprocess {

std::shared_ptr<Run> start(const std::string& kind, HANDLE in, HANDLE out, HANDLE err, std::string* problem,
    unsigned long* error)
{
    *error = 0;
    const auto closeEnds = [in, out, err] {
        ::CloseHandle(in);
        ::CloseHandle(out);
        ::CloseHandle(err);
    };
    auto run = std::make_shared<Run>();
    const auto finish = [run, closeEnds](DWORD code) {
        closeEnds(); // its reader sees the end of its output
        run->code = code;
        ::SetEvent(run->done.get());
    };
    if (kind == "tools") {
        std::thread([finish, in, out] {
            DWORD code = 3;
            try {
                code = static_cast<DWORD>(tools::serve(in, out));
            } catch (...) {
            }
            finish(code);
        }).detach();
        return run;
    }
    *problem = "unknown: " + kind;
    closeEnds();
    return nullptr;
}

} // namespace ws::plugin::inprocess
