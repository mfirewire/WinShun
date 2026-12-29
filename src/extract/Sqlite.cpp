#include "Sqlite.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace ws::extract {
namespace {

// Caps (the plan's, on top of the table protocol's): a sheet is a table's
// first rows, not a database tool.
constexpr std::size_t kMaxDataRows = 1'000;
constexpr std::size_t kMaxDisplayCols = 256; // the rowid column included
constexpr std::size_t kMaxCellChars = 512;
constexpr std::size_t kMaxSheetNameBytes = 128;
constexpr std::size_t kMaxSchemaEntries = 10'000;
constexpr std::size_t kMaxSqlBytes = 64u << 10; // for the column-name reading
constexpr std::size_t kMaxSchemaSqlBytes = 8u << 20; // every table's sql kept, together
constexpr int kMaxDepth = 64;
constexpr std::uint64_t kMaxPayloadBytes = 16ull << 20; // one record
constexpr std::size_t kMaxSerialTypes = 4'096;
constexpr std::size_t kMaxOverflowPages = 1'024;
constexpr std::size_t kMaxViewRows = 1'000;

std::uint16_t be16(std::string_view bytes, std::size_t at)
{
    return static_cast<std::uint16_t>((static_cast<unsigned char>(bytes[at]) << 8)
        | static_cast<unsigned char>(bytes[at + 1]));
}

std::uint32_t be32(std::string_view bytes, std::size_t at)
{
    return (static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[at])) << 24)
        | (static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[at + 1])) << 16)
        | (static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[at + 2])) << 8)
        | static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[at + 3]));
}

// A SQLite varint at `at`, within [at, limit): its value and byte count,
// or false past nine bytes or the limit.
bool varint(std::string_view bytes, std::size_t at, std::size_t limit, std::uint64_t& value, std::size_t& used)
{
    value = 0;
    for (std::size_t i = 0; i < 9; ++i) {
        if (at + i >= limit)
            return false;
        const auto byte = static_cast<unsigned char>(bytes[at + i]);
        if (i == 8) {
            value = (value << 8) | byte;
            used = 9;
            return true;
        }
        value = (value << 7) | (byte & 0x7F);
        if ((byte & 0x80) == 0) {
            used = i + 1;
            return true;
        }
    }
    return false;
}

void appendUtf8(std::string& out, std::uint32_t cp)
{
    if (cp < 0x80) {
        out += static_cast<char>(cp);
    } else if (cp < 0x800) {
        out += static_cast<char>(0xC0 | (cp >> 6));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += static_cast<char>(0xE0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (cp >> 18));
        out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
}

constexpr std::string_view kReplacement = "\xEF\xBF\xBD"; // U+FFFD

// UTF-8 made valid: each byte that is no part of a sound sequence (overlong
// and surrogate forms included) becomes U+FFFD.
std::string sanitizeUtf8(std::string_view in)
{
    std::string out;
    out.reserve(in.size());
    std::size_t i = 0;
    while (i < in.size()) {
        const auto lead = static_cast<unsigned char>(in[i]);
        if (lead < 0x80) {
            out += in[i++];
            continue;
        }
        std::size_t length = 0;
        std::uint32_t cp = 0;
        std::uint32_t least = 0;
        if ((lead & 0xE0) == 0xC0) {
            length = 2;
            cp = lead & 0x1F;
            least = 0x80;
        } else if ((lead & 0xF0) == 0xE0) {
            length = 3;
            cp = lead & 0x0F;
            least = 0x800;
        } else if ((lead & 0xF8) == 0xF0) {
            length = 4;
            cp = lead & 0x07;
            least = 0x10000;
        }
        bool sound = length != 0 && i + length <= in.size();
        if (sound) {
            for (std::size_t k = 1; k < length; ++k) {
                const auto next = static_cast<unsigned char>(in[i + k]);
                if ((next & 0xC0) != 0x80) {
                    sound = false;
                    break;
                }
                cp = (cp << 6) | (next & 0x3F);
            }
        }
        if (!sound || cp < least || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) {
            out += kReplacement;
            ++i;
            continue;
        }
        out.append(in.substr(i, length));
        i += length;
    }
    return out;
}

// UTF-16 (either order) to UTF-8: a lone surrogate becomes U+FFFD, an odd
// trailing byte is dropped.
std::string utf16ToUtf8(std::string_view in, bool bigEndian)
{
    const auto unit = [&](std::size_t at) {
        const auto a = static_cast<unsigned char>(in[at]);
        const auto b = static_cast<unsigned char>(in[at + 1]);
        return static_cast<std::uint16_t>(bigEndian ? (a << 8) | b : (b << 8) | a);
    };
    std::string out;
    std::size_t i = 0;
    while (i + 2 <= in.size()) {
        const std::uint16_t first = unit(i);
        i += 2;
        if (first >= 0xD800 && first <= 0xDBFF) {
            if (i + 2 <= in.size()) {
                const std::uint16_t second = unit(i);
                if (second >= 0xDC00 && second <= 0xDFFF) {
                    i += 2;
                    appendUtf8(out, 0x10000 + ((first - 0xD800) << 10) + (second - 0xDC00));
                    continue;
                }
            }
            out += kReplacement;
        } else if (first >= 0xDC00 && first <= 0xDFFF) {
            out += kReplacement;
        } else {
            appendUtf8(out, first);
        }
    }
    return out;
}

// A cell's text as shown: valid UTF-8 on one line (controls become spaces),
// a leading BOM dropped, cut at the character cap with an ellipsis.
std::string cleanCell(std::string utf8, bool cut = true, bool keepNewlines = false)
{
    utf8 = sanitizeUtf8(utf8);
    if (utf8.starts_with("\xEF\xBB\xBF"))
        utf8.erase(0, 3);
    std::string out;
    std::size_t chars = 0;
    for (std::size_t i = 0; i < utf8.size();) {
        const auto lead = static_cast<unsigned char>(utf8[i]);
        const std::size_t length = lead < 0x80 ? 1 : (lead & 0xE0) == 0xC0 ? 2 : (lead & 0xF0) == 0xE0 ? 3 : 4;
        std::uint32_t cp = lead & (length == 1 ? 0x7F : length == 2 ? 0x1F : length == 3 ? 0x0F : 0x07);
        for (std::size_t k = 1; k < length && i + k < utf8.size(); ++k)
            cp = (cp << 6) | (static_cast<unsigned char>(utf8[i + k]) & 0x3F);
        if (cut && chars == kMaxCellChars) {
            out += "\xE2\x80\xA6"; // …
            return out;
        }
        if ((cp < 0x20 && !(keepNewlines && cp == '\n')) || (cp >= 0x7F && cp <= 0x9F))
            out += ' ';
        else
            out.append(utf8.substr(i, length));
        i += length;
        ++chars;
    }
    return out;
}

std::string lowerAscii(std::string_view in)
{
    std::string out(in);
    for (char& c : out)
        if (c >= 'A' && c <= 'Z')
            c = static_cast<char>(c - 'A' + 'a');
    return out;
}

std::string_view trimmed(std::string_view in)
{
    const auto space = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v'; };
    while (!in.empty() && space(in.front()))
        in.remove_prefix(1);
    while (!in.empty() && space(in.back()))
        in.remove_suffix(1);
    return in;
}

// The word at the start (letters, digits, underscore, $), lowercased, and
// where it ends.
std::pair<std::string, std::size_t> firstWord(std::string_view in)
{
    std::size_t end = 0;
    while (end < in.size()) {
        const char c = in[end];
        const bool word = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'
            || c == '$' || static_cast<unsigned char>(c) >= 0x80;
        if (!word)
            break;
        ++end;
    }
    return {lowerAscii(in.substr(0, end)), end};
}

// The end of a quoted run starting at `at` (single, double, backtick or
// bracket), past its close; the run's end when it never closes.
std::size_t quotedEnd(std::string_view in, std::size_t at)
{
    const char open = in[at];
    const char close = open == '[' ? ']' : open;
    std::size_t i = at + 1;
    while (i < in.size()) {
        if (in[i] == close) {
            if (close != ']' && i + 1 < in.size() && in[i + 1] == close) {
                i += 2; // a doubled quote inside
                continue;
            }
            return i + 1;
        }
        ++i;
    }
    return in.size();
}

// The end of a SQL comment starting at `at` (/*...*/ or -- to line
// end), or npos when none starts there. An unterminated block
// comment runs to the end. SQLite comments do not nest.
std::size_t commentEnd(std::string_view in, std::size_t at)
{
    if (at + 1 >= in.size())
        return std::string_view::npos;
    if (in[at] == '/' && in[at + 1] == '*') {
        const std::size_t close = in.find("*/", at + 2);
        return close == std::string_view::npos ? in.size() : close + 2;
    }
    if (in[at] == '-' && in[at + 1] == '-') {
        const std::size_t eol = in.find('\n', at + 2);
        return eol == std::string_view::npos ? in.size() : eol;
    }
    return std::string_view::npos;
}

// Past any run of whitespace and comments: comments stand where
// whitespace stands in the stored DDL.
std::size_t skipSpaceAndComments(std::string_view in, std::size_t at)
{
    for (;;) {
        while (at < in.size() && (in[at] == ' ' || in[at] == '\t' || in[at] == '\r' || in[at] == '\n'
                   || in[at] == '\f' || in[at] == '\v'))
            ++at;
        const std::size_t end = commentEnd(in, at);
        if (end == std::string_view::npos)
            return at;
        at = end;
    }
}

bool phraseWordChar(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'
        || c == '$';
}

// `phrase` (lowercase words, single spaces) matched at `at` as whole
// words, the words apart by any run of whitespace (the stored DDL is the
// author's own spacing, newlines included): where the match ends, or
// npos. The caller keeps `at` itself outside quotes.
std::size_t phraseEndAt(std::string_view in, std::size_t at, std::string_view phrase)
{
    if (at > 0 && phraseWordChar(in[at - 1]))
        return std::string_view::npos;
    std::size_t i = at;
    std::size_t word = 0;
    while (word < phrase.size()) {
        const std::size_t space = phrase.find(' ', word);
        const std::string_view part = phrase.substr(word,
            space == std::string_view::npos ? std::string_view::npos : space - word);
        if (word > 0) {
            const std::size_t run = i;
            i = skipSpaceAndComments(in, i);
            if (i == run)
                return std::string_view::npos; // the words stand apart
        }
        if (i + part.size() > in.size() || lowerAscii(in.substr(i, part.size())) != part)
            return std::string_view::npos;
        i += part.size();
        word = space == std::string_view::npos ? phrase.size() : space + 1;
    }
    if (i < in.size() && phraseWordChar(in[i]))
        return std::string_view::npos;
    return i;
}

// The first `phrase` standing in `in` as whole words outside quotes
// (a literal 'primary key' or a quoted name is not the phrase): its
// start and end, or npos.
std::pair<std::size_t, std::size_t> findPhrase(std::string_view in, std::string_view phrase)
{
    for (std::size_t i = 0; i < in.size();) {
        const char c = in[i];
        if (c == '\'' || c == '"' || c == '`' || c == '[') {
            i = quotedEnd(in, i);
            continue;
        }
        if (const std::size_t end = commentEnd(in, i); end != std::string_view::npos) {
            i = end;
            continue;
        }
        if (const std::size_t end = phraseEndAt(in, i, phrase); end != std::string_view::npos)
            return {i, end};
        ++i;
    }
    return {std::string_view::npos, std::string_view::npos};
}

bool hasPhrase(std::string_view in, std::string_view phrase)
{
    return findPhrase(in, phrase).first != std::string_view::npos;
}

struct Value {
    enum class Kind { Null, Int, Real, Text, Blob, Placeholder };
    Kind kind = Kind::Null;
    std::int64_t integer = 0;
    double real = 0;
    std::string text; // Text: UTF-8 as stored (cleaned when shown)
    std::uint64_t blobBytes = 0;
};

struct Row {
    std::int64_t rowid = 0;
    std::vector<Value> values; // the first kMaxDisplayCols at most
    std::size_t columns = 0; // the record's own column count
};

struct Walk {
    int skippedCells = 0;
    int skippedRows = 0;
    bool corrupt = false; // a page, child or cell bound did not hold
    bool tooDeep = false;
    bool wrongKind = false; // an index page inside a table tree
    bool stopped = false; // the caller asked to stop (its cap)
};

struct Db {
    std::string bytes;
    std::uint32_t pageSize = 0;
    std::uint32_t usable = 0; // pageSize - reserved
    std::uint32_t pageCount = 0;
    int encoding = 1; // 1 UTF-8, 2 UTF-16le, 3 UTF-16be
    std::size_t textCap = 4096; // raw bytes kept per text value (512 shown chars)
    std::unordered_set<std::uint32_t> visited; // every page read, overflow too

    std::string_view page(std::uint32_t number) const
    {
        return std::string_view(bytes).substr(static_cast<std::size_t>(number - 1) * pageSize, pageSize);
    }

    std::string decodeText(std::string_view raw) const
    {
        if (encoding == 2)
            return utf16ToUtf8(raw, false);
        if (encoding == 3)
            return utf16ToUtf8(raw, true);
        return std::string(raw);
    }

    // One record from a payload (perhaps only its local part, when its
    // overflow chain failed: the values past what arrived are placeholders).
    // False: no sound record (a reserved serial type, a header past the
    // payload, more columns than the cap).
    bool record(std::string_view payload, std::uint64_t declared, Row& row) const
    {
        std::uint64_t headerBytes = 0;
        std::size_t used = 0;
        if (!varint(payload, 0, payload.size(), headerBytes, used) || headerBytes < used || headerBytes > declared)
            return false;
        std::vector<std::uint64_t> serials;
        std::size_t at = used;
        while (at < headerBytes) {
            if (at >= payload.size())
                return false; // the header itself did not arrive
            std::uint64_t serial = 0;
            std::size_t took = 0;
            if (!varint(payload, at, static_cast<std::size_t>(std::min<std::uint64_t>(headerBytes, payload.size())),
                    serial, took))
                return false;
            at += took;
            if (serial == 10 || serial == 11)
                return false;
            serials.push_back(serial);
            if (serials.size() > kMaxSerialTypes)
                return false;
        }
        if (at != headerBytes)
            return false;
        row.columns = serials.size();
        std::uint64_t offset = headerBytes;
        for (const std::uint64_t serial : serials) {
            std::uint64_t size = 0;
            Value value;
            if (serial == 0) {
                value.kind = Value::Kind::Null;
            } else if (serial >= 1 && serial <= 6) {
                static constexpr std::uint64_t kSizes[] = {1, 2, 3, 4, 6, 8};
                size = kSizes[serial - 1];
                value.kind = Value::Kind::Int;
            } else if (serial == 7) {
                size = 8;
                value.kind = Value::Kind::Real;
            } else if (serial == 8 || serial == 9) {
                value.kind = Value::Kind::Int;
                value.integer = serial == 9 ? 1 : 0;
            } else if (serial % 2 == 0) {
                size = (serial - 12) / 2;
                value.kind = Value::Kind::Blob;
                value.blobBytes = size;
            } else {
                size = (serial - 13) / 2;
                value.kind = Value::Kind::Text;
            }
            if (offset > declared || size > declared - offset)
                return false;
            if (row.values.size() < kMaxDisplayCols) {
                if (size > 0 && (offset >= payload.size() || size > payload.size() - offset)) {
                    value = {};
                    value.kind = Value::Kind::Placeholder; // its overflow did not arrive
                } else if (value.kind == Value::Kind::Int && size > 0) {
                    std::uint64_t bits = 0;
                    for (std::uint64_t i = 0; i < size; ++i)
                        bits = (bits << 8) | static_cast<unsigned char>(payload[static_cast<std::size_t>(offset + i)]);
                    if (size < 8 && (bits & (1ull << (size * 8 - 1))) != 0)
                        bits |= ~0ull << (size * 8);
                    value.integer = static_cast<std::int64_t>(bits);
                } else if (value.kind == Value::Kind::Real) {
                    std::uint64_t bits = 0;
                    for (int i = 0; i < 8; ++i)
                        bits = (bits << 8) | static_cast<unsigned char>(payload[static_cast<std::size_t>(offset) + i]);
                    std::memcpy(&value.real, &bits, 8);
                } else if (value.kind == Value::Kind::Text) {
                    value.text = decodeText(payload.substr(static_cast<std::size_t>(offset),
                        static_cast<std::size_t>(std::min<std::uint64_t>(size, textCap))));
                }
                row.values.push_back(std::move(value));
            }
            offset += size;
        }
        return true;
    }

    // A leaf cell's payload: its local part, then its overflow chain. The
    // row is kept with placeholders when the chain fails (`whole` false).
    std::string payloadOf(std::string_view pageBytes, std::size_t at, std::size_t limit, std::uint64_t declared,
        bool& whole)
    {
        whole = true;
        const std::uint64_t usable64 = usable;
        const std::uint64_t x = usable64 - 35;
        std::uint64_t local = declared;
        if (declared > x) {
            const std::uint64_t m = ((usable64 - 12) * 32 / 255) - 23;
            const std::uint64_t k = m + ((declared - m) % (usable64 - 4));
            local = k <= x ? k : m;
        }
        if (at > limit || local > limit - at || (declared > x && limit - at - local < 4)) {
            whole = false;
            return {};
        }
        std::string out(pageBytes.substr(at, static_cast<std::size_t>(local)));
        if (declared <= x)
            return out;
        std::uint32_t next = be32(pageBytes, at + static_cast<std::size_t>(local));
        std::size_t chain = 0;
        while (out.size() < declared) {
            if (next == 0 || next > pageCount || visited.count(next) != 0 || chain >= kMaxOverflowPages) {
                whole = false;
                return out;
            }
            visited.insert(next);
            ++chain;
            const std::string_view over = page(next);
            next = be32(over, 0);
            const std::size_t take = static_cast<std::size_t>(
                std::min<std::uint64_t>(usable - 4, declared - out.size()));
            out.append(over.substr(4, take));
        }
        return out;
    }

    // A table b-tree in rowid order, iteratively. `take` returns false to
    // stop (its cap reached).
    Walk walk(std::uint32_t root, const std::function<bool(Row&&)>& take)
    {
        Walk result;
        struct Frame {
            std::vector<std::uint32_t> children;
            std::size_t next = 0;
            int depth = 1;
        };
        std::vector<Frame> stack;
        std::uint32_t pending = root;
        int pendingDepth = 1;
        bool havePending = true;
        while (havePending || !stack.empty()) {
            if (!havePending) {
                Frame& frame = stack.back();
                if (frame.next >= frame.children.size()) {
                    stack.pop_back();
                    continue;
                }
                pending = frame.children[frame.next++];
                pendingDepth = frame.depth + 1;
                havePending = true;
            }
            havePending = false;
            if (pendingDepth > kMaxDepth) {
                result.tooDeep = true;
                result.corrupt = true;
                continue;
            }
            if (pending == 0 || pending > pageCount || visited.count(pending) != 0) {
                result.corrupt = true;
                continue;
            }
            visited.insert(pending);
            const std::string_view bytes = page(pending);
            const std::size_t headAt = pending == 1 ? 100 : 0;
            if (headAt + 8 > usable) {
                result.corrupt = true;
                continue;
            }
            const auto kind = static_cast<unsigned char>(bytes[headAt]);
            if (kind == 0x02 || kind == 0x0A) {
                result.wrongKind = true;
                result.corrupt = true;
                continue;
            }
            if (kind != 0x05 && kind != 0x0D) {
                result.corrupt = true;
                continue;
            }
            const bool interior = kind == 0x05;
            const std::size_t headerBytes = interior ? 12 : 8;
            if (headAt + headerBytes > usable) {
                result.corrupt = true;
                continue;
            }
            const std::uint32_t cells = be16(bytes, headAt + 3); // 0 is 0, even on a 64K page
            std::uint32_t contentAt = be16(bytes, headAt + 5);
            if (contentAt == 0) {
                if (pageSize != 65536) {
                    result.corrupt = true;
                    continue;
                }
                contentAt = 65536;
            }
            const std::size_t pointersAt = headAt + headerBytes;
            if (cells > (usable - pointersAt) / 2 || pointersAt + 2ull * cells > contentAt) {
                result.corrupt = true; // the pointer array itself does not fit
                continue;
            }
            std::vector<std::uint16_t> offsets;
            offsets.reserve(cells);
            std::unordered_set<std::uint16_t> seen;
            for (std::uint32_t i = 0; i < cells; ++i) {
                const std::uint16_t offset = be16(bytes, pointersAt + 2ull * i);
                if (offset < pointersAt + 2ull * cells || offset >= usable || seen.count(offset) != 0) {
                    ++result.skippedCells;
                    continue;
                }
                seen.insert(offset);
                offsets.push_back(offset);
            }
            if (interior) {
                Frame frame;
                frame.depth = pendingDepth;
                frame.children.reserve(offsets.size() + 1);
                for (const std::uint16_t offset : offsets) {
                    if (offset + 4u > usable) {
                        ++result.skippedCells;
                        continue;
                    }
                    std::uint64_t key = 0;
                    std::size_t used = 0;
                    if (!varint(bytes, offset + 4, usable, key, used)) {
                        ++result.skippedCells;
                        continue;
                    }
                    frame.children.push_back(be32(bytes, offset));
                }
                frame.children.push_back(be32(bytes, headAt + 8)); // the rightmost child
                stack.push_back(std::move(frame));
                continue;
            }
            for (const std::uint16_t offset : offsets) {
                std::uint64_t declared = 0;
                std::uint64_t rowidBits = 0;
                std::size_t used = 0;
                std::size_t at = offset;
                if (!varint(bytes, at, usable, declared, used)) {
                    ++result.skippedCells;
                    continue;
                }
                at += used;
                if (!varint(bytes, at, usable, rowidBits, used)) {
                    ++result.skippedCells;
                    continue;
                }
                at += used;
                if (declared > kMaxPayloadBytes) {
                    ++result.skippedRows; // not materialised
                    continue;
                }
                bool whole = true;
                std::string payload = payloadOf(bytes, at, usable, declared, whole);
                if (payload.empty() && declared > 0 && !whole) {
                    ++result.skippedCells;
                    continue;
                }
                Row row;
                row.rowid = static_cast<std::int64_t>(rowidBits);
                if (!record(payload, declared, row)) {
                    ++result.skippedRows;
                    continue;
                }
                if (!take(std::move(row))) {
                    result.stopped = true;
                    return result;
                }
            }
        }
        return result;
    }
};

// The CREATE TABLE reading: column names, a literal default per column, the
// INTEGER PRIMARY KEY alias column, GENERATED and WITHOUT ROWID. Shallow by
// design: what it cannot tell, it leaves unnamed rather than misaligned.
struct Ddl {
    std::vector<std::string> names;
    std::vector<std::string> defaults; // a literal's shown form, "" for none
    int alias = -1; // the rowid alias column, -1 for none told apart
    bool generated = false;
    bool withoutRowid = false;
    bool virtualTable = false;
    bool read = false; // a parenthesised column list was found
};

// Split at top-level commas (parentheses, quotes and comments
// respected: a comma inside a comment separates nothing).
std::vector<std::string_view> splitTop(std::string_view in)
{
    std::vector<std::string_view> parts;
    int depth = 0;
    std::size_t start = 0;
    for (std::size_t i = 0; i < in.size();) {
        const char c = in[i];
        if (c == '\'' || c == '"' || c == '`' || c == '[') {
            i = quotedEnd(in, i);
            continue;
        }
        if (const std::size_t end = commentEnd(in, i); end != std::string_view::npos) {
            i = end;
            continue;
        }
        if (c == '(')
            ++depth;
        else if (c == ')')
            --depth;
        else if (c == ',' && depth == 0) {
            parts.push_back(in.substr(start, i - start));
            start = i + 1;
        }
        ++i;
    }
    parts.push_back(in.substr(start));
    return parts;
}

std::string unquote(std::string_view in)
{
    if (in.size() < 2)
        return std::string(in);
    const char open = in.front();
    if (open != '"' && open != '`' && open != '[' && open != '\'')
        return std::string(in);
    const char close = open == '[' ? ']' : open;
    std::string out;
    for (std::size_t i = 1; i + 1 < in.size(); ++i) {
        if (in[i] == close && close != ']' && in[i + 1] == close)
            ++i; // one of the pair
        out += in[i];
    }
    return out;
}

// A literal DEFAULT's shown form, or "" when it is no literal (an
// expression is not evaluated).
std::string literalDefault(std::string_view rest)
{
    // The DEFAULT keyword outside quotes: a CHECK literal naming it
    // ('default 5') is not a default.
    const auto [at, after] = findPhrase(rest, "default");
    if (at == std::string_view::npos)
        return {};
    std::string_view value = trimmed(rest.substr(skipSpaceAndComments(rest, after)));
    if (value.starts_with('(')) {
        int depth = 0;
        std::size_t i = 0;
        for (; i < value.size(); ++i) {
            const char c = value[i];
            if (c == '\'' || c == '"' || c == '`' || c == '[') {
                i = quotedEnd(value, i) - 1;
                continue;
            }
            if (const std::size_t end = commentEnd(value, i); end != std::string_view::npos) {
                i = end - 1; // the loop's ++i lands past the comment
                continue;
            }
            if (c == '(')
                ++depth;
            else if (c == ')' && --depth == 0)
                break;
        }
        if (depth != 0)
            return {};
        const std::size_t inner = skipSpaceAndComments(value, 1);
        value = trimmed(value.substr(inner, i - inner));
    }
    if (value.starts_with('\'')) {
        const std::size_t end = quotedEnd(value, 0);
        return cleanCell(unquote(value.substr(0, end)));
    }
    const auto [word, wordEnd] = firstWord(value);
    if (word == "null")
        return {};
    if (word == "true")
        return "1";
    if (word == "false")
        return "0";
    // A number, signed, as written.
    std::size_t i = 0;
    if (i < value.size() && (value[i] == '+' || value[i] == '-'))
        ++i;
    bool digit = false;
    bool dot = false;
    for (; i < value.size(); ++i) {
        const char c = value[i];
        if (c >= '0' && c <= '9')
            digit = true;
        else if (c == '.' && !dot)
            dot = true;
        else if ((c == 'e' || c == 'E') && digit) {
            if (i + 1 < value.size() && (value[i + 1] == '+' || value[i + 1] == '-'))
                ++i;
        } else
            break;
    }
    if (!digit)
        return {};
    return std::string(value.substr(0, i));
    (void)wordEnd;
}

Ddl readDdl(std::string_view sql)
{
    Ddl ddl;
    const std::string_view head = trimmed(sql);
    // Anchored at the statement's head: a table merely named
    // "create virtual table" is a table, its rows shown.
    ddl.virtualTable = phraseEndAt(head, 0, "create virtual table") != std::string_view::npos;
    if (sql.size() > kMaxSqlBytes)
        return ddl; // too long to read shallowly: colN names
    // The column list: the first '(' and its match, comments skipped
    // (a '(' inside one opens nothing).
    std::size_t open = std::string_view::npos;
    for (std::size_t i = 0; i < sql.size();) {
        const char c = sql[i];
        if (c == '\'' || c == '"' || c == '`' || c == '[') {
            i = quotedEnd(sql, i);
            continue;
        }
        if (const std::size_t end = commentEnd(sql, i); end != std::string_view::npos) {
            i = end;
            continue;
        }
        if (c == '(') {
            open = i;
            break;
        }
        ++i;
    }
    if (open == std::string_view::npos)
        return ddl;
    int depth = 0;
    std::size_t close = std::string_view::npos;
    for (std::size_t i = open; i < sql.size();) {
        const char c = sql[i];
        if (c == '\'' || c == '"' || c == '`' || c == '[') {
            i = quotedEnd(sql, i);
            continue;
        }
        if (const std::size_t end = commentEnd(sql, i); end != std::string_view::npos) {
            i = end;
            continue;
        }
        if (c == '(')
            ++depth;
        else if (c == ')' && --depth == 0) {
            close = i;
            break;
        }
        ++i;
    }
    if (close == std::string_view::npos)
        return ddl;
    ddl.read = true;
    ddl.withoutRowid = hasPhrase(sql.substr(close + 1), "without rowid");
    ddl.generated = hasPhrase(sql, "generated always");
    bool tablePrimaryKey = false;
    std::vector<int> aliasCandidates;
    for (const std::string_view part : splitTop(sql.substr(open + 1, close - open - 1))) {
        const std::string_view segment = trimmed(part.substr(skipSpaceAndComments(part, 0)));
        if (segment.empty())
            continue;
        const auto [word, wordEnd] = firstWord(segment);
        if (word == "primary" || word == "foreign" || word == "check" || word == "unique"
            || word == "constraint" || word == "exclude") {
            if (word == "primary")
                tablePrimaryKey = true;
            continue;
        }
        std::string name;
        std::string_view rest;
        const char lead = segment.front();
        if (lead == '"' || lead == '`' || lead == '[' || lead == '\'') {
            const std::size_t end = quotedEnd(segment, 0);
            name = unquote(segment.substr(0, end));
            rest = trimmed(segment.substr(skipSpaceAndComments(segment, end)));
        } else if (wordEnd > 0) {
            name = std::string(segment.substr(0, wordEnd));
            rest = trimmed(segment.substr(skipSpaceAndComments(segment, wordEnd)));
        } else {
            continue;
        }
        const int column = static_cast<int>(ddl.names.size());
        ddl.names.push_back(cleanCell(name));
        ddl.defaults.push_back(literalDefault(rest));
        // The alias: the type word exactly INTEGER (no length), PRIMARY KEY
        // in the definition, and no DESC right after it.
        const auto [type, typeEnd] = firstWord(rest);
        const auto [keyAt, keyAfter] = findPhrase(rest, "primary key");
        if (type == "integer"
            && !rest.substr(skipSpaceAndComments(rest, typeEnd)).starts_with('(')
            && keyAt != std::string_view::npos) {
            const std::string_view after = trimmed(rest.substr(skipSpaceAndComments(rest, keyAfter)));
            if (firstWord(after).first != "desc")
                aliasCandidates.push_back(column);
        }
    }
    if (!tablePrimaryKey && !ddl.generated && aliasCandidates.size() == 1)
        ddl.alias = aliasCandidates.front();
    return ddl;
}

std::string shownValue(const Value& value)
{
    switch (value.kind) {
    case Value::Kind::Null:
        return {};
    case Value::Kind::Int:
        return std::to_string(value.integer);
    case Value::Kind::Real: {
        if (std::isnan(value.real))
            return {}; // SQLite stores NaN as NULL; a crafted file shows empty
        char buffer[64];
        const auto [end, error] = std::to_chars(buffer, buffer + sizeof buffer, value.real,
            std::chars_format::general, 15);
        return error == std::errc() ? std::string(buffer, end) : std::string();
    }
    case Value::Kind::Text:
        return cleanCell(value.text);
    case Value::Kind::Blob:
        return "[blob " + std::to_string(value.blobBytes) + " \xE5\xAD\x97\xE8\x8A\x82]"; // [blob N 字节]
    case Value::Kind::Placeholder:
        return "[\xE5\x86\x85\xE5\xAE\xB9\xE8\xBF\x87\xE9\x95\xBF]"; // [内容过长]
    }
    return {};
}

struct SchemaEntry {
    std::string type;
    std::string name;
    std::int64_t rootpage = 0;
    bool rootpageIsInt = false;
    std::string sql;
    // The DDL reading's verdicts, taken before the sql budget may clear
    // the sql: a cleared entry still knows what it is, only its column
    // names fall back to colN.
    bool virtualTable = false;
    bool withoutRowid = false;
    bool generated = false;
    int alias = -1;
};

// A sheet name within the byte cap: the base cut at a UTF-8 boundary with
// an ellipsis, the suffix and a dedup number counted in the cap.
std::string sheetName(std::string base, const std::string& suffix, int sheetIndex,
    std::unordered_set<std::string>& used)
{
    base = cleanCell(std::move(base), false);
    if (base.empty())
        base = "\xE8\xA1\xA8" + std::to_string(sheetIndex + 1); // 表N
    for (int number = 1;; ++number) {
        const std::string tail = suffix + (number > 1 ? " (" + std::to_string(number) + ")" : "");
        const std::size_t room = kMaxSheetNameBytes > tail.size() ? kMaxSheetNameBytes - tail.size() : 0;
        std::string head = base;
        if (head.size() > room) {
            std::size_t cut = room > 3 ? room - 3 : 0;
            while (cut > 0 && (static_cast<unsigned char>(head[cut]) & 0xC0) == 0x80)
                --cut;
            head = head.substr(0, cut) + "\xE2\x80\xA6";
        }
        std::string name = head + tail;
        if (used.insert(name).second)
            return name;
    }
}

bool startsWith(std::string_view in, std::string_view prefix)
{
    return in.size() >= prefix.size() && in.substr(0, prefix.size()) == prefix;
}

bool endsWith(std::string_view in, std::string_view suffix)
{
    return in.size() >= suffix.size() && in.substr(in.size() - suffix.size()) == suffix;
}

} // namespace

Status extractSqliteTable(Source& source, tableproto::Workbook& out)
{
    out = {};
    Db db;
    db.bytes.assign(static_cast<std::size_t>(source.size()), '\0');
    db.bytes.resize(source.read(0, db.bytes.data(), db.bytes.size()));
    const std::string_view bytes = db.bytes;
    // WAL first, before the page geometry: its main file may be missing
    // what was not checkpointed, and showing the rest would mislead.
    if (bytes.size() >= 20) {
        const auto writeVersion = static_cast<unsigned char>(bytes[18]);
        const auto readVersion = static_cast<unsigned char>(bytes[19]);
        if (writeVersion == 2 || readVersion == 2)
            return Status::Wal;
        if ((writeVersion != 1 && writeVersion != 2) || (readVersion != 1 && readVersion != 2))
            return Status::Broken;
    }
    if (bytes.size() < 100)
        return Status::Broken;
    std::uint32_t pageSize = be16(bytes, 16);
    if (pageSize == 1)
        pageSize = 65536;
    if (pageSize < 512 || pageSize > 65536 || (pageSize & (pageSize - 1)) != 0)
        return Status::Broken;
    if (bytes.size() % pageSize != 0)
        return Status::Broken; // a whole database is whole pages
    db.pageSize = pageSize;
    db.pageCount = static_cast<std::uint32_t>(bytes.size() / pageSize);
    const std::uint32_t reserved = static_cast<unsigned char>(bytes[20]);
    if (reserved >= pageSize || pageSize - reserved < 480)
        return Status::Broken;
    db.usable = pageSize - reserved;
    if (static_cast<unsigned char>(bytes[21]) != 64 || static_cast<unsigned char>(bytes[22]) != 32
        || static_cast<unsigned char>(bytes[23]) != 32)
        return Status::Broken;
    const std::uint32_t schemaFormat = be32(bytes, 44);
    if (schemaFormat < 1 || schemaFormat > 4)
        return Status::Broken;
    const std::uint32_t encoding = be32(bytes, 56);
    if (encoding < 1 || encoding > 3)
        return Status::Broken;
    db.encoding = static_cast<int>(encoding);

    // The schema: rootpage 1's table tree.
    db.textCap = kMaxSqlBytes + 4096; // the schema's sql, for its column names
    std::vector<SchemaEntry> entries;
    bool schemaTruncated = false;
    std::size_t schemaSqlBytes = 0;
    const Walk schemaWalk = db.walk(1, [&](Row&& row) {
        if (entries.size() >= kMaxSchemaEntries) {
            schemaTruncated = true;
            return false;
        }
        SchemaEntry entry;
        const auto text = [&](std::size_t at) {
            return at < row.values.size() && row.values[at].kind == Value::Kind::Text
                ? cleanCell(row.values[at].text, false)
                : std::string();
        };
        entry.type = text(0).substr(0, 64);
        entry.name = text(1).substr(0, 512);
        if (row.values.size() > 3 && row.values[3].kind == Value::Kind::Int) {
            entry.rootpage = row.values[3].integer;
            entry.rootpageIsInt = true;
        }
        if (entry.type == "table") {
            // Newlines stay: a -- comment in the DDL ends at one, and
            // readDdl's comment skipping needs the line ends intact.
            entry.sql = (row.values.size() > 4 && row.values[4].kind == Value::Kind::Text
                             ? cleanCell(row.values[4].text, false, true)
                             : std::string())
                            .substr(0, kMaxSqlBytes + 1);
            const Ddl ddl = readDdl(entry.sql);
            entry.virtualTable = ddl.virtualTable;
            entry.withoutRowid = ddl.withoutRowid;
            entry.generated = ddl.generated;
            entry.alias = ddl.alias;
            // The kept sql together is budgeted: past it an entry's sql
            // is let go (its verdicts above stay, its columns read colN)
            // rather than 10,000 entries holding 64KiB apiece.
            if (schemaSqlBytes + entry.sql.size() > kMaxSchemaSqlBytes) {
                std::string().swap(entry.sql);
                schemaTruncated = true;
            } else {
                schemaSqlBytes += entry.sql.size();
            }
        }
        entries.push_back(std::move(entry));
        return true;
    });
    if (schemaWalk.corrupt || schemaWalk.wrongKind || schemaWalk.tooDeep)
        return Status::Broken;

    std::vector<const SchemaEntry*> tables;
    std::vector<std::string> views;
    std::unordered_set<std::string> virtualTables;
    for (const SchemaEntry& entry : entries) {
        if (entry.type == "table") {
            tables.push_back(&entry);
            if (entry.virtualTable)
                virtualTables.insert(entry.name);
        } else if (entry.type == "view") {
            views.push_back(entry.name);
        }
    }
    if (tables.empty())
        return Status::NoText;

    tableproto::Workbook workbook;
    workbook.truncated = schemaTruncated || schemaWalk.skippedRows > 0 || schemaWalk.skippedCells > 0;
    std::unordered_set<std::string> usedNames;
    std::uint64_t totalRows = 0;
    std::uint64_t totalCells = 0;
    std::uint64_t totalText = 0;
    const auto roomFor = [&](std::uint64_t rows, std::uint64_t cells, std::uint64_t text) {
        return totalRows + rows <= tableproto::kMaxRows && totalCells + cells <= tableproto::kMaxCells
            && totalText + text <= tableproto::kMaxTextBytes;
    };

    static constexpr std::string_view kShadowSuffixes[] = {"_data", "_idx", "_content", "_docsize",
        "_config", "_segments", "_segdir", "_stat", "_node", "_rowid", "_parent"};
    for (const SchemaEntry* table : tables) {
        if (workbook.sheets.size() >= tableproto::kMaxSheets) {
            workbook.truncated = true;
            break;
        }
        Ddl ddl = readDdl(table->sql);
        // The verdicts as read before the sql budget: with the sql let
        // go, readDdl above sees nothing, and the table must still be
        // known for what it is (only its names read colN).
        ddl.virtualTable = table->virtualTable;
        ddl.withoutRowid = table->withoutRowid;
        ddl.generated = table->generated;
        ddl.alias = table->alias;
        std::string suffix;
        if (startsWith(table->name, "sqlite_"))
            suffix = "\xEF\xBC\x88\xE5\x86\x85\xE9\x83\xA8\xE8\xA1\xA8\xEF\xBC\x89"; // （内部表）
        else {
            for (const std::string_view shadow : kShadowSuffixes) {
                if (endsWith(table->name, shadow)
                    && virtualTables.count(table->name.substr(0, table->name.size() - shadow.size())) != 0) {
                    suffix = "\xEF\xBC\x88\xE5\xBD\xB1\xE5\xAD\x90\xE8\xA1\xA8\xEF\xBC\x89"; // （影子表）
                    break;
                }
            }
        }
        tableproto::Sheet sheet;
        sheet.name = sheetName(table->name, suffix,
            static_cast<int>(workbook.sheets.size()), usedNames);
        std::vector<std::string> notes;
        const bool rootUsable = table->rootpageIsInt && table->rootpage >= 1
            && table->rootpage <= db.pageCount;
        const bool indexRoot = rootUsable
            && (static_cast<unsigned char>(db.page(static_cast<std::uint32_t>(table->rootpage))
                        [table->rootpage == 1 ? 100 : 0])
                    == 0x02
                || static_cast<unsigned char>(db.page(static_cast<std::uint32_t>(table->rootpage))
                           [table->rootpage == 1 ? 100 : 0])
                    == 0x0A);
        const bool noRows = ddl.virtualTable || ddl.withoutRowid || indexRoot || !rootUsable;
        std::vector<Row> buffered;
        bool moreRows = false;
        bool textCut = false;
        std::size_t widest = 0;
        if (!noRows) {
            const std::uint64_t rowRoom = tableproto::kMaxRows > totalRows + 2
                ? tableproto::kMaxRows - totalRows - 2
                : 0;
            const std::size_t collect = static_cast<std::size_t>(std::min<std::uint64_t>(kMaxDataRows, rowRoom));
            db.textCap = 4096;
            // The buffered rows' materialised text together is budgeted
            // at the workbook's own text cap: overlapping cells can
            // materialise far past the file's size, and the sheet could
            // never show more than the cap anyway.
            std::size_t bufferedText = 0;
            const Walk walk = db.walk(static_cast<std::uint32_t>(table->rootpage), [&](Row&& row) {
                if (buffered.size() >= collect) {
                    moreRows = true;
                    return false;
                }
                std::size_t rowText = 0;
                for (const Value& value : row.values)
                    if (value.kind == Value::Kind::Text)
                        rowText += value.text.size();
                if (bufferedText + rowText > tableproto::kMaxTextBytes) {
                    moreRows = true;
                    textCut = true;
                    return false;
                }
                bufferedText += rowText;
                widest = std::max(widest, row.columns);
                buffered.push_back(std::move(row));
                return true;
            });
            if (textCut)
                workbook.truncated = true;
            if (moreRows)
                notes.push_back(textCut || collect < kMaxDataRows
                        ? "\xE4\xBB\x85\xE6\x98\xBE\xE7\xA4\xBA\xE9\x83\xA8\xE5\x88\x86\xE8\xA1\x8C" // 仅显示部分行
                        : "\xE4\xBB\x85\xE6\x98\xBE\xE7\xA4\xBA\xE5\x89\x8D 1,000 \xE8\xA1\x8C"); // 仅显示前 1,000 行
            if (walk.skippedRows > 0)
                notes.push_back("\xE8\xB7\xB3\xE8\xBF\x87 " + std::to_string(walk.skippedRows)
                    + " \xE8\xA1\x8C\xE6\x8D\x9F\xE5\x9D\x8F\xE8\xAE\xB0\xE5\xBD\x95"); // 跳过 N 行损坏记录
            if (walk.skippedCells > 0 || walk.corrupt)
                notes.push_back("\xE8\xAF\xA5\xE8\xA1\xA8\xE6\x9C\x89\xE6\x8D\x9F\xE5\x9D\x8F\xE9\xA1\xB5\xEF\xBC\x8C\xE5\xB7\xB2\xE6\x88\xAA\xE6\x96\xAD"); // 该表有损坏页，已截断
            if (walk.tooDeep)
                notes.push_back("\xE8\xAF\xA5\xE8\xA1\xA8\xE5\xB1\x82\xE7\xBA\xA7\xE8\xBF\x87\xE6\xB7\xB1\xEF\xBC\x8C\xE5\xB7\xB2\xE6\x88\xAA\xE6\x96\xAD"); // 该表层级过深，已截断
        } else if (ddl.virtualTable) {
            notes.push_back("\xE8\x99\x9A\xE6\x8B\x9F\xE8\xA1\xA8\xEF\xBC\x8C\xE8\xA1\x8C\xE9\xA2\x84\xE8\xA7\x88\xE6\x9C\xAA\xE6\x94\xAF\xE6\x8C\x81"); // 虚拟表，行预览未支持
        } else if (ddl.withoutRowid || indexRoot) {
            notes.push_back("WITHOUT ROWID \xE8\xA1\xA8\xEF\xBC\x8C\xE8\xA1\x8C\xE9\xA2\x84\xE8\xA7\x88\xE6\x9C\xAA\xE6\x94\xAF\xE6\x8C\x81");
        } else {
            notes.push_back("\xE8\xAF\xA5\xE8\xA1\xA8\xE6\x8D\x9F\xE5\x9D\x8F\xEF\xBC\x8C\xE6\x97\xA0\xE6\xB3\x95\xE9\xA2\x84\xE8\xA7\x88"); // 该表损坏，无法预览
        }

        const bool extraRowid = !noRows && ddl.alias < 0;
        std::size_t dataCols = ddl.generated ? widest : std::max(ddl.names.size(), widest);
        if (noRows)
            dataCols = ddl.names.size();
        const std::size_t colCap = kMaxDisplayCols - (extraRowid ? 1 : 0);
        if (dataCols > colCap) {
            dataCols = colCap;
            notes.push_back("\xE4\xBB\x85\xE6\x98\xBE\xE7\xA4\xBA\xE5\x89\x8D "
                + std::to_string(colCap) + " \xE5\x88\x97"); // 仅显示前 N 列
            workbook.truncated = true;
        }
        if (dataCols == 0)
            dataCols = 1;
        const std::size_t displayCols = dataCols + (extraRowid ? 1 : 0);
        sheet.maxCol = static_cast<std::uint16_t>(displayCols);

        // The header row, then the buffered rows, within the protocol caps.
        std::vector<tableproto::Row> rows;
        std::uint64_t sheetCells = 0;
        std::uint64_t sheetText = sheet.name.size();
        const auto addRow = [&](std::vector<std::string> cells) {
            tableproto::Row row;
            row.number = static_cast<std::uint32_t>(rows.size() + 1);
            std::uint64_t cellsHere = 0;
            std::uint64_t textHere = 0;
            for (std::size_t col = 0; col < cells.size(); ++col) {
                if (cells[col].empty())
                    continue;
                ++cellsHere;
                textHere += cells[col].size();
            }
            if (!roomFor(rows.size() + 1, sheetCells + cellsHere, sheetText + textHere))
                return false;
            for (std::size_t col = 0; col < cells.size(); ++col) {
                if (!cells[col].empty())
                    row.cells.push_back({static_cast<std::uint16_t>(col), std::move(cells[col])});
            }
            sheetCells += cellsHere;
            sheetText += textHere;
            rows.push_back(std::move(row));
            return true;
        };
        std::vector<std::string> header;
        if (extraRowid)
            header.push_back("rowid");
        for (std::size_t col = 0; col < dataCols; ++col) {
            if (!ddl.generated && col < ddl.names.size() && !ddl.names[col].empty())
                header.push_back(ddl.names[col]);
            else
                header.push_back("col" + std::to_string(col + 1));
        }
        bool cut = !addRow(header);
        for (const Row& bufferedRow : buffered) {
            if (cut)
                break;
            std::vector<std::string> cells;
            if (extraRowid)
                cells.push_back(std::to_string(bufferedRow.rowid));
            for (std::size_t col = 0; col < dataCols; ++col) {
                std::string shown;
                if (col < bufferedRow.values.size())
                    shown = shownValue(bufferedRow.values[col]);
                else if (!ddl.generated && col < ddl.defaults.size())
                    shown = ddl.defaults[col]; // an old row, before the column was added
                if (static_cast<int>(col) == ddl.alias
                    && (col >= bufferedRow.values.size()
                        || bufferedRow.values[col].kind == Value::Kind::Null))
                    shown = std::to_string(bufferedRow.rowid);
                cells.push_back(std::move(shown));
            }
            cut = !addRow(std::move(cells));
        }
        if (cut) {
            workbook.truncated = true;
            notes.push_back("\xE5\x86\x85\xE5\xAE\xB9\xE8\xBF\x87\xE9\xA2\x9D\xEF\xBC\x8C\xE5\xB7\xB2\xE6\x88\xAA\xE6\x96\xAD"); // 内容过额，已截断
        }
        if (!notes.empty()) {
            std::string note;
            for (const std::string& part : notes) {
                if (!note.empty())
                    note += " \xC2\xB7 "; // ·
                note += part;
            }
            if (!addRow({note}))
                workbook.truncated = true;
        }
        totalRows += rows.size();
        totalCells += sheetCells;
        totalText += sheetText;
        sheet.rows = std::move(rows);
        workbook.sheets.push_back(std::move(sheet));
    }

    if (!views.empty()) {
        if (workbook.sheets.size() >= tableproto::kMaxSheets) {
            workbook.truncated = true;
        } else {
            tableproto::Sheet sheet;
            sheet.name = sheetName("\xE8\xA7\x86\xE5\x9B\xBE\xEF\xBC\x88\xE4\xBB\x85\xE5\x88\x97\xE5\x90\x8D\xEF\xBC\x89", // 视图（仅列名）
                "", static_cast<int>(workbook.sheets.size()), usedNames);
            std::uint64_t sheetCells = 0;
            std::uint64_t sheetText = sheet.name.size();
            const auto addRow = [&](const std::string& cell) {
                if (!roomFor(sheet.rows.size() + 1, sheetCells + 1, sheetText + cell.size()))
                    return false;
                tableproto::Row row;
                row.number = static_cast<std::uint32_t>(sheet.rows.size() + 1);
                row.cells.push_back({0, cell});
                sheet.rows.push_back(std::move(row));
                ++sheetCells;
                sheetText += cell.size();
                return true;
            };
            bool cut = !addRow("\xE8\xA7\x86\xE5\x9B\xBE\xE5\x90\x8D"); // 视图名
            std::size_t shown = 0;
            for (const std::string& view : views) {
                if (cut || shown >= kMaxViewRows)
                    break;
                cut = !addRow(cleanCell(view, false));
                ++shown;
            }
            if (views.size() > shown || cut) {
                workbook.truncated = true;
                addRow("\xE4\xBB\x85\xE6\x98\xBE\xE7\xA4\xBA\xE5\x89\x8D 1,000 \xE4\xB8\xAA\xE8\xA7\x86\xE5\x9B\xBE"); // 仅显示前 1,000 个视图
            }
            sheet.maxCol = 1;
            totalRows += sheet.rows.size();
            totalCells += sheetCells;
            totalText += sheetText;
            workbook.sheets.push_back(std::move(sheet));
        }
    }
    if (workbook.sheets.empty())
        return Status::NoText;
    out = std::move(workbook);
    return Status::Ok;
}

} // namespace ws::extract
