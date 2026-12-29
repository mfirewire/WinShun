#include "SvgText.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <utility>
#include <vector>

namespace ws::svgtext {
namespace {

using extractproto::SvgLogicalKind;
using extractproto::SvgReason;

bool isSpace(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f';
}
bool isNameChar(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
}
char lower(char c)
{
    return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
}
bool equalCI(std::string_view a, std::string_view b)
{
    if (a.size() != b.size())
        return false;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (lower(a[i]) != lower(b[i]))
            return false;
    return true;
}
// `needle` is already lower-case ASCII.
std::size_t findCI(std::string_view text, std::string_view needle, std::size_t from = 0)
{
    if (needle.empty() || text.size() < needle.size())
        return std::string_view::npos;
    for (std::size_t i = from; i + needle.size() <= text.size(); ++i) {
        std::size_t j = 0;
        while (j < needle.size() && lower(text[i + j]) == needle[j])
            ++j;
        if (j == needle.size())
            return i;
    }
    return std::string_view::npos;
}
bool containsCI(std::string_view text, std::string_view needle)
{
    return findCI(text, needle) != std::string_view::npos;
}
// Leading blanks off, the tail left alone: where only the first
// non-blank character is of use (a url(...) naming a fragment),
// trimming the tail too rescans it per judgement, and nested
// unquoted url(# sharing one closing ')' and a long run of blanks
// before it would be judged in time quadratic in the file.
std::string_view leftTrimmed(std::string_view v)
{
    while (!v.empty() && (isSpace(v.front()) || static_cast<unsigned char>(v.front()) < 0x20))
        v.remove_prefix(1);
    return v;
}
std::string_view trimmed(std::string_view v)
{
    v = leftTrimmed(v);
    while (!v.empty() && (isSpace(v.back()) || static_cast<unsigned char>(v.back()) < 0x20))
        v.remove_suffix(1);
    return v;
}
// A name at `at` that stands alone: not the tail of a longer name, and not
// a namespaced tail either (xlink:href is matched by its whole name).
bool nameBoundaryBefore(std::string_view text, std::size_t at)
{
    if (at == 0)
        return true;
    const char before = text[at - 1];
    return !isNameChar(before) && before != ':' && before != '.';
}

// ---- decoding -----------------------------------------------------------------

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

bool validUtf8(std::string_view text)
{
    std::size_t i = 0;
    while (i < text.size()) {
        const auto c = static_cast<unsigned char>(text[i]);
        if (c < 0x80) {
            ++i;
            continue;
        }
        std::uint32_t cp = 0;
        std::size_t extra = 0;
        if ((c & 0xE0) == 0xC0) {
            cp = c & 0x1F;
            extra = 1;
            if (cp < 2)
                return false; // overlong
        } else if ((c & 0xF0) == 0xE0) {
            cp = c & 0x0F;
            extra = 2;
        } else if ((c & 0xF8) == 0xF0) {
            cp = c & 0x07;
            extra = 3;
        } else {
            return false;
        }
        if (i + extra >= text.size())
            return false;
        for (std::size_t j = 1; j <= extra; ++j) {
            const auto cc = static_cast<unsigned char>(text[i + j]);
            if ((cc & 0xC0) != 0x80)
                return false;
            cp = (cp << 6) | (cc & 0x3F);
        }
        if ((extra == 2 && cp < 0x800) || (extra == 3 && cp < 0x10000) || cp > 0x10FFFF
            || (cp >= 0xD800 && cp <= 0xDFFF))
            return false;
        i += extra + 1;
    }
    return true;
}

enum class Encoding { Utf8, Utf16LE, Utf16BE };

// The file as UTF-8 text, or a reason it is not read. The XML declaration
// is checked against the bytes and then removed, so what is drawn later
// carries no encoding claim of its own.
SvgReason decode(std::string_view bytes, std::string& text)
{
    const auto byte = [bytes](std::size_t i) { return static_cast<unsigned char>(bytes[i]); };
    if (bytes.size() >= 4
        && ((byte(0) == 0xFF && byte(1) == 0xFE && byte(2) == 0 && byte(3) == 0)
            || (byte(0) == 0 && byte(1) == 0 && byte(2) == 0xFE && byte(3) == 0xFF)))
        return SvgReason::UnsupportedEncoding; // UTF-32
    Encoding encoding = Encoding::Utf8;
    std::size_t at = 0;
    if (bytes.size() >= 2 && byte(0) == 0xFF && byte(1) == 0xFE) {
        encoding = Encoding::Utf16LE;
        at = 2;
    } else if (bytes.size() >= 2 && byte(0) == 0xFE && byte(1) == 0xFF) {
        encoding = Encoding::Utf16BE;
        at = 2;
    } else if (bytes.size() >= 3 && byte(0) == 0xEF && byte(1) == 0xBB && byte(2) == 0xBF) {
        at = 3;
    } else if (bytes.size() >= 2 && ((bytes[0] == '<' && bytes[1] == '\0') || (bytes[0] == '\0' && bytes[1] == '<'))) {
        return SvgReason::UnsupportedEncoding; // UTF-16 without a BOM is not read
    }
    if (encoding == Encoding::Utf8) {
        text.assign(bytes.substr(at));
        if (!validUtf8(text))
            return SvgReason::UnsupportedEncoding; // some other encoding, whatever it claims
    } else {
        const bool le = encoding == Encoding::Utf16LE;
        if ((bytes.size() - at) % 2 != 0)
            return SvgReason::Broken;
        text.clear();
        text.reserve(bytes.size() - at);
        const auto unit = [&](std::size_t i) -> std::uint32_t {
            const std::uint32_t a = byte(at + i * 2);
            const std::uint32_t b = byte(at + i * 2 + 1);
            return le ? a | (b << 8) : (a << 8) | b;
        };
        const std::size_t units = (bytes.size() - at) / 2;
        for (std::size_t i = 0; i < units; ++i) {
            std::uint32_t cp = unit(i);
            if (cp >= 0xD800 && cp <= 0xDBFF) {
                if (i + 1 >= units)
                    return SvgReason::Broken;
                const std::uint32_t next = unit(++i);
                if (next < 0xDC00 || next > 0xDFFF)
                    return SvgReason::Broken;
                cp = 0x10000 + ((cp - 0xD800) << 10) + (next - 0xDC00);
            } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                return SvgReason::Broken;
            }
            appendUtf8(text, cp);
        }
    }
    if (text.find('\0') != std::string::npos)
        return SvgReason::Broken;
    // The declaration, if the file opens with one.
    std::string_view view(text);
    const std::size_t lead = view.find_first_not_of(" \t\r\n");
    if (lead != std::string_view::npos && view.substr(lead).starts_with("<?xml")
        && lead + 5 < view.size() && (isSpace(view[lead + 5]) || view[lead + 5] == '?')) {
        const std::size_t close = view.find("?>", lead);
        if (close == std::string_view::npos)
            return SvgReason::Broken;
        const std::string_view decl = view.substr(lead, close - lead);
        const std::size_t enc = findCI(decl, "encoding");
        if (enc != std::string_view::npos && nameBoundaryBefore(decl, enc)) {
            std::size_t i = enc + 8;
            while (i < decl.size() && isSpace(decl[i]))
                ++i;
            if (i < decl.size() && decl[i] == '=') {
                ++i;
                while (i < decl.size() && isSpace(decl[i]))
                    ++i;
                if (i < decl.size() && (decl[i] == '"' || decl[i] == '\'')) {
                    const char quote = decl[i++];
                    const std::size_t end = decl.find(quote, i);
                    const std::string_view name = end == std::string_view::npos ? std::string_view() : decl.substr(i, end - i);
                    const bool agrees = encoding == Encoding::Utf8
                        ? (equalCI(name, "utf-8") || equalCI(name, "utf8"))
                        : encoding == Encoding::Utf16LE
                        ? (equalCI(name, "utf-16") || equalCI(name, "utf-16le"))
                        : (equalCI(name, "utf-16") || equalCI(name, "utf-16be"));
                    if (!agrees)
                        return SvgReason::UnsupportedEncoding;
                }
            }
        }
        text.erase(lead, close + 2 - lead);
    }
    return SvgReason::None;
}

// ---- references ----------------------------------------------------------------

struct AttrHit {
    std::size_t nameBegin = 0;
    std::size_t attrEnd = 0; // just past the value (and its closing quote)
    std::size_t valueBegin = 0;
    std::size_t valueEnd = 0;
    bool quoted = false;
    std::string_view name;
};

// The next `name="value"` (or unquoted) for one of `names` at or after
// `from`. Names are lower-case; matching is not.
bool nextAttr(std::string_view text, std::size_t from, const std::vector<std::string_view>& names, AttrHit& hit)
{
    for (std::size_t i = from; i < text.size(); ++i) {
        for (const std::string_view name : names) {
            if (i + name.size() > text.size() || !equalCI(text.substr(i, name.size()), name)
                || !nameBoundaryBefore(text, i))
                continue;
            std::size_t j = i + name.size();
            if (j < text.size() && isNameChar(text[j]))
                continue; // a longer name that starts with this one
            while (j < text.size() && isSpace(text[j]))
                ++j;
            if (j >= text.size() || text[j] != '=')
                continue;
            ++j;
            while (j < text.size() && isSpace(text[j]))
                ++j;
            hit = {};
            hit.nameBegin = i;
            hit.name = name;
            if (j < text.size() && (text[j] == '"' || text[j] == '\'')) {
                const char quote = text[j];
                const std::size_t end = text.find(quote, j + 1);
                if (end == std::string_view::npos)
                    return false; // an unterminated value: nothing past it can be read safely
                hit.quoted = true;
                hit.valueBegin = j + 1;
                hit.valueEnd = end;
                hit.attrEnd = end + 1;
            } else {
                std::size_t end = j;
                while (end < text.size() && !isSpace(text[end]) && text[end] != '>')
                    ++end;
                if (end > j && text[end - 1] == '/' && end < text.size() && text[end] == '>')
                    --end; // the self-closing slash is not the value's
                hit.valueBegin = j;
                hit.valueEnd = end;
                hit.attrEnd = end;
            }
            return true;
        }
    }
    return false;
}

enum class Ref { Internal, DataPicture, External };

// What an href/src value names: within the drawing, a data: picture of a
// kind that may stay, or anything else (a file, an address, a nested SVG,
// a font, a script). The value is taken as written: one that hides behind
// a character reference does not start with '#' or 'data:' and is
// stripped, which is the safe side to err on.
// Exactly "#id", no blanks around it: a renderer that does not know
// the reference as a fragment (QtSvg's <image> above all) reads the
// value as a file name, so anything that could name a path -- a
// slash, a blank, a percent -- is not an internal reference here.
bool fragmentId(std::string_view value)
{
    if (value.size() < 2 || value.front() != '#')
        return false;
    for (const char c : value.substr(1)) {
        const auto byte = static_cast<unsigned char>(c);
        if (!isNameChar(c) && c != '.' && c != ':' && byte < 0x80)
            return false;
    }
    return true;
}

Ref classify(std::string_view value, std::string_view* pictureKind = nullptr)
{
    const std::string_view v = trimmed(value);
    if (fragmentId(value))
        return Ref::Internal;
    if (v.size() > 11 && equalCI(v.substr(0, 5), "data:") && equalCI(v.substr(5, 6), "image/")) {
        std::size_t i = 11;
        while (i < v.size() && isNameChar(v[i]))
            ++i;
        const std::string_view kind = v.substr(11, i - 11);
        if ((equalCI(kind, "png") || equalCI(kind, "jpeg") || equalCI(kind, "jpg") || equalCI(kind, "gif"))
            && i < v.size() && (v[i] == ';' || v[i] == ',')) {
            if (pictureKind)
                *pictureKind = kind;
            return Ref::DataPicture;
        }
    }
    return Ref::External;
}

// The head of a data: picture, decoded far enough to read its size from
// its header. Empty: it cannot be read.
std::string dataHead(std::string_view value)
{
    const std::size_t comma = value.find(',');
    if (comma == std::string_view::npos)
        return {};
    const std::string_view meta = value.substr(0, comma);
    const std::string_view payload = value.substr(comma + 1);
    constexpr std::size_t kHead = 192 * 1024;
    std::string out;
    if (meta.size() >= 7 && equalCI(meta.substr(meta.size() - 7), ";base64")) {
        int bits = 0;
        int held = 0;
        for (const char c : payload) {
            if (out.size() >= kHead)
                break;
            int digit = -1;
            if (c >= 'A' && c <= 'Z')
                digit = c - 'A';
            else if (c >= 'a' && c <= 'z')
                digit = c - 'a' + 26;
            else if (c >= '0' && c <= '9')
                digit = c - '0' + 52;
            else if (c == '+')
                digit = 62;
            else if (c == '/')
                digit = 63;
            else if (c == '=' || isSpace(c))
                continue;
            else
                return {};
            held = (held << 6) | digit;
            bits += 6;
            if (bits >= 8) {
                bits -= 8;
                out += static_cast<char>((held >> bits) & 0xFF);
            }
        }
        return out;
    }
    for (std::size_t i = 0; i < payload.size() && out.size() < kHead; ++i) {
        if (payload[i] == '%' && i + 2 < payload.size()) {
            const auto hex = [](char c) {
                if (c >= '0' && c <= '9')
                    return c - '0';
                if (c >= 'a' && c <= 'f')
                    return c - 'a' + 10;
                if (c >= 'A' && c <= 'F')
                    return c - 'A' + 10;
                return -1;
            };
            const int hi = hex(payload[i + 1]);
            const int lo = hex(payload[i + 2]);
            if (hi < 0 || lo < 0)
                return {};
            out += static_cast<char>(hi * 16 + lo);
            i += 2;
        } else {
            out += payload[i];
        }
    }
    return out;
}

// A data: picture's size from its header alone. False: not read.
bool pictureSize(std::string_view kind, const std::string& head, std::uint32_t& width, std::uint32_t& height)
{
    const auto byte = [&head](std::size_t i) { return static_cast<unsigned char>(head[i]); };
    if (equalCI(kind, "png")) {
        if (head.size() < 24 || head.compare(0, 8, "\x89PNG\r\n\x1A\n") != 0 || head.compare(12, 4, "IHDR") != 0)
            return false;
        const auto be32 = [&](std::size_t i) {
            return (std::uint32_t {byte(i)} << 24) | (std::uint32_t {byte(i + 1)} << 16)
                | (std::uint32_t {byte(i + 2)} << 8) | byte(i + 3);
        };
        width = be32(16);
        height = be32(20);
        return true;
    }
    if (equalCI(kind, "gif")) {
        if (head.size() < 10 || head.compare(0, 4, "GIF8") != 0)
            return false;
        width = byte(6) | (std::uint32_t {byte(7)} << 8);
        height = byte(8) | (std::uint32_t {byte(9)} << 8);
        return true;
    }
    // JPEG: walk the segments to a start-of-frame.
    if (head.size() < 4 || byte(0) != 0xFF || byte(1) != 0xD8)
        return false;
    std::size_t i = 2;
    while (i + 4 <= head.size()) {
        if (byte(i) != 0xFF)
            return false;
        std::size_t marker = i + 1;
        while (marker < head.size() && byte(marker) == 0xFF)
            ++marker;
        if (marker >= head.size())
            return false;
        const unsigned char kindByte = byte(marker);
        i = marker + 1;
        if (kindByte == 0xD9 || kindByte == 0xDA)
            return false; // the end, or the scan data, with no frame read
        if (kindByte >= 0xD0 && kindByte <= 0xD7)
            continue; // a restart marker carries no length
        if (i + 2 > head.size())
            return false;
        const std::size_t length = (std::size_t {byte(i)} << 8) | byte(i + 1);
        if (length < 2 || i + length > head.size() + 2)
            return false;
        const bool frame = (kindByte >= 0xC0 && kindByte <= 0xCF && kindByte != 0xC4 && kindByte != 0xC8
            && kindByte != 0xCC);
        if (frame) {
            if (length < 7 || i + 7 > head.size())
                return false;
            height = (std::uint32_t {byte(i + 3)} << 8) | byte(i + 4);
            width = (std::uint32_t {byte(i + 5)} << 8) | byte(i + 6);
            return true;
        }
        i += length;
    }
    return false;
}

// ---- stripping ------------------------------------------------------------------

// Removes [begin, end) ranges (sorted, not overlapping) from text.
void eraseRanges(std::string& text, std::vector<std::pair<std::size_t, std::size_t>> ranges)
{
    if (ranges.empty())
        return;
    std::string out;
    out.reserve(text.size());
    std::size_t at = 0;
    for (const auto& [begin, end] : ranges) {
        if (begin > at)
            out.append(text.substr(at, begin - at));
        at = std::max(at, end);
    }
    out.append(text.substr(at));
    text = std::move(out);
}

// The end of a tag starting before `from`, past its '>', quote-aware.
std::size_t tagEnd(std::string_view text, std::size_t from)
{
    char quote = 0;
    for (std::size_t i = from; i < text.size(); ++i) {
        if (quote) {
            if (text[i] == quote)
                quote = 0;
        } else if (text[i] == '"' || text[i] == '\'') {
            quote = text[i];
        } else if (text[i] == '>') {
            return i + 1;
        }
    }
    return text.size();
}

// The next occurrence of one character, remembered between searches
// whose starts only move forward: the first occurrence at or after an
// earlier start is still the first at or after a later start up to it,
// and none found once is none found later. Without it, a file of
// openers whose closing character sits only at its end (or nowhere)
// is scanned to the end from every opener.
struct NextChar {
    std::size_t known = std::string_view::npos;
    bool searched = false;

    std::size_t find(std::string_view text, char c, std::size_t from)
    {
        if (searched && (known == std::string_view::npos || from <= known))
            return known;
        searched = true;
        known = text.find(c, from);
        return known;
    }
};

struct Stripper {
    std::uint32_t flags = 0;
    int pictures = 0;
    std::uint64_t picturePixels = 0;

    void stylesheetInstructions(std::string& text)
    {
        std::vector<std::pair<std::size_t, std::size_t>> gone;
        // One pass, the cursor past each instruction taken out: a file
        // of openers with no close anywhere would otherwise be scanned
        // to its end from every one of them.
        for (std::size_t at = findCI(text, "<?xml-stylesheet"); at != std::string::npos;) {
            const std::size_t close = text.find("?>", at);
            const std::size_t end = close == std::string::npos ? text.size() : close + 2;
            gone.emplace_back(at, end);
            flags |= extractproto::kSvgExternalStripped;
            at = close == std::string::npos ? std::string::npos : findCI(text, "<?xml-stylesheet", end);
        }
        eraseRanges(text, std::move(gone));
    }

    // A SMIL element that would set href when it runs. Animations are off
    // in the renderer besides; this is the second lock on that door.
    void smilHref(std::string& text)
    {
        std::vector<std::pair<std::size_t, std::size_t>> gone;
        for (const std::string_view element : {std::string_view("<animate"), std::string_view("<set")}) {
            const std::string closeTag = "</" + std::string(element.substr(1));
            bool noClose = false; // no close tag from some point on: none later either
            // One pass, the cursor past each tag read -- past the whole
            // element when it is taken out, so one nested in its content
            // goes with it and one nested in a kept element's content is
            // still read. A file of openers with no '>' (or no close
            // tag) anywhere is then scanned once, not from every opener.
            for (std::size_t at = findCI(text, element); at != std::string::npos;) {
                const std::size_t after = at + element.size();
                if (after < text.size() && isNameChar(text[after])) {
                    at = findCI(text, element, at + 1);
                    continue; // <animateTransform and its kin set other things
                }
                const std::size_t end = tagEnd(text, after);
                AttrHit hit;
                std::string_view target;
                if (nextAttr(std::string_view(text).substr(at, end - at), 0, {"attributename"}, hit))
                    target = trimmed(std::string_view(text).substr(at + hit.valueBegin, hit.valueEnd - hit.valueBegin));
                if (!equalCI(target, "href") && !equalCI(target, "xlink:href")) {
                    at = findCI(text, element, end);
                    continue;
                }
                std::size_t whole = end;
                const bool selfClosing = end >= 2 && text[end - 2] == '/';
                if (!selfClosing && !noClose) {
                    const std::size_t closeAt = findCI(text, closeTag, end);
                    if (closeAt == std::string::npos)
                        noClose = true;
                    else
                        whole = tagEnd(text, closeAt);
                }
                gone.emplace_back(at, whole);
                flags |= extractproto::kSvgExternalStripped;
                at = findCI(text, element, whole);
            }
        }
        std::ranges::sort(gone);
        eraseRanges(text, std::move(gone));
    }

    void fontFaces(std::string& text)
    {
        std::vector<std::pair<std::size_t, std::size_t>> gone;
        // One pass, the cursor past each block taken out, as in
        // stylesheetInstructions: openers with no '{' anywhere, or
        // blocks that never close, are scanned once in all.
        for (std::size_t at = findCI(text, "@font-face"); at != std::string::npos;) {
            const std::size_t after = at + 10;
            if (after < text.size() && (isNameChar(text[after]))) {
                at = findCI(text, "@font-face", at + 1);
                continue;
            }
            const std::size_t open = text.find('{', after);
            if (open == std::string::npos)
                break; // no block for this or any later one; left for verification to refuse
            int depth = 0;
            char quote = 0;
            std::size_t i = open;
            for (; i < text.size(); ++i) {
                const char c = text[i];
                if (quote) {
                    if (c == '\\')
                        ++i;
                    else if (c == quote)
                        quote = 0;
                } else if (c == '"' || c == '\'') {
                    quote = c;
                } else if (c == '{') {
                    ++depth;
                } else if (c == '}' && --depth == 0) {
                    ++i;
                    break;
                }
            }
            i = std::min(i, text.size()); // a trailing escape in a quote steps past the end
            gone.emplace_back(at, i);
            flags |= extractproto::kSvgExternalStripped;
            at = findCI(text, "@font-face", i);
        }
        eraseRanges(text, std::move(gone));
    }

    void imports(std::string& text)
    {
        std::vector<std::pair<std::size_t, std::size_t>> gone;
        // One pass, the cursor past each statement taken out, as in
        // fontFaces: statements with no ';' anywhere are scanned once.
        for (std::size_t at = findCI(text, "@import"); at != std::string::npos;) {
            const std::size_t after = at + 7;
            if (after < text.size() && isNameChar(text[after])) {
                at = findCI(text, "@import", at + 1);
                continue; // @important and the like are not this
            }
            std::size_t i = after;
            char quote = 0;
            int parens = 0;
            for (; i < text.size(); ++i) {
                const char c = text[i];
                if (quote) {
                    if (c == '\\')
                        ++i;
                    else if (c == quote)
                        quote = 0;
                } else if (c == '"' || c == '\'') {
                    quote = c;
                } else if (c == '(') {
                    ++parens;
                } else if (c == ')') {
                    parens = std::max(0, parens - 1);
                } else if (c == ';' && parens == 0) {
                    ++i;
                    break;
                } else if (c == '}' && parens == 0) {
                    break;
                }
            }
            i = std::min(i, text.size()); // a trailing escape in a quote steps past the end
            gone.emplace_back(at, i);
            flags |= extractproto::kSvgExternalStripped;
            at = findCI(text, "@import", i);
        }
        eraseRanges(text, std::move(gone));
    }

    // url(...) that names anything but a fragment becomes none.
    void urls(std::string& text)
    {
        std::string out;
        out.reserve(text.size());
        std::size_t at = 0;
        NextChar singleQuote;
        NextChar doubleQuote;
        for (;;) {
            const std::size_t found = findCI(text, "url", at);
            if (found == std::string::npos)
                break;
            std::size_t i = found + 3;
            while (i < text.size() && isSpace(text[i]))
                ++i;
            if ((found > 0 && isNameChar(text[found - 1])) || i >= text.size() || text[i] != '(') {
                out.append(text.substr(at, found + 3 - at));
                at = found + 3;
                continue;
            }
            std::size_t j = i + 1;
            while (j < text.size() && isSpace(text[j]))
                ++j;
            std::size_t valueBegin = j;
            std::size_t valueEnd = j;
            std::size_t whole = std::string::npos;
            if (j < text.size() && (text[j] == '"' || text[j] == '\'')) {
                NextChar& nextQuote = text[j] == '\'' ? singleQuote : doubleQuote;
                const std::size_t close = nextQuote.find(text, text[j], j + 1);
                if (close != std::string::npos) {
                    valueBegin = j + 1;
                    valueEnd = close;
                    std::size_t k = close + 1;
                    while (k < text.size() && isSpace(text[k]))
                        ++k;
                    if (k < text.size() && text[k] == ')')
                        whole = k + 1;
                }
            } else {
                const std::size_t close = text.find(')', j);
                if (close == std::string::npos)
                    break; // no ')' in the rest: no later url(...) closes either
                valueBegin = j;
                valueEnd = close;
                whole = close + 1;
            }
            if (whole == std::string::npos) {
                out.append(text.substr(at, found + 3 - at));
                at = found + 3;
                continue; // verification refuses what cannot be read here
            }
            out.append(text.substr(at, found - at));
            if (leftTrimmed(std::string_view(text).substr(valueBegin, valueEnd - valueBegin)).starts_with('#')) {
                out.append(text.substr(found, whole - found));
            } else {
                out += "none";
                flags |= extractproto::kSvgExternalStripped;
            }
            at = whole;
        }
        out.append(text.substr(at));
        text = std::move(out);
    }

    // Which element a hit sits in, tracked in one forward pass: the
    // cursor only advances, so a file of repeated hrefs is scanned
    // once, not back to its tag from every hit. A fragment reference
    // is kept only on the elements that resolve it within the drawing
    // (use and its kin); on an <image> QtSvg reads "#id" as a file
    // name, and every other element -- known or not -- is stripped
    // the same way, so nothing outside the file can be named.
    struct TagTracker {
        std::size_t cursor = 0;
        bool inTag = false;
        bool known = false; // the tag's name was read
        char quote = 0;
        std::string tag; // local name, lower-case
        std::string_view skipUntil; // comment/CDATA/PI terminator, while inside one
        std::size_t skipMatched = 0;

        void advance(std::string_view text, std::size_t upto)
        {
            std::size_t i = cursor;
            while (i < upto) {
                const char c = text[i];
                if (!skipUntil.empty()) {
                    // Inside a comment, CDATA section or processing
                    // instruction: its content names no element, however
                    // tag-like, and a quote in it shields nothing.
                    std::size_t matched = skipMatched + 1;
                    if (matched > skipUntil.size())
                        matched = skipUntil.size();
                    while (matched > 0
                        && text.substr(i + 1 - matched, matched) != skipUntil.substr(0, matched))
                        --matched;
                    skipMatched = matched;
                    if (skipMatched == skipUntil.size()) {
                        skipUntil = {};
                        skipMatched = 0;
                    }
                    ++i;
                } else if (quote) {
                    if (c == quote)
                        quote = 0;
                    ++i;
                } else if (!inTag) {
                    if (c != '<') {
                        ++i;
                        continue;
                    }
                    const std::string_view rest = text.substr(i);
                    if (rest.starts_with("<!--") || rest.starts_with("<![CDATA[") || rest.starts_with("<?")) {
                        skipUntil = rest.starts_with("<!--") ? "-->"
                            : rest.starts_with("<![CDATA[") ? "]]>" : "?>";
                        skipMatched = 0;
                        i += rest.starts_with("<![CDATA[") ? 9 : rest.starts_with("<!--") ? 4 : 2;
                        continue;
                    }
                    inTag = true;
                    known = false;
                    tag.clear();
                    std::size_t j = i + 1;
                    const auto nameStart = [](char ch) {
                        return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || ch == '_'
                            || static_cast<unsigned char>(ch) >= 0x80;
                    };
                    if (j < text.size() && nameStart(text[j])) {
                        const std::size_t begin = j;
                        while (j < text.size()
                            && (isNameChar(text[j]) || text[j] == '.' || text[j] == ':'
                                || static_cast<unsigned char>(text[j]) >= 0x80))
                            ++j;
                        std::string_view name = text.substr(begin, j - begin);
                        if (const std::size_t colon = name.rfind(':'); colon != std::string_view::npos)
                            name = name.substr(colon + 1);
                        for (const char ch : name)
                            tag += lower(ch);
                        known = !tag.empty();
                        i = j;
                    } else {
                        ++i; // </ and kin: no element to name
                    }
                } else if (c == '"' || c == '\'') {
                    quote = c;
                    ++i;
                } else if (c == '>') {
                    inTag = false;
                    known = false;
                    tag.clear();
                    ++i;
                } else {
                    ++i;
                }
            }
            cursor = upto;
        }

        bool keepsFragment() const
        {
            if (!inTag || !known || quote)
                return false;
            return tag == "use" || tag == "a" || tag == "mpath" || tag == "textpath"
                || tag == "lineargradient" || tag == "radialgradient" || tag == "pattern";
        }
    };

    // href/src on any element, and xml:base: kept only within the drawing
    // or as a data: picture under the caps. An unquoted value is taken
    // out whatever it names (XML wants quotes; QtSvg is lenient).
    void attributes(std::string& text)
    {
        std::string out;
        out.reserve(text.size());
        std::size_t at = 0;
        AttrHit hit;
        TagTracker tracker;
        const std::vector<std::string_view> names {"xlink:href", "xml:base", "href", "srcset", "src"};
        while (nextAttr(text, at, names, hit)) {
            tracker.advance(text, hit.nameBegin);
            const std::string_view value = std::string_view(text).substr(hit.valueBegin, hit.valueEnd - hit.valueBegin);
            bool keep = false;
            if (hit.quoted && hit.name != "xml:base" && hit.name != "srcset") {
                std::string_view kind;
                switch (classify(value, &kind)) {
                case Ref::Internal:
                    keep = tracker.keepsFragment();
                    if (!keep)
                        flags |= extractproto::kSvgExternalStripped;
                    break;
                case Ref::DataPicture: {
                    ++pictures;
                    std::uint32_t width = 0;
                    std::uint32_t height = 0;
                    const std::string head = dataHead(trimmed(value));
                    if (pictures <= kEmbeddedPictures && pictureSize(kind, head, width, height) && width > 0
                        && height > 0 && width <= kEmbeddedSide && height <= kEmbeddedSide
                        && std::uint64_t {width} * height <= std::uint64_t {kEmbeddedSide} * kEmbeddedSide
                        && picturePixels + std::uint64_t {width} * height <= kEmbeddedPixels) {
                        picturePixels += std::uint64_t {width} * height;
                        keep = true;
                    } else {
                        flags |= extractproto::kSvgEmbeddedImageDropped;
                    }
                    break;
                }
                case Ref::External:
                    flags |= extractproto::kSvgExternalStripped;
                    break;
                }
            } else {
                flags |= extractproto::kSvgExternalStripped;
            }
            out.append(text.substr(at, (keep ? hit.attrEnd : hit.nameBegin) - at));
            at = hit.attrEnd;
            // The value is scanned like anything else: in a real tag
            // its quotes make it inert, but a hit in text or a comment
            // is no attribute at all, and an opener hidden in its
            // value still opens what it opens.
            tracker.advance(text, hit.attrEnd);
        }
        out.append(text.substr(at));
        text = std::move(out);
    }
};

// ---- verification -----------------------------------------------------------------
// A second scan, of a normalised copy, by a different route than the
// stripping: character references and CSS escapes are decoded and CSS
// comments removed first, so what was spelled to slip past the stripper
// is spelled plainly here. Anything it cannot clear is not drawn.

std::string normalised(std::string_view text)
{
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size();) {
        // A data: picture's payload is blanked: its alphabet can spell
        // href= by chance, and its form is checked at its head instead.
        if (equalCI(text.substr(i, std::min<std::size_t>(5, text.size() - i)), "data:")) {
            // The comma is of use only within 64 chars; look no
            // further, or a file of data: with no comma anywhere is
            // scanned to its end from every one of them.
            const std::size_t commaAt = text.substr(i, std::min<std::size_t>(65, text.size() - i)).find(',');
            if (commaAt != std::string_view::npos) {
                const std::size_t comma = i + commaAt;
                out.append(text.substr(i, comma - i + 1));
                std::size_t j = comma + 1;
                while (j < text.size() && text[j] != '"' && text[j] != '\'' && text[j] != '<' && text[j] != ')')
                    ++j;
                out.append(j - comma - 1, 'A');
                i = j;
                continue;
            }
        }
        if (text[i] == '&') {
            // Likewise the ';': of use only within 12 chars.
            const std::size_t semiAt = text.substr(i, std::min<std::size_t>(13, text.size() - i)).find(';');
            if (semiAt != std::string_view::npos) {
                const std::size_t semi = i + semiAt;
                const std::string_view body = text.substr(i + 1, semi - i - 1);
                std::uint32_t cp = 0;
                bool decoded = true;
                if (body.starts_with("#x") || body.starts_with("#X")) {
                    if (body.size() == 2)
                        decoded = false;
                    for (const char c : body.substr(2)) {
                        cp <<= 4;
                        if (c >= '0' && c <= '9')
                            cp |= static_cast<std::uint32_t>(c - '0');
                        else if (c >= 'a' && c <= 'f')
                            cp |= static_cast<std::uint32_t>(c - 'a' + 10);
                        else if (c >= 'A' && c <= 'F')
                            cp |= static_cast<std::uint32_t>(c - 'A' + 10);
                        else
                            decoded = false;
                    }
                } else if (body.starts_with('#')) {
                    if (body.size() == 1)
                        decoded = false;
                    for (const char c : body.substr(1)) {
                        if (c < '0' || c > '9')
                            decoded = false;
                        else
                            cp = cp * 10 + static_cast<std::uint32_t>(c - '0');
                    }
                } else if (body == "amp") {
                    cp = '&';
                } else if (body == "lt") {
                    cp = '<';
                } else if (body == "gt") {
                    cp = '>';
                } else if (body == "quot") {
                    cp = '"';
                } else if (body == "apos") {
                    cp = '\'';
                } else {
                    decoded = false;
                }
                if (decoded && cp <= 0x10FFFF) {
                    appendUtf8(out, cp);
                    i = semi + 1;
                    continue;
                }
            }
        }
        if (text[i] == '\\' && i + 1 < text.size()) {
            std::size_t j = i + 1;
            std::uint32_t cp = 0;
            int digits = 0;
            while (j < text.size() && digits < 6) {
                const char c = text[j];
                int digit = -1;
                if (c >= '0' && c <= '9')
                    digit = c - '0';
                else if (c >= 'a' && c <= 'f')
                    digit = c - 'a' + 10;
                else if (c >= 'A' && c <= 'F')
                    digit = c - 'A' + 10;
                if (digit < 0)
                    break;
                cp = cp * 16 + static_cast<std::uint32_t>(digit);
                ++j;
                ++digits;
            }
            if (digits > 0) {
                if (j < text.size() && isSpace(text[j]))
                    ++j; // one space ends a CSS escape
                appendUtf8(out, cp == 0 || cp > 0x10FFFF ? 0xFFFD : cp);
                i = j;
                continue;
            }
            if (text[j] == '\n' || text[j] == '\r') {
                i = j + 1; // a line continuation
                continue;
            }
            out += text[j]; // an escaped character stands for itself
            i = j + 1;
            continue;
        }
        out += text[i++];
    }
    // CSS comments out, joining what they split (u/**/rl( is url().
    std::string joined;
    joined.reserve(out.size());
    for (std::size_t i = 0; i < out.size();) {
        if (out[i] == '/' && i + 1 < out.size() && out[i + 1] == '*') {
            const std::size_t close = out.find("*/", i + 2);
            i = close == std::string::npos ? out.size() : close + 2;
            continue;
        }
        joined += out[i++];
    }
    return joined;
}

bool verified(const std::string& text)
{
    const std::string copy = normalised(text);
    if (containsCI(copy, "<!entity") || containsCI(copy, "<!doctype"))
        return false;
    for (const std::string_view atRule : {std::string_view("@import"), std::string_view("@font-face")}) {
        for (std::size_t at = findCI(copy, atRule); at != std::string::npos; at = findCI(copy, atRule, at + 1)) {
            const std::size_t after = at + atRule.size();
            if (after >= copy.size() || !isNameChar(copy[after]))
                return false;
        }
    }
    // Every href/src left names the drawing itself or a data: picture of
    // an allowed kind, quoted; xml:base is gone. Written out again here
    // rather than shared with the stripper, so the two cannot share a
    // blind spot in what they allow.
    AttrHit hit;
    std::size_t at = 0;
    // The element each hit sits in, tracked again here in one forward
    // pass: a fragment is allowed only on the elements that resolve
    // it within the drawing, the same list the stripper keeps.
    std::size_t scanned = 0;
    bool inTag = false;
    bool knownTag = false;
    char openQuote = 0;
    std::string element;
    std::string_view skipUntil;
    std::size_t skipMatched = 0;
    const auto scanTo = [&](std::size_t upto) {
        std::size_t i = scanned;
        while (i < upto) {
            const char c = copy[i];
            if (!skipUntil.empty()) {
                std::size_t matched = skipMatched + 1;
                if (matched > skipUntil.size())
                    matched = skipUntil.size();
                while (matched > 0
                    && std::string_view(copy).substr(i + 1 - matched, matched) != skipUntil.substr(0, matched))
                    --matched;
                skipMatched = matched;
                if (skipMatched == skipUntil.size()) {
                    skipUntil = {};
                    skipMatched = 0;
                }
                ++i;
            } else if (openQuote) {
                if (c == openQuote)
                    openQuote = 0;
                ++i;
            } else if (!inTag) {
                if (c != '<') {
                    ++i;
                    continue;
                }
                const std::string_view rest = std::string_view(copy).substr(i);
                if (rest.starts_with("<!--") || rest.starts_with("<![CDATA[") || rest.starts_with("<?")) {
                    skipUntil = rest.starts_with("<!--") ? "-->"
                        : rest.starts_with("<![CDATA[") ? "]]>" : "?>";
                    skipMatched = 0;
                    i += rest.starts_with("<![CDATA[") ? 9 : rest.starts_with("<!--") ? 4 : 2;
                    continue;
                }
                inTag = true;
                knownTag = false;
                element.clear();
                std::size_t j = i + 1;
                const auto startsName = [](char ch) {
                    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || ch == '_'
                        || static_cast<unsigned char>(ch) >= 0x80;
                };
                if (j < copy.size() && startsName(copy[j])) {
                    const std::size_t begin = j;
                    while (j < copy.size()
                        && (isNameChar(copy[j]) || copy[j] == '.' || copy[j] == ':'
                            || static_cast<unsigned char>(copy[j]) >= 0x80))
                        ++j;
                    std::string_view name = std::string_view(copy).substr(begin, j - begin);
                    if (const std::size_t colon = name.rfind(':'); colon != std::string_view::npos)
                        name = name.substr(colon + 1);
                    for (const char ch : name)
                        element += lower(ch);
                    knownTag = !element.empty();
                    i = j;
                } else {
                    ++i;
                }
            } else if (c == '"' || c == '\'') {
                openQuote = c;
                ++i;
            } else if (c == '>') {
                inTag = false;
                knownTag = false;
                element.clear();
                ++i;
            } else {
                ++i;
            }
        }
        scanned = upto;
    };
    const std::vector<std::string_view> names {"xlink:href", "xml:base", "href", "srcset", "src"};
    while (nextAttr(copy, at, names, hit)) {
        scanTo(hit.nameBegin);
        if (hit.name == "xml:base" || hit.name == "srcset" || !hit.quoted)
            return false;
        const std::string_view raw = std::string_view(copy).substr(hit.valueBegin, hit.valueEnd - hit.valueBegin);
        const std::string_view value = trimmed(raw);
        bool fragment = raw.size() >= 2 && raw.front() == '#';
        if (fragment) {
            for (const char c : raw.substr(1)) {
                if (!isNameChar(c) && c != '.' && c != ':' && static_cast<unsigned char>(c) < 0x80)
                    fragment = false;
            }
        }
        bool allowed = fragment && inTag && knownTag && !openQuote
            && (element == "use" || element == "a" || element == "mpath" || element == "textpath"
                || element == "lineargradient" || element == "radialgradient" || element == "pattern");
        if (!allowed && value.size() > 11 && equalCI(value.substr(0, 11), "data:image/")) {
            std::size_t i = 11;
            while (i < value.size() && isNameChar(value[i]))
                ++i;
            const std::string_view kind = value.substr(11, i - 11);
            allowed = (equalCI(kind, "png") || equalCI(kind, "jpeg") || equalCI(kind, "jpg") || equalCI(kind, "gif"))
                && i < value.size() && (value[i] == ';' || value[i] == ',');
        }
        if (!allowed)
            return false;
        at = hit.attrEnd;
        scanTo(hit.attrEnd); // as the stripper: the value is scanned too
    }
    // Every url(...) left names a fragment.
    NextChar singleQuote;
    NextChar doubleQuote;
    NextChar paren;
    for (std::size_t found = findCI(copy, "url"); found != std::string::npos; found = findCI(copy, "url", found + 3)) {
        std::size_t i = found + 3;
        while (i < copy.size() && isSpace(copy[i]))
            ++i;
        if ((found > 0 && isNameChar(copy[found - 1])) || i >= copy.size() || copy[i] != '(')
            continue;
        std::size_t j = i + 1;
        while (j < copy.size() && isSpace(copy[j]))
            ++j;
        std::size_t valueBegin = j;
        std::size_t valueEnd = j;
        if (j < copy.size() && (copy[j] == '"' || copy[j] == '\'')) {
            NextChar& nextQuote = copy[j] == '\'' ? singleQuote : doubleQuote;
            const std::size_t close = nextQuote.find(copy, copy[j], j + 1);
            if (close == std::string::npos)
                return false;
            valueBegin = j + 1;
            valueEnd = close;
        } else {
            const std::size_t close = paren.find(copy, ')', j);
            if (close == std::string::npos)
                return false;
            valueBegin = j;
            valueEnd = close;
        }
        if (!leftTrimmed(std::string_view(copy).substr(valueBegin, valueEnd - valueBegin)).starts_with('#'))
            return false;
    }
    return true;
}

// ---- the root element, its size, and the raster -----------------------------------

struct RootAttr {
    std::string_view name;
    std::string_view value;
    std::size_t valueBegin = 0; // the quoted value, quotes and all
    std::size_t valueEnd = 0;
};

struct Length {
    bool present = false;
    bool percent = false;
    double px = 0; // CSS pixels, when not a percentage
};

Length parseLength(std::string_view raw)
{
    Length out;
    const std::string_view v = trimmed(raw);
    if (v.empty())
        return out;
    const std::string text(v);
    char* end = nullptr;
    const double number = std::strtod(text.c_str(), &end);
    if (end == text.c_str() || !std::isfinite(number))
        return out;
    const std::string_view unit = trimmed(std::string_view(text).substr(static_cast<std::size_t>(end - text.c_str())));
    double factor = 1;
    if (unit.empty() || equalCI(unit, "px")) {
        factor = 1;
    } else if (unit == "%") {
        out.present = true;
        out.percent = true;
        return out;
    } else if (equalCI(unit, "in")) {
        factor = 96;
    } else if (equalCI(unit, "cm")) {
        factor = 96 / 2.54;
    } else if (equalCI(unit, "mm")) {
        factor = 96 / 25.4;
    } else if (equalCI(unit, "pt")) {
        factor = 96 / 72.0;
    } else if (equalCI(unit, "pc")) {
        factor = 16;
    } else if (equalCI(unit, "em")) {
        factor = 16;
    } else if (equalCI(unit, "ex")) {
        factor = 8;
    } else {
        return out; // a unit not read here is no size at all
    }
    out.present = true;
    out.px = number * factor;
    return out;
}

double clamped(double v)
{
    return std::clamp(v, 0.001, 1'000'000.0);
}

std::string numberText(double v)
{
    char buffer[64];
    std::snprintf(buffer, sizeof buffer, "%.4f", v);
    std::string out(buffer);
    while (out.find('.') != std::string::npos && (out.back() == '0' || out.back() == '.'))
        out.pop_back();
    return out;
}

} // namespace

Prepared prepare(std::string_view bytes)
{
    Prepared out;
    if (bytes.size() > extractproto::kSvgMaxBytes) {
        out.reason = SvgReason::TooLarge;
        return out;
    }
    std::string text;
    if (const SvgReason reason = decode(bytes, text); reason != SvgReason::None) {
        out.reason = reason;
        return out;
    }
    // Entities are not stripped or expanded: a file that defines them is
    // not drawn. A DOCTYPE with an internal subset is the same door; a
    // plain one (an external DTD named) is removed whole, quotes and all.
    if (containsCI(text, "<!entity")) {
        out.reason = SvgReason::EntityRefused;
        return out;
    }
    Stripper stripper;
    {
        // One pass, the ranges taken out together at the end: erasing
        // each and searching afresh from the top moves the whole text
        // per DOCTYPE. One spelled across a removed one is left in
        // the text for verification to refuse, not drawn.
        std::vector<std::pair<std::size_t, std::size_t>> gone;
        for (std::size_t at = findCI(text, "<!doctype"); at != std::string::npos;) {
            std::size_t i = at + 9;
            char quote = 0;
            bool subset = false;
            for (; i < text.size(); ++i) {
                const char c = text[i];
                if (quote) {
                    if (c == quote)
                        quote = 0;
                } else if (c == '"' || c == '\'') {
                    quote = c;
                } else if (c == '[') {
                    subset = true;
                } else if (c == '>') {
                    ++i;
                    break;
                }
            }
            if (subset) {
                out.reason = SvgReason::EntityRefused;
                return out;
            }
            if (containsCI(std::string_view(text).substr(at, i - at), "system")
                || containsCI(std::string_view(text).substr(at, i - at), "public"))
                stripper.flags |= extractproto::kSvgExternalStripped;
            gone.emplace_back(at, i);
            at = findCI(text, "<!doctype", i);
        }
        eraseRanges(text, std::move(gone));
    }

    stripper.stylesheetInstructions(text);
    stripper.smilHref(text);
    stripper.fontFaces(text);
    stripper.imports(text);
    stripper.urls(text);
    stripper.attributes(text);
    out.flags = stripper.flags;

    if (!verified(text)) {
        out.reason = SvgReason::ExternalRefused;
        return out;
    }

    // The root element: the first element in the file, past comments and
    // processing instructions, and it must be <svg>.
    std::size_t rootAt = std::string::npos;
    std::size_t rootEnd = 0;
    for (std::size_t i = 0; i < text.size();) {
        const std::size_t lt = text.find('<', i);
        if (lt == std::string::npos)
            break;
        if (text.compare(lt, 4, "<!--") == 0) {
            const std::size_t close = text.find("-->", lt + 4);
            if (close == std::string::npos)
                break;
            i = close + 3;
            continue;
        }
        if (text.compare(lt, 2, "<?") == 0) {
            const std::size_t close = text.find("?>", lt + 2);
            if (close == std::string::npos)
                break;
            i = close + 2;
            continue;
        }
        if (text.compare(lt, 2, "<!") == 0) {
            i = tagEnd(text, lt + 2);
            continue;
        }
        rootAt = lt;
        rootEnd = tagEnd(text, lt + 1);
        break;
    }
    if (rootAt == std::string::npos || !equalCI(std::string_view(text).substr(rootAt + 1, 3), "svg")
        || (rootAt + 4 < text.size() && isNameChar(text[rootAt + 4]))) {
        out.reason = SvgReason::NotSvg;
        return out;
    }
    // Its attributes, with where their values sit for the rewrite below.
    std::vector<RootAttr> attrs;
    {
        std::size_t i = rootAt + 4;
        while (i < rootEnd) {
            while (i < rootEnd && isSpace(text[i]))
                ++i;
            if (i >= rootEnd || text[i] == '>' || text[i] == '/')
                break;
            const std::size_t nameBegin = i;
            while (i < rootEnd && !isSpace(text[i]) && text[i] != '=' && text[i] != '>' && text[i] != '/')
                ++i;
            RootAttr attr;
            attr.name = std::string_view(text).substr(nameBegin, i - nameBegin);
            while (i < rootEnd && isSpace(text[i]))
                ++i;
            if (i < rootEnd && text[i] == '=') {
                ++i;
                while (i < rootEnd && isSpace(text[i]))
                    ++i;
                if (i < rootEnd && (text[i] == '"' || text[i] == '\'')) {
                    const char quote = text[i];
                    const std::size_t close = text.find(quote, i + 1);
                    if (close == std::string::npos || close >= rootEnd)
                        break;
                    attr.valueBegin = i;
                    attr.valueEnd = close + 1;
                    attr.value = std::string_view(text).substr(i + 1, close - i - 1);
                    i = close + 1;
                } else {
                    const std::size_t begin = i;
                    while (i < rootEnd && !isSpace(text[i]) && text[i] != '>')
                        ++i;
                    attr.valueBegin = begin;
                    attr.valueEnd = i;
                    attr.value = std::string_view(text).substr(begin, i - begin);
                }
            }
            if (!attr.name.empty())
                attrs.push_back(attr);
        }
    }
    const auto attrOf = [&attrs](std::string_view name) -> const RootAttr* {
        for (const RootAttr& attr : attrs)
            if (attr.name == name)
                return &attr;
        return nullptr;
    };
    // viewBox: four numbers, its width and height positive and finite. A
    // negative origin is the drawing's own business.
    bool viewBox = false;
    double boxX = 0;
    double boxY = 0;
    double boxWidth = 0;
    double boxHeight = 0;
    if (const RootAttr* attr = attrOf("viewBox")) {
        std::vector<double> numbers;
        const std::string value(attr->value);
        const char* p = value.c_str();
        while (*p) {
            while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r' || *p == ',')
                ++p;
            if (!*p)
                break;
            char* end = nullptr;
            const double number = std::strtod(p, &end);
            if (end == p || !std::isfinite(number)) {
                numbers.clear();
                break;
            }
            numbers.push_back(number);
            p = end;
        }
        if (numbers.size() == 4 && numbers[2] > 0 && numbers[3] > 0) {
            viewBox = true;
            boxX = numbers[0];
            boxY = numbers[1];
            boxWidth = numbers[2];
            boxHeight = numbers[3];
        }
    }
    const Length width = attrOf("width") ? parseLength(attrOf("width")->value) : Length {};
    const Length height = attrOf("height") ? parseLength(attrOf("height")->value) : Length {};
    const bool hasWidth = width.present && !width.percent && width.px > 0;
    const bool hasHeight = height.present && !height.percent && height.px > 0;

    double logicalWidth = 0;
    double logicalHeight = 0;
    double ratio = 1; // width over height, of the rectangle drawn into
    if (viewBox && hasWidth && hasHeight) {
        // The viewBox is the size stated; the viewport's ratio is the
        // rectangle's, and preserveAspectRatio meets it as it says.
        logicalWidth = boxWidth;
        logicalHeight = boxHeight;
        ratio = clamped(width.px) / clamped(height.px);
        out.logicalKind = SvgLogicalKind::ViewBox;
    } else if (viewBox) {
        logicalWidth = boxWidth;
        logicalHeight = boxHeight;
        ratio = clamped(boxWidth) / clamped(boxHeight);
        out.logicalKind = SvgLogicalKind::ViewBox;
    } else if (hasWidth && hasHeight) {
        logicalWidth = width.px;
        logicalHeight = height.px;
        ratio = clamped(width.px) / clamped(height.px);
        out.logicalKind = SvgLogicalKind::WidthHeight;
    } else if (hasWidth || hasHeight) {
        logicalWidth = logicalHeight = hasWidth ? width.px : height.px; // the other side: square
        ratio = 1;
        out.logicalKind = SvgLogicalKind::WidthHeight;
    } else {
        out.logicalKind = width.percent || height.percent ? SvgLogicalKind::Percent : SvgLogicalKind::None;
        out.flags |= extractproto::kSvgNoIntrinsicSize;
    }
    if (out.logicalKind == SvgLogicalKind::ViewBox || out.logicalKind == SvgLogicalKind::WidthHeight) {
        out.logicalWidth = static_cast<float>(clamped(logicalWidth));
        out.logicalHeight = static_cast<float>(clamped(logicalHeight));
        const double longer = std::clamp(std::ceil(std::max(logicalWidth, logicalHeight)), 1024.0, 4096.0);
        const double wide = ratio >= 1 ? longer : std::max(1.0, std::round(longer * ratio));
        const double tall = ratio >= 1 ? std::max(1.0, std::round(longer / ratio)) : longer;
        out.rasterWidth = static_cast<std::uint32_t>(wide);
        out.rasterHeight = static_cast<std::uint32_t>(tall);
        if (std::max(ratio, 1 / ratio) > 1024)
            out.flags |= extractproto::kSvgExtremeAspect;
    } else {
        // No size of its own: a square canvas, a user unit a pixel, so an
        // icon drawn in small coordinates sits in its corner as written.
        out.rasterWidth = 1024;
        out.rasterHeight = 1024;
        logicalWidth = logicalHeight = 1024;
    }

    // preserveAspectRatio, by its grammar and case-sensitively:
    // [defer] align [meet|slice], align alone meaning meet, none
    // taking no meet/slice after it. Anything else is the default,
    // centred meet, alignment and all -- not the loose reading
    // (a "slice" anywhere) this used to give such values.
    if (const RootAttr* attr = attrOf("preserveAspectRatio")) {
        std::vector<std::string_view> tokens;
        std::string_view rest = attr->value;
        while (!rest.empty()) {
            rest = leftTrimmed(rest);
            if (rest.empty())
                break;
            std::size_t end = 0;
            while (end < rest.size() && !isSpace(rest[end]))
                ++end;
            tokens.push_back(rest.substr(0, end));
            rest = rest.substr(end);
        }
        std::size_t at = 0;
        if (at < tokens.size() && tokens[at] == "defer")
            ++at;
        bool valid = false;
        if (at < tokens.size() && tokens[at] == "none") {
            valid = at + 1 == tokens.size();
            if (valid)
                out.aspect = Aspect::None;
        } else if (at < tokens.size()) {
            const std::string_view align = tokens[at];
            const auto axis = [](std::string_view part, double& value) {
                if (part == "Min")
                    value = 0;
                else if (part == "Mid")
                    value = 0.5;
                else if (part == "Max")
                    value = 1;
                else
                    return false;
                return true;
            };
            double alignX = 0.5;
            double alignY = 0.5;
            if (align.size() == 8 && align[0] == 'x' && align[4] == 'Y'
                && axis(align.substr(1, 3), alignX) && axis(align.substr(5, 3), alignY)) {
                if (at + 1 == tokens.size()) {
                    valid = true;
                } else if (at + 2 == tokens.size() && (tokens[at + 1] == "meet" || tokens[at + 1] == "slice")) {
                    valid = true;
                    out.aspect = tokens[at + 1] == "slice" ? Aspect::Slice : Aspect::Meet;
                }
                if (valid) {
                    out.alignX = alignX;
                    out.alignY = alignY;
                }
            }
        }
        if (!valid) {
            out.aspect = Aspect::Meet;
            out.alignX = 0.5;
            out.alignY = 0.5;
        }
    }
    if (containsCI(text, "<animate") || containsCI(text, "<set") || containsCI(text, "@keyframes")
        || containsCI(text, "animation:") || containsCI(text, "animation-name:"))
        out.flags |= extractproto::kSvgAnimated;

    // The root, rewritten for the renderer: width/height the raster's, so
    // its default size is the rectangle drawn into, and a viewBox where
    // the file had no usable one, so user units map as the size above
    // says. Everything else of the tag is left as written.
    std::vector<std::pair<std::pair<std::size_t, std::size_t>, std::string>> edits;
    const auto setAttr = [&](std::string_view name, const std::string& value) {
        if (const RootAttr* attr = attrOf(name))
            edits.push_back({{attr->valueBegin, attr->valueEnd}, "\"" + value + "\""});
        else
            edits.push_back({{rootEnd - (rootEnd >= 2 && text[rootEnd - 2] == '/' ? 2 : 1),
                                  rootEnd - (rootEnd >= 2 && text[rootEnd - 2] == '/' ? 2 : 1)},
                " " + std::string(name) + "=\"" + value + "\""});
    };
    setAttr("width", std::to_string(out.rasterWidth));
    setAttr("height", std::to_string(out.rasterHeight));
    if (!viewBox) {
        setAttr("viewBox", "0 0 " + numberText(clamped(logicalWidth)) + " " + numberText(clamped(logicalHeight)));
    } else if (out.aspect != Aspect::None) {
        // Meet/slice with its alignment, as a widened (or narrowed)
        // viewBox: the visible user rectangle at the raster's ratio,
        // placed by the alignment, so the renderer stretches it over
        // the whole raster undistorted and what lies outside the
        // viewBox still shows in the letterbox, as in a browser.
        // QtSvg honours neither alignment nor slice on the root, so
        // this is where both are settled. A visible rectangle that
        // cannot be written (overflow, underflow to nothing) leaves
        // the viewBox as written and the aspect for the drawing side
        // to place by bounds instead.
        const double rasterRatio = static_cast<double>(out.rasterWidth) / out.rasterHeight;
        const bool slice = out.aspect == Aspect::Slice;
        const double visibleWidth = slice ? std::min(boxWidth, boxHeight * rasterRatio)
                                          : std::max(boxWidth, boxHeight * rasterRatio);
        const double visibleHeight = slice ? std::min(boxHeight, boxWidth / rasterRatio)
                                           : std::max(boxHeight, boxWidth / rasterRatio);
        const double visibleX = boxX - out.alignX * (visibleWidth - boxWidth);
        const double visibleY = boxY - out.alignY * (visibleHeight - boxHeight);
        if (std::isfinite(visibleX) && std::isfinite(visibleY) && std::isfinite(visibleWidth)
            && std::isfinite(visibleHeight) && visibleWidth > 0 && visibleHeight > 0) {
            const auto exact = [](double v) {
                char buffer[64];
                std::snprintf(buffer, sizeof buffer, "%.17g", v);
                return std::string(buffer);
            };
            setAttr("viewBox",
                exact(visibleX) + " " + exact(visibleY) + " " + exact(visibleWidth) + " " + exact(visibleHeight));
            out.aspect = Aspect::None; // settled here; stretch it whole
        }
    }
    std::ranges::sort(edits, [](const auto& a, const auto& b) { return a.first.first > b.first.first; });
    for (const auto& [range, replacement] : edits)
        text.replace(range.first, range.second - range.first, replacement);

    out.text = std::move(text);
    out.reason = SvgReason::None;
    return out;
}

} // namespace ws::svgtext
