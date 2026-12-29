// WinShunExtract.exe: reads the text out of documents for WinShun's content
// index and content search. WinShun runs as administrator (it reads the
// MFT); document parsers are large and the documents untrusted, so they run
// here instead: started by WinShun (DocExtractor) with a restricted token at
// low integrity, in a job that caps its memory and lets it start nothing.
// It opens no files itself: each request comes with a handle to the file.
//
//   WinShunExtract.exe --pipe <handle>
//
// Requests and answers go over the pipe (Protocol.h), one at a time, until
// WinShun closes it. Besides text and pictures it lists what is inside an
// archive (ArchiveList.h), for the preview, and draws the pages of a PDF
// it keeps open (PdfPages.h).
//
//   WinShunExtract.exe --thumbnails <handle>
//
// Makes thumbnails by the handlers of the files' types instead (Thumbnails.h,
// ThumbnailProtocol.h), started by WinShun outside the sandbox.

#include "ArchiveList.h"
#include "DocText.h"
#include "Extract.h"
#include "Font.h"
#include "Formats.h"
#include "Mail.h"
#include "PdfPages.h"
#include "Protocol.h"
#include "Render.h"
#include "Svg.h"
#include "Thumbnails.h"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cwchar>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace {

bool readExact(HANDLE pipe, void* buffer, std::size_t n)
{
    auto* p = static_cast<char*>(buffer);
    while (n > 0) {
        DWORD got = 0;
        if (!::ReadFile(pipe, p, static_cast<DWORD>(std::min<std::size_t>(n, 1u << 20)), &got, nullptr) || got == 0)
            return false;
        p += got;
        n -= got;
    }
    return true;
}

bool writeExact(HANDLE pipe, const void* buffer, std::size_t n)
{
    const auto* p = static_cast<const char*>(buffer);
    while (n > 0) {
        DWORD put = 0;
        if (!::WriteFile(pipe, p, static_cast<DWORD>(std::min<std::size_t>(n, 1u << 20)), &put, nullptr) || put == 0)
            return false;
        p += put;
        n -= put;
    }
    return true;
}

// The PDF whose pages are looked at (kPagesMagic), and what it is read from:
// a file, by its handle, or an archive member's bytes, taken into memory
// and kept here for as long as its pages are looked at (the archive's
// handle is already closed then, and is not this one's to close again).
// A print-replica book's (.azw4) PDF is read where it lies in the
// container (an OffsetSource over the file, or over the member's bytes)
// or from the bytes spliced out of its records (a MemorySource over
// pdfBytes); a plain PDF is the container itself. Member order is the
// lifetime: pages first to go, then the sources it reads through, then
// the bytes behind those, then the file.
struct OpenPdf {
    OpenPdf(HANDLE handle, std::uint64_t size)
        : file(handle)
        , fileSource(handle, size)
    {
    }
    // A member's bytes, moved in: the source over them is made only once
    // they are here, for a move leaves any view of where they were behind.
    explicit OpenPdf(std::string bytes)
        : file(nullptr)
        , fileSource(nullptr, 0)
        , memberBytes(std::move(bytes))
        , memberSource(std::make_unique<ws::extract::MemorySource>(memberBytes))
    {
    }
    ~OpenPdf()
    {
        pages.reset();
        source.reset();
        memberSource.reset();
        if (file)
            ::CloseHandle(file);
    }
    // The file, or the member's bytes: what a plain PDF is, and what an
    // .azw4's PDF is located in.
    ws::extract::Source& container() { return memberSource ? *memberSource : fileSource; }
    ws::extract::Source& pdfSource() { return source ? *source : container(); }
    HANDLE file; // null: a member, whose archive's handle is closed already
    ws::extract::HandleSource fileSource;
    std::string memberBytes; // a member's bytes, kept while its pages are looked at
    std::string pdfBytes; // an .azw4 PDF spliced out of its records
    std::unique_ptr<ws::extract::Source> memberSource; // over memberBytes; null: a file
    std::unique_ptr<ws::extract::Source> source; // over container() or pdfBytes; null: the container itself
    std::unique_ptr<ws::extract::PdfPages> pages;
};

// Part of a page into the section sent with the request.
ws::extractproto::Status drawPart(OpenPdf* pdf, const ws::extractproto::PagePart& part, HANDLE section, std::uint64_t bytes)
{
    using ws::extractproto::Status;
    const std::uint64_t needed = std::uint64_t {part.partWidth} * part.partHeight * 4;
    if (!pdf || needed == 0 || needed > bytes)
        return Status::Unsupported;
    void* const pixels = ::MapViewOfFile(section, FILE_MAP_WRITE, 0, 0, static_cast<SIZE_T>(needed));
    if (!pixels)
        return Status::Unsupported;
    const bool drawn = pdf->pages->draw(part, static_cast<unsigned char*>(pixels));
    ::UnmapViewOfFile(pixels);
    return drawn ? Status::Ok : Status::Broken;
}

} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR commandLine, int)
{
    // A crash ends the process quietly: WinShun sees the pipe break.
    ::SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);

    // Thumbnails by the handlers of their types (Thumbnails.h), with the
    // user's rights as WinShun has them, outside the sandbox: they keep what
    // they make in the user's thumbnail cache.
    if (const wchar_t* thumbnails = std::wcsstr(commandLine, L"--thumbnails "))
        return ws::thumbnails::serve(reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(std::wcstoull(thumbnails + 13, nullptr, 16))));

    const wchar_t* arg = std::wcsstr(commandLine, L"--pipe ");
    if (!arg)
        return 2;
    const auto pipe = reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(std::wcstoull(arg + 7, nullptr, 16)));

    ws::extractproto::Ready ready;
    if (ws::extract::loadPdfium())
        ready.flags |= ws::extractproto::Ready::kPdf;
    if (!writeExact(pipe, &ready, sizeof ready))
        return 0;

    std::unique_ptr<OpenPdf> pdf;
    for (;;) {
        ws::extractproto::Request request;
        if (!readExact(pipe, &request, sizeof request))
            return 0; // WinShun closed the pipe
        // A member request (Protocol.h): kMemberFlag on a face's magic, or
        // kMemberMagic for the member's bytes themselves. The tail follows
        // the request; the member is taken into memory here and the face
        // reads it from there, the archive's handle closed before parsing.
        const bool flagged = (request.magic & ws::extractproto::kMemberFlag) != 0;
        const std::uint32_t magic = request.magic & ~ws::extractproto::kMemberFlag;
        const bool memberFace = magic == ws::extractproto::kRequestMagic || magic == ws::extractproto::kRenderMagic
            || magic == ws::extractproto::kTableMagic || magic == ws::extractproto::kMailMagic
            || magic == ws::extractproto::kFontMagic || magic == ws::extractproto::kStructMagic
            || magic == ws::extractproto::kRowsMagic || magic == ws::extractproto::kPagesMagic
            || magic == ws::extractproto::kListMagic;
        if ((magic != ws::extractproto::kRequestMagic && magic != ws::extractproto::kRenderMagic
                && magic != ws::extractproto::kListMagic && magic != ws::extractproto::kPagesMagic
                && magic != ws::extractproto::kDrawMagic && magic != ws::extractproto::kFindMagic
                && magic != ws::extractproto::kTableMagic && magic != ws::extractproto::kMailMagic
                && magic != ws::extractproto::kFontMagic && magic != ws::extractproto::kStructMagic
                && magic != ws::extractproto::kRowsMagic && magic != ws::extractproto::kMemberMagic
                && magic != ws::extractproto::kSvgMagic)
            || (flagged && !memberFace))
            return 3;
        const auto file = reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(request.file));
        const auto answer = [pipe](ws::extractproto::Status status, const void* payload, std::size_t bytes,
                                bool truncated = false) {
            ws::extractproto::ResponseHeader header;
            header.status = status;
            header.reserved[0] = truncated ? ws::extractproto::kResponseTruncated : 0;
            header.payloadBytes = bytes;
            return writeExact(pipe, &header, sizeof header) && writeExact(pipe, payload, bytes);
        };
        const bool member = flagged || magic == ws::extractproto::kMemberMagic;
        std::string memberBytes; // a member's bytes, alive until its answer is written
        std::string outerBytes; // a nested member's archive, alive until the member is taken from it
        bool truncated = false; // a partial head was cut at the limit
        ws::extract::HandleSource handleSource(file, request.fileSize);
        std::optional<ws::extract::MemorySource> memorySource;
        if (member) {
            // One tail, or two for a member of an archive inside the
            // archive (kMemberNested, Protocol.h): the tails and their
            // paths are all read before anything is taken, so a refusal
            // below is still at a request boundary.
            struct Tail {
                ws::extractproto::MemberTail tail;
                std::string path;
            };
            std::vector<Tail> tails;
            bool nested = false;
            for (;;) {
                Tail one;
                if (!readExact(pipe, &one.tail, sizeof one.tail)) {
                    ::CloseHandle(file);
                    return 0; // WinShun closed the pipe
                }
                const bool partial = (one.tail.flags & ws::extractproto::kMemberPartial) != 0;
                const bool partialFace = magic == ws::extractproto::kMemberMagic
                    || magic == ws::extractproto::kRowsMagic;
                const bool first = tails.empty();
                nested = first && (one.tail.flags & ws::extractproto::kMemberNested) != 0;
                // What this program speaks, and no more: a path there is
                // some of and not too much, no reserved word, no flag it
                // does not know; a head only of the faces that take one
                // and only at the last level, with a limit to cut at;
                // nested only on the first tail, only for a one-shot
                // face or the bytes themselves (not pages, not list),
                // the inner archive taken whole at its cap, so its
                // tail asks for no limit of its own. The second tail
                // carrying nested would be a third level: refused here,
                // whatever the app meant.
                if (one.tail.pathBytes == 0 || one.tail.pathBytes > ws::extractproto::kMaxMemberPath
                    || one.tail.reserved != 0
                    || (one.tail.flags & ~(ws::extractproto::kMemberPartial | ws::extractproto::kMemberNested)) != 0
                    || (partial && (!partialFace || one.tail.limit == 0 || nested))
                    || (!first && (one.tail.flags & ws::extractproto::kMemberNested) != 0)
                    || (nested && (magic == ws::extractproto::kPagesMagic || magic == ws::extractproto::kListMagic
                                       || one.tail.limit != 0))) {
                    ::CloseHandle(file);
                    return 3; // not a tail this program speaks
                }
                one.path.assign(one.tail.pathBytes, '\0');
                if (!readExact(pipe, one.path.data(), one.path.size())) {
                    ::CloseHandle(file);
                    return 0;
                }
                tails.push_back(std::move(one));
                if (!nested || tails.size() == 2)
                    break;
            }
            const Tail& last = tails.back();
            const bool partial = (last.tail.flags & ws::extractproto::kMemberPartial) != 0;
            // The face's cap, clamped here whatever the app asked for: a
            // font member as a font file, rows their head and its sentinel
            // byte, every other face the member cap. It is the last
            // level's cap: an inner archive is taken whole at the member
            // cap first, or a large inner archive's small font or rows
            // head would be refused for the archive's size, and a head
            // cut out of the archive's bytes instead of the member's.
            const std::uint64_t cap = magic == ws::extractproto::kFontMagic ? ws::extractproto::kFontMemberBytes
                : magic == ws::extractproto::kRowsMagic
                ? static_cast<std::uint64_t>(ws::rowsproto::kInputBytes) + 1
                : ws::extractproto::kMaxMemberBytes;
            const std::uint64_t limit = last.tail.limit == 0 ? cap : std::min(last.tail.limit, cap);
            ws::extractproto::Status status;
            if (tails.size() == 2) {
                bool outerTruncated = false; // never: taken whole or not at all
                status = ws::extract::readMemberBytes(file, request.codePage, tails[0].path, tails[0].tail.index,
                    ws::extractproto::kMaxMemberBytes, false, outerBytes, outerTruncated);
                ::CloseHandle(file); // parsing is in memory from here
                if (status == ws::extractproto::Status::Ok)
                    status = ws::extract::readMemberBytes(std::string_view(outerBytes), request.codePage, last.path,
                        last.tail.index, limit, partial, memberBytes, truncated);
            } else {
                status = ws::extract::readMemberBytes(
                    file, request.codePage, last.path, last.tail.index, limit, partial, memberBytes, truncated);
                ::CloseHandle(file); // parsing is in memory from here
            }
            if (status != ws::extractproto::Status::Ok) {
                if (magic == ws::extractproto::kPagesMagic) {
                    // The words are already on their way behind the tail:
                    // read and drop them, and let no PDF kept open stand
                    // for this one, so the pipe is at a request again
                    // whatever the app does with the answer.
                    pdf.reset();
                    ws::extractproto::WordsHeader sent;
                    if (!readExact(pipe, &sent, sizeof sent) || sent.bytes > ws::extractproto::kMaxWords
                        || sent.bytes % 2 != 0)
                        return 3;
                    std::u16string dropped(sent.bytes / 2, u'\0');
                    if (sent.bytes > 0 && !readExact(pipe, dropped.data(), sent.bytes))
                        return 0;
                }
                if (!answer(status, nullptr, 0))
                    return 0;
                continue;
            }
            if (magic == ws::extractproto::kMemberMagic) { // the bytes themselves are the payload
                if (!answer(status, memberBytes.data(), memberBytes.size(), truncated))
                    return 0;
                continue;
            }
            // A member's pages keep the bytes themselves (OpenPdf), and a
            // member archive is listed from them: a view of them here
            // would be left behind by the move, and is not what list reads.
            if (magic != ws::extractproto::kPagesMagic && magic != ws::extractproto::kListMagic)
                memorySource.emplace(memberBytes);
        }
        ws::extract::Source& source = memorySource ? static_cast<ws::extract::Source&>(*memorySource) : handleSource;
        if (magic == ws::extractproto::kPagesMagic) { // a PDF opened for its pages
            pdf.reset();
            ws::extractproto::WordsHeader sent;
            if (!readExact(pipe, &sent, sizeof sent) || sent.bytes > ws::extractproto::kMaxWords || sent.bytes % 2 != 0)
                return 3;
            std::u16string text(sent.bytes / 2, u'\0');
            if (sent.bytes > 0 && !readExact(pipe, text.data(), sent.bytes))
                return 0;
            std::vector<std::u16string> words;
            for (std::size_t at = 0; at < text.size();) {
                const std::size_t end = std::min(text.find(u'\0', at), text.size());
                words.push_back(text.substr(at, end - at));
                at = end + 1;
            }
            // A member's bytes move into the PDF kept open, and are
            // read from there; a file is read by its handle, as ever.
            auto opened = member ? std::make_unique<OpenPdf>(std::move(memberBytes))
                                 : std::make_unique<OpenPdf>(file, request.fileSize);
            ws::extractproto::Status status = ws::extractproto::Status::Broken;
            // A Mobipocket container (.azw4) holds its PDF in its
            // records: locate it first, and open that; anything else
            // is the PDF itself. The sniff is by the bytes, as ever --
            // a member's own, not the archive's size or its closed handle.
            bool mobi = false;
            if (opened->container().size() >= 68) {
                char head[68] {};
                mobi = opened->container().readExact(0, head, sizeof head)
                    && std::string_view(head + 60, 8) == "BOOKMOBI";
            }
            if (mobi) {
                ws::extract::Azw4Pdf located;
                status = ws::extract::locateAzw4Pdf(opened->container(), located);
                if (status == ws::extractproto::Status::Ok) {
                    if (!located.bytes.empty()) {
                        opened->pdfBytes = std::move(located.bytes);
                        opened->source = std::make_unique<ws::extract::MemorySource>(opened->pdfBytes);
                    } else {
                        opened->source = std::make_unique<ws::extract::OffsetSource>(
                            opened->container(), located.offset, located.length);
                    }
                    opened->pages = ws::extract::PdfPages::open(opened->pdfSource(), std::move(words), status);
                }
            } else {
                opened->pages = ws::extract::PdfPages::open(opened->container(), std::move(words), status);
            }
            if (!opened->pages) {
                if (!answer(status, nullptr, 0))
                    return 0;
                continue;
            }
            pdf = std::move(opened);
            const auto& sizes = pdf->pages->sizes();
            if (!answer(status, sizes.data(), sizes.size() * sizeof sizes[0]))
                return 0;
            continue;
        }
        if (magic == ws::extractproto::kDrawMagic) { // part of a page of it
            ws::extractproto::PagePart part;
            if (!readExact(pipe, &part, sizeof part))
                return 0;
            const ws::extractproto::Status status = drawPart(pdf.get(), part, file, request.fileSize);
            if (!member)
                ::CloseHandle(file);
            if (!answer(status, nullptr, 0))
                return 0;
            continue;
        }
        if (magic == ws::extractproto::kFindMagic) { // where the words begin in it
            if (!pdf)
                return 3;
            const ws::extractproto::Match match
                = pdf->pages->find(static_cast<std::uint32_t>(std::min<std::uint64_t>(request.maxText, ws::extractproto::kMaxPages)),
                    std::chrono::milliseconds(request.codePage));
            if (!answer(ws::extractproto::Status::Ok, &match, sizeof match))
                return 0;
            continue;
        }
        if (magic == ws::extractproto::kTableMagic) { // structured spreadsheet cells
            ws::extract::Options options;
            options.maxText = static_cast<std::size_t>(std::min<std::uint64_t>(request.maxText, ws::tableproto::kMaxTextBytes));
            options.codePage = request.codePage;
            ws::tableproto::Workbook workbook;
            const ws::extractproto::Status status = ws::extract::extractTable(source, options, workbook);
            if (!member)
                ::CloseHandle(file);
            const std::string payload = status == ws::extractproto::Status::Ok
                ? ws::tableproto::serialize(workbook)
                : std::string();
            if (!answer(status, payload.data(), payload.size(), truncated))
                return 0;
            continue;
        }
        if (magic == ws::extractproto::kMailMagic) { // a mail's headers, body and attachments
            ws::mailproto::Mail mail;
            const ws::extractproto::Status status = ws::extract::parseMail(source, request.codePage, mail);
            if (!member)
                ::CloseHandle(file);
            const std::string payload = status == ws::extractproto::Status::Ok ? ws::mailproto::serialize(mail) : std::string();
            if (!answer(status, payload.data(), payload.size(), truncated))
                return 0;
            continue;
        }
        if (magic == ws::extractproto::kFontMagic) { // a font's specimen
            ws::fontproto::Specimen specimen;
            const ws::extractproto::Status status = ws::extract::renderFont(
                source, static_cast<std::uint32_t>(request.maxText), specimen);
            if (!member)
                ::CloseHandle(file);
            const std::string payload
                = status == ws::extractproto::Status::Ok ? ws::fontproto::serialize(specimen) : std::string();
            if (!answer(status, payload.data(), payload.size(), truncated))
                return 0;
            continue;
        }
        if (magic == ws::extractproto::kStructMagic) { // a document's structure
            ws::structproto::Document document;
            const ws::extractproto::Status status = ws::extract::extractStruct(source, request.codePage, document);
            if (!member)
                ::CloseHandle(file);
            const std::string payload
                = status == ws::extractproto::Status::Ok ? ws::structproto::serialize(document) : std::string();
            if (!answer(status, payload.data(), payload.size(), truncated))
                return 0;
            continue;
        }
        if (magic == ws::extractproto::kRowsMagic) { // a text file's rows (tree / subtitle timeline)
            ws::rowsproto::Rows rows;
            const auto kind = static_cast<ws::rowsproto::Kind>(
                std::min<std::uint64_t>(request.maxText, static_cast<std::uint64_t>(ws::rowsproto::Kind::Lrc)));
            const ws::extractproto::Status status = ws::extract::extractRows(source, kind, request.codePage, rows);
            if (!member)
                ::CloseHandle(file);
            const std::string payload
                = status == ws::extractproto::Status::Ok ? ws::rowsproto::serialize(rows) : std::string();
            if (!answer(status, payload.data(), payload.size(), truncated))
                return 0;
            continue;
        }
        if (magic == ws::extractproto::kListMagic) { // what is in the archive
            // A member archive is listed from its bytes, taken above and
            // the outer archive's handle already closed; the answer
            // claims no cut head (none was asked for).
            std::string payload;
            const ws::extractproto::Status status = member
                ? ws::extract::listArchive(std::string_view(memberBytes), request.codePage, request.maxText, payload)
                : ws::extract::listArchive(file, request.codePage, request.maxText, payload);
            if (!member)
                ::CloseHandle(file);
            if (!answer(status, payload.data(), payload.size()))
                return 0;
            continue;
        }
        if (magic == ws::extractproto::kRenderMagic) { // the file as a picture
            ws::extract::Picture picture;
            const ws::extractproto::Status status
                = ws::extract::render(source, static_cast<std::uint32_t>(std::min<std::uint64_t>(request.maxText, 8192)), picture);
            if (!member)
                ::CloseHandle(file);
            const ws::extractproto::PictureHeader size {picture.width, picture.height, picture.fullWidth, picture.fullHeight};
            const bool ok = status == ws::extractproto::Status::Ok;
            ws::extractproto::ResponseHeader header;
            header.status = status;
            header.reserved[0] = truncated ? ws::extractproto::kResponseTruncated : 0;
            header.payloadBytes = ok ? sizeof size + picture.bgra.size() : 0;
            if (!writeExact(pipe, &header, sizeof header)
                || (ok && (!writeExact(pipe, &size, sizeof size) || !writeExact(pipe, picture.bgra.data(), picture.bgra.size()))))
                return 0;
            continue;
        }
        if (magic == ws::extractproto::kSvgMagic) { // an .svg as a picture
            ws::extract::SvgPicture picture;
            const ws::extractproto::Status status
                = ws::extract::renderSvg(source, static_cast<std::uint32_t>(std::min<std::uint64_t>(request.maxText, 4096)), picture);
            if (!member)
                ::CloseHandle(file);
            // The header always goes back, drawn or not: it says why.
            const bool ok = status == ws::extractproto::Status::Ok;
            ws::extractproto::ResponseHeader header;
            header.status = status;
            header.payloadBytes = sizeof picture.header + (ok ? picture.bgra.size() : 0);
            if (!writeExact(pipe, &header, sizeof header) || !writeExact(pipe, &picture.header, sizeof picture.header)
                || (ok && !writeExact(pipe, picture.bgra.data(), picture.bgra.size())))
                return 0;
            continue;
        }
        ws::extract::Options options;
        options.maxText = static_cast<std::size_t>(std::min<std::uint64_t>(request.maxText, 256u << 20));
        options.codePage = request.codePage;
        ws::doctext::DocText text;
        const ws::extractproto::Status status = ws::extract::extract(source, options, text);
        if (!member)
            ::CloseHandle(file);

        const std::string payload = status == ws::extractproto::Status::Ok ? ws::doctext::serialize(text) : std::string();
        ws::extractproto::ResponseHeader header;
        header.status = status;
        header.reserved[0] = truncated ? ws::extractproto::kResponseTruncated : 0;
        header.payloadBytes = payload.size();
        if (!writeExact(pipe, &header, sizeof header) || !writeExact(pipe, payload.data(), payload.size()))
            return 0;
    }
}
