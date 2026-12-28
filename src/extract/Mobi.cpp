// A Mobipocket e-book (.mobi, and Amazon's .azw, which is the same
// container): a PalmDB of records, the first of them the PalmDOC and
// MOBI headers, then the book's HTML in text records (plain, or PalmDOC
// LZ77), then its pictures, one a record. The structure is the HTML's
// blocks (extractMarkupStruct), the title, author, publisher and
// description from the headers set before them, the cover picture
// first and the body's pictures in place. A DRM book (the encryption
// field set) is Encrypted, never decrypted; HUFF/CDIC compression and
// a KF8 book (azw3's form) are Unsupported here. Nothing is fetched:
// a picture outside the records is a placeholder.

#include "ExcelDate.h"
#include "Formats.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ws::extract {

namespace {

using structproto::ImageReason;
using structproto::Kind;

constexpr std::size_t kPalmDbHeader = 78;
constexpr std::size_t kMaxRecordBytes = 16u << 20; // one record; a picture's is capped lower still by its decoder
constexpr std::size_t kMaxRecordText = 1u << 20; // one text record decompressed (nominally 4,096)
constexpr std::size_t kMaxBookText = 32u << 20; // all of them; more is cut, and said
constexpr std::size_t kMaxExthBytes = 1u << 20;
constexpr std::size_t kMaxExthEntries = 1024;
constexpr std::size_t kMaxExthEntry = 256u << 10;
constexpr std::size_t kMaxNameBytes = 4u << 10;

std::uint16_t be16(std::string_view at)
{
    return static_cast<std::uint16_t>((static_cast<unsigned char>(at[0]) << 8)
        | static_cast<unsigned char>(at[1]));
}

std::uint32_t be32(std::string_view at)
{
    return (static_cast<std::uint32_t>(static_cast<unsigned char>(at[0])) << 24)
        | (static_cast<std::uint32_t>(static_cast<unsigned char>(at[1])) << 16)
        | (static_cast<std::uint32_t>(static_cast<unsigned char>(at[2])) << 8)
        | static_cast<unsigned char>(at[3]);
}

char lower(char c)
{
    return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
}

bool foldedEqual(std::string_view a, std::string_view b)
{
    if (a.size() != b.size())
        return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (lower(a[i]) != lower(b[i]))
            return false;
    }
    return true;
}

// Bytes in the book's encoding as UTF-8. UTF-8 goes through the code
// page reader too, so a malformed sequence is U+FFFD, never a block the
// protocol would cut at. A code page Windows does not know reads as
// nothing; the book is then read as CP1252, Mobipocket's own default.
std::string toUtf8(std::string_view bytes, unsigned encoding)
{
    if (bytes.empty())
        return {};
    std::u16string wide = decodeCodePage(bytes, encoding);
    if (wide.empty() && encoding != 1252)
        wide = decodeCodePage(bytes, 1252);
    if (!wide.empty() && wide.front() == 0xFEFF)
        wide.erase(wide.begin());
    return utf16ToUtf8(wide);
}

std::string trimmed(std::string text)
{
    const auto blank = [](char c) {
        return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\0';
    };
    std::size_t first = 0;
    while (first < text.size() && blank(text[first]))
        ++first;
    std::size_t last = text.size();
    while (last > first && blank(text[last - 1]))
        --last;
    return text.substr(first, last - first);
}

// A description may carry markup of its own; its words are what shows.
std::string wordsOnly(std::string_view text)
{
    if (text.find('<') == std::string_view::npos)
        return trimmed(std::string(text));
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size();) {
        if (text[i] == '<') {
            const std::size_t end = text.find('>', i);
            if (end == std::string_view::npos)
                break;
            i = end + 1;
            if (!out.empty() && out.back() != ' ')
                out.push_back(' ');
            continue;
        }
        if (text.substr(i).starts_with("&amp;")) {
            out.push_back('&');
            i += 5;
            continue;
        }
        if (text.substr(i).starts_with("&lt;")) {
            out.push_back('<');
            i += 4;
            continue;
        }
        if (text.substr(i).starts_with("&gt;")) {
            out.push_back('>');
            i += 4;
            continue;
        }
        if (text.substr(i).starts_with("&nbsp;")) {
            out.push_back(' ');
            i += 6;
            continue;
        }
        out.push_back(text[i]);
        ++i;
    }
    std::string squeezed;
    squeezed.reserve(out.size());
    for (const char c : out) {
        if ((c == ' ' || c == '\t' || c == '\r' || c == '\n')
            && (squeezed.empty() || squeezed.back() == ' '))
            continue;
        squeezed.push_back(c == '\t' || c == '\r' || c == '\n' ? ' ' : c);
    }
    return trimmed(std::move(squeezed));
}

// The trailing data a text record carries after its compressed bytes,
// as the extra data flags (MOBI header, low 16 bits) say: each set bit
// above bit 0 an index entry ending in a backwards variable-length
// size (the entry's whole size, that size's own bytes counted), bit 0
// the bytes of a multibyte character overlapping into the next record
// (their count in the last of them, low two bits, plus one). The size
// of it all, or npos when it does not fit the record: the container
// is not to be trusted past there.
std::size_t trailingBytes(std::string_view record, std::uint32_t flags)
{
    const auto entrySize = [](std::string_view upTo) -> std::size_t {
        std::size_t result = 0;
        for (int i = 0, bitpos = 0; bitpos < 28; ++i, bitpos += 7) {
            if (upTo.size() <= static_cast<std::size_t>(i))
                return std::string_view::npos;
            const unsigned char v = static_cast<unsigned char>(upTo[upTo.size() - 1 - i]);
            result |= static_cast<std::size_t>(v & 0x7F) << bitpos;
            if ((v & 0x80) != 0)
                return result;
        }
        return result;
    };
    std::size_t num = 0;
    for (std::uint32_t test = flags >> 1; test != 0; test >>= 1) {
        if ((test & 1) == 0)
            continue;
        if (num >= record.size())
            return std::string_view::npos;
        const std::size_t entry = entrySize(record.substr(0, record.size() - num));
        if (entry == std::string_view::npos || entry > record.size() - num)
            return std::string_view::npos;
        num += entry;
    }
    if ((flags & 1) != 0) {
        if (num >= record.size())
            return std::string_view::npos;
        num += (static_cast<unsigned char>(record[record.size() - num - 1]) & 0x3) + 1;
        if (num > record.size())
            return std::string_view::npos;
    }
    return num;
}

// PalmDOC LZ77: a byte 1..8 copies that many bytes literally, 9..0x7F
// is itself, 0x80..0xBF begins a length/distance pair (11 bits of
// distance back into this record's own output, a length of 3..10),
// 0xC0.. is a space and the byte with its top bit cleared. 0 is
// itself. Appends to `out`, at most `room` bytes; false when the
// record is malformed (a copy past its end, a distance before its
// start). `cut` says the room ran out first.
bool palmDocDecompress(std::string_view in, std::string& out, std::size_t room, bool& cut)
{
    const std::size_t start = out.size();
    const auto full = [&] { return out.size() - start >= room; };
    std::size_t i = 0;
    while (i < in.size()) {
        if (full()) {
            cut = true;
            return true;
        }
        const unsigned char c = static_cast<unsigned char>(in[i++]);
        if (c >= 1 && c <= 8) {
            if (in.size() - i < c)
                return false;
            const std::size_t take = std::min<std::size_t>(c, room - (out.size() - start));
            out.append(in.substr(i, take));
            i += c;
            if (take < c)
                cut = true;
        } else if (c < 0x80) {
            out.push_back(static_cast<char>(c));
        } else if (c < 0xC0) {
            if (i >= in.size())
                return false;
            const std::uint32_t pair = (static_cast<std::uint32_t>(c) << 8)
                | static_cast<unsigned char>(in[i++]);
            const std::size_t distance = (pair >> 3) & 0x7FF;
            const std::size_t length = (pair & 0x7) + 3;
            if (distance == 0 || distance > out.size() - start)
                return false;
            std::size_t k = 0;
            for (; k < length && !full(); ++k)
                out.push_back(out[out.size() - distance]);
            if (k < length)
                cut = true;
        } else {
            out.push_back(' ');
            if (!full())
                out.push_back(static_cast<char>(c ^ 0x80));
            else
                cut = true;
        }
    }
    return true;
}

// The book's HTML with its pictures named as the markup reader's
// callback can resolve them, and its page breaks as scene breaks: an
// <img recindex="N"> gains a src="mobi-rec:N" before its other
// attributes (so it wins over a src already there; N is kept as
// written, the record it names is worked out in the callback, the one
// place the bases are converted), an <mbp:pagebreak> becomes an <hr>.
// Only tags are touched, and only an img's own recindex: the same
// words in text or in another attribute's value are left alone.
std::string rewritten(std::string_view html)
{
    std::string out;
    out.reserve(html.size() + html.size() / 16);
    std::size_t i = 0;
    while (i < html.size()) {
        const std::size_t lt = html.find('<', i);
        if (lt == std::string_view::npos) {
            out.append(html.substr(i));
            break;
        }
        out.append(html.substr(i, lt - i));
        if (html.substr(lt).starts_with("<!--")) {
            const std::size_t end = html.find("-->", lt + 4);
            const std::size_t stop = end == std::string_view::npos ? html.size() : end + 3;
            out.append(html.substr(lt, stop - lt));
            i = stop;
            continue;
        }
        // The tag's end, a '>' inside a quoted value not counting.
        std::size_t end = lt + 1;
        char quote = 0;
        while (end < html.size() && (quote != 0 || html[end] != '>')) {
            if (quote != 0 && html[end] == quote)
                quote = 0;
            else if (quote == 0 && (html[end] == '"' || html[end] == '\''))
                quote = html[end];
            ++end;
        }
        const std::size_t tagEnd = end < html.size() ? end + 1 : html.size();
        std::size_t k = lt + 1;
        const bool closing = k < end && html[k] == '/';
        if (closing)
            ++k;
        const std::size_t nameStart = k;
        while (k < end && html[k] != ' ' && html[k] != '\t' && html[k] != '\r' && html[k] != '\n'
            && html[k] != '/' && html[k] != '>')
            ++k;
        const std::string_view name = html.substr(nameStart, k - nameStart);
        if (!closing && foldedEqual(name, "mbp:pagebreak")) {
            out.append("<hr/>");
            i = tagEnd;
            continue;
        }
        // The book's encoding has already been applied; a charset the
        // HTML declares must not be applied again over UTF-8 bytes.
        if (!closing && (foldedEqual(name, "meta") || foldedEqual(name, "?xml"))) {
            out.append(foldedEqual(name, "meta") ? "<meta>" : "<?xml?>");
            i = tagEnd;
            continue;
        }
        std::string_view recindex;
        if (!closing && foldedEqual(name, "img")) {
            // Its attributes, one by one: a recindex among them, its
            // value all digits.
            std::size_t at = k;
            while (at < end) {
                while (at < end && (html[at] == ' ' || html[at] == '\t' || html[at] == '\r'
                           || html[at] == '\n' || html[at] == '/'))
                    ++at;
                if (at >= end)
                    break;
                const std::size_t attrStart = at;
                while (at < end && html[at] != '=' && html[at] != ' ' && html[at] != '\t'
                    && html[at] != '\r' && html[at] != '\n' && html[at] != '/')
                    ++at;
                const std::string_view attr = html.substr(attrStart, at - attrStart);
                while (at < end && (html[at] == ' ' || html[at] == '\t'))
                    ++at;
                std::string_view value;
                if (at < end && html[at] == '=') {
                    ++at;
                    while (at < end && (html[at] == ' ' || html[at] == '\t'))
                        ++at;
                    if (at < end && (html[at] == '"' || html[at] == '\'')) {
                        const char q = html[at++];
                        const std::size_t valueStart = at;
                        while (at < end && html[at] != q)
                            ++at;
                        value = html.substr(valueStart, at - valueStart);
                        if (at < end)
                            ++at;
                    } else {
                        const std::size_t valueStart = at;
                        while (at < end && html[at] != ' ' && html[at] != '\t' && html[at] != '\r'
                            && html[at] != '\n' && html[at] != '/' && html[at] != '>')
                            ++at;
                        value = html.substr(valueStart, at - valueStart);
                    }
                }
                if (foldedEqual(attr, "recindex") && !value.empty()
                    && std::all_of(value.begin(), value.end(),
                           [](char c) { return c >= '0' && c <= '9'; })) {
                    recindex = value;
                    break;
                }
            }
        }
        if (recindex.empty()) {
            out.append(html.substr(lt, tagEnd - lt));
        } else {
            out.append(html.substr(lt, k - lt)); // "<img"
            out.append(" src=\"mobi-rec:");
            out.append(recindex);
            out.push_back('"');
            out.append(html.substr(k, tagEnd - k));
        }
        i = tagEnd;
    }
    return out;
}

// A decimal or base-32 (0-9, A-V) picture number, 1-based as both
// recindex and kindle:embed write it; 0 when it is not one.
std::uint64_t pictureNumber(std::string_view text, bool base32)
{
    if (text.empty() || text.size() > 12)
        return 0;
    std::uint64_t value = 0;
    for (const char c : text) {
        unsigned digit = 0;
        if (c >= '0' && c <= '9')
            digit = static_cast<unsigned>(c - '0');
        else if (base32 && c >= 'A' && c <= 'V')
            digit = static_cast<unsigned>(c - 'A') + 10;
        else if (base32 && c >= 'a' && c <= 'v')
            digit = static_cast<unsigned>(c - 'a') + 10;
        else
            return 0;
        value = value * (base32 ? 32 : 10) + digit;
        if (value > 0xFFFFFFFFull)
            return 0;
    }
    return value;
}

struct Metadata {
    std::vector<std::string> authors;
    std::string publisher;
    std::string description;
    bool hasCover = false;
    std::uint32_t coverOffset = 0; // from the first picture record, 0-based
};

// The EXTH block after the MOBI header, when its flag is set: author,
// publisher, description and the cover's offset are kept, the rest
// skipped. Past a cap the whole block is skipped (the book still
// reads); a malformed entry ends it, what was read before kept.
Metadata readExth(std::string_view record0, std::size_t start, unsigned encoding)
{
    Metadata made;
    if (start > record0.size() || record0.size() - start < 12)
        return made;
    const std::string_view exth = record0.substr(start);
    if (!exth.starts_with("EXTH"))
        return made;
    const std::uint32_t total = be32(exth.substr(4));
    const std::uint32_t entries = be32(exth.substr(8));
    if (total < 12 || total > kMaxExthBytes || total > exth.size() || entries > kMaxExthEntries)
        return made;
    std::size_t at = 12;
    for (std::uint32_t i = 0; i < entries; ++i) {
        if (total - at < 8)
            break;
        const std::uint32_t type = be32(exth.substr(at));
        const std::uint32_t length = be32(exth.substr(at + 4));
        if (length < 8 || length - 8 > kMaxExthEntry || length > total - at)
            break;
        const std::string_view data = exth.substr(at + 8, length - 8);
        at += length;
        switch (type) {
        case 100: { // author, one entry each; a book has only so many
            std::string author = trimmed(toUtf8(data, encoding));
            if (!author.empty() && made.authors.size() < 64)
                made.authors.push_back(std::move(author));
            break;
        }
        case 101:
            if (made.publisher.empty())
                made.publisher = trimmed(toUtf8(data, encoding));
            break;
        case 103:
            if (made.description.empty())
                made.description = wordsOnly(toUtf8(data, encoding));
            break;
        case 201: // cover offset, from the first picture record
            if (data.size() == 4 && !made.hasCover) {
                made.hasCover = true;
                made.coverOffset = be32(data);
            }
            break;
        default:
            break;
        }
    }
    return made;
}

} // namespace

Status extractMobiStruct(Source& source, structproto::Document& out)
{
    out = {};
    const std::uint64_t fileSize = source.size();
    if (fileSize < kPalmDbHeader)
        return Status::Broken;
    std::string head(kPalmDbHeader, '\0');
    if (!source.readExact(0, head.data(), head.size()))
        return Status::Broken;
    if (std::string_view(head).substr(60, 8) != "BOOKMOBI")
        return Status::Unsupported; // renamed something else; not a Mobipocket book
    const std::uint32_t records = be16(std::string_view(head).substr(76));
    if (records == 0 || kPalmDbHeader + 8ull * records > fileSize)
        return Status::Broken;
    std::string table(static_cast<std::size_t>(8ull * records), '\0');
    if (!source.readExact(kPalmDbHeader, table.data(), table.size()))
        return Status::Broken;
    // Record offsets, checked before any of them is read: inside the
    // file, past the table, never going backwards (an empty record
    // shares the next one's offset).
    std::vector<std::uint32_t> offsets;
    offsets.reserve(records);
    for (std::uint32_t i = 0; i < records; ++i) {
        const std::uint32_t offset = be32(std::string_view(table).substr(8ull * i));
        if (offset < kPalmDbHeader + 8ull * records || offset > fileSize
            || (!offsets.empty() && offset < offsets.back()))
            return Status::Broken;
        offsets.push_back(offset);
    }
    const auto recordSize = [&](std::uint32_t i) -> std::uint64_t {
        const std::uint64_t end = i + 1 < records ? offsets[i + 1] : fileSize;
        return end - offsets[i];
    };
    const auto readRecord = [&](std::uint32_t i, std::string& bytes) {
        bytes.assign(static_cast<std::size_t>(recordSize(i)), '\0');
        return bytes.empty() || source.readExact(offsets[i], bytes.data(), bytes.size());
    };

    if (recordSize(0) < 16 || recordSize(0) > kMaxRecordBytes)
        return Status::Broken;
    std::string record0;
    if (!readRecord(0, record0))
        return Status::Broken;
    const std::string_view r0(record0);
    const std::uint16_t compression = be16(r0);
    const std::uint16_t textRecords = be16(r0.substr(8));
    const std::uint16_t encryption = be16(r0.substr(12));
    if (encryption != 0)
        return Status::Encrypted; // DRM, old or Mobipocket: not decrypted, ever
    if (compression == 17480)
        return Status::Unsupported; // HUFF/CDIC: not read here
    if (compression != 1 && compression != 2)
        return Status::Broken;
    if (r0.size() < 24 || r0.substr(16, 4) != "MOBI")
        return Status::Broken;
    const std::uint32_t headerLength = be32(r0.substr(20));
    // A MOBI field is read only when the header is long enough to hold
    // it (offsets from the MOBI identifier at 16; an old book's header
    // is short, and the fields past it are absent, not zero-filled).
    const auto field32 = [&](std::size_t at, std::uint32_t fallback) -> std::uint32_t {
        return at + 4 <= r0.size() && at - 16 + 4 <= headerLength ? be32(r0.substr(at)) : fallback;
    };
    const std::uint32_t mobiType = field32(24, 2);
    std::uint32_t encoding = field32(28, 1252);
    if (encoding == 0)
        encoding = 1252;
    const std::uint32_t fileVersion = field32(36, 6);
    if (mobiType == 248 || fileVersion >= 8)
        return Status::Unsupported; // KF8 (azw3's form): its own reader, not this one
    const std::uint32_t firstImage = field32(108, 0xFFFFFFFFu);
    const std::uint32_t exthFlags = field32(128, 0);
    const std::uint32_t extraFlags = field32(240, 0) & 0xFFFFu;

    // Title: the full name in record 0, else the PalmDB name.
    std::string title;
    const std::uint32_t nameAt = field32(84, 0);
    const std::uint32_t nameLength = field32(88, 0);
    if (nameAt > 0 && nameLength > 0 && nameAt < r0.size()) {
        const std::size_t take = std::min<std::size_t>(
            {nameLength, kMaxNameBytes, r0.size() - nameAt});
        title = trimmed(toUtf8(r0.substr(nameAt, take), encoding));
    }
    if (title.empty()) {
        std::string_view palmName = std::string_view(head).substr(0, 32);
        if (const std::size_t nul = palmName.find('\0'); nul != std::string_view::npos)
            palmName = palmName.substr(0, nul);
        title = trimmed(toUtf8(palmName, encoding));
    }
    const Metadata meta = (exthFlags & 0x40) != 0 && headerLength <= r0.size()
        ? readExth(r0, 16ull + headerLength, encoding)
        : Metadata {};

    if (textRecords == 0)
        return Status::NoText;
    if (1ull + textRecords > records)
        return Status::Broken; // the text records it names are not there

    // The book's HTML: its text records in order, trailing data
    // stripped, decompressed inside the caps. Past the total cap the
    // rest is cut and said, what was read still shown.
    std::string html;
    bool cut = false;
    for (std::uint32_t i = 1; i <= textRecords && !cut; ++i) {
        if (recordSize(i) > kMaxRecordBytes)
            return Status::Broken;
        std::string record;
        if (!readRecord(i, record))
            return Status::Broken;
        const std::size_t trailing = trailingBytes(record, extraFlags);
        if (trailing == std::string_view::npos)
            return Status::Broken; // the tail is mis-sized: the container is not trusted
        const std::string_view body = std::string_view(record).substr(0, record.size() - trailing);
        const std::size_t room = std::min(kMaxRecordText, kMaxBookText - html.size());
        if (compression == 1) {
            const std::size_t take = std::min(body.size(), room);
            html.append(body.substr(0, take));
            cut = take < body.size();
        } else if (!palmDocDecompress(body, html, room, cut)) {
            return Status::Broken;
        }
        if (html.size() >= kMaxBookText)
            cut = true;
    }
    if (html.empty())
        return Status::NoText;
    // Into UTF-8 before the markup reader, in the book's own encoding
    // (its meta charset, if any, is not the book's word on it).
    std::string utf8 = encoding == 65001 ? std::move(html) : toUtf8(html, encoding);
    if (utf8.empty())
        return Status::NoText;

    structproto::Builder made;
    StructImages images(made);
    // A picture record by its absolute number, decoded in the sandbox
    // and remembered under that number: the cover and the same picture
    // in the body are decoded and counted once.
    const auto pictureAt = [&](std::uint64_t record) -> StructImageRef {
        if (record >= records)
            return StructImages::placeholder(ImageReason::Failed);
        const std::string key = "mobi-record-" + std::to_string(record);
        if (const auto hit = images.cached(key))
            return *hit;
        if (recordSize(static_cast<std::uint32_t>(record)) == 0)
            return StructImages::placeholder(ImageReason::Failed);
        if (recordSize(static_cast<std::uint32_t>(record)) > kMaxRecordBytes)
            return StructImages::placeholder(ImageReason::Omitted);
        std::string bytes;
        if (!readRecord(static_cast<std::uint32_t>(record), bytes))
            return StructImages::placeholder(ImageReason::Failed);
        return images.addKeyed(key, bytes, {});
    };
    // The one place the picture bases are converted: recindex and
    // kindle:embed number from 1, the cover offset from 0, all from
    // the first picture record.
    const auto picture = [&](std::string_view src, std::string_view) -> StructImageRef {
        std::uint64_t number = 0;
        if (src.starts_with("mobi-rec:")) {
            number = pictureNumber(src.substr(9), false);
        } else if (src.starts_with("kindle:embed:")) {
            std::string_view rest = src.substr(13);
            if (const std::size_t query = rest.find('?'); query != std::string_view::npos)
                rest = rest.substr(0, query); // ?mime=... says nothing the bytes do not
            number = pictureNumber(rest, true);
        } else {
            return webImage(images, src); // data: in place; anything else external, never fetched
        }
        if (number == 0 || firstImage == 0xFFFFFFFFu)
            return StructImages::placeholder(ImageReason::Failed);
        return pictureAt(static_cast<std::uint64_t>(firstImage) + number - 1);
    };

    if (!title.empty())
        made.add(Kind::Heading, 1, title);
    if (meta.hasCover && firstImage != 0xFFFFFFFFu) {
        const StructImageRef cover = pictureAt(static_cast<std::uint64_t>(firstImage) + meta.coverOffset);
        made.add(Kind::Image, 0, {}, cover.index, cover.reason);
    }
    for (const std::string& author : meta.authors)
        made.add(Kind::Note, 0, author);
    if (!meta.publisher.empty())
        made.add(Kind::Note, 0, meta.publisher);
    if (!meta.description.empty())
        made.add(Kind::Note, 0, meta.description);
    const std::size_t frontMatter = made.blocks();
    extractMarkupStruct(rewritten(utf8), 65001, made, picture);
    if (cut)
        made.document().truncated = true;
    out = made.take();
    // Front matter with no words of the book after it is not a reading
    // face; the caller says so among the facts.
    const bool words = std::any_of(out.blocks.begin() + static_cast<std::ptrdiff_t>(frontMatter),
        out.blocks.end(), [](const structproto::Block& block) { return !block.text.empty(); });
    return words ? Status::Ok : Status::NoText;
}

} // namespace ws::extract
