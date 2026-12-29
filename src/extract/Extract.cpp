#include "Extract.h"

#include "Cfb.h"
#include "ExcelDate.h"
#include "Formats.h"
#include "Sqlite.h"
#include "TextRows.h"
#include "Zip.h"

#include <algorithm>
#include <cstring>
#include <utility>

namespace ws::extract {

namespace {

constexpr std::size_t kMaxTextFile = 64u << 20; // an HTML or text file under a document's name

bool isText(std::string_view head)
{
    if (head.size() >= 2
        && ((head[0] == '\xFF' && head[1] == '\xFE') || (head[0] == '\xFE' && head[1] == '\xFF')))
        return true; // UTF-16
    return std::memchr(head.data(), 0, head.size()) == nullptr;
}

} // namespace

const char* statusName(Status status) noexcept
{
    switch (status) {
    case Status::Ok:
        return "ok";
    case Status::NoText:
        return "no text";
    case Status::Encrypted:
        return "encrypted";
    case Status::Unsupported:
        return "unsupported";
    case Status::Broken:
        return "broken";
    case Status::Failed:
        return "failed";
    case Status::Wal:
        return "wal";
    }
    return "?";
}

Status extract(Source& source, const Options& options, doctext::DocText& out)
{
    out = {};
    Writer writer(out, options.maxText);
    const unsigned codePage = options.codePage != 0 ? options.codePage : ::GetACP();
    char buffer[2048];
    const std::size_t got = source.read(0, buffer, sizeof buffer);
    const std::string_view head(buffer, got);

    Status status = Status::Unsupported;
    if (head.starts_with("PK\x03\x04")) {
        Zip zip(source, options.unpackBudget);
        if (!zip.ok())
            status = Status::Broken;
        else if (zip.find("META-INF/container.xml")) // an EPUB; Office's packages have none
            status = extractEpub(zip, writer, codePage);
        else
            status = extractOoxml(zip, writer, out);
    } else if (Cfb::isCfb(head)) {
        Cfb cfb(source);
        if (!cfb.ok())
            status = Status::Broken;
        else if (cfb.has(u"EncryptedPackage"))
            status = Status::Encrypted; // Office Open XML with a password
        else if (cfb.has(u"WordDocument"))
            status = extractDoc(cfb, writer, codePage);
        else if (cfb.has(u"Workbook") || cfb.has(u"Book"))
            status = extractXls(cfb, writer, codePage);
        else if (cfb.has(u"PowerPoint Document"))
            status = extractPpt(cfb, writer);
    } else if (head.substr(0, 1024).find("%PDF-") != std::string_view::npos) {
        status = extractPdf(source, writer);
    } else if (looksLikeRtf(head)) {
        std::string bytes(static_cast<std::size_t>(std::min<std::uint64_t>(source.size(), kMaxTextFile)), '\0');
        bytes.resize(source.read(0, bytes.data(), bytes.size()));
        status = extractRtf(bytes, writer, codePage);
    } else if (isText(head)) {
        std::string bytes(static_cast<std::size_t>(std::min<std::uint64_t>(source.size(), kMaxTextFile)), '\0');
        bytes.resize(source.read(0, bytes.data(), bytes.size()));
        if (looksLikeMhtml(head))
            status = extractMhtml(bytes, writer, codePage);
        else if (looksLikeMarkup(head))
            status = extractMarkup(bytes, writer, codePage);
        else
            status = extractPlain(bytes, writer, codePage);
    }
    writer.finish();
    // What was read before a part turned out broken still counts.
    if (!out.text.empty())
        return Status::Ok;
    if (status == Status::Ok)
        return Status::NoText;
    out = {};
    return status;
}

Status extractStruct(Source& source, unsigned codePage, structproto::Document& out)
{
    out = {};
    if (source.size() > (64ull << 20)) // a larger file is not read for its structure
        return Status::Unsupported;
    const unsigned page = codePage != 0 ? codePage : ::GetACP();
    char buffer[2048];
    const std::size_t got = source.read(0, buffer, sizeof buffer);
    const std::string_view head(buffer, got);
    if (head.starts_with("PK\x03\x04")) {
        Zip zip(source, 1ull << 30);
        if (!zip.ok())
            return Status::Broken;
        if (zip.find("META-INF/container.xml")) // an EPUB; Office's packages have none
            return extractEpubStruct(zip, page, out);
        if (isOdfPackage(zip)) // an OpenDocument text or presentation
            return extractOdfStruct(zip, out);
        return extractOoxmlStruct(zip, out); // a Word document or a presentation
    }
    if (Cfb::isCfb(head)) {
        Cfb cfb(source);
        if (!cfb.ok())
            return Status::Broken;
        if (cfb.has(u"EncryptedPackage"))
            return Status::Encrypted; // Office Open XML with a password
        if (cfb.has(u"WordDocument"))
            return extractDocStruct(cfb, out);
        if (cfb.has(u"PowerPoint Document"))
            return extractPptStruct(cfb, out);
        if (cfb.has(u"Workbook") || cfb.has(u"Book"))
            return Status::Unsupported; // a workbook: its table face instead
        return extractMsgStruct(cfb, page, out); // an Outlook mail, or Unsupported
    }
    if (looksLikeRtf(head)) {
        std::string bytes(static_cast<std::size_t>(std::min<std::uint64_t>(source.size(), kMaxTextFile)), '\0');
        bytes.resize(source.read(0, bytes.data(), bytes.size()));
        return extractRtfStruct(bytes, page, out);
    }
    // A Mobipocket e-book, by the type/creator in its PalmDB header
    // (its head holds NULs, so the text road below never claims it).
    if (head.size() >= 68 && head.substr(60, 8) == "BOOKMOBI")
        return extractMobiStruct(source, out);
    // A compiled HTML help file, by its ITSF signature (its head
    // holds NULs, so the text road below never claims it).
    if (head.size() >= 96 && head.starts_with("ITSF"))
        return extractChmStruct(source, page, out);
    // A web page, saved or single-file: what it is comes from its bytes,
    // not its name (an .html that is MHTML, an .mhtml that is plain
    // HTML, each read as what it is). MHTML is asked first, and not
    // through isText: a binary part near its start puts a NUL in the
    // head of a page that is still a page.
    if (looksLikeMhtml(head) || (isText(head) && looksLikeMarkup(head))) {
        std::string bytes(static_cast<std::size_t>(std::min<std::uint64_t>(source.size(), kMaxTextFile)), '\0');
        bytes.resize(source.read(0, bytes.data(), bytes.size()));
        return looksLikeMhtml(head) ? extractMhtmlStruct(bytes, page, out)
                                     : extractHtmlStruct(bytes, page, out);
    }
    return Status::Unsupported;
}

Status extractRows(Source& source, rowsproto::Kind kind, unsigned codePage, rowsproto::Rows& out)
{
    out = {};
    if (source.size() == 0)
        return Status::Unsupported;
    const unsigned page = codePage != 0 ? codePage : ::GetACP();
    // The head of the file, as the text face reads it: a longer file's
    // rows are of its start, and said so (a longer JSON file is not
    // parsed at all, in parseTextRows).
    const bool inputCut = source.size() > rowsproto::kInputBytes;
    std::string bytes(static_cast<std::size_t>(std::min<std::uint64_t>(source.size(), rowsproto::kInputBytes)), '\0');
    bytes.resize(source.read(0, bytes.data(), bytes.size()));
    if (bytes.empty())
        return Status::Broken;
    std::string text = utf16ToUtf8(decodeText(bytes, page, false));
    // A lone surrogate in the file encodes as bytes that are not UTF-8:
    // they become U+FFFD here, so the rows the parser makes are UTF-8.
    // One pass rebuilding (a malformed byte one U+FFFD, as replacing in
    // place did): replacing one by one memmoves the tail every time,
    // and a head full of lone surrogates ran to the timeout.
    {
        std::string cleaned;
        cleaned.reserve(text.size());
        std::size_t run = 0;
        for (std::size_t i = 0; i < text.size();) {
            const std::size_t length = rowsproto::detail::utf8CharBytes(text, i);
            if (length == 0) {
                cleaned.append(text, run, i - run);
                cleaned += "\xEF\xBF\xBD";
                ++i;
                run = i;
            } else {
                i += length;
            }
        }
        cleaned.append(text, run, text.size() - run);
        text = std::move(cleaned);
    }
    return parseTextRows(kind, text, inputCut, out) ? Status::Ok : Status::Unsupported;
}

Status extractTable(Source& source, const Options& options, tableproto::Workbook& out)
{
    out = {};
    const unsigned codePage = options.codePage != 0 ? options.codePage : ::GetACP();
    char buffer[2048];
    const std::size_t got = source.read(0, buffer, sizeof buffer);
    const std::string_view head(buffer, got);

    if (head.starts_with("PK\x03\x04")) {
        Zip zip(source, options.unpackBudget);
        if (!zip.ok())
            return Status::Broken;
        if (zip.find("META-INF/container.xml"))
            return Status::Unsupported;
        if (isOdfPackage(zip)) // an OpenDocument spreadsheet
            return extractOdfTable(zip, out);
        return extractOoxmlTable(zip, options, out);
    }
    if (head.starts_with("SQLite format 3")) // by its bytes, not its name
        return extractSqliteTable(source, out);
    if (Cfb::isCfb(head)) {
        Cfb cfb(source);
        if (!cfb.ok())
            return Status::Broken;
        if (cfb.has(u"EncryptedPackage"))
            return Status::Encrypted;
        if (cfb.has(u"Workbook") || cfb.has(u"Book"))
            return extractXlsTable(cfb, codePage, options, out);
        return Status::Unsupported;
    }
    if (isText(head) && looksLikeMarkup(head)) {
        std::string bytes(static_cast<std::size_t>(std::min<std::uint64_t>(source.size(), kMaxTextFile)), '\0');
        bytes.resize(source.read(0, bytes.data(), bytes.size()));
        return extractMarkupTable(bytes, codePage, options, out);
    }
    return Status::Unsupported;
}

} // namespace ws::extract
