#include "DocExtractor.h"

#include "ContentScanner.h"
#include "DiagnosticLog.h"

#include <cstring>
#include <sddl.h>

#include <algorithm>
#include <atomic>
#include <cwchar>
#include <string_view>

using namespace std::chrono_literals;

namespace ws {

namespace {

constexpr auto kIdleExit = 30s; // an extractor with nothing to read ends after this
constexpr auto kStartWait = 10s; // for an extractor to say it is ready
constexpr auto kRetryStart = 60s; // after one could not be started
constexpr auto kPageTime = 20s; // for one page to be drawn: one of a great many lines takes seconds
// A ceiling, not a reservation: a PDF page with a huge drawing can take over
// a gigabyte while it is read (seen: 1.2 GB for a 94 MB manual).
constexpr std::uint64_t kMaxProcessMemory = 2ull << 30;
// In addition to the text: places, sheet names and the serialized header.
constexpr std::uint64_t kMaxMetadata = doctext::kMaxPlaces * 12 + doctext::kMaxSheets * (2 + 0xFFFF) + 64;

// How long a file may take: more for a larger one (a PDF of hundreds of pages).
std::chrono::milliseconds timeFor(std::uint64_t size)
{
    return std::min<std::chrono::milliseconds>(20s + std::chrono::milliseconds(size / 1024 / 8), 180s);
}

// A member's tail (Protocol.h) as the bytes sent after the request.
bool memberPathOk(const DocExtractor::MemberRef& member)
{
    return !member.path.empty() && member.path.size() <= extractproto::kMaxMemberPath;
}

bool memberChainOk(const DocExtractor::MemberChain& member)
{
    if (member.count != 1 && member.count != 2)
        return false;
    for (int i = 0; i < member.count; ++i) {
        if (!memberPathOk(member.refs[static_cast<std::size_t>(i)]))
            return false;
    }
    return true;
}

std::string memberTail(const DocExtractor::MemberRef& member, std::uint64_t limit, bool partial)
{
    extractproto::MemberTail tail;
    tail.pathBytes = static_cast<std::uint32_t>(member.path.size());
    tail.index = member.index;
    tail.flags = partial ? extractproto::kMemberPartial : 0;
    tail.limit = limit;
    std::string after(reinterpret_cast<const char*>(&tail), sizeof tail);
    after += member.path;
    return after;
}

// A chain's tails: the inner archive's first, asking for no limit of its
// own (taken whole at the member cap there), then its member's, with the
// face's limit and head. One ref is the single tail it always was.
std::string memberTail(const DocExtractor::MemberChain& member, std::uint64_t limit, bool partial)
{
    if (member.count == 1)
        return memberTail(member.refs[0], limit, partial);
    extractproto::MemberTail first;
    first.pathBytes = static_cast<std::uint32_t>(member.refs[0].path.size());
    first.index = member.refs[0].index;
    first.flags = extractproto::kMemberNested;
    std::string after(reinterpret_cast<const char*>(&first), sizeof first);
    after += member.refs[0].path;
    after += memberTail(member.refs[1], limit, partial);
    return after;
}

// How long a member may take: its taking counts, as well as the archive,
// or a small archive's large member would be given less to be read in
// than the same file alone. A member of an inner archive is taken twice
// (each taking its two passes at the reader's limit), so its time grows
// by a level's worth and keeps the same room to be read in after the
// takings, whatever face it is read on -- a rows head or a font, whose
// own cap is small, no less than a document's.
std::chrono::milliseconds memberTime(std::uint64_t archiveSize, const DocExtractor::MemberChain& member,
    std::uint64_t singleCap)
{
    if (member.count == 2)
        return std::min<std::chrono::milliseconds>(timeFor(archiveSize + 2 * extractproto::kMaxMemberBytes) + 8s, 180s);
    return timeFor(archiveSize + singleCap);
}

// A file (or an archive) opened for the reader: nothing for one that
// cannot be opened, is a folder, is not on this computer (a cloud file is
// not downloaded for this), or is empty.
struct OpenedFile {
    win32::UniqueHandle file;
    std::uint64_t size = 0;
};

std::optional<OpenedFile> openFor(std::wstring_view path, DWORD flags)
{
    OpenedFile opened;
    opened.file.reset(::CreateFileW(win32::longPath(path).c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, flags, nullptr));
    FILE_BASIC_INFO basic {};
    LARGE_INTEGER size {};
    if (!opened.file.valid() || !::GetFileInformationByHandleEx(opened.file.get(), FileBasicInfo, &basic, sizeof basic)
        || !::GetFileSizeEx(opened.file.get(), &size))
        return std::nullopt;
    constexpr DWORD kNotHere = FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_RECALL_ON_OPEN
        | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS;
    if ((basic.FileAttributes & kNotHere) || size.QuadPart <= 0)
        return std::nullopt;
    opened.size = static_cast<std::uint64_t>(size.QuadPart);
    return opened;
}

// The faces that read a file through (its text, a spreadsheet's cells) at
// the lowest I/O priority, an archive member's taking included; the rest
// are not set, as they were not.
void lowIo(HANDLE file)
{
    FILE_IO_PRIORITY_HINT_INFO hint {};
    hint.PriorityHint = IoPriorityHintLow;
    ::SetFileInformationByHandle(file, FileIoPriorityHintInfo, &hint, sizeof hint);
}

enum class Io { Done, Failed, TimedOut, Cancelled };

// Reads or writes all of `buffer` on the (overlapped) pipe by `deadline`.
Io transfer(bool write, HANDLE pipe, HANDLE event, void* buffer, std::size_t n,
    std::chrono::steady_clock::time_point deadline, const std::function<bool()>& cancelled)
{
    auto* p = static_cast<char*>(buffer);
    std::size_t done = 0;
    while (done < n) {
        OVERLAPPED overlapped {};
        overlapped.hEvent = event;
        ::ResetEvent(event);
        const auto ask = static_cast<DWORD>(std::min<std::size_t>(n - done, 1u << 20));
        const BOOL ok
            = write ? ::WriteFile(pipe, p + done, ask, nullptr, &overlapped) : ::ReadFile(pipe, p + done, ask, nullptr, &overlapped);
        if (!ok && ::GetLastError() != ERROR_IO_PENDING)
            return Io::Failed;
        for (;;) {
            if (::WaitForSingleObject(event, 50) == WAIT_OBJECT_0)
                break;
            const bool stop = cancelled && cancelled();
            if (stop || std::chrono::steady_clock::now() >= deadline) {
                ::CancelIoEx(pipe, &overlapped);
                DWORD ignored = 0;
                ::GetOverlappedResult(pipe, &overlapped, &ignored, TRUE);
                return stop ? Io::Cancelled : Io::TimedOut;
            }
        }
        DWORD moved = 0;
        if (!::GetOverlappedResult(pipe, &overlapped, &moved, FALSE) || moved == 0)
            return Io::Failed;
        done += moved;
    }
    return Io::Done;
}

// Our own token, made into one without administrator rights or privileges,
// at low integrity; objects it creates are its user's and the system's.
win32::UniqueHandle restrictedToken()
{
    HANDLE own = nullptr;
    if (!::OpenProcessToken(::GetCurrentProcess(),
            TOKEN_DUPLICATE | TOKEN_QUERY | TOKEN_ASSIGN_PRIMARY | TOKEN_ADJUST_DEFAULT, &own))
        return {};
    const win32::UniqueHandle ownToken(own);

    BYTE administrators[SECURITY_MAX_SID_SIZE];
    BYTE localAdministrator[SECURITY_MAX_SID_SIZE];
    DWORD size = sizeof administrators;
    if (!::CreateWellKnownSid(WinBuiltinAdministratorsSid, nullptr, administrators, &size))
        return {};
    size = sizeof localAdministrator;
    if (!::CreateWellKnownSid(WinLocalAccountAndAdministratorSid, nullptr, localAdministrator, &size))
        return {};
    SID_AND_ATTRIBUTES deny[] = {{administrators, 0}, {localAdministrator, 0}};
    HANDLE restricted = nullptr;
    if (!::CreateRestrictedToken(own, DISABLE_MAX_PRIVILEGE, 2, deny, 0, nullptr, 0, nullptr, &restricted))
        return {};
    win32::UniqueHandle token(restricted);

    BYTE low[SECURITY_MAX_SID_SIZE];
    size = sizeof low;
    if (!::CreateWellKnownSid(WinLowLabelSid, nullptr, low, &size))
        return {};
    TOKEN_MANDATORY_LABEL label {};
    label.Label.Attributes = SE_GROUP_INTEGRITY;
    label.Label.Sid = low;
    if (!::SetTokenInformation(restricted, TokenIntegrityLevel, &label, sizeof label + ::GetLengthSid(low)))
        return {};

    // The default DACL (of what the extractor creates, its process among
    // them): its user and the system. An elevated token's grants only
    // Administrators, which the extractor is not.
    BYTE userBuffer[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
    BYTE system[SECURITY_MAX_SID_SIZE];
    size = sizeof system;
    DWORD got = 0;
    if (::GetTokenInformation(own, TokenUser, userBuffer, sizeof userBuffer, &got)
        && ::CreateWellKnownSid(WinLocalSystemSid, nullptr, system, &size)) {
        const PSID user = reinterpret_cast<TOKEN_USER*>(userBuffer)->User.Sid;
        BYTE aclBuffer[256];
        auto* acl = reinterpret_cast<PACL>(aclBuffer);
        if (::InitializeAcl(acl, sizeof aclBuffer, ACL_REVISION) && ::AddAccessAllowedAce(acl, ACL_REVISION, GENERIC_ALL, user)
            && ::AddAccessAllowedAce(acl, ACL_REVISION, GENERIC_ALL, system)) {
            TOKEN_DEFAULT_DACL dacl {acl};
            ::SetTokenInformation(restricted, TokenDefaultDacl, &dacl, sizeof dacl);
        }
    }
    return token;
}

// A job that ends its process with WinShun (or when the job is closed),
// caps its memory, lets it start nothing and keeps it to itself.
win32::UniqueHandle sandboxJob()
{
    win32::UniqueHandle job(::CreateJobObjectW(nullptr, nullptr));
    if (!job.valid())
        return {};
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits {};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_ACTIVE_PROCESS
        | JOB_OBJECT_LIMIT_PROCESS_MEMORY | JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION;
    limits.BasicLimitInformation.ActiveProcessLimit = 1;
    limits.ProcessMemoryLimit = kMaxProcessMemory;
    JOBOBJECT_BASIC_UI_RESTRICTIONS ui {};
    ui.UIRestrictionsClass = JOB_OBJECT_UILIMIT_DESKTOP | JOB_OBJECT_UILIMIT_DISPLAYSETTINGS
        | JOB_OBJECT_UILIMIT_EXITWINDOWS | JOB_OBJECT_UILIMIT_GLOBALATOMS | JOB_OBJECT_UILIMIT_HANDLES
        | JOB_OBJECT_UILIMIT_READCLIPBOARD | JOB_OBJECT_UILIMIT_WRITECLIPBOARD | JOB_OBJECT_UILIMIT_SYSTEMPARAMETERS;
    if (!::SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &limits, sizeof limits)
        || !::SetInformationJobObject(job.get(), JobObjectBasicUIRestrictions, &ui, sizeof ui))
        return {};
    return job;
}

} // namespace

struct DocExtractor::Process {
    win32::UniqueHandle job; // closing it ends the process
    win32::UniqueHandle process;
    win32::UniqueHandle pipe;
    win32::UniqueHandle event;
    std::chrono::steady_clock::time_point idleSince;

    // A request, with `after` right behind it, and its answer. Anything but
    // Done leaves the pipe in the middle of something: the process is to be
    // ended. `about`: the bytes of the file it is about, for the log.
    Io converse(extractproto::Request request, std::string_view after, std::uint64_t maxPayload, std::uint64_t about,
        std::chrono::milliseconds time, const std::function<bool()>& cancelled, extractproto::Status& status,
        std::string& payload, bool* truncated)
    {
        const auto deadline = std::chrono::steady_clock::now() + time;
        extractproto::ResponseHeader header;
        header.magic = 0;
        Io io = transfer(true, pipe.get(), event.get(), &request, sizeof request, deadline, cancelled);
        if (io == Io::Done && !after.empty())
            io = transfer(true, pipe.get(), event.get(), const_cast<char*>(after.data()), after.size(), deadline, cancelled);
        if (io == Io::Done)
            io = transfer(false, pipe.get(), event.get(), &header, sizeof header, deadline, cancelled);
        const bool cut = (header.reserved[0] & extractproto::kResponseTruncated) != 0;
        if (io == Io::Done
            && (header.magic != extractproto::kResponseMagic || header.payloadBytes > maxPayload
                || header.status == extractproto::Status::Failed || header.status > extractproto::Status::TooLarge
                || (header.reserved[0] & ~extractproto::kResponseTruncated) != 0 || header.reserved[1] != 0
                || header.reserved[2] != 0 || (cut && !truncated)))
            io = Io::Failed;
        if (io == Io::Done && header.payloadBytes > 0) {
            payload.resize(static_cast<std::size_t>(header.payloadBytes));
            io = transfer(false, pipe.get(), event.get(), payload.data(), payload.size(), deadline, cancelled);
        }
        if (io == Io::Done) {
            status = header.status;
            if (truncated)
                *truncated = cut;
        } else if (io != Io::Cancelled) {
            DWORD exitCode = STILL_ACTIVE;
            ::WaitForSingleObject(process.get(), 100);
            ::GetExitCodeProcess(process.get(), &exitCode);
            qWarning("WinShun: the document reader %s (exit code 0x%08lx)",
                io == Io::TimedOut ? "took too long" : "stopped", exitCode);
            diagnostics::record(QStringLiteral("document-extractor-error"),
                {{QStringLiteral("reason"), io == Io::TimedOut ? QStringLiteral("timeout") : QStringLiteral("stopped")},
                    {QStringLiteral("file_bytes"), static_cast<qint64>(about)},
                    {QStringLiteral("timeout_ms"), static_cast<qint64>(time.count())},
                    {QStringLiteral("exit_code"), static_cast<qint64>(exitCode)}});
        }
        return io;
    }

    ~Process()
    {
        // Gone, with the file handle it may hold, before this returns: a
        // volume being ejected waits for every handle on it to close.
        if (job.valid())
            ::TerminateJobObject(job.get(), 1);
        if (process.valid())
            ::WaitForSingleObject(process.get(), 5000);
    }
};

DocExtractor::DocExtractor(int maxProcesses, Priority priority, std::uint64_t alone)
    : m_max(std::max(1, maxProcesses))
    , m_priority(priority)
    , m_codePage(ContentScanner::legacyCodePage())
    , m_alone(alone)
{
    m_reaper = std::jthread([this](std::stop_token stop) { reap(stop); });
}

DocExtractor::~DocExtractor()
{
    m_reaper.request_stop();
    m_cv.notify_all();
    if (m_reaper.joinable())
        m_reaper.join();
    std::lock_guard lock(m_mutex);
    m_idle.clear();
}

std::wstring DocExtractor::programPath()
{
    std::wstring path(MAX_PATH, L'\0');
    for (;;) {
        const DWORD n = ::GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
        if (n < path.size()) {
            path.resize(n);
            break;
        }
        path.resize(path.size() * 2);
    }
    path.resize(path.find_last_of(L'\\') + 1);
    return path + L"WinShunExtract.exe";
}

std::unique_ptr<DocExtractor::Process> DocExtractor::start()
{
    // Every way out says where it stopped: a start that fails in
    // silence comes back as the same Failed as a reader that
    // crashed answering, and the two want opposite fixes.
    static std::atomic<unsigned> counter {0};
    wchar_t name[96];
    std::swprintf(name, std::size(name), L"\\\\.\\pipe\\WinShun.extract.%lu.%u.%llu", ::GetCurrentProcessId(),
        counter.fetch_add(1), static_cast<unsigned long long>(::GetTickCount64()));
    auto p = std::make_unique<Process>();
    p->pipe.reset(::CreateNamedPipeW(name, PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, 64 * 1024, 64 * 1024, 0,
        nullptr));
    if (!p->pipe.valid()) {
        qWarning("WinShun: the document reader was not started (pipe, error %lu)", ::GetLastError());
        return nullptr;
    }
    SECURITY_ATTRIBUTES inheritable {sizeof inheritable, nullptr, TRUE};
    const win32::UniqueHandle client(
        ::CreateFileW(name, GENERIC_READ | GENERIC_WRITE, 0, &inheritable, OPEN_EXISTING, 0, nullptr));
    p->event.reset(::CreateEventW(nullptr, TRUE, FALSE, nullptr));
    const win32::UniqueHandle token = restrictedToken();
    p->job = sandboxJob();
    if (!client.valid() || !p->event.valid() || !token.valid() || !p->job.valid()) {
        qWarning("WinShun: the document reader was not started (client %d, event %d, token %d, job %d)",
            client.valid() ? 1 : 0, p->event.valid() ? 1 : 0, token.valid() ? 1 : 0, p->job.valid() ? 1 : 0);
        return nullptr;
    }

    // Only the pipe is inherited; and mitigations no document reader needs
    // to be without (it generates no code, loads nothing from the network).
    SIZE_T size = 0;
    ::InitializeProcThreadAttributeList(nullptr, 2, 0, &size);
    std::vector<char> attributes(size);
    auto* list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributes.data());
    if (!::InitializeProcThreadAttributeList(list, 2, 0, &size)) {
        qWarning("WinShun: the document reader was not started (attribute list, error %lu)", ::GetLastError());
        return nullptr;
    }
    HANDLE inherited = client.get();
    DWORD64 mitigations[2] = {PROCESS_CREATION_MITIGATION_POLICY_HEAP_TERMINATE_ALWAYS_ON
            | PROCESS_CREATION_MITIGATION_POLICY_BOTTOM_UP_ASLR_ALWAYS_ON
            | PROCESS_CREATION_MITIGATION_POLICY_HIGH_ENTROPY_ASLR_ALWAYS_ON
            | PROCESS_CREATION_MITIGATION_POLICY_EXTENSION_POINT_DISABLE_ALWAYS_ON
            | PROCESS_CREATION_MITIGATION_POLICY_PROHIBIT_DYNAMIC_CODE_ALWAYS_ON
            | PROCESS_CREATION_MITIGATION_POLICY_IMAGE_LOAD_NO_REMOTE_ALWAYS_ON
            | PROCESS_CREATION_MITIGATION_POLICY_IMAGE_LOAD_NO_LOW_LABEL_ALWAYS_ON,
        0};
    const bool listed = ::UpdateProcThreadAttribute(
                            list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, &inherited, sizeof inherited, nullptr, nullptr)
        && ::UpdateProcThreadAttribute(
            list, 0, PROC_THREAD_ATTRIBUTE_MITIGATION_POLICY, mitigations, sizeof mitigations, nullptr, nullptr);
    const DWORD listedError = listed ? 0 : ::GetLastError();
    STARTUPINFOEXW startup {};
    startup.StartupInfo.cb = sizeof startup;
    startup.lpAttributeList = list;

    const std::wstring program = programPath();
    const std::wstring folder = program.substr(0, program.find_last_of(L'\\'));
    wchar_t handle[32];
    std::swprintf(handle, std::size(handle), L"%llx",
        static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(client.get())));
    std::wstring commandLine = L"\"" + program + L"\" --pipe " + handle;
    PROCESS_INFORMATION info {};
    const BOOL created = listed
        && ::CreateProcessAsUserW(token.get(), program.c_str(), commandLine.data(), nullptr, nullptr, TRUE,
            CREATE_SUSPENDED | CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr, folder.c_str(),
            &startup.StartupInfo, &info);
    const DWORD createError = created ? 0 : listed ? ::GetLastError() : listedError;
    ::DeleteProcThreadAttributeList(list);
    if (!created) {
        qWarning("WinShun: the document reader was not started (%s, error %lu)",
            listed ? "CreateProcessAsUser" : "attribute list entry", createError);
        return nullptr;
    }
    p->process.reset(info.hProcess);
    const win32::UniqueHandle thread(info.hThread);
    if (!::AssignProcessToJobObject(p->job.get(), info.hProcess)) {
        qWarning("WinShun: the document reader was not started (job assignment, error %lu)", ::GetLastError());
        ::TerminateProcess(info.hProcess, 1);
        return nullptr;
    }
    // A lower processor priority only. Background mode (disk and memory
    // priority very low too) made no difference to documents read alone, but
    // while the content indexer read other files they took nearly four times
    // as long (93 ms each rather than 25), and one ran past its 20 s
    // (wsbench --extract --sandbox --background, --service --content).
    ::SetPriorityClass(info.hProcess, m_priority == Priority::Background ? IDLE_PRIORITY_CLASS : BELOW_NORMAL_PRIORITY_CLASS);
    ::ResumeThread(info.hThread);

    extractproto::Ready ready;
    ready.magic = 0;
    const Io readyIo = transfer(false, p->pipe.get(), p->event.get(), &ready, sizeof ready,
        std::chrono::steady_clock::now() + kStartWait, {});
    if (readyIo != Io::Done || ready.magic != extractproto::kReadyMagic) {
        // The exit code is the tell here: a reader that never said
        // Ready died loading (a missing DLL is 0xC0000135) or hung.
        DWORD exitCode = STILL_ACTIVE;
        ::WaitForSingleObject(p->process.get(), 100);
        ::GetExitCodeProcess(p->process.get(), &exitCode);
        qWarning("WinShun: the document reader was not started (ready %d, magic 0x%08x, exit code 0x%08lx)",
            static_cast<int>(readyIo), ready.magic, exitCode);
        return nullptr;
    }
    return p;
}

std::unique_ptr<DocExtractor::Process> DocExtractor::acquire(const std::function<bool()>& cancelled)
{
    std::unique_lock lock(m_mutex);
    for (;;) {
        if (!m_idle.empty()) {
            auto p = std::move(m_idle.back());
            m_idle.pop_back();
            return p;
        }
        if (m_running < m_max) {
            if (std::chrono::steady_clock::now() < m_retryStartAt)
                return nullptr;
            ++m_running;
            lock.unlock();
            auto p = start();
            lock.lock();
            if (!p) {
                --m_running;
                m_retryStartAt = std::chrono::steady_clock::now() + kRetryStart;
                m_cv.notify_all();
            }
            return p;
        }
        if (cancelled && cancelled())
            return nullptr;
        m_cv.wait_for(lock, 50ms);
    }
}

void DocExtractor::release(std::unique_ptr<Process> process)
{
    std::lock_guard lock(m_mutex);
    if (process) {
        process->idleSince = std::chrono::steady_clock::now();
        m_idle.push_back(std::move(process));
    } else {
        --m_running;
    }
    m_cv.notify_all();
}

bool DocExtractor::takeAlone(const std::function<bool()>& cancelled)
{
    std::unique_lock lock(m_mutex);
    while (m_aloneBusy) {
        if (cancelled && cancelled())
            return false;
        m_cv.wait_for(lock, 50ms);
    }
    m_aloneBusy = true;
    return true;
}

void DocExtractor::releaseAlone()
{
    {
        std::lock_guard lock(m_mutex);
        m_aloneBusy = false;
    }
    m_cv.notify_all();
}

void DocExtractor::closeIdle()
{
    std::vector<std::unique_ptr<Process>> closing;
    {
        std::lock_guard lock(m_mutex);
        closing.swap(m_idle);
        m_running -= static_cast<int>(closing.size());
    }
    m_cv.notify_all();
}

void DocExtractor::reap(std::stop_token stop)
{
    std::unique_lock lock(m_mutex);
    while (!stop.stop_requested()) {
        m_cv.wait_for(lock, stop, 5s, [] { return false; });
        const auto now = std::chrono::steady_clock::now();
        std::vector<std::unique_ptr<Process>> closing;
        for (auto it = m_idle.begin(); it != m_idle.end();) {
            if (now - (*it)->idleSince >= kIdleExit) {
                closing.push_back(std::move(*it));
                it = m_idle.erase(it);
                --m_running;
            } else {
                ++it;
            }
        }
        if (!closing.empty()) {
            lock.unlock();
            closing.clear(); // ends them
            lock.lock();
        }
    }
}

DocExtractor::Result DocExtractor::extractFile(
    std::wstring_view path, std::int64_t maxBytes, const std::function<bool()>& cancelled)
{
    return extractImpl(path, maxBytes, nullptr, cancelled);
}

DocExtractor::Result DocExtractor::extractMemberFile(
    std::wstring_view path, const MemberChain& member, const std::function<bool()>& cancelled)
{
    return extractImpl(path, 0, &member, cancelled);
}

DocExtractor::Result DocExtractor::extractImpl(
    std::wstring_view path, std::int64_t maxBytes, const MemberChain* member, const std::function<bool()>& cancelled)
{
    Result result;
    if (member && !memberChainOk(*member)) {
        result.status = extractproto::Status::Broken; // the addressing itself is wrong: not asked
        return result;
    }
    const auto opened = openFor(path, member ? FILE_FLAG_RANDOM_ACCESS : FILE_FLAG_SEQUENTIAL_SCAN);
    if (!opened)
        return result;
    if (!member && static_cast<std::int64_t>(opened->size) > maxBytes) {
        result.large = true;
        return result;
    }
    lowIo(opened->file.get());
    if (!member)
        return extract(opened->file.get(), opened->size, cancelled);
    // A member's text: the archive is opened here, the member taken and
    // read there. Its time counts the taking (up to the cap) as well as
    // the archive, or a small archive's large member would be given less
    // to be read in than the same file alone.
    // What the reader holds: the member, and at two levels the inner
    // archive it came out of as well.
    const std::uint64_t held = extractproto::kMaxMemberBytes
        + (member->count == 2 ? extractproto::kMaxMemberBytes : 0);
    // The first pass is as it was: alone only when this instance has an
    // alone limit the held bytes reach (the preview's has none). A
    // truncated workbook's second pass is always alone and ends the
    // reader, as a large file's is; aloneHeld is set only once the flag
    // is really held, and the guard reads it by reference, so a second
    // pass that takes it late still releases it, and one cancelled
    // while waiting releases nothing of another's.
    bool aloneHeld = false;
    const struct Alone {
        DocExtractor* extractor;
        const bool& on;
        ~Alone()
        {
            if (on)
                extractor->releaseAlone();
        }
    } aloneTaken {this, aloneHeld};
    const auto read = [&](std::size_t limit, bool endAfter, Result& out) {
        std::string payload;
        extractproto::Status status = extractproto::Status::Failed;
        bool retry = false;
        if (!ask(opened->file.get(), opened->size, extractproto::kRequestMagic | extractproto::kMemberFlag, limit,
                limit + kMaxMetadata, endAfter, memberTime(opened->size, *member, extractproto::kMaxMemberBytes),
                opened->size, cancelled, status, payload, retry, memberTail(*member, 0, false))) {
            out.retry = retry;
            return false;
        }
        out.status = status;
        out.large = status == extractproto::Status::TooLarge;
        out.retry = retry;
        if (status == extractproto::Status::Ok) {
            auto text = doctext::deserialize(payload, limit);
            if (text)
                out.text = std::move(*text);
            else
                out.status = extractproto::Status::Failed;
        }
        return true;
    };
    if (m_alone > 0 && held >= m_alone) {
        if (!takeAlone(cancelled)) {
            result.retry = true;
            return result;
        }
        aloneHeld = true;
    }
    if (!read(kMaxText, aloneHeld, result))
        return result;
    if (result.status != extractproto::Status::Ok || !result.text.truncated || result.text.sheets.empty())
        return result;
    // A workbook member cut at kMaxText is read again at the workbook
    // limit: the reader takes the member and parses it afresh, each pass
    // with its own memberTime. Only an Ok answer that deserializes
    // replaces the first pass; a cancelled wait, a cancelled or failed
    // ask, or any other status keeps the first pass as it stands, with
    // retry false -- it was tried, and opening it again tries again.
    if (cancelled && cancelled()) {
        result.retry = false;
        return result;
    }
    if (!aloneHeld) {
        if (!takeAlone(cancelled)) {
            result.retry = false;
            return result;
        }
        aloneHeld = true;
    }
    Result more;
    more.large = result.large;
    if (!read(kMaxWorkbookText, true, more) || more.status != extractproto::Status::Ok) {
        result.retry = false;
        return result;
    }
    more.large = result.large;
    more.retry = false;
    return more;
}

bool DocExtractor::ask(HANDLE file, std::uint64_t fileSize, std::uint32_t magic, std::uint64_t argument,
    std::uint64_t maxPayload, bool endAfter, std::chrono::milliseconds time, std::uint64_t about,
    const std::function<bool()>& cancelled, extractproto::Status& status, std::string& payload, bool& retry,
    std::string after, bool* truncated)
{
    auto p = acquire(cancelled);
    if (!p) {
        retry = true;
        return false;
    }
    HANDLE remote = nullptr;
    if (!::DuplicateHandle(::GetCurrentProcess(), file, p->process.get(), &remote, FILE_GENERIC_READ, FALSE, 0)) {
        qWarning("WinShun: the document reader was not asked (handle duplication, error %lu)", ::GetLastError());
        release(std::move(p));
        retry = true;
        return false;
    }
    extractproto::Request request;
    request.magic = magic;
    request.codePage = m_codePage;
    request.file = reinterpret_cast<std::uintptr_t>(remote);
    request.fileSize = fileSize;
    request.maxText = argument;
    const Io io = p->converse(request, after, maxPayload, about, time, cancelled, status, payload, truncated);
    if (io != Io::Done) {
        p.reset(); // in the middle of something: ended, and replaced when needed
        release(nullptr);
        retry = io == Io::Cancelled;
        return false;
    }
    if (endAfter) {
        p.reset();
        release(nullptr);
    } else {
        release(std::move(p));
    }
    return true;
}

DocExtractor::PageReader::~PageReader() = default;

DocExtractor::Opened DocExtractor::openPages(
    std::wstring_view path, const std::vector<std::u16string>& words, const std::function<bool()>& cancelled)
{
    return openPagesImpl(path, nullptr, words, cancelled);
}

DocExtractor::Opened DocExtractor::openPagesMemberFile(std::wstring_view path, const MemberRef& member,
    const std::vector<std::u16string>& words, const std::function<bool()>& cancelled)
{
    return openPagesImpl(path, &member, words, cancelled);
}

DocExtractor::Opened DocExtractor::openPagesImpl(std::wstring_view path, const MemberRef* member,
    const std::vector<std::u16string>& words, const std::function<bool()>& cancelled)
{
    Opened result;
    if (member && !memberPathOk(*member))
        return result;
    const auto opened = openFor(path, FILE_FLAG_RANDOM_ACCESS);
    if (!opened)
        return result;
    auto p = acquire(cancelled);
    if (!p) {
        result.retry = true;
        return result;
    }
    release(nullptr); // the reader's from here on: another may be started for the next file
    HANDLE remote = nullptr;
    if (!::DuplicateHandle(::GetCurrentProcess(), opened->file.get(), p->process.get(), &remote, FILE_GENERIC_READ, FALSE, 0)) {
        result.retry = true;
        return result;
    }
    // Someone is looking at what it draws.
    ::SetPriorityClass(p->process.get(), NORMAL_PRIORITY_CLASS);
    std::u16string joined;
    for (const std::u16string& word : words) {
        if ((joined.size() + word.size() + 1) * 2 > extractproto::kMaxWords)
            break;
        joined += word;
        joined += u'\0';
    }
    extractproto::WordsHeader sent;
    sent.bytes = static_cast<std::uint32_t>(joined.size() * 2);
    // A member's tail and path first, then the words (Protocol.h).
    std::string after = member ? memberTail(*member, 0, false) : std::string();
    after.append(reinterpret_cast<const char*>(&sent), sizeof sent);
    after.append(reinterpret_cast<const char*>(joined.data()), sent.bytes);
    const std::uint64_t fileSize = opened->size;
    extractproto::Request request;
    request.magic = extractproto::kPagesMagic | (member ? extractproto::kMemberFlag : 0);
    // A member is named as the list named it, in this PC's code page for
    // an old zip's names; a file's pages do not read it.
    request.codePage = m_codePage;
    request.file = reinterpret_cast<std::uintptr_t>(remote);
    request.fileSize = fileSize;
    std::string payload;
    // A member's taking counts in its time, as the other member faces':
    // a small archive's large member is not given less than the file alone.
    // Anything but Ok ends the process with the return (it is not put
    // back): the reader drops the words of a member it could not take,
    // and this is the second lock on that door.
    const Io io = p->converse(request, after,
        std::uint64_t {extractproto::kMaxPages} * sizeof(extractproto::PageSize), fileSize,
        member ? timeFor(fileSize + extractproto::kMaxMemberBytes) : timeFor(fileSize), cancelled, result.status,
        payload, nullptr);
    if (io != Io::Done) {
        result.retry = io == Io::Cancelled;
        return result;
    }
    result.large = result.status == extractproto::Status::TooLarge;
    if (result.status != extractproto::Status::Ok)
        return result;
    std::vector<extractproto::PageSize> sizes(payload.size() / sizeof(extractproto::PageSize));
    std::memcpy(sizes.data(), payload.data(), sizes.size() * sizeof(extractproto::PageSize));
    // The process reads anyone's files: what it says is looked at before it is laid out.
    const auto usable = [](const extractproto::PageSize& s) {
        return s.width >= 1 && s.height >= 1 && s.width <= 200'000 && s.height <= 200'000; // false for a NaN too
    };
    if (sizes.empty() || !std::ranges::all_of(sizes, usable)) {
        result.status = extractproto::Status::Failed;
        return result;
    }
    result.reader.reset(new PageReader);
    result.reader->m_process = std::move(p);
    result.reader->m_fileSize = fileSize;
    result.reader->m_sizes = std::move(sizes);
    return result;
}

std::shared_ptr<const void> DocExtractor::PageReader::draw(
    const extractproto::PagePart& part, const std::function<bool()>& cancelled)
{
    const std::uint64_t bytes = std::uint64_t {part.partWidth} * part.partHeight * 4;
    if (!m_process || bytes == 0 || bytes > std::uint64_t {1} << 30)
        return nullptr;
    const win32::UniqueHandle section(::CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE,
        static_cast<DWORD>(bytes >> 32), static_cast<DWORD>(bytes), nullptr));
    if (!section.valid())
        return nullptr;
    const void* const pixels = ::MapViewOfFile(section.get(), FILE_MAP_READ, 0, 0, static_cast<SIZE_T>(bytes));
    if (!pixels)
        return nullptr;
    std::shared_ptr<const void> view(pixels, [](const void* p) { ::UnmapViewOfFile(p); });
    HANDLE remote = nullptr;
    if (!::DuplicateHandle(::GetCurrentProcess(), section.get(), m_process->process.get(), &remote, FILE_MAP_WRITE, FALSE, 0)) {
        m_process.reset(); // it is gone
        return nullptr;
    }
    extractproto::Request request;
    request.magic = extractproto::kDrawMagic;
    request.file = reinterpret_cast<std::uintptr_t>(remote);
    request.fileSize = bytes;
    extractproto::Status status = extractproto::Status::Failed;
    std::string payload;
    if (m_process->converse(request, {reinterpret_cast<const char*>(&part), sizeof part}, 0, m_fileSize, kPageTime, cancelled,
            status, payload, nullptr)
        != Io::Done) {
        m_process.reset();
        return nullptr;
    }
    return status == extractproto::Status::Ok ? view : nullptr;
}

std::optional<extractproto::Match> DocExtractor::PageReader::find(
    std::uint32_t from, std::chrono::milliseconds budget, const std::function<bool()>& cancelled)
{
    if (!m_process)
        return std::nullopt;
    extractproto::Request request;
    request.magic = extractproto::kFindMagic;
    request.codePage = static_cast<std::uint32_t>(budget.count());
    request.maxText = from;
    extractproto::Status status = extractproto::Status::Failed;
    extractproto::Match match;
    std::string payload;
    if (m_process->converse(request, {}, sizeof match, m_fileSize, kPageTime, cancelled, status, payload, nullptr)
        != Io::Done) {
        m_process.reset();
        return std::nullopt;
    }
    if (status != extractproto::Status::Ok || payload.size() != sizeof match)
        return std::nullopt;
    std::memcpy(&match, payload.data(), sizeof match);
    if (!(match.y >= 0 && match.y <= 1))
        match.y = 0;
    return match;
}

DocExtractor::Rendered DocExtractor::renderFile(
    std::wstring_view path, std::uint32_t largest, const std::function<bool()>& cancelled)
{
    return renderImpl(path, largest, nullptr, cancelled);
}

DocExtractor::Rendered DocExtractor::renderMemberFile(std::wstring_view path, const MemberChain& member,
    std::uint32_t largest, const std::function<bool()>& cancelled)
{
    return renderImpl(path, largest, &member, cancelled);
}

DocExtractor::Rendered DocExtractor::renderImpl(std::wstring_view path, std::uint32_t largest, const MemberChain* member,
    const std::function<bool()>& cancelled)
{
    Rendered result;
    if (member && !memberChainOk(*member)) {
        result.status = extractproto::Status::Broken; // the addressing itself is wrong: not asked
        return result;
    }
    const auto opened = openFor(path, FILE_FLAG_RANDOM_ACCESS);
    if (!opened)
        return result;
    largest = std::min(largest, kLargestPicture);
    std::string payload;
    extractproto::Status status = extractproto::Status::Failed;
    // The process is ended after it: a page of drawings can leave it with
    // hundreds of megabytes, and previews come one at a time.
    if (!ask(opened->file.get(), opened->size,
            extractproto::kRenderMagic | (member ? extractproto::kMemberFlag : 0), largest,
            sizeof(extractproto::PictureHeader) + std::uint64_t {kLargestPicture} * kLargestPicture * 4, true,
            member ? memberTime(opened->size, *member, extractproto::kMaxMemberBytes) : timeFor(opened->size),
            opened->size, cancelled, status, payload, result.retry,
            member ? memberTail(*member, 0, false) : std::string()))
        return result;
    result.status = status;
    result.large = status == extractproto::Status::TooLarge;
    if (status != extractproto::Status::Ok)
        return result;
    result.status = extractproto::Status::Failed;
    if (payload.size() < sizeof result.size)
        return result;
    std::memcpy(&result.size, payload.data(), sizeof result.size);
    const std::uint64_t bytes = std::uint64_t {result.size.width} * result.size.height * 4;
    if (result.size.width == 0 || result.size.height == 0 || result.size.width > largest || result.size.height > largest
        || payload.size() != sizeof result.size + bytes)
        return result;
    payload.erase(0, sizeof result.size);
    result.bgra = std::move(payload);
    result.status = extractproto::Status::Ok;
    return result;
}

DocExtractor::SvgRendered DocExtractor::renderSvg(std::wstring_view path, const std::function<bool()>& cancelled)
{
    SvgRendered result;
    const win32::UniqueHandle file(::CreateFileW(win32::longPath(path).c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_RANDOM_ACCESS, nullptr));
    FILE_BASIC_INFO basic {};
    LARGE_INTEGER size {};
    if (!file.valid() || !::GetFileInformationByHandleEx(file.get(), FileBasicInfo, &basic, sizeof basic)
        || !::GetFileSizeEx(file.get(), &size))
        return result;
    constexpr DWORD kNotHere = FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_RECALL_ON_OPEN
        | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS;
    if ((basic.FileAttributes & kNotHere) || size.QuadPart <= 0)
        return result;
    if (static_cast<std::uint64_t>(size.QuadPart) > extractproto::kSvgMaxBytes) {
        result.large = true;
        result.header.reason = extractproto::SvgReason::TooLarge;
        return result;
    }
    std::string payload;
    extractproto::Status status = extractproto::Status::Failed;
    // The process is ended after it: it has Qt and a drawing's caches in
    // it by then, and previews come one at a time (as renderFile).
    if (!ask(file.get(), static_cast<std::uint64_t>(size.QuadPart), extractproto::kSvgMagic, kLargestPicture,
            sizeof(extractproto::SvgHeader) + std::uint64_t {kLargestPicture} * kLargestPicture * 4, true,
            timeFor(static_cast<std::uint64_t>(size.QuadPart)), static_cast<std::uint64_t>(size.QuadPart), cancelled,
            status, payload, result.retry))
        return result;
    result.status = status;
    // The process reads anyone's files: what it says is looked at before
    // it is laid out. The header always travels; pixels only with Ok.
    if (payload.size() < sizeof result.header) {
        qWarning("WinShun: the svg answer was refused (status %d, %llu bytes, no header)", static_cast<int>(status),
            static_cast<unsigned long long>(payload.size()));
        result.status = extractproto::Status::Failed;
        return result;
    }
    std::memcpy(&result.header, payload.data(), sizeof result.header);
    const auto& header = result.header;
    const std::uint32_t knownFlags = extractproto::kSvgExternalStripped | extractproto::kSvgEmbeddedImageDropped
        | extractproto::kSvgNoIntrinsicSize | extractproto::kSvgAnimated | extractproto::kSvgExtremeAspect;
    if ((header.flags & ~knownFlags) != 0 || header.reason > extractproto::SvgReason::NoRenderer
        || header.logicalKind > extractproto::SvgLogicalKind::Percent) {
        qWarning("WinShun: the svg answer was refused (status %d, flags 0x%x, reason %d, kind %d)",
            static_cast<int>(status), header.flags, static_cast<int>(header.reason),
            static_cast<int>(header.logicalKind));
        result.status = extractproto::Status::Failed;
        return result;
    }
    // A logical size outside its bounds (a NaN among them) is no size at
    // all in the summary, not a reason to drop the picture.
    const auto usable = [](float v) { return v >= 0 && v <= 1'000'000; };
    if (!usable(header.logicalWidth) || !usable(header.logicalHeight)) {
        result.header.logicalWidth = 0;
        result.header.logicalHeight = 0;
        result.header.logicalKind = extractproto::SvgLogicalKind::None;
    }
    if (status != extractproto::Status::Ok) {
        if (payload.size() != sizeof result.header) {
            qWarning("WinShun: the svg answer was refused (status %d, reason %d, %llu bytes beside the header)",
                static_cast<int>(status), static_cast<int>(header.reason),
                static_cast<unsigned long long>(payload.size()));
            result.status = extractproto::Status::Failed;
        }
        return result;
    }
    const std::uint64_t bytes = std::uint64_t {header.width} * header.height * 4;
    if (header.width == 0 || header.height == 0 || header.width > kLargestPicture || header.height > kLargestPicture
        || payload.size() != sizeof result.header + bytes) {
        qWarning("WinShun: the svg answer was refused (header %ux%u, %llu bytes)", header.width, header.height,
            static_cast<unsigned long long>(payload.size()));
        result.status = extractproto::Status::Failed;
        return result;
    }
    payload.erase(0, sizeof result.header);
    result.bgra = std::move(payload);
    return result;
}

DocExtractor::Listed DocExtractor::listArchive(
    std::wstring_view path, std::chrono::milliseconds budget, const std::function<bool()>& cancelled)
{
    return listImpl(path, nullptr, budget, cancelled);
}

DocExtractor::Listed DocExtractor::listArchiveMember(std::wstring_view path, const MemberRef& member,
    std::chrono::milliseconds budget, const std::function<bool()>& cancelled)
{
    return listImpl(path, &member, budget, cancelled);
}

DocExtractor::Listed DocExtractor::listImpl(std::wstring_view path, const MemberRef* member,
    std::chrono::milliseconds budget, const std::function<bool()>& cancelled)
{
    Listed result;
    if (member && !memberPathOk(*member)) {
        result.status = extractproto::Status::Broken; // the addressing itself is wrong: not asked
        return result;
    }
    const auto opened = openFor(path, FILE_FLAG_RANDOM_ACCESS);
    if (!opened)
        return result;
    std::string payload;
    extractproto::Status status = extractproto::Status::Failed;
    // The process stays for the next one: a list is made of small strings.
    // A member archive's taking counts in its time, as a member face's
    // does, and the budget is the listing's own once it is taken.
    if (!ask(opened->file.get(), opened->size,
            extractproto::kListMagic | (member ? extractproto::kMemberFlag : 0),
            static_cast<std::uint64_t>(std::max<std::int64_t>(budget.count(), 0)), archiveproto::kMaxPayload, false,
            member ? timeFor(opened->size + extractproto::kMaxMemberBytes) : timeFor(opened->size), opened->size,
            cancelled, status, payload, result.retry, member ? memberTail(*member, 0, false) : std::string()))
        return result;
    result.status = status;
    result.large = status == extractproto::Status::TooLarge;
    if (status != extractproto::Status::Ok)
        return result;
    if (auto list = archiveproto::parse(payload))
        result.list = std::move(*list);
    else
        result.status = extractproto::Status::Failed;
    return result;
}

DocExtractor::Member DocExtractor::readArchiveMember(std::wstring_view path, const std::string& member,
    std::uint32_t index, std::uint64_t limit, bool partial, const std::function<bool()>& cancelled)
{
    MemberChain chain;
    chain.refs[0] = {member, index};
    return readArchiveMember(path, chain, limit, partial, cancelled);
}

DocExtractor::Member DocExtractor::readArchiveMember(std::wstring_view path, const MemberChain& member,
    std::uint64_t limit, bool partial, const std::function<bool()>& cancelled)
{
    Member result;
    if (!memberChainOk(member) || (partial && limit == 0)) {
        result.status = extractproto::Status::Broken; // the addressing itself is wrong: not asked
        return result;
    }
    const auto opened = openFor(path, FILE_FLAG_RANDOM_ACCESS);
    if (!opened)
        return result;
    const std::uint64_t taken = limit == 0 ? extractproto::kMaxMemberBytes
                                            : std::min(limit, extractproto::kMaxMemberBytes);
    std::string payload;
    extractproto::Status status = extractproto::Status::Failed;
    // The process stays for the next one: a member is read into one string.
    // No more than the limit is taken back, whatever it answers.
    if (!ask(opened->file.get(), opened->size, extractproto::kMemberMagic, 0, taken, false,
            memberTime(opened->size, member, taken), opened->size, cancelled, status, payload, result.retry,
            memberTail(member, taken, partial), &result.truncated))
        return result;
    result.status = status;
    if (status == extractproto::Status::Ok)
        result.bytes = std::move(payload);
    return result;
}

DocExtractor::TableResult DocExtractor::extractTableFile(
    std::wstring_view path, std::int64_t maxBytes, const std::function<bool()>& cancelled)
{
    return tableImpl(path, maxBytes, nullptr, cancelled);
}

DocExtractor::TableResult DocExtractor::extractTableMemberFile(
    std::wstring_view path, const MemberChain& member, const std::function<bool()>& cancelled)
{
    return tableImpl(path, 0, &member, cancelled);
}

DocExtractor::TableResult DocExtractor::tableImpl(std::wstring_view path, std::int64_t maxBytes,
    const MemberChain* member, const std::function<bool()>& cancelled)
{
    TableResult result;
    if (member && !memberChainOk(*member)) {
        result.status = extractproto::Status::Broken; // the addressing itself is wrong: not asked
        return result;
    }
    const auto opened = openFor(path, member ? FILE_FLAG_RANDOM_ACCESS : FILE_FLAG_SEQUENTIAL_SCAN);
    if (!opened)
        return result;
    if (!member && static_cast<std::int64_t>(opened->size) > maxBytes) {
        result.large = true;
        return result;
    }
    lowIo(opened->file.get());
    const std::uint64_t basis = member
        ? extractproto::kMaxMemberBytes + (member->count == 2 ? extractproto::kMaxMemberBytes : 0)
        : opened->size;
    const bool alone = m_alone > 0 && basis >= m_alone;
    if (alone && !takeAlone(cancelled)) {
        result.retry = true;
        return result;
    }
    const struct Alone {
        DocExtractor* extractor;
        bool on;
        ~Alone()
        {
            if (on)
                extractor->releaseAlone();
        }
    } aloneTaken {this, alone};
    std::string payload;
    extractproto::Status status = extractproto::Status::Failed;
    if (!ask(opened->file.get(), opened->size,
            extractproto::kTableMagic | (member ? extractproto::kMemberFlag : 0), tableproto::kMaxTextBytes,
            tableproto::kMaxPayload, alone,
            member ? memberTime(opened->size, *member, extractproto::kMaxMemberBytes) : timeFor(opened->size),
            opened->size,
            cancelled, status, payload, result.retry, member ? memberTail(*member, 0, false) : std::string()))
        return result;
    result.status = status;
    result.large = status == extractproto::Status::TooLarge;
    if (status == extractproto::Status::Ok) {
        if (auto wb = tableproto::parse(payload))
            result.workbook = std::move(*wb);
        else
            result.status = extractproto::Status::Failed;
    }
    return result;
}

DocExtractor::MailResult DocExtractor::mailFile(
    std::wstring_view path, std::int64_t maxBytes, const std::function<bool()>& cancelled)
{
    return mailImpl(path, maxBytes, nullptr, cancelled);
}

DocExtractor::MailResult DocExtractor::mailMemberFile(
    std::wstring_view path, const MemberChain& member, const std::function<bool()>& cancelled)
{
    return mailImpl(path, 0, &member, cancelled);
}

DocExtractor::MailResult DocExtractor::mailImpl(std::wstring_view path, std::int64_t maxBytes, const MemberChain* member,
    const std::function<bool()>& cancelled)
{
    MailResult result;
    if (member && !memberChainOk(*member)) {
        result.status = extractproto::Status::Broken; // the addressing itself is wrong: not asked
        return result;
    }
    const auto opened = openFor(path, member ? FILE_FLAG_RANDOM_ACCESS : FILE_FLAG_SEQUENTIAL_SCAN);
    if (!opened)
        return result;
    if (!member && static_cast<std::int64_t>(opened->size) > maxBytes) {
        result.large = true;
        return result;
    }
    std::string payload;
    extractproto::Status status = extractproto::Status::Failed;
    // The process stays for the next one: a mail is read into bounded strings.
    if (!ask(opened->file.get(), opened->size, extractproto::kMailMagic | (member ? extractproto::kMemberFlag : 0), 0,
            mailproto::kMaxPayload, false,
            member ? memberTime(opened->size, *member, extractproto::kMaxMemberBytes) : timeFor(opened->size),
            opened->size,
            cancelled, status, payload, result.retry, member ? memberTail(*member, 0, false) : std::string()))
        return result;
    result.status = status;
    result.large = status == extractproto::Status::TooLarge;
    if (status == extractproto::Status::Ok) {
        if (auto mail = mailproto::parse(payload))
            result.mail = std::move(*mail);
        else
            result.status = extractproto::Status::Failed;
    }
    return result;
}

DocExtractor::FontResult DocExtractor::fontFile(
    std::wstring_view path, std::int64_t maxBytes, std::uint32_t faceIndex, const std::function<bool()>& cancelled)
{
    return fontImpl(path, maxBytes, faceIndex, nullptr, cancelled);
}

DocExtractor::FontResult DocExtractor::fontMemberFile(std::wstring_view path, const MemberChain& member,
    std::uint32_t faceIndex, const std::function<bool()>& cancelled)
{
    return fontImpl(path, 0, faceIndex, &member, cancelled);
}

DocExtractor::FontResult DocExtractor::fontImpl(std::wstring_view path, std::int64_t maxBytes,
    std::uint32_t faceIndex, const MemberChain* member, const std::function<bool()>& cancelled)
{
    FontResult result;
    if (member && !memberChainOk(*member)) {
        result.status = extractproto::Status::Broken; // the addressing itself is wrong: not asked
        return result;
    }
    const auto opened = openFor(path, FILE_FLAG_RANDOM_ACCESS);
    if (!opened)
        return result;
    if (!member && static_cast<std::int64_t>(opened->size) > maxBytes) {
        result.large = true;
        return result;
    }
    std::string payload;
    extractproto::Status status = extractproto::Status::Failed;
    // The process is ended after it: DirectWrite keeps the font's tables and
    // caches, and previews come one at a time (as renderFile).
    if (!ask(opened->file.get(), opened->size, extractproto::kFontMagic | (member ? extractproto::kMemberFlag : 0),
            faceIndex, fontproto::kMaxPayload, true,
            member ? memberTime(opened->size, *member, extractproto::kFontMemberBytes) : timeFor(opened->size),
            opened->size,
            cancelled, status, payload, result.retry, member ? memberTail(*member, 0, false) : std::string()))
        return result;
    result.status = status;
    result.large = status == extractproto::Status::TooLarge;
    if (status == extractproto::Status::Ok) {
        if (auto specimen = fontproto::parse(payload))
            result.specimen = std::move(*specimen);
        else
            result.status = extractproto::Status::Failed;
    }
    return result;
}

DocExtractor::StructResult DocExtractor::structFile(
    std::wstring_view path, std::int64_t maxBytes, const std::function<bool()>& cancelled)
{
    return structImpl(path, maxBytes, nullptr, cancelled);
}

DocExtractor::StructResult DocExtractor::structMemberFile(
    std::wstring_view path, const MemberChain& member, const std::function<bool()>& cancelled)
{
    return structImpl(path, 0, &member, cancelled);
}

DocExtractor::StructResult DocExtractor::structImpl(std::wstring_view path, std::int64_t maxBytes,
    const MemberChain* member, const std::function<bool()>& cancelled)
{
    StructResult result;
    if (member && !memberChainOk(*member)) {
        result.status = extractproto::Status::Broken; // the addressing itself is wrong: not asked
        return result;
    }
    const auto opened = openFor(path, member ? FILE_FLAG_RANDOM_ACCESS : FILE_FLAG_SEQUENTIAL_SCAN);
    if (!opened)
        return result;
    if (!member && static_cast<std::int64_t>(opened->size) > maxBytes) {
        result.large = true;
        return result;
    }
    std::string payload;
    extractproto::Status status = extractproto::Status::Failed;
    // The process is ended after it: a structured document can hold
    // 16 MiB of text, and previews come one at a time (as fontFile).
    if (!ask(opened->file.get(), opened->size,
            extractproto::kStructMagic | (member ? extractproto::kMemberFlag : 0), 0, structproto::kMaxPayload, true,
            member ? memberTime(opened->size, *member, extractproto::kMaxMemberBytes) : timeFor(opened->size),
            opened->size,
            cancelled, status, payload, result.retry, member ? memberTail(*member, 0, false) : std::string()))
        return result;
    result.status = status;
    result.large = status == extractproto::Status::TooLarge;
    if (status == extractproto::Status::Ok) {
        if (auto document = structproto::parse(payload))
            result.document = std::move(*document);
        else
            result.status = extractproto::Status::Failed;
    }
    return result;
}

DocExtractor::RowsResult DocExtractor::rowsFile(
    std::wstring_view path, rowsproto::Kind kind, const std::function<bool()>& cancelled)
{
    return rowsImpl(path, kind, nullptr, cancelled);
}

DocExtractor::RowsResult DocExtractor::rowsMemberFile(std::wstring_view path, const MemberChain& member,
    rowsproto::Kind kind, const std::function<bool()>& cancelled)
{
    return rowsImpl(path, kind, &member, cancelled);
}

DocExtractor::RowsResult DocExtractor::rowsImpl(std::wstring_view path, rowsproto::Kind kind,
    const MemberChain* member, const std::function<bool()>& cancelled)
{
    RowsResult result;
    if (member && !memberChainOk(*member)) {
        result.status = extractproto::Status::Broken; // the addressing itself is wrong: not asked
        return result;
    }
    const auto opened = openFor(path, member ? FILE_FLAG_RANDOM_ACCESS : FILE_FLAG_SEQUENTIAL_SCAN);
    if (!opened)
        return result;
    std::string payload;
    extractproto::Status status = extractproto::Status::Failed;
    // Only the head is read there, so the size a file is told (and the time
    // it is given, which grows with it) is capped just past the head: one
    // byte over still says the file goes on. A member's head is taken the
    // same way, partial past the sentinel byte, and the archive's size is
    // what it is told; its time counts the taking too.
    const std::uint64_t head = static_cast<std::uint64_t>(rowsproto::kInputBytes) + 1;
    const std::uint64_t told = member ? opened->size : std::min(opened->size, head);
    if (!ask(opened->file.get(), told, extractproto::kRowsMagic | (member ? extractproto::kMemberFlag : 0),
            static_cast<std::uint64_t>(kind), rowsproto::kMaxPayload, false,
            member ? memberTime(opened->size, *member, head) : timeFor(told), member ? opened->size : told,
            cancelled, status,
            payload, result.retry, member ? memberTail(*member, head, true) : std::string(),
            member ? &result.truncated : nullptr))
        return result;
    result.status = status;
    if (status == extractproto::Status::Ok) {
        if (auto rows = rowsproto::parse(payload))
            result.rows = std::move(*rows);
        else
            result.status = extractproto::Status::Failed;
    }
    return result;
}

DocExtractor::Result DocExtractor::extract(HANDLE file, std::uint64_t size, const std::function<bool()>& cancelled)
{
    struct Alone {
        DocExtractor* extractor;
        bool on = false;
        ~Alone()
        {
            if (on)
                extractor->releaseAlone();
        }
    } alone {this};
    const auto read = [&](std::size_t limit, bool large) {
        Result result;
        // Wait before acquiring a process. End it after a large read so its
        // private memory isn't kept for the next file (179 MB after a
        // 46 MB PDF); a fresh one is quick: a small document read in a
        // process of its own took 29 ms at the median.
        if (large) {
            if ((cancelled && cancelled()) || (!alone.on && !takeAlone(cancelled))) {
                result.retry = true;
                return result;
            }
            alone.on = true;
        }
        std::string payload;
        if (!ask(file, size, extractproto::kRequestMagic, limit, limit + kMaxMetadata, large, timeFor(size), size,
                cancelled, result.status, payload, result.retry))
            return result;
        if (result.status == extractproto::Status::Ok) {
            if (auto text = doctext::deserialize(payload, limit))
                result.text = std::move(*text);
            else
                result.status = extractproto::Status::Failed;
        }
        return result;
    };

    Result first = read(kMaxText, m_alone > 0 && size >= m_alone);
    if (!first.text.truncated || first.text.sheets.empty())
        return first;

    // The file may be tiny on disk. Only a truncated workbook needs a
    // second pass, even for handle-only requests (e.g. a network share).
    // Keep the marked prefix if the larger read runs out of time or memory.
    Result more = read(kMaxWorkbookText, true);
    if (more.retry || more.status == extractproto::Status::Ok)
        return more;
    return first;
}

} // namespace ws
