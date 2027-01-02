#pragma once

#include "ArchiveProtocol.h"
#include "DocText.h"
#include "FontProtocol.h"
#include "MailProtocol.h"
#include "Protocol.h"
#include "RowsProtocol.h"
#include "StructProtocol.h"
#include "TableProtocol.h"
#include "Win32Util.h"

#include <windows.h>

#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

namespace ws {

// Reads the text of documents (Word, Excel, PowerPoint, PDF) in
// WinShunExtract.exe, never in WinShun itself: WinShun runs as administrator,
// and document parsers are big programs fed untrusted files. The extractor
// processes run with a restricted token (no administrator rights, no
// privileges) at low integrity, each in a job that caps its memory, lets it
// start no process, keeps it off the clipboard and other programs' windows,
// and ends it with WinShun. They open no files: each request carries a
// read-only handle to one. A process reads one file at a time; up to
// `maxProcesses` run at once, and those left idle end after a while.
//
// A file the extractor crashes on, or takes too long with, comes back as
// Failed (and the process is replaced); one that could not be tried (no
// extractor could be started, or `cancelled` said stop) as `retry`.
class DocExtractor {
    struct Process;

public:
    enum class Priority { Background, Normal };
    // `alone`: documents of at least this many bytes are read one at a time
    // (0: no such limit), and the process that read one ends after it: a
    // large PDF can take hundreds of megabytes while it is read, and its
    // process keeps much of that afterwards (wsbench --document-memory).
    DocExtractor(int maxProcesses, Priority priority, std::uint64_t alone = 0);
    ~DocExtractor();
    DocExtractor(const DocExtractor&) = delete;
    DocExtractor& operator=(const DocExtractor&) = delete;

    // UTF-8 bytes, independent of the original file size (ContentSizeLimits).
    // A workbook can repeat a single shared string in millions of cells.
    static constexpr std::size_t kMaxText = 16u << 20;
    static constexpr std::size_t kMaxWorkbookText = 64u << 20;

    // One member of an archive, as listArchive named it: its path and its
    // index in the list. The *MemberFile faces below read that member in
    // the reader's process (taken into memory there, never unpacked to a
    // file here) on the same face the file itself would take; `path` in
    // those calls is the archive's. A member past the face's cap
    // (extractproto::kMaxMemberBytes, a font's kFontMemberBytes) comes
    // back TooLarge with `large` set, as a file past maxBytes does; the
    // archive's own size is no cap on it. The alone limit, when there is
    // one, is judged by the cap, for the member and its answer are what
    // the reader holds, not the archive.
    struct MemberRef {
        std::string path;
        std::uint32_t index = 0;
    };
    // A member, or a member of an archive that is itself a member: one
    // ref, or two (the inner archive's, then its member's). The inner
    // archive is taken whole in the reader's process (at most
    // kMaxMemberBytes) and the member read from it there, under the
    // face's own cap; nothing is unpacked here. No deeper: a count that
    // is neither, or a path that is empty or past the reader's limit at
    // either level, is Broken and no request is sent -- the addressing
    // itself is what is wrong, at one level as at two. The pages face
    // and the listing of an inner archive take a single ref only: a PDF
    // in an archive in an archive is not opened, and no third level is
    // listed.
    struct MemberChain {
        std::array<MemberRef, 2> refs;
        int count = 1;
    };

    struct Result {
        extractproto::Status status = extractproto::Status::Failed;
        doctext::DocText text; // when Ok
        bool retry = false; // not tried: ask again later
        bool large = false; // not read: more than extractFile's maxBytes (a search counts those)
    };
    // The text of an open file (read access). Waits for a free extractor
    // unless `cancelled` says stop.
    Result extract(HANDLE file, std::uint64_t size, const std::function<bool()>& cancelled);
    // ... of a file by its path, if it has no more than `maxBytes`. A cloud
    // file that is not on this computer is not downloaded: it comes back
    // Failed, as does one that cannot be opened.
    Result extractFile(std::wstring_view path, std::int64_t maxBytes, const std::function<bool()>& cancelled);
    // ... of a member of the archive at `path` (MemberRef above).
    Result extractMemberFile(std::wstring_view path, const MemberChain& member, const std::function<bool()>& cancelled);
    // A file as a picture, for the preview (GitHub #297): a PDF's first
    // page (so an Illustrator .ai) or a Photoshop file's flattened picture,
    // at most `largest` pixels on its longer side (extract::render). As
    // extractFile for what cannot be opened or is not on this computer.
    struct Rendered {
        extractproto::Status status = extractproto::Status::Failed;
        extractproto::PictureHeader size;
        std::string bgra; // size.width * size.height * 4, opaque, top row first
        bool retry = false;
        bool large = false; // a member past its cap (renderMemberFile)
    };
    static constexpr std::uint32_t kLargestPicture = 4096;
    Rendered renderFile(std::wstring_view path, std::uint32_t largest, const std::function<bool()>& cancelled);
    Rendered renderMemberFile(std::wstring_view path, const MemberChain& member, std::uint32_t largest,
        const std::function<bool()>& cancelled);
    // An .svg drawn as a picture, for the preview: rasterised by QtSvg in
    // WinShunExtract.exe after every reference outside itself is stripped
    // and verified away (extract/Svg.h), never parsed here. The pixels are
    // premultiplied BGRA -- a drawing's transparent parts stay transparent,
    // unlike renderFile's opaque pictures -- and the header comes back
    // drawn or not, saying why not. Over extractproto::kSvgMaxBytes the
    // file is not sent at all (`large`). As renderFile otherwise.
    struct SvgRendered {
        extractproto::Status status = extractproto::Status::Failed;
        extractproto::SvgHeader header;
        std::string bgra; // header.width * header.height * 4, premultiplied, top row first (Ok only)
        bool retry = false;
        bool large = false;
    };
    SvgRendered renderSvg(std::wstring_view path, const std::function<bool()>& cancelled);
    // What is inside an archive (zip, 7z, rar, tar.gz...), for the preview
    // (GitHub #739): what the reader lists of it in `budget` at the most
    // (a .tar.gz is read from its start, so a large one comes back cut: its
    // list says so). Status: Ok, the list; Encrypted, its names are behind a
    // password; Unsupported, not an archive it reads; Broken, damaged from
    // its start; Failed, it could not be read. As extractFile for what cannot
    // be opened or is not on this computer.
    struct Listed {
        extractproto::Status status = extractproto::Status::Failed;
        archiveproto::List list; // when Ok
        bool retry = false;
        bool large = false; // a member archive past the cap (listArchiveMember)
    };
    Listed listArchive(std::wstring_view path, std::chrono::milliseconds budget, const std::function<bool()>& cancelled);
    // ... of an archive that is a member of the archive at `path`: taken
    // whole there (at most kMaxMemberBytes; past it TooLarge, `large`
    // set) and listed from its bytes. As listArchive otherwise.
    Listed listArchiveMember(std::wstring_view path, const MemberRef& member, std::chrono::milliseconds budget,
        const std::function<bool()>& cancelled);
    // One member of an archive as it unpacks (a file in it, for the preview),
    // named as listArchive gave it: its path and its index in the list, at
    // most `limit` bytes of it (0: extractproto::kMaxMemberBytes; more is
    // clamped to that). Status: Ok, the bytes; Encrypted, it needs a
    // password; TooLarge, more than the limit; Broken, gone, damaged or too
    // slow. With `partial` (a limit over 0) the head up to the limit is Ok
    // instead, `truncated` saying the member went on past it. As extractFile
    // for an archive that cannot be opened.
    struct Member {
        extractproto::Status status = extractproto::Status::Failed;
        std::string bytes; // when Ok
        bool retry = false;
        bool truncated = false; // a partial head was cut at the limit
    };
    Member readArchiveMember(std::wstring_view path, const std::string& member, std::uint32_t index,
        std::uint64_t limit, bool partial, const std::function<bool()>& cancelled);
    // ... of a member named by a chain (MemberChain above): the partial
    // head, when there is one, is the last member's.
    Member readArchiveMember(std::wstring_view path, const MemberChain& member, std::uint64_t limit, bool partial,
        const std::function<bool()>& cancelled);
    // A PDF open in a process of its own while its pages are looked at (the
    // preview, GitHub #813), until this is gone. Used by one thread at a time.
    // `words` are marked on the pages.
    class PageReader {
    public:
        ~PageReader(); // ends the process, and so lets go of the file
        PageReader(const PageReader&) = delete;
        PageReader& operator=(const PageReader&) = delete;
        const std::vector<extractproto::PageSize>& sizes() const { return m_sizes; }
        // False once a page crashed it, took too long, or was cancelled: open another.
        bool alive() const { return m_process != nullptr; }
        // Part of a page: part.partWidth * part.partHeight * 4 bytes (BGRA,
        // opaque, top row first), drawn where they are read from. Null: that
        // page cannot be drawn (or see alive()).
        std::shared_ptr<const void> draw(const extractproto::PagePart& part, const std::function<bool()>& cancelled);
        // The first of the words from page `from` on, looked for `budget` long at the most.
        std::optional<extractproto::Match> find(
            std::uint32_t from, std::chrono::milliseconds budget, const std::function<bool()>& cancelled);

    private:
        friend class DocExtractor;
        PageReader() = default;
        std::unique_ptr<Process> m_process;
        std::uint64_t m_fileSize = 0;
        std::vector<extractproto::PageSize> m_sizes;
    };
    struct Opened {
        extractproto::Status status = extractproto::Status::Failed;
        std::unique_ptr<PageReader> reader; // when Ok
        bool retry = false;
        bool large = false; // a member past its cap (openPagesMemberFile)
    };
    // As extractFile for what cannot be opened or is not on this computer.
    Opened openPages(std::wstring_view path, const std::vector<std::u16string>& words, const std::function<bool()>& cancelled);
    // ... of a member of the archive at `path` (MemberRef above): the
    // member is taken into the reader's process and kept there while its
    // pages are looked at, the archive itself let go once it is taken, so
    // the archive may be changed or deleted meanwhile and only a reopen
    // (PageReader gone, this asked again) touches it. A member past
    // extractproto::kMaxMemberBytes is TooLarge with `large` set, as the
    // other member faces are; a PDF file itself has no such cap.
    Opened openPagesMemberFile(std::wstring_view path, const MemberRef& member,
        const std::vector<std::u16string>& words, const std::function<bool()>& cancelled);

    // Structured cells of a spreadsheet (.xlsx, .xls, .et, HTML/XML .xls),
    // preserving column indices and formatted dates for the content pane's
    // table preview. Runs in WinShunExtract.exe, never in WinShun.
    struct TableResult {
        extractproto::Status status = extractproto::Status::Failed;
        tableproto::Workbook workbook; // when Ok
        bool retry = false;
        bool large = false;
    };
    TableResult extractTableFile(std::wstring_view path, std::int64_t maxBytes, const std::function<bool()>& cancelled);
    TableResult extractTableMemberFile(std::wstring_view path, const MemberChain& member,
        const std::function<bool()>& cancelled);
    // A mail's headers, plain-text body and attachment list (.eml), parsed
    // in WinShunExtract.exe (extract::parseMail), never in WinShun. As
    // extractFile for what cannot be opened or is not on this computer;
    // `large`: more than maxBytes, not read.
    struct MailResult {
        extractproto::Status status = extractproto::Status::Failed;
        mailproto::Mail mail; // when Ok
        bool retry = false;
        bool large = false;
    };
    MailResult mailFile(std::wstring_view path, std::int64_t maxBytes, const std::function<bool()>& cancelled);
    MailResult mailMemberFile(std::wstring_view path, const MemberChain& member, const std::function<bool()>& cancelled);
    // A font face's specimen picture and metadata (.ttf/.otf/.ttc/.woff;
    // faceIndex picks the face of a collection), drawn in
    // WinShunExtract.exe (extract::renderFont): WinShun never loads the
    // font. WOFF2 answers Unsupported. As mailFile otherwise.
    struct FontResult {
        extractproto::Status status = extractproto::Status::Failed;
        fontproto::Specimen specimen; // when Ok
        bool retry = false;
        bool large = false;
    };
    FontResult fontFile(std::wstring_view path, std::int64_t maxBytes, std::uint32_t faceIndex,
        const std::function<bool()>& cancelled);
    FontResult fontMemberFile(std::wstring_view path, const MemberChain& member, std::uint32_t faceIndex,
        const std::function<bool()>& cancelled);
    // A document's structure for its structured preview (an .epub's
    // chapters, a Word document's headings, a presentation's slides, an
    // Outlook mail's body), read in WinShunExtract.exe
    // (extract::extractStruct), never in WinShun. Unsupported: no
    // structured reader for its kind yet, and its text is shown instead.
    // As mailFile otherwise.
    struct StructResult {
        extractproto::Status status = extractproto::Status::Failed;
        structproto::Document document; // when Ok
        bool retry = false;
        bool large = false;
    };
    StructResult structFile(std::wstring_view path, std::int64_t maxBytes, const std::function<bool()>& cancelled);
    StructResult structMemberFile(std::wstring_view path, const MemberChain& member,
        const std::function<bool()>& cancelled);
    // A text file's rows for its tree or timeline preview (a
    // .json/.jsonc/.yaml/.yml tree, a subtitle's timed entries), read
    // in WinShunExtract.exe (extract::extractRows), never in WinShun:
    // the untrusted text is parsed there, the rows come back. Only the
    // first 1 MiB is read, so there is no size cap; Unsupported: not
    // read as rows, and its text is shown instead.
    struct RowsResult {
        extractproto::Status status = extractproto::Status::Failed;
        rowsproto::Rows rows; // when Ok (lowConfidence: no rows, the text face)
        bool retry = false;
        bool truncated = false; // a member's head was cut past the sentinel byte (rowsMemberFile)
    };
    RowsResult rowsFile(std::wstring_view path, rowsproto::Kind kind, const std::function<bool()>& cancelled);
    RowsResult rowsMemberFile(std::wstring_view path, const MemberChain& member, rowsproto::Kind kind,
        const std::function<bool()>& cancelled);
    void closeIdle(); // ends the extractor processes not reading now

    static std::wstring programPath(); // WinShunExtract.exe, next to this program

private:
    std::unique_ptr<Process> start();
    // One request and its answer. False: no answer (`retry`: not tried, or
    // cancelled); the process that was asked is ended then, and after an
    // answer too with `endAfter`. `fileSize` is what the reader is told the
    // handle holds (a rows file's head, an archive's whole size); `time`
    // its deadline and `about` the bytes the log blames, the caller's to
    // say (a member's taking counts in its time, not in the archive's
    // size). `after`: sent right after the request (a member's tail).
    // `truncated`: where a partial head's cut is said; an answer that
    // claims one nobody asked to hear of is refused.
    bool ask(HANDLE file, std::uint64_t fileSize, std::uint32_t magic, std::uint64_t argument, std::uint64_t maxPayload,
        bool endAfter, std::chrono::milliseconds time, std::uint64_t about, const std::function<bool()>& cancelled,
        extractproto::Status& status, std::string& payload, bool& retry, std::string after = {},
        bool* truncated = nullptr);
    // Each face, of a file (member null, maxBytes its cap) or of a member.
    Result extractImpl(std::wstring_view path, std::int64_t maxBytes, const MemberChain* member,
        const std::function<bool()>& cancelled);
    Rendered renderImpl(std::wstring_view path, std::uint32_t largest, const MemberChain* member,
        const std::function<bool()>& cancelled);
    TableResult tableImpl(std::wstring_view path, std::int64_t maxBytes, const MemberChain* member,
        const std::function<bool()>& cancelled);
    MailResult mailImpl(std::wstring_view path, std::int64_t maxBytes, const MemberChain* member,
        const std::function<bool()>& cancelled);
    FontResult fontImpl(std::wstring_view path, std::int64_t maxBytes, std::uint32_t faceIndex, const MemberChain* member,
        const std::function<bool()>& cancelled);
    StructResult structImpl(std::wstring_view path, std::int64_t maxBytes, const MemberChain* member,
        const std::function<bool()>& cancelled);
    RowsResult rowsImpl(std::wstring_view path, rowsproto::Kind kind, const MemberChain* member,
        const std::function<bool()>& cancelled);
    Listed listImpl(std::wstring_view path, const MemberRef* member, std::chrono::milliseconds budget,
        const std::function<bool()>& cancelled);
    Opened openPagesImpl(std::wstring_view path, const MemberRef* member,
        const std::vector<std::u16string>& words, const std::function<bool()>& cancelled);
    std::unique_ptr<Process> acquire(const std::function<bool()>& cancelled);
    void release(std::unique_ptr<Process> process); // null: it was ended
    void reap(std::stop_token stop);
    bool takeAlone(const std::function<bool()>& cancelled); // false: cancelled first
    void releaseAlone();

    const int m_max;
    const Priority m_priority;
    const unsigned m_codePage;
    const std::uint64_t m_alone;
    bool m_aloneBusy = false; // a document of m_alone bytes or more is being read
    std::mutex m_mutex;
    std::condition_variable_any m_cv;
    std::vector<std::unique_ptr<Process>> m_idle;
    int m_running = 0; // processes, idle or reading
    std::chrono::steady_clock::time_point m_retryStartAt {}; // after starting one failed
    std::jthread m_reaper; // last: ends idle processes
};

} // namespace ws
