#pragma once

// How the app talks to WinShunExtract.exe, the process that reads documents
// (see DocExtractor in src/core). Over a pipe: once started, the extractor
// says it is Ready; then one request at a time, the app sends a Request with
// a read-only handle to the file already duplicated into the extractor, and
// the extractor answers with a ResponseHeader followed by `payloadBytes` of
// doctext::serialize() output. A request with kRenderMagic asks for the file
// as a picture instead (Render.h, the preview of .ai and .psd): `maxText` is
// then the most pixels on its longer side, and the payload a PictureHeader
// followed by width * height * 4 bytes (BGRA, opaque, top row first). A request
// with kListMagic asks for the members of an archive (the preview of a zip, 7z,
// rar...): `maxText` is then the time it may take, in milliseconds, and the
// payload an ArchiveProtocol.h list; the status says what became of it (Ok:
// listed, though perhaps not all; Encrypted: its names need a password;
// Unsupported: not an archive it reads; Broken: damaged from its start). A
// request with kPagesMagic opens a PDF to look at its pages
// (PdfPages.h, the preview of a .pdf): the Request is followed by a WordsHeader
// and that many bytes of UTF-16, the words to mark on them, each ended by a
// zero. Ok: the payload is a PageSize for each page, and the PDF stays open in
// this process, for requests with kDrawMagic and kFindMagic, until the next
// kPagesMagic or the end. With kMemberFlag on kPagesMagic the file is an
// archive and a MemberTail and the member's path come first, before the
// WordsHeader: the member (a .pdf, or an .azw4 whose PDF is located in it as
// a file's is) is taken into memory here and its bytes stay with the open
// PDF, the archive's handle closed once they are taken, so the archive may
// be changed or deleted while its pages are looked at. kDrawMagic and
// kFindMagic never carry the flag: they are about the PDF kept open, not
// about where it came from. With kMemberFlag on kListMagic the file is an
// archive and the member named by the tail is itself an archive, listed
// from the bytes taken into memory here (an archive inside an archive,
// one level in: a member of that inner archive is reached by a second
// tail, below, and no deeper). kDrawMagic draws part of a page: `file` is then a
// section (memory the two processes share, writable) of `fileSize` bytes that
// takes the pixels, so that megabytes a page go through no pipe, and a
// PagePart follows; no payload. kFindMagic looks for the words from page
// `maxText` on, for `codePage` milliseconds at the most: the payload is a
// Match. Qt-free.
// A request with kMemberMagic asks for one member of an archive, its bytes as
// they unpack (the preview of a file inside it): the Request is followed by a
// MemberTail and that many bytes of the member's path as the list gave it.
// Ok: the payload is its bytes, at most kMaxMemberBytes; Encrypted: it needs
// a password; TooLarge: it is larger than the tail's limit; Broken: not
// there any more, damaged, or it took too long. The same tail, with
// kMemberFlag set on the magic, turns the table, mail, font, structure,
// rows, render, pages and document-text requests into ones about a member: the
// file is then the archive, the member is taken into memory in this process
// (at most the tail's limit, clamped here to that face's cap) and the face
// reads it from there, as it would the file itself. With kMemberPartial
// (the member's own bytes and rows only) the head up to the limit is taken
// and kResponseTruncated in the answer's reserved[0] says there was more. A request with
// kTableMagic asks for a spreadsheet's sparse cells in their real
// columns (TableProtocol.h, for the content pane's table preview): `maxText` is
// the text-byte cap. A request with kMailMagic asks for a mail's headers, body
// and attachment list (MailProtocol.h, the preview of an .eml); one with
// kFontMagic for a font face's specimen picture and metadata
// (FontProtocol.h, the preview of a .ttf/.otf/.ttc/.woff; `maxText` is the
// face to draw, WOFF2 answers Unsupported). A request with kStructMagic asks for a document's structure
// (StructProtocol.h, the structured preview of an .epub, a Word document
// or presentation in either Office form, RTF, or an Outlook mail; a kind
// with no structured reader answers Unsupported and its text is shown
// instead). A request with kRowsMagic asks for a text file's rows
// (RowsProtocol.h, the tree preview of a .json/.jsonc/.yaml/.yml and
// the timeline preview of a subtitle): `maxText` is then the
// rowsproto::Kind, and only the first 1 MiB of the file is read.
// A request with kSvgMagic asks for an .svg drawn as a picture (Svg.h,
// the preview of an .svg): `maxText` is then the most pixels on its
// longer side, and the payload is always an SvgHeader, followed by
// width * height * 4 bytes of premultiplied BGRA (top row first) when
// the status is Ok and by nothing otherwise, so the reason a drawing
// could not be made travels with the answer. Qt-free.

#include <cstdint>

namespace ws::extractproto {

inline constexpr std::uint32_t kRequestMagic = 0x51525857; // "WXRQ"
inline constexpr std::uint32_t kResponseMagic = 0x53525857; // "WXRS"
inline constexpr std::uint32_t kReadyMagic = 0x59525857; // "WXRY"
inline constexpr std::uint32_t kRenderMagic = 0x50525857; // "WXRP": a Request for a picture
inline constexpr std::uint32_t kListMagic = 0x534C5857; // "WXLS": a Request for the members of an archive
inline constexpr std::uint32_t kPagesMagic = 0x47505857; // "WXPG": a Request that opens a PDF for its pages
inline constexpr std::uint32_t kDrawMagic = 0x52445857; // "WXDR": a Request for part of a page of it
inline constexpr std::uint32_t kFindMagic = 0x44465857; // "WXFD": a Request for the first of the words in it
inline constexpr std::uint32_t kMaxPages = 100'000; // the rest of a PDF with more is not shown
inline constexpr std::uint32_t kMaxWords = 64 * 1024; // bytes
inline constexpr std::uint32_t kTableMagic = 0x42545857; // "WXTB": a Request for structured spreadsheet cells
inline constexpr std::uint32_t kMailMagic = 0x4C4D5857; // "WXML": a Request for a mail's headers, body and attachments
inline constexpr std::uint32_t kFontMagic = 0x54465857; // "WXFT": a Request for a font's specimen
inline constexpr std::uint32_t kStructMagic = 0x54535857; // "WXST": a Request for a document's structure
inline constexpr std::uint32_t kRowsMagic = 0x57525857; // "WXRW": a Request for a text file's rows
inline constexpr std::uint32_t kMemberMagic = 0x424D5857; // "WXMB": a Request for one member of an archive
inline constexpr std::uint32_t kMaxMemberPath = 64 * 1024; // bytes of UTF-8
inline constexpr std::uint64_t kMaxMemberBytes = std::uint64_t {64} << 20;
inline constexpr std::uint64_t kFontMemberBytes = std::uint64_t {32} << 20; // a font member's cap, as a font file's
inline constexpr std::uint32_t kMemberFlag = 0x8000'0000; // on a magic: a MemberTail follows, the file is an archive
inline constexpr std::uint32_t kMemberPartial = 1; // MemberTail.flags: take the head up to the limit, not TooLarge
inline constexpr std::uint32_t kMemberNested = 2; // MemberTail.flags, first tail only: a second tail follows (above)
static_assert((kMemberPartial & kMemberNested) == 0);
inline constexpr std::uint32_t kResponseTruncated = 1; // ResponseHeader.reserved[0]: a partial head was cut
inline constexpr std::uint32_t kSvgMagic = 0x47565357; // "WSVG": a Request for an .svg as a picture
inline constexpr std::uint64_t kSvgMaxBytes = 8ull << 20; // a larger .svg is not drawn (its source is shown)

struct MemberTail {
    std::uint32_t pathBytes = 0; // of the path that follows, at most kMaxMemberPath
    std::uint32_t index = 0; // its place in the archive's list (the path tells apart same names with it)
    std::uint32_t flags = 0; // kMemberPartial, kMemberNested
    std::uint32_t reserved = 0; // must be 0
    std::uint64_t limit = 0; // most member bytes taken; 0: the face's cap (partial: must be over 0)
};

enum class Status : std::uint8_t {
    Ok, // text found
    NoText, // read, nothing to find (a scanned PDF, an empty sheet)
    Encrypted, // needs a password
    Unsupported, // not a format it reads (Word 95, a private WPS format)
    Broken, // not what its type says, or damaged
    Failed, // (the app's verdict) the extractor crashed, ran out of time or memory
    Wal, // a SQLite database in WAL mode: its main file alone may be stale
    TooLarge, // a member past its face's cap (a file's own size is checked before asking)
};

struct Ready {
    std::uint32_t magic = kReadyMagic;
    std::uint32_t flags = 0; // kPdf
    static constexpr std::uint32_t kPdf = 1; // PDFium loaded
};

struct Request {
    std::uint32_t magic = kRequestMagic;
    std::uint32_t codePage = 0; // of legacy text with no code page of its own (GBK on Chinese Windows)
    std::uint64_t file = 0; // HANDLE, valid in the extractor
    std::uint64_t fileSize = 0;
    std::uint64_t maxText = 0; // bytes of UTF-8
};

struct ResponseHeader {
    std::uint32_t magic = kResponseMagic;
    Status status = Status::Broken;
    std::uint8_t reserved[3] = {};
    std::uint64_t payloadBytes = 0;
};

struct PictureHeader {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t fullWidth = 0; // the page in points, or the picture as stored
    std::uint32_t fullHeight = 0;
};

// Why an .svg was not drawn, or None when it was (Svg.h). The app says
// it in the preview's summary rather than guessing from the status.
enum class SvgReason : std::uint8_t {
    None,
    TooLarge, // over kSvgMaxBytes
    NotSvg, // the root element is not <svg>, or QtSvg cannot read it
    ExternalRefused, // an outside reference could not be stripped safely: not drawn
    EntityRefused, // an entity definition or a DOCTYPE internal subset: not drawn
    Empty, // drawn, but nothing to see (no pixel with any alpha)
    UnsupportedEncoding, // not UTF-8, nor UTF-16 with a BOM, or the declaration says otherwise
    Broken, // damaged (bad UTF-16, a NUL, no closing declaration)
    NoRenderer, // the offscreen platform plugin is not beside the extractor
};

// Where an .svg's logical size in its SvgHeader came from.
enum class SvgLogicalKind : std::uint8_t {
    None, // no size it states (shown as 无尺寸)
    ViewBox, // its viewBox
    WidthHeight, // its width/height, in CSS pixels
    Percent, // only percentages: no size of its own
};

inline constexpr std::uint32_t kSvgExternalStripped = 1; // an outside reference was taken out before drawing
inline constexpr std::uint32_t kSvgEmbeddedImageDropped = 2; // a data: picture over the caps was taken out
inline constexpr std::uint32_t kSvgNoIntrinsicSize = 4; // no logical size: drawn on a square canvas
inline constexpr std::uint32_t kSvgAnimated = 8; // it animates: a still frame is drawn
inline constexpr std::uint32_t kSvgExtremeAspect = 16; // so wide or tall that the short side is a sliver

struct SvgHeader {
    std::uint32_t width = 0; // the picture's pixels (0 unless Ok)
    std::uint32_t height = 0;
    float logicalWidth = 0; // the size the file states, for the summary (not the pixels)
    float logicalHeight = 0;
    std::uint32_t flags = 0; // kSvg… above
    SvgReason reason = SvgReason::Broken;
    SvgLogicalKind logicalKind = SvgLogicalKind::None;
    std::uint8_t reserved[2] = {};
};

struct WordsHeader {
    std::uint32_t bytes = 0; // that follow, at most kMaxWords
};

struct PageSize { // points, as the page is turned
    float width = 0;
    float height = 0;
};

// Part of page `page` (from 0) drawn width × height pixels as a whole.
struct PagePart {
    std::uint32_t page = 0;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t left = 0;
    std::uint32_t top = 0;
    std::uint32_t partWidth = 0;
    std::uint32_t partHeight = 0;
};

struct Match {
    std::uint32_t page = 0; // found: the page it is on; else the page to go on from
    std::uint32_t found = 0;
    float y = 0; // how far down that page, 0..1
};

static_assert(sizeof(PageSize) == 8);
static_assert(sizeof(PagePart) == 28);
static_assert(sizeof(Match) == 12);
static_assert(sizeof(PictureHeader) == 16);
static_assert(sizeof(SvgHeader) == 24);
static_assert(sizeof(Ready) == 8);
static_assert(sizeof(Request) == 32);
static_assert(sizeof(ResponseHeader) == 16);
static_assert(sizeof(MemberTail) == 24);

} // namespace ws::extractproto
