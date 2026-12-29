// A Mobipocket e-book (.mobi, and Amazon's .azw, which is the same
// container): a PalmDB of records, the first of them the PalmDOC and
// MOBI headers, then the book's HTML in text records (plain, or PalmDOC
// LZ77), then its pictures, one a record. The structure is the HTML's
// blocks (extractMarkupStruct), the title, author, publisher and
// description from the headers set before them, the cover picture
// first and the body's pictures in place. A DRM book (the encryption
// field set) is Encrypted, never decrypted; HUFF/CDIC compression and
// a KF8 book (azw3's form, alone or after a MOBI 7 half in a combined
// file) has its skeletons and fragments spliced back into XHTML.
// Nothing is fetched:
// a picture outside the records is a placeholder.

#include "ExcelDate.h"
#include "Formats.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <optional>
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
    bool hasBoundary = false;
    std::uint32_t boundary = 0; // EXTH 121: the BOUNDARY record of a combined file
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
        case 121: // KF8 boundary record, in a combined file's first half
            if (data.size() == 4 && !made.hasBoundary) {
                made.hasBoundary = true;
                made.boundary = be32(data);
            }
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


// KF8's skeleton and fragment indexes are INDX tables: a meta record
// (header, then the TAGX table saying how entries are coded), then
// entry records, each with an IDXT table of entry offsets. An entry
// is a one-byte key length, the key, control bytes, then the tags'
// values as forward variable-width integers (seven bits a byte, the
// high bit set on the last). For each TAGX tag in order, its bits of
// the current control byte say how many values follow: none when
// clear, a byte count first when every bit of a multi-bit mask is
// set, else the masked bits shifted down. An end-flag tag moves to
// the next control byte. Everything is bounds-checked; a table that
// does not parse is no table, and the caller falls back to the raw
// order rather than trusting a half-read index.
struct IndxEntry {
    std::string key;
    std::vector<std::pair<std::uint32_t, std::vector<std::uint64_t>>> tags;
};

const std::vector<std::uint64_t>* indxTag(const IndxEntry& entry, std::uint32_t tag)
{
    for (const auto& [number, values] : entry.tags) {
        if (number == tag)
            return &values;
    }
    return nullptr;
}

bool decint(std::string_view bytes, std::size_t& at, std::size_t end, std::uint64_t& value)
{
    value = 0;
    for (int i = 0; i < 10; ++i) {
        if (at >= end)
            return false;
        const unsigned char c = static_cast<unsigned char>(bytes[at++]);
        if (value > (UINT64_MAX >> 7))
            return false;
        value = (value << 7) | (c & 0x7F);
        if ((c & 0x80) != 0)
            return true;
    }
    return false; // no terminator within ten bytes: not a value here
}

bool parseIndx(std::uint32_t base, std::uint32_t indexRecord, std::uint32_t records,
    const std::function<std::uint64_t(std::uint32_t)>& recordSize,
    const std::function<bool(std::uint32_t, std::string&)>& readRecord,
    std::size_t maxEntries, std::vector<IndxEntry>& entries)
{
    entries.clear();
    if (indexRecord == 0xFFFFFFFFu || static_cast<std::uint64_t>(base) + indexRecord >= records)
        return false;
    const std::uint32_t metaAt = base + indexRecord;
    if (recordSize(metaAt) < 56 || recordSize(metaAt) > kMaxRecordBytes)
        return false;
    std::string meta;
    if (!readRecord(metaAt, meta) || !std::string_view(meta).starts_with("INDX"))
        return false;
    const std::string_view m(meta);
    const std::uint32_t headerLength = be32(m.substr(4));
    const std::uint32_t entryRecords = be32(m.substr(24));
    const std::uint32_t totalEntries = be32(m.substr(36));
    if (headerLength < 56 || headerLength > meta.size() || entryRecords == 0
        || entryRecords > 10000
        || static_cast<std::uint64_t>(metaAt) + entryRecords >= records
        || totalEntries > maxEntries)
        return false;
    std::size_t tagxAt = headerLength;
    if (headerLength >= 184) {
        const std::uint64_t named = be32(m.substr(180));
        if (named >= 56 && named + 12 <= meta.size()
            && m.substr(static_cast<std::size_t>(named), 4) == "TAGX")
            tagxAt = named;
    }
    if (tagxAt + 12 > meta.size() || m.substr(tagxAt, 4) != "TAGX")
        return false;
    const std::uint32_t tagxLength = be32(m.substr(tagxAt + 4));
    const std::uint32_t controlBytes = be32(m.substr(tagxAt + 8));
    if (tagxLength < 12 || (tagxLength - 12) % 4 != 0
        || tagxAt + tagxLength > meta.size() || controlBytes == 0 || controlBytes > 8
        || (tagxLength - 12) / 4 > 64)
        return false;
    struct TagDef {
        std::uint32_t tag;
        std::uint32_t valuesPerEntry;
        std::uint32_t mask;
        bool endFlag;
    };
    std::vector<TagDef> defs;
    for (std::size_t at = tagxAt + 12; at < tagxAt + tagxLength; at += 4) {
        TagDef def {static_cast<unsigned char>(meta[at]),
            static_cast<unsigned char>(meta[at + 1]),
            static_cast<unsigned char>(meta[at + 2]),
            static_cast<unsigned char>(meta[at + 3]) != 0};
        if (!def.endFlag && (def.valuesPerEntry == 0 || def.valuesPerEntry > 8 || def.mask == 0))
            return false;
        defs.push_back(def);
    }
    if (defs.empty())
        return false;

    for (std::uint32_t r = 1; r <= entryRecords; ++r) {
        const std::uint32_t at = metaAt + r;
        if (recordSize(at) < 56 || recordSize(at) > kMaxRecordBytes)
            return false;
        std::string record;
        if (!readRecord(at, record) || !std::string_view(record).starts_with("INDX"))
            return false;
        const std::string_view rec(record);
        const std::uint64_t idxtAt = be32(rec.substr(20));
        const std::uint32_t count = be32(rec.substr(24));
        if (count > maxEntries - entries.size() || idxtAt > record.size()
            || record.size() - idxtAt < 4
            || rec.substr(static_cast<std::size_t>(idxtAt), 4) != "IDXT"
            || idxtAt + 4 + 2ull * count > record.size())
            return false;
        std::vector<std::size_t> starts;
        starts.reserve(count);
        for (std::uint32_t i = 0; i < count; ++i) {
            const std::size_t start = be16(
                rec.substr(static_cast<std::size_t>(idxtAt + 4 + 2ull * i)));
            if (start >= idxtAt || (!starts.empty() && start <= starts.back()))
                return false;
            starts.push_back(start);
        }
        for (std::uint32_t i = 0; i < count; ++i) {
            const std::size_t start = starts[i];
            const std::size_t end = i + 1 < count ? starts[i + 1]
                                                  : static_cast<std::size_t>(idxtAt);
            if (end - start < 1 + controlBytes)
                return false;
            const std::size_t keyLength = static_cast<unsigned char>(record[start]);
            if (1 + keyLength + controlBytes > end - start)
                return false;
            IndxEntry entry;
            entry.key = record.substr(start + 1, keyLength);
            std::size_t pos = start + 1 + keyLength + controlBytes;
            std::size_t controlIndex = 0;
            for (const TagDef& def : defs) {
                if (def.endFlag) {
                    ++controlIndex;
                    continue;
                }
                if (controlIndex >= controlBytes)
                    return false;
                const std::uint32_t control = static_cast<unsigned char>(
                    record[start + 1 + keyLength + controlIndex]);
                const std::uint32_t masked = control & def.mask;
                if (masked == 0)
                    continue;
                std::vector<std::uint64_t> values;
                if (masked == def.mask && (def.mask & (def.mask - 1)) != 0) {
                    // Every bit set on a multi-bit mask: a byte count
                    // of values follows, then the values themselves.
                    std::uint64_t byteCount = 0;
                    if (!decint(rec, pos, end, byteCount) || byteCount > end - pos)
                        return false;
                    const std::size_t segmentEnd = pos + static_cast<std::size_t>(byteCount);
                    while (pos < segmentEnd) {
                        std::uint64_t value = 0;
                        if (!decint(rec, pos, segmentEnd, value) || values.size() >= 1024)
                            return false;
                        values.push_back(value);
                    }
                    if (values.empty() || values.size() % def.valuesPerEntry != 0)
                        return false;
                } else {
                    std::uint32_t shift = 0;
                    while (((def.mask >> shift) & 1) == 0)
                        ++shift;
                    const std::uint64_t numbers = static_cast<std::uint64_t>(masked >> shift)
                        * def.valuesPerEntry;
                    if (numbers == 0 || numbers > 1024)
                        return false;
                    for (std::uint64_t n = 0; n < numbers; ++n) {
                        std::uint64_t value = 0;
                        if (!decint(rec, pos, end, value))
                            return false;
                        values.push_back(value);
                    }
                }
                entry.tags.emplace_back(def.tag, std::move(values));
            }
            entries.push_back(std::move(entry));
        }
    }
    return !entries.empty();
}

// KF8 flow 0 stored as skeletons with fragments spliced into them:
// a skeleton entry's key is its file name, tag 1 its fragment count,
// tag 6 its start and length in the flow; a fragment entry's key is
// the position in the flow where it is inserted (decimal), tag 3 the
// skeleton file it belongs to, tag 4 its sequence in that file, tag
// 6 its own start and length (tag 2, the identifying attribute's
// string, is not needed to splice). Any entry that does not fit the
// flow fails the whole reconstruction: the caller shows the raw
// order and says so, rather than a silently wrong order.
bool reconstructKf8(std::string_view flow, const std::vector<IndxEntry>& skeletons,
    const std::vector<IndxEntry>& fragments, std::string& out)
{
    struct Fragment {
        std::size_t insertAt;
        std::uint64_t sequence;
        std::size_t start;
        std::size_t length;
    };
    std::vector<std::vector<Fragment>> bySkeleton(skeletons.size());
    for (const IndxEntry& entry : fragments) {
        if (entry.key.empty()
            || !std::all_of(entry.key.begin(), entry.key.end(),
                   [](char c) { return c >= '0' && c <= '9'; }))
            return false;
        std::uint64_t insertAt = 0;
        for (const char c : entry.key) {
            insertAt = insertAt * 10 + static_cast<std::uint64_t>(c - '0');
            if (insertAt > flow.size())
                return false;
        }
        const auto* file = indxTag(entry, 3);
        const auto* sequence = indxTag(entry, 4);
        const auto* place = indxTag(entry, 6);
        if (!file || file->size() != 1 || (*file)[0] >= skeletons.size()
            || !sequence || sequence->size() != 1
            || !place || place->size() != 2
            || (*place)[0] > flow.size() || (*place)[1] > flow.size() - (*place)[0])
            return false;
        bySkeleton[static_cast<std::size_t>((*file)[0])].push_back(
            {static_cast<std::size_t>(insertAt), (*sequence)[0],
                static_cast<std::size_t>((*place)[0]),
                static_cast<std::size_t>((*place)[1])});
    }
    out.clear();
    for (std::size_t i = 0; i < skeletons.size(); ++i) {
        const auto* count = indxTag(skeletons[i], 1);
        const auto* place = indxTag(skeletons[i], 6);
        if (!count || count->size() != 1 || (*count)[0] != bySkeleton[i].size()
            || !place || place->size() != 2
            || (*place)[0] > flow.size() || (*place)[1] > flow.size() - (*place)[0])
            return false;
        const std::size_t skelStart = static_cast<std::size_t>((*place)[0]);
        const std::size_t skelLength = static_cast<std::size_t>((*place)[1]);
        std::vector<Fragment>& mine = bySkeleton[i];
        std::vector<std::uint64_t> sequences;
        sequences.reserve(mine.size());
        for (const Fragment& fragment : mine) {
            if (fragment.insertAt < skelStart
                || fragment.insertAt > skelStart + skelLength)
                return false;
            sequences.push_back(fragment.sequence);
        }
        std::sort(sequences.begin(), sequences.end());
        if (std::adjacent_find(sequences.begin(), sequences.end()) != sequences.end())
            return false;
        std::sort(mine.begin(), mine.end(), [](const Fragment& a, const Fragment& b) {
            return a.insertAt != b.insertAt ? a.insertAt < b.insertAt
                                           : a.sequence < b.sequence;
        });
        std::size_t assembled = skelLength + 1; // and the newline after it
        for (const Fragment& fragment : mine)
            assembled += fragment.length;
        if (out.size() > kMaxBookText || assembled > kMaxBookText - out.size())
            return false;
        std::size_t at = skelStart;
        for (const Fragment& fragment : mine) {
            out.append(flow.substr(at, fragment.insertAt - at));
            out.append(flow.substr(fragment.start, fragment.length));
            at = fragment.insertAt;
        }
        out.append(flow.substr(at, skelStart + skelLength - at));
        out.push_back('\n');
    }
    return !out.empty();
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

    // One half of the book: a MOBI 7 book whole, a KF8 book whole, or
    // either half of a combined file (its record numbers count from
    // its own record 0, `base` in the file's numbering).
    struct Half {
        std::uint32_t base = 0;
        std::uint16_t compression = 0;
        std::uint16_t textRecords = 0;
        std::uint32_t mobiType = 2;
        std::uint32_t encoding = 1252;
        std::uint32_t fileVersion = 6;
        std::uint32_t firstImage = 0xFFFFFFFFu; // relative to base
        std::uint32_t extraFlags = 0;
        std::uint32_t fdst = 0xFFFFFFFFu; // KF8, relative to base
        std::uint32_t fragmentIndex = 0xFFFFFFFFu;
        std::uint32_t skeletonIndex = 0xFFFFFFFFu;
        std::string title;
        Metadata meta;
        bool kf8() const { return mobiType == 248 || fileVersion >= 8; }
    };
    // Reads the half whose record 0 is `base`. False when that record
    // is not a MOBI header at all; the status says why a header that
    // is there cannot be read (DRM, HUFF, a broken container).
    const auto readHalf = [&](std::uint32_t base, Half& half, Status& why) -> bool {
        half = {};
        half.base = base;
        why = Status::Broken;
        if (base >= records || recordSize(base) < 24 || recordSize(base) > kMaxRecordBytes)
            return false;
        std::string record0;
        if (!readRecord(base, record0))
            return false;
        const std::string_view r0(record0);
        if (r0.substr(16, 4) != "MOBI")
            return false;
        half.compression = be16(r0);
        half.textRecords = be16(r0.substr(8));
        const std::uint16_t encryption = be16(r0.substr(12));
        const std::uint32_t headerLength = be32(r0.substr(20));
        // A MOBI field is read only when the header is long enough to
        // hold it (offsets from the MOBI identifier at 16; an old
        // book's header is short, and the fields past it are absent,
        // not zero-filled).
        const auto field32 = [&](std::size_t at, std::uint32_t fallback) -> std::uint32_t {
            return at + 4 <= r0.size() && at - 16 + 4 <= headerLength
                ? be32(r0.substr(at)) : fallback;
        };
        half.mobiType = field32(24, 2);
        half.encoding = field32(28, 1252);
        if (half.encoding == 0)
            half.encoding = 1252;
        half.fileVersion = field32(36, 6);
        half.firstImage = field32(108, 0xFFFFFFFFu);
        const std::uint32_t exthFlags = field32(128, 0);
        half.extraFlags = field32(240, 0) & 0xFFFFu;
        half.fdst = field32(192, 0xFFFFFFFFu);
        half.fragmentIndex = field32(248, 0xFFFFFFFFu);
        half.skeletonIndex = field32(252, 0xFFFFFFFFu);
        // The type and version above are read first, so a combined
        // file's KF8 half is known for what it is even when it cannot
        // be read: its DRM or compression is the book's, not a reason
        // to fall back to the MOBI 7 half silently.
        if (encryption != 0) {
            why = Status::Encrypted; // DRM, old or Mobipocket: not decrypted, ever
            return true;
        }
        if (half.compression == 17480) {
            why = Status::Unsupported; // HUFF/CDIC: not read here
            return true;
        }
        if (half.compression != 1 && half.compression != 2)
            return true;
        // Title: the full name in record 0, else the PalmDB name.
        const std::uint32_t nameAt = field32(84, 0);
        const std::uint32_t nameLength = field32(88, 0);
        if (nameAt > 0 && nameLength > 0 && nameAt < r0.size()) {
            const std::size_t take = std::min<std::size_t>(
                {nameLength, kMaxNameBytes, r0.size() - nameAt});
            half.title = trimmed(toUtf8(r0.substr(nameAt, take), half.encoding));
        }
        if (half.title.empty() && base == 0) {
            std::string_view palmName = std::string_view(head).substr(0, 32);
            if (const std::size_t nul = palmName.find('\0'); nul != std::string_view::npos)
                palmName = palmName.substr(0, nul);
            half.title = trimmed(toUtf8(palmName, half.encoding));
        }
        half.meta = (exthFlags & 0x40) != 0 && headerLength <= r0.size()
            ? readExth(r0, 16ull + headerLength, half.encoding)
            : Metadata {};
        why = Status::Ok;
        return true;
    };

    Half front;
    Status why = Status::Broken;
    if (!readHalf(0, front, why))
        return Status::Broken;
    if (why != Status::Ok)
        return why;
    Half book = front;
    std::string note; // said among the front matter when a fallback was taken
    if (!front.kf8() && front.meta.hasBoundary) {
        // A combined file: EXTH 121 names the BOUNDARY record, and the
        // KF8 half's record 0 follows it (some writers point straight
        // at that record 0 instead; both shapes are taken). A boundary
        // that does not lead to a KF8 header leaves the MOBI 7 half
        // readable, and says so.
        const std::uint32_t boundary = front.meta.boundary;
        std::optional<std::uint32_t> kf8Base;
        if (boundary < records && recordSize(boundary) >= 8
            && recordSize(boundary) <= kMaxRecordBytes) {
            std::string marker;
            if (readRecord(boundary, marker)
                && std::string_view(marker).starts_with("BOUNDARY")
                && boundary + 1 < records)
                kf8Base = boundary + 1;
        }
        Half kf8;
        Status kf8Why = Status::Broken;
        const bool found = (kf8Base && readHalf(*kf8Base, kf8, kf8Why))
            || (!kf8Base && readHalf(boundary, kf8, kf8Why));
        if (found && kf8.kf8()) {
            if (kf8Why != Status::Ok)
                return kf8Why; // the KF8 half is the book: its DRM is the book's
            book = kf8;
        } else {
            note = "未读出 KF8 部分，按 MOBI 格式显示";
        }
    }
    const std::uint32_t base = book.base;
    const std::uint32_t compression = book.compression;
    const std::uint32_t encoding = book.encoding;
    // Metadata from the half being read, the front half's where it
    // has none of its own. The cover keeps its own half's picture
    // base, so it is settled to an absolute record here.
    std::string title = book.title.empty() ? front.title : book.title;
    Metadata meta = book.meta;
    if (meta.authors.empty())
        meta.authors = front.meta.authors;
    if (meta.publisher.empty())
        meta.publisher = front.meta.publisher;
    if (meta.description.empty())
        meta.description = front.meta.description;
    std::optional<std::uint64_t> coverRecord;
    if (meta.hasCover && book.firstImage != 0xFFFFFFFFu) {
        coverRecord = static_cast<std::uint64_t>(base) + book.firstImage + meta.coverOffset;
    } else if (front.meta.hasCover && front.firstImage != 0xFFFFFFFFu) {
        coverRecord = static_cast<std::uint64_t>(front.firstImage) + front.meta.coverOffset;
    }
    const std::optional<std::uint64_t> firstImage = book.firstImage == 0xFFFFFFFFu
        ? std::nullopt
        : std::optional<std::uint64_t>(static_cast<std::uint64_t>(base) + book.firstImage);

    if (book.textRecords == 0)
        return Status::NoText;
    if (static_cast<std::uint64_t>(base) + 1 + book.textRecords > records)
        return Status::Broken; // the text records it names are not there

    // The book's text: its text records in order, trailing data
    // stripped, decompressed inside the caps. Past the total cap the
    // rest is cut and said, what was read still shown.
    std::string html;
    bool cut = false;
    for (std::uint32_t i = 1; i <= book.textRecords && !cut; ++i) {
        const std::uint32_t at = base + i;
        if (recordSize(at) > kMaxRecordBytes)
            return Status::Broken;
        std::string record;
        if (!readRecord(at, record))
            return Status::Broken;
        const std::size_t trailing = trailingBytes(record, book.extraFlags);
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
    if (book.kf8()) {
        // Flow 0 of the text is the XHTML, stored as skeletons and
        // fragments; the other flows (style sheets and the like) are
        // not read. The FDST record gives each flow's span in the
        // decompressed text.
        std::string_view flow(html);
        bool flowKnown = false;
        if (book.fdst != 0xFFFFFFFFu
            && static_cast<std::uint64_t>(base) + book.fdst < records
            && recordSize(base + book.fdst) >= 20
            && recordSize(base + book.fdst) <= kMaxRecordBytes) {
            std::string fdst;
            if (readRecord(base + book.fdst, fdst)
                && std::string_view(fdst).starts_with("FDST")) {
                const std::uint32_t pairsAt = be32(std::string_view(fdst).substr(4));
                const std::uint32_t flows = be32(std::string_view(fdst).substr(8));
                if (flows >= 1 && flows <= 1024 && pairsAt >= 12
                    && pairsAt + 8ull * flows <= fdst.size()) {
                    const std::uint32_t flowStart = be32(std::string_view(fdst).substr(pairsAt));
                    const std::uint32_t flowEnd = be32(std::string_view(fdst).substr(pairsAt + 4));
                    if (flowStart <= flowEnd && flowEnd <= html.size()) {
                        flow = std::string_view(html).substr(flowStart, flowEnd - flowStart);
                        flowKnown = true;
                    }
                }
            }
        }
        std::vector<IndxEntry> skeletons;
        std::vector<IndxEntry> fragments;
        std::string spliced;
        if (flowKnown
            && parseIndx(base, book.skeletonIndex, records, recordSize, readRecord,
                   10000, skeletons)
            && parseIndx(base, book.fragmentIndex, records, recordSize, readRecord,
                   100000, fragments)
            && reconstructKf8(flow, skeletons, fragments, spliced)) {
            html = std::move(spliced);
        } else {
            // No index, or one that does not fit the text: the raw
            // order (skeletons and fragments as stored) still reads,
            // and the front matter says that is what it is.
            html = std::string(flow);
            note = "结构重构失败，按原始顺序显示";
        }
        if (html.empty())
            return Status::NoText;
    }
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
        if (number == 0 || !firstImage)
            return StructImages::placeholder(ImageReason::Failed);
        return pictureAt(*firstImage + number - 1);
    };

    if (!title.empty())
        made.add(Kind::Heading, 1, title);
    if (coverRecord) {
        const StructImageRef cover = pictureAt(*coverRecord);
        made.add(Kind::Image, 0, {}, cover.index, cover.reason);
    }
    for (const std::string& author : meta.authors)
        made.add(Kind::Note, 0, author);
    if (!meta.publisher.empty())
        made.add(Kind::Note, 0, meta.publisher);
    if (!meta.description.empty())
        made.add(Kind::Note, 0, meta.description);
    if (!note.empty())
        made.add(Kind::Note, 0, note);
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

// The PDF a print-replica book (.azw4) carries in its records. The
// records holding it are whole when the book's text records carry no
// trailing data: the PDF is then one stretch of the file, from its
// %PDF- to its last %%EOF, and is read where it lies. With trailing
// data flagged, each record's share is stripped of it and the shares
// spliced in memory (capped; past the cap Unsupported, said among
// the facts). The mobi type is not gated on -- a print replica's
// value is not one this reader can name with certainty -- the PDF
// in the records is the mark; a book with none is Unsupported.
Status locateAzw4Pdf(Source& source, Azw4Pdf& out)
{
    out = {};
    constexpr std::size_t kMaxSplicedPdf = 256u << 20;
    const std::uint64_t fileSize = source.size();
    if (fileSize < kPalmDbHeader)
        return Status::Broken;
    std::string head(kPalmDbHeader, '\0');
    if (!source.readExact(0, head.data(), head.size()))
        return Status::Broken;
    if (std::string_view(head).substr(60, 8) != "BOOKMOBI")
        return Status::Unsupported; // not a Mobipocket book at all
    const std::uint32_t records = be16(std::string_view(head).substr(76));
    if (records < 2 || kPalmDbHeader + 8ull * records > fileSize)
        return Status::Broken;
    std::string table(static_cast<std::size_t>(8ull * records), '\0');
    if (!source.readExact(kPalmDbHeader, table.data(), table.size()))
        return Status::Broken;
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
    // Record 0's word on it: DRM first (never decrypted, whatever
    // PDF-shaped bytes the records hold), then whether its records
    // carry trailing data to strip. A short or absent MOBI header
    // says neither; the records are then taken whole.
    std::uint32_t extraFlags = 0;
    if (recordSize(0) >= 16) {
        std::string record0(static_cast<std::size_t>(
                                std::min<std::uint64_t>(recordSize(0), 256)),
            '\0');
        if (!source.readExact(offsets[0], record0.data(), record0.size()))
            return Status::Broken;
        if (be16(std::string_view(record0).substr(12)) != 0)
            return Status::Encrypted;
        if (record0.size() >= 24 && std::string_view(record0).substr(16, 4) == "MOBI") {
            const std::uint32_t headerLength = be32(std::string_view(record0).substr(20));
            if (240 + 4 <= record0.size() && 240 - 16 + 4 <= headerLength)
                extraFlags = be32(std::string_view(record0).substr(240)) & 0xFFFFu;
        }
    }
    // A needle in the file from `from`, chunked so a book-sized PDF
    // is never held whole to be searched; the first hit, or the last
    // when `last` (a PDF's %%EOF is its last one: streams may hold
    // the same bytes earlier). npos when there is none; a read that
    // fails is npos too, and the caller tells damage from absence
    // by whether the needle had to be there.
    const auto search = [&](std::uint64_t from, std::string_view needle, bool last) {
        constexpr std::size_t kChunk = 1u << 20;
        std::uint64_t found = std::string_view::npos;
        std::string carry; // the chunk's tail, for a needle across chunks
        for (std::uint64_t at = from; at < fileSize;) {
            const std::size_t take = static_cast<std::size_t>(
                std::min<std::uint64_t>(kChunk, fileSize - at));
            std::string chunk(carry.size() + take, '\0');
            if (!source.readExact(at, chunk.data() + carry.size(), take))
                return found;
            std::memcpy(chunk.data(), carry.data(), carry.size());
            const std::uint64_t base = at - carry.size();
            for (std::size_t pos = chunk.find(needle); pos != std::string::npos;
                 pos = chunk.find(needle, pos + 1)) {
                found = base + pos;
                if (!last)
                    return found;
            }
            carry = chunk.size() >= needle.size() - 1
                ? chunk.substr(chunk.size() - (needle.size() - 1))
                : chunk;
            at += take;
        }
        return found;
    };
    const std::uint64_t pdfAt = search(offsets[1], "%PDF-", false);
    if (pdfAt == std::string_view::npos)
        return Status::Unsupported; // no PDF in its records
    if (extraFlags == 0) {
        // Whole records: one stretch of the file, read in place.
        const std::uint64_t eofAt = search(pdfAt, "%%EOF", true);
        if (eofAt == std::string_view::npos)
            return Status::Broken; // a PDF with no end: damaged
        out.offset = pdfAt;
        out.length = eofAt + 5 - pdfAt;
        return Status::Ok;
    }
    // Shares with trailing data: stripped and spliced, to the
    // %%EOF that ends it (which may itself straddle two shares).
    std::uint32_t at = 1;
    while (at + 1 < records && offsets[at + 1] <= pdfAt)
        ++at;
    std::string bytes;
    for (; at < records; ++at) {
        if (recordSize(at) > kMaxSplicedPdf)
            return Status::Unsupported; // one share alone past the cap
        std::string record(static_cast<std::size_t>(recordSize(at)), '\0');
        if (!record.empty() && !source.readExact(offsets[at], record.data(), record.size()))
            return Status::Broken;
        const std::size_t trailing = trailingBytes(record, extraFlags);
        if (trailing == std::string_view::npos)
            return Status::Broken; // the tail is mis-sized: not trusted
        std::string_view share = std::string_view(record).substr(0, record.size() - trailing);
        if (pdfAt > offsets[at]) { // the first share may begin before the PDF
            if (pdfAt - offsets[at] > share.size())
                return Status::Broken; // the %PDF- was in trailing data, not the PDF
            share = share.substr(static_cast<std::size_t>(pdfAt - offsets[at]));
        }
        if (share.size() > kMaxSplicedPdf - bytes.size())
            return Status::Unsupported; // past the spliced cap, said so
        const std::size_t searchFrom = bytes.size() > 4 ? bytes.size() - 4 : 0;
        bytes.append(share);
        if (const std::size_t eof = bytes.find("%%EOF", searchFrom);
            eof != std::string::npos) {
            bytes.resize(eof + 5);
            out.bytes = std::move(bytes);
            return Status::Ok;
        }
    }
    return Status::Broken; // the records end before the PDF does
}

} // namespace ws::extract
