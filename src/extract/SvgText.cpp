#include "SvgText.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <optional>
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

// The root element: the first element in the text, past comments and
// processing instructions (a <!...> that is neither is skipped whole).
// `at` is npos when there is none; `end` is just past its '>', or the
// end of the text when the tag never closes. prepare() judges whether
// it is an <svg>; the font rewrite reuses the same finding so the two
// cannot disagree about which tag is the root.
struct RootTag {
    std::size_t at = std::string_view::npos;
    std::size_t end = 0;
};

RootTag findRoot(std::string_view text)
{
    for (std::size_t i = 0; i < text.size();) {
        const std::size_t lt = text.find('<', i);
        if (lt == std::string_view::npos)
            break;
        if (text.compare(lt, 4, "<!--") == 0) {
            const std::size_t close = text.find("-->", lt + 4);
            if (close == std::string_view::npos)
                break;
            i = close + 3;
            continue;
        }
        if (text.compare(lt, 2, "<?") == 0) {
            const std::size_t close = text.find("?>", lt + 2);
            if (close == std::string_view::npos)
                break;
            i = close + 2;
            continue;
        }
        if (text.compare(lt, 2, "<!") == 0) {
            i = tagEnd(text, lt + 2);
            continue;
        }
        return {lt, tagEnd(text, lt + 1)};
    }
    return {};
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

// ---- font fallback ----------------------------------------------------------------
// The deciding half of the header's font note. A declaration value is
// resolved in two passes over its comma-separated candidates, so the
// list keeps its meaning: first a generic family (to its pick) or a
// family that is actually present (in the database's spelling), then --
// only when nothing in the list is present -- a known alias to the face
// it stands for, and failing all that the sans pick. An alias therefore
// never beats a later candidate that is installed. The scanner that
// finds declarations is context-aware and single-pass: it rewrites only
// inside tags and <style> content, never visible text, script, comments
// or CDATA outside <style>, because this layer is about appearance and
// may not corrupt what the drawing says. Candidates are attacker-shaped
// input, so family lookup is a binary search over a sorted vector (no
// hash table to collide), a value over 8 KiB or over 64 candidates
// resolves straight to the sans pick, and a replacement name is written
// only when it is plain letters, digits, spaces, hyphens, underscores
// and non-ASCII bytes, at most 64 bytes -- nothing that could spell a
// reference back into the text.

int compareLower(std::string_view a, std::string_view b)
{
    const std::size_t common = std::min(a.size(), b.size());
    for (std::size_t i = 0; i < common; ++i) {
        const char x = lower(a[i]);
        const char y = lower(b[i]);
        if (x != y)
            return x < y ? -1 : 1;
    }
    return a.size() == b.size() ? 0 : a.size() < b.size() ? -1 : 1;
}

// The enumerated families, sorted for binary search. The sort is stable,
// so among spellings that differ only in ASCII case the one enumerated
// first is the canonical one handed back.
struct FamilyIndex {
    std::vector<std::string> sorted;

    explicit FamilyIndex(const std::vector<std::string>& families) : sorted(families)
    {
        std::ranges::stable_sort(sorted, [](const std::string& a, const std::string& b) {
            return compareLower(a, b) < 0;
        });
    }

    const std::string* find(std::string_view name) const
    {
        std::size_t lo = 0;
        std::size_t hi = sorted.size();
        while (lo < hi) {
            const std::size_t mid = lo + (hi - lo) / 2;
            const int order = compareLower(sorted[mid], name);
            if (order < 0)
                lo = mid + 1;
            else if (order > 0)
                hi = mid;
            else {
                std::size_t first = mid;
                while (first > 0 && compareLower(sorted[first - 1], name) == 0)
                    --first;
                return &sorted[first];
            }
        }
        return nullptr;
    }
};

bool usableFamily(std::string_view name)
{
    if (name.empty() || name.size() > 64)
        return false;
    for (const char c : name) {
        const auto byte = static_cast<unsigned char>(c);
        if (byte >= 0x80 || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')
            || c == ' ' || c == '-' || c == '_')
            continue;
        return false;
    }
    return true;
}

// Preference groups in FontPicks order: sans, serif, mono, cursive,
// fantasy, cjkSans, cjkSerif. Arial leads the sans group because SVG
// authors write to Arial/Helvetica metrics; the .ttc CJK faces are
// listed first for the machines that do enumerate them, with the
// single-file SimHei/FangSong/KaiTi as the usual landing place.
const std::vector<std::vector<std::string_view>>& preferenceGroups()
{
    static const std::vector<std::vector<std::string_view>> groups {
        {"Arial", "Segoe UI", "Tahoma", "Verdana", "DejaVu Sans"},
        {"Times New Roman", "Georgia", "DejaVu Serif"},
        {"Consolas", "Courier New", "Cascadia Mono", "DejaVu Sans Mono"},
        {"Comic Sans MS", "Segoe Print", "Segoe Script"},
        {"Impact", "Papyrus"},
        {"Microsoft YaHei UI", "Microsoft YaHei", "SimHei", "DengXian", "Noto Sans CJK SC",
            "Source Han Sans SC"},
        {"SimSun", "FangSong", "KaiTi", "Noto Serif CJK SC", "Source Han Serif SC"},
    };
    return groups;
}

const std::string& pickOf(const FontPicks& picks, std::size_t group)
{
    switch (group) {
    case 0:
        return picks.sans;
    case 1:
        return picks.serif;
    case 2:
        return picks.mono;
    case 3:
        return picks.cursive;
    case 4:
        return picks.fantasy;
    case 5:
        return picks.cjkSans;
    default:
        return picks.cjkSerif;
    }
}

// One row of the shared alias table: what a name stands for. `targets`
// is the substitution list (the pick, then its CJK companion where one
// applies); `primary` is the single family a rewritten declaration
// resolves to. Generic families resolve in the first pass, the rest in
// the second, which is what keeps an alias behind an installed family.
struct AliasEntry {
    std::string key;
    std::vector<std::string> targets;
    std::string primary;
    bool generic = false;
};

// The table in substitution order: generic families, common missing
// aliases, absent preference families, Chinese family names. The
// rewrite reads the same rows, so the two cannot drift apart.
std::vector<AliasEntry> aliasTable(const FontPicks& picks, const FamilyIndex& families)
{
    std::vector<AliasEntry> table;
    const auto add = [&table](std::string key, std::vector<std::string> targets, std::string primary,
                         bool generic = false) {
        table.push_back({std::move(key), std::move(targets), std::move(primary), generic});
    };
    const std::vector<std::string> sansChain {picks.sans, picks.cjkSans};
    const std::vector<std::string> serifChain {picks.serif, picks.cjkSerif};
    for (const std::string_view name : {"sans-serif", "ui-sans-serif", "ui-rounded", "system-ui"})
        add(std::string(name), sansChain, picks.sans, true);
    for (const std::string_view name : {"serif", "ui-serif"})
        add(std::string(name), serifChain, picks.serif, true);
    for (const std::string_view name : {"monospace", "ui-monospace"})
        add(std::string(name), {picks.mono, picks.cjkSans}, picks.mono, true);
    add("cursive", {picks.cursive, picks.cjkSerif}, picks.cursive, true);
    add("fantasy", {picks.fantasy}, picks.fantasy, true);
    add("fangsong", {picks.cjkSerif}, picks.cjkSerif, true);
    add("math", serifChain, picks.serif, true);
    // Colour emoji faces are barely reachable through this renderer;
    // the sans chain at least draws the text around them.
    add("emoji", sansChain, picks.sans, true);

    add("Helvetica", sansChain, picks.sans);
    add("Helvetica Neue", sansChain, picks.sans);
    add("Times", serifChain, picks.serif);
    add("Courier", {picks.mono, picks.cjkSans}, picks.mono);
    add("Sans Serif", sansChain, picks.sans); // the offscreen default's own name
    // The dialog pseudo-families mean Tahoma where there is one.
    const std::string* tahoma = families.find("Tahoma");
    const std::string shell = tahoma ? *tahoma : picks.sans;
    add("MS Shell Dlg", {shell}, shell);
    add("MS Shell Dlg 2", {shell}, shell);

    const auto& groups = preferenceGroups();
    for (std::size_t group = 0; group < groups.size(); ++group)
        for (const std::string_view name : groups[group])
            if (!families.find(name))
                add(std::string(name), {pickOf(picks, group)}, pickOf(picks, group));

    // Chinese names, for the machines whose .ttc faces are not
    // enumerated under either spelling. A substitution only decides
    // where a missing family lands, so a present one is not taken over.
    add("微软雅黑", {picks.cjkSans}, picks.cjkSans);
    add("宋体", {picks.cjkSerif}, picks.cjkSerif);
    add("黑体", {picks.cjkSans}, picks.cjkSans);
    add("楷体", {picks.cjkSerif}, picks.cjkSerif);
    add("仿宋", {picks.cjkSerif}, picks.cjkSerif);
    add("等线", {picks.cjkSans}, picks.cjkSans);
    return table;
}

// A candidate as it is matched: CSS escapes and XML character
// references decoded, so a family spelled either way still names
// itself. Comments are not stripped here on purpose: a value carrying
// one ("Arial /*c*/") then matches nothing and lands on the next
// candidate or the sans pick -- a safe landing, recorded as a residual
// rather than parsed around.
std::string decodeName(std::string_view raw)
{
    std::string out;
    out.reserve(raw.size());
    for (std::size_t i = 0; i < raw.size();) {
        if (raw[i] == '&') {
            const std::size_t semiAt = raw.substr(i, std::min<std::size_t>(13, raw.size() - i)).find(';');
            if (semiAt != std::string_view::npos) {
                const std::string_view body = raw.substr(i + 1, semiAt - 1);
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
                if (decoded) {
                    appendUtf8(out, cp == 0 || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF) ? 0xFFFD : cp);
                    i += semiAt + 1;
                    continue;
                }
            }
        }
        if (raw[i] == '\\' && i + 1 < raw.size()) {
            std::size_t j = i + 1;
            std::uint32_t cp = 0;
            int digits = 0;
            while (j < raw.size() && digits < 6) {
                const char c = raw[j];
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
                if (j < raw.size() && isSpace(raw[j])) {
                    if (raw[j] == '\r' && j + 1 < raw.size() && raw[j + 1] == '\n')
                        ++j;
                    ++j; // one space ends a CSS escape
                }
                appendUtf8(out, cp == 0 || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF) ? 0xFFFD : cp);
                i = j;
                continue;
            }
            if (raw[j] == '\n' || raw[j] == '\r') {
                i = j + 1; // a line continuation names nothing
                continue;
            }
            out += raw[j]; // an escaped character stands for itself
            i = j + 1;
            continue;
        }
        out += raw[i++];
    }
    return out;
}

std::string collapseSpaces(std::string_view raw)
{
    std::string out;
    out.reserve(raw.size());
    for (const char c : raw) {
        if (isSpace(c)) {
            if (!out.empty() && out.back() != ' ')
                out += ' ';
        } else {
            out += c;
        }
    }
    if (!out.empty() && out.back() == ' ')
        out.pop_back();
    return out;
}

struct Candidate {
    std::string name;
    bool quoted = false; // a quoted generic or keyword is a family name, not the generic
};

Candidate normalisedCandidate(std::string_view raw)
{
    const std::string_view value = trimmed(raw);
    Candidate out;
    if (value.size() >= 2 && (value.front() == '"' || value.front() == '\'') && value.back() == value.front()) {
        out.quoted = true;
        out.name = collapseSpaces(decodeName(value.substr(1, value.size() - 2)));
    } else {
        out.name = collapseSpaces(decodeName(value));
    }
    return out;
}

// Picks as the rewrite can use them: a name that could not be written
// back plainly is no pick, and the sans pick falls back to the literal
// name rather than leaving a declaration empty. fontPicks() output
// needs neither step; this guards a caller-built set.
FontPicks effectivePicks(FontPicks picks)
{
    const auto usableOr = [](std::string& pick, const char* fallback) {
        if (!usableFamily(pick))
            pick = fallback;
    };
    usableOr(picks.sans, "Arial");
    usableOr(picks.serif, "");
    usableOr(picks.mono, "");
    usableOr(picks.cursive, "");
    usableOr(picks.fantasy, "");
    usableOr(picks.cjkSans, "");
    usableOr(picks.cjkSerif, "");
    return picks;
}

struct FontContext {
    const FamilyIndex& families;
    FontPicks picks; // effective: every name usable, sans never empty
    std::vector<AliasEntry> aliases;
    std::vector<const AliasEntry*> aliasesByKey; // the same rows, sorted for binary search

    FontContext(const FamilyIndex& index, const FontPicks& given)
        : families(index), picks(effectivePicks(given)), aliases(aliasTable(picks, index))
    {
        aliasesByKey.reserve(aliases.size());
        for (const AliasEntry& entry : aliases)
            aliasesByKey.push_back(&entry);
        std::ranges::stable_sort(aliasesByKey, [](const AliasEntry* a, const AliasEntry* b) {
            return compareLower(a->key, b->key) < 0;
        });
    }

    const AliasEntry* aliasFor(std::string_view name) const
    {
        std::size_t lo = 0;
        std::size_t hi = aliasesByKey.size();
        while (lo < hi) {
            const std::size_t mid = lo + (hi - lo) / 2;
            const int order = compareLower(aliasesByKey[mid]->key, name);
            if (order < 0)
                lo = mid + 1;
            else if (order > 0)
                hi = mid;
            else
                return aliasesByKey[mid];
        }
        return nullptr;
    }
};

bool cssWideKeyword(std::string_view name)
{
    return equalCI(name, "inherit") || equalCI(name, "unset") || equalCI(name, "initial")
        || equalCI(name, "revert") || equalCI(name, "revert-layer");
}

// A family list resolved to the one family it lands on. Always a
// usable name: the sans pick is the floor.
std::string resolveFamilyList(std::string_view value, const FontContext& context)
{
    if (value.size() > 8192)
        return context.picks.sans;
    // Split on commas that are neither quoted nor parenthesised (a
    // var() fallback's comma is its own). A comma spelled as a
    // character reference does not split here; decoded afterwards it
    // makes the candidate match nothing, the recorded residual.
    std::vector<Candidate> candidates;
    std::size_t begin = 0;
    char quote = 0;
    int parens = 0;
    const auto take = [&](std::size_t end) {
        Candidate candidate = normalisedCandidate(value.substr(begin, end - begin));
        if (!candidate.name.empty())
            candidates.push_back(std::move(candidate));
    };
    for (std::size_t i = 0; i < value.size(); ++i) {
        const char c = value[i];
        if (quote) {
            if (c == '\\')
                ++i;
            else if (c == quote)
                quote = 0;
        } else if (c == '"' || c == '\'') {
            quote = c;
        } else if (c == '\\') {
            ++i; // an escaped comma is part of the name
        } else if (c == '(') {
            ++parens;
        } else if (c == ')') {
            parens = std::max(0, parens - 1);
        } else if (c == ',' && parens == 0) {
            take(i);
            begin = i + 1;
        }
    }
    take(value.size());
    if (candidates.size() > 64)
        return context.picks.sans;

    // First pass: a generic family to its pick, a present family to
    // itself. An empty pick is a miss, not an empty declaration, and a
    // present family whose spelling could not be written back plainly
    // is skipped rather than spliced into the text.
    for (const Candidate& candidate : candidates) {
        if (!candidate.quoted) {
            if (cssWideKeyword(candidate.name))
                continue; // in a list it names no family
            if (const AliasEntry* alias = context.aliasFor(candidate.name); alias && alias->generic) {
                if (usableFamily(alias->primary))
                    return alias->primary;
                continue;
            }
        }
        if (const std::string* present = context.families.find(candidate.name)) {
            if (usableFamily(*present))
                return *present;
            continue;
        }
    }
    // Second pass: known aliases, in list order.
    for (const Candidate& candidate : candidates) {
        if (const AliasEntry* alias = context.aliasFor(candidate.name);
            alias && !alias->generic && usableFamily(alias->primary))
            return alias->primary;
    }
    return context.picks.sans;
}

bool wholeVar(std::string_view value)
{
    const std::string_view v = trimmed(value);
    if (v.size() < 5 || !equalCI(v.substr(0, 4), "var("))
        return false;
    int parens = 0;
    char quote = 0;
    for (std::size_t i = 3; i < v.size(); ++i) {
        const char c = v[i];
        if (quote) {
            if (c == '\\')
                ++i;
            else if (c == quote)
                quote = 0;
        } else if (c == '"' || c == '\'') {
            quote = c;
        } else if (c == '(') {
            ++parens;
        } else if (c == ')' && --parens == 0) {
            return i == v.size() - 1;
        }
    }
    return false;
}

// A whole font-family value resolved, or nothing when it is to be left
// as written: var() (the renderer settles it, or ignores it onto the
// inherited face) and inherit/unset away from the root, where mapping
// them to the sans pick would cut the inheritance they ask for. On the
// root there is nothing to inherit, and leaving them would also block
// the root injection, so there they resolve to the sans pick. The
// CSS-wide keywords and var() count only as the whole value, unquoted.
std::optional<std::string> resolveDeclaration(std::string_view value, const FontContext& context, bool root)
{
    if (value.size() > 8192)
        return context.picks.sans;
    if (trimmed(value).empty())
        return context.picks.sans;
    if (wholeVar(value))
        return std::nullopt;
    const Candidate whole = normalisedCandidate(value);
    if (!whole.quoted) {
        if (equalCI(whole.name, "inherit") || equalCI(whole.name, "unset")) {
            if (root)
                return context.picks.sans;
            return std::nullopt;
        }
        if (equalCI(whole.name, "initial") || equalCI(whole.name, "revert")
            || equalCI(whole.name, "revert-layer"))
            return context.picks.sans;
    }
    return resolveFamilyList(value, context);
}

struct FontEdit {
    std::size_t begin = 0;
    std::size_t end = 0;
    std::string replacement;
};

// A tag read as a tag: its qualified name and each attribute's name and
// value span, so an attribute value that merely mentions font-family=
// is never mistaken for the attribute, and a namespaced x:font-family
// is not the presentation attribute.
struct TagAttr {
    std::string_view name;
    bool hasValue = false;
    bool quoted = false;
    std::size_t valueBegin = 0;
    std::size_t valueEnd = 0;
};

struct Tag {
    std::string_view qualifiedName;
    std::string localName; // lower-case, after the last ':'
    std::vector<TagAttr> attrs;
    std::size_t end = 0; // just past '>', or the end of the text
    bool closed = false;
    bool selfClosing = false;
    std::size_t gtAt = 0;
    std::size_t slashAt = 0; // the self-closing '/', when there is one
};

bool nameStart(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'
        || static_cast<unsigned char>(c) >= 0x80;
}

// `lt` at the '<' of an opening tag whose name starts at lt + 1.
Tag parseTag(std::string_view text, std::size_t lt)
{
    Tag tag;
    std::size_t i = lt + 1;
    const std::size_t nameBegin = i;
    while (i < text.size()
        && (isNameChar(text[i]) || text[i] == '.' || text[i] == ':' || static_cast<unsigned char>(text[i]) >= 0x80))
        ++i;
    tag.qualifiedName = text.substr(nameBegin, i - nameBegin);
    std::string_view local = tag.qualifiedName;
    if (const std::size_t colon = local.rfind(':'); colon != std::string_view::npos)
        local = local.substr(colon + 1);
    for (const char c : local)
        tag.localName += lower(c);
    tag.end = text.size();
    while (i < text.size()) {
        while (i < text.size() && isSpace(text[i]))
            ++i;
        if (i >= text.size())
            break;
        if (text[i] == '>') {
            tag.closed = true;
            tag.gtAt = i;
            tag.end = i + 1;
            return tag;
        }
        if (text[i] == '/') {
            if (i + 1 < text.size() && text[i + 1] == '>') {
                tag.closed = true;
                tag.selfClosing = true;
                tag.slashAt = i;
                tag.gtAt = i + 1;
                tag.end = i + 2;
                return tag;
            }
            ++i; // a stray slash names no attribute
            continue;
        }
        const std::size_t attrBegin = i;
        while (i < text.size() && !isSpace(text[i]) && text[i] != '=' && text[i] != '>' && text[i] != '/'
            && text[i] != '<')
            ++i;
        TagAttr attr;
        attr.name = text.substr(attrBegin, i - attrBegin);
        if (attr.name.empty()) {
            ++i; // a stray character: step over it, read no attribute
            continue;
        }
        while (i < text.size() && isSpace(text[i]))
            ++i;
        if (i < text.size() && text[i] == '=') {
            ++i;
            while (i < text.size() && isSpace(text[i]))
                ++i;
            attr.hasValue = true;
            if (i < text.size() && (text[i] == '"' || text[i] == '\'')) {
                const char quote = text[i];
                const std::size_t close = text.find(quote, i + 1);
                attr.quoted = true;
                attr.valueBegin = i + 1;
                if (close == std::string_view::npos) {
                    attr.valueEnd = text.size();
                    i = text.size();
                } else {
                    attr.valueEnd = close;
                    i = close + 1;
                }
            } else {
                attr.valueBegin = i;
                while (i < text.size() && !isSpace(text[i]) && text[i] != '>')
                    ++i;
                attr.valueEnd = i;
                // The self-closing slash is not the value's.
                if (attr.valueEnd > attr.valueBegin && text[attr.valueEnd - 1] == '/'
                    && attr.valueEnd < text.size() && text[attr.valueEnd] == '>')
                    --attr.valueEnd;
                i = attr.valueEnd;
            }
        }
        tag.attrs.push_back(attr);
    }
    return tag;
}

// A closing tag for the qualified name, exactly: </svg:style> closes
// <svg:style>, </style> does not. Case is not exact, matching how the
// opening name was recognised.
bool closeTagAt(std::string_view text, std::size_t at, std::string_view qualifiedName)
{
    if (text.compare(at, 2, "</") != 0)
        return false;
    const std::size_t nameAt = at + 2;
    if (nameAt + qualifiedName.size() > text.size()
        || !equalCI(text.substr(nameAt, qualifiedName.size()), qualifiedName))
        return false;
    const std::size_t after = nameAt + qualifiedName.size();
    return after >= text.size() || isSpace(text[after]) || text[after] == '>' || text[after] == '/';
}

bool identChar(char c)
{
    return isNameChar(c) || c == '\\' || static_cast<unsigned char>(c) >= 0x80;
}

// Whitespace and CSS comments skipped between a property name and its
// colon. In <style> content a comment that holds the element's end (or
// another XML construct) is not skipped over: the XML layer ends the
// element there whatever the CSS says, so the match fails and the
// scanner meets the construct itself. Returns npos on such a failure
// or an unterminated comment.
std::size_t skipCssBlanks(std::string_view text, std::size_t at, std::size_t bound,
    std::string_view styleName)
{
    std::size_t i = at;
    for (;;) {
        while (i < bound && isSpace(text[i]))
            ++i;
        if (i + 1 >= bound || text[i] != '/' || text[i + 1] != '*')
            return i;
        std::size_t j = i + 2;
        bool closed = false;
        while (j < bound) {
            if (!styleName.empty() && text[j] == '<'
                && (closeTagAt(text, j, styleName) || text.compare(j, 9, "<![CDATA[") == 0
                    || text.compare(j, 4, "<!--") == 0 || text.compare(j, 2, "<?") == 0))
                return std::string_view::npos;
            if (text[j] == '*' && j + 1 < bound && text[j + 1] == '/') {
                closed = true;
                j += 2;
                break;
            }
            ++j;
        }
        if (!closed)
            return std::string_view::npos;
        i = j;
    }
}

struct Property {
    bool shorthand = false; // font: rather than font-family:
    std::size_t valueBegin = 0; // just past the colon
};

// A font-family: or font: property at `at`, where the caller has
// already established a declaration starts (so the name's left boundary
// is structural and a selector's .font-family or #font-family, a custom
// --font-family, or a longer my-font-family never reaches here). The
// name is ASCII case-insensitive; its right side must not run on into
// a longer name (font-family-x, font-size).
std::optional<Property> matchProperty(std::string_view text, std::size_t at, std::size_t bound,
    std::string_view styleName)
{
    const auto colonAfter = [&](std::size_t nameEnd) -> std::optional<std::size_t> {
        if (nameEnd < bound && identChar(text[nameEnd]))
            return std::nullopt;
        const std::size_t colon = skipCssBlanks(text, nameEnd, bound, styleName);
        if (colon == std::string_view::npos || colon >= bound || text[colon] != ':')
            return std::nullopt;
        return colon + 1;
    };
    if (at + 11 <= bound && equalCI(text.substr(at, 11), "font-family")) {
        if (const auto value = colonAfter(at + 11))
            return Property {false, *value};
        return std::nullopt;
    }
    if (at + 4 <= bound && equalCI(text.substr(at, 4), "font")) {
        if (const auto value = colonAfter(at + 4))
            return Property {true, *value};
    }
    return std::nullopt;
}

enum class ValueEnd { Semicolon, BraceClose, BraceOpen, Boundary, End };

struct ValueSpan {
    std::size_t at = 0; // where the value stops
    ValueEnd kind = ValueEnd::End;
};

// Where a declaration value stops: a ';' or the block's '}' outside
// strings, comments and parentheses. A '{' first means this was a
// nested selector wearing a declaration's shape (.a{font-family:hover{}})
// and the caller leaves it alone. In <style> content an XML construct
// -- the element's end, a CDATA or comment boundary -- stops the value
// as a boundary the rewrite does not cross; inside CDATA only its own
// end does, since </style> there is CSS text. In a style attribute the
// value simply runs to the attribute's end or its ';'.
ValueSpan scanValue(std::string_view text, std::size_t at, std::size_t bound, std::string_view styleName,
    bool inCdata)
{
    char quote = 0;
    bool comment = false;
    int parens = 0;
    for (std::size_t i = at; i < bound; ++i) {
        if (!styleName.empty()) {
            if (inCdata) {
                if (text.compare(i, 3, "]]>") == 0)
                    return {i, ValueEnd::Boundary};
            } else if (text[i] == '<'
                && (closeTagAt(text, i, styleName) || text.compare(i, 9, "<![CDATA[") == 0
                    || text.compare(i, 4, "<!--") == 0 || text.compare(i, 2, "<?") == 0)) {
                return {i, ValueEnd::Boundary};
            }
        }
        const char c = text[i];
        if (comment) {
            if (c == '*' && i + 1 < bound && text[i + 1] == '/') {
                comment = false;
                ++i;
            }
        } else if (quote) {
            if (c == '\\')
                ++i;
            else if (c == quote || c == '\n' || c == '\r')
                quote = 0;
        } else if (c == '/' && i + 1 < bound && text[i + 1] == '*') {
            comment = true;
            ++i;
        } else if (c == '"' || c == '\'') {
            quote = c;
        } else if (c == '(') {
            ++parens;
        } else if (c == ')') {
            parens = std::max(0, parens - 1);
        } else if (parens == 0 && c == ';') {
            return {i, ValueEnd::Semicolon};
        } else if (parens == 0 && !styleName.empty() && c == '}') {
            return {i, ValueEnd::BraceClose};
        } else if (parens == 0 && !styleName.empty() && c == '{') {
            return {i, ValueEnd::BraceOpen};
        }
    }
    return {bound, ValueEnd::End};
}

// The '!' of a trailing !important in [begin, end), or npos. The flag
// itself is left in the text; only the value before it is resolved.
std::size_t importantAt(std::string_view text, std::size_t begin, std::size_t end)
{
    char quote = 0;
    bool comment = false;
    int parens = 0;
    for (std::size_t i = begin; i < end; ++i) {
        const char c = text[i];
        if (comment) {
            if (c == '*' && i + 1 < end && text[i + 1] == '/') {
                comment = false;
                ++i;
            }
            continue;
        }
        if (quote) {
            if (c == '\\')
                ++i;
            else if (c == quote || c == '\n' || c == '\r')
                quote = 0;
            continue;
        }
        if (c == '/' && i + 1 < end && text[i + 1] == '*') {
            comment = true;
            ++i;
            continue;
        }
        if (c == '"' || c == '\'') {
            quote = c;
            continue;
        }
        if (c == '(')
            ++parens;
        else if (c == ')')
            parens = std::max(0, parens - 1);
        else if (c == '!' && parens == 0) {
            std::size_t j = skipCssBlanks(text, i + 1, end, {});
            if (j != std::string_view::npos && j + 9 <= end && equalCI(text.substr(j, 9), "important")) {
                j = skipCssBlanks(text, j + 9, end, {});
                if (j == end)
                    return i;
            }
        }
    }
    return std::string_view::npos;
}

struct CssToken {
    std::size_t begin = 0;
    std::size_t end = 0;
    bool comment = false;
};

// Whitespace-separated tokens of a shorthand value, with strings,
// parentheses and comments kept whole: calc(1px + 2px) is one token,
// and a comment is a token of its own so one standing in the family
// part keeps the candidate from matching, as in a plain declaration.
std::vector<CssToken> shorthandTokens(std::string_view text, std::size_t begin, std::size_t end)
{
    std::vector<CssToken> tokens;
    std::size_t i = begin;
    while (i < end) {
        while (i < end && isSpace(text[i]))
            ++i;
        if (i >= end)
            break;
        CssToken token;
        token.begin = i;
        if (text.compare(i, 2, "/*") == 0) {
            const std::size_t close = text.find("*/", i + 2);
            token.end = close == std::string_view::npos || close + 2 > end ? end : close + 2;
            token.comment = true;
            tokens.push_back(token);
            i = token.end;
            continue;
        }
        char quote = 0;
        int parens = 0;
        while (i < end) {
            const char c = text[i];
            if (quote) {
                if (c == '\\')
                    ++i;
                else if (c == quote || c == '\n' || c == '\r')
                    quote = 0;
            } else if (c == '"' || c == '\'') {
                quote = c;
            } else if (c == '(') {
                ++parens;
            } else if (c == ')') {
                parens = std::max(0, parens - 1);
            } else if (parens == 0 && (isSpace(c) || text.compare(i, 2, "/*") == 0)) {
                break;
            }
            ++i;
        }
        token.end = std::min(i, end);
        tokens.push_back(token);
    }
    return tokens;
}

bool lengthUnit(std::string_view unit)
{
    static const std::vector<std::string_view> units {
        "px", "pt", "pc", "in", "cm", "mm", "q", "em", "rem", "ex", "rex", "ch", "rch", "cap", "rcap",
        "ic", "ric", "lh", "rlh", "vw", "vh", "vi", "vb", "vmin", "vmax", "svw", "svh", "svi", "svb",
        "svmin", "svmax", "lvw", "lvh", "lvi", "lvb", "lvmin", "lvmax", "dvw", "dvh", "dvi", "dvb",
        "dvmin", "dvmax", "cqw", "cqh", "cqi", "cqb", "cqmin", "cqmax",
    };
    for (const std::string_view known : units)
        if (equalCI(unit, known))
            return true;
    return false;
}

struct SizeWord {
    bool size = false;
    bool zero = false; // a zero length or percentage: no size at all
    std::size_t slash = std::string_view::npos; // '/' before a line-height, within the token
};

// Whether a shorthand token is the size word: a length or percentage
// with a real unit (10deg is an angle, not a size), an absolute-size
// keyword, or larger/smaller, each optionally carrying /line-height.
// The word is read at parenthesis depth zero by construction, so a
// length inside calc() never qualifies.
SizeWord sizeWord(std::string_view token)
{
    SizeWord out;
    char quote = 0;
    int parens = 0;
    std::size_t headEnd = token.size();
    for (std::size_t i = 0; i < token.size(); ++i) {
        const char c = token[i];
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
        } else if (c == '/' && parens == 0) {
            out.slash = i;
            headEnd = i;
            break;
        }
    }
    const std::string_view head = token.substr(0, headEnd);
    for (const std::string_view keyword :
        {"xx-small", "x-small", "small", "medium", "large", "x-large", "xx-large", "larger", "smaller"})
        if (equalCI(head, keyword)) {
            out.size = true;
            return out;
        }
    std::size_t i = 0;
    bool digits = false;
    bool nonzero = false;
    while (i < head.size() && head[i] >= '0' && head[i] <= '9') {
        digits = true;
        nonzero = nonzero || head[i] != '0';
        ++i;
    }
    if (i < head.size() && head[i] == '.') {
        ++i;
        while (i < head.size() && head[i] >= '0' && head[i] <= '9') {
            digits = true;
            nonzero = nonzero || head[i] != '0';
            ++i;
        }
    }
    if (!digits)
        return out;
    // An exponent, only where digits follow it: 12em and 12ex keep
    // their units, 1.2e1px is a length.
    if (i < head.size() && (head[i] == 'e' || head[i] == 'E')) {
        std::size_t j = i + 1;
        if (j < head.size() && (head[j] == '+' || head[j] == '-'))
            ++j;
        if (j < head.size() && head[j] >= '0' && head[j] <= '9') {
            while (j < head.size() && head[j] >= '0' && head[j] <= '9')
                ++j;
            i = j;
        }
    }
    const std::string_view unit = head.substr(i);
    if (unit == "%" || lengthUnit(unit)) {
        out.size = nonzero;
        out.zero = !nonzero;
    } else if (unit.empty() && !nonzero) {
        out.zero = true; // font:0 Arial
    }
    return out;
}

bool functionToken(std::string_view token, std::string_view name)
{
    return token.size() > name.size() && equalCI(token.substr(0, name.size()), name)
        && token[name.size()] == '(';
}

// One CSS declaration's value in [valueBegin, valueEnd): a font-family
// list resolved whole, or a font shorthand whose family part alone is
// resolved and whose prefix is left byte for byte. A shorthand with no
// size word (a system-font keyword, a calc() size, a zero size), a
// calc()/var() line-height, or no family part is left as written: the
// renderer settles or ignores it onto the inherited face, and guessing
// at its grammar would risk the declarations that do parse.
void rewriteDeclaration(std::string_view text, std::size_t valueBegin, std::size_t valueEnd, bool shorthand,
    bool root, const FontContext& context, std::vector<FontEdit>& edits)
{
    std::size_t coreLimit = valueEnd;
    if (const std::size_t bang = importantAt(text, valueBegin, valueEnd); bang != std::string_view::npos)
        coreLimit = bang;
    std::size_t coreBegin = valueBegin;
    while (coreBegin < coreLimit && isSpace(text[coreBegin]))
        ++coreBegin;
    std::size_t coreEnd = coreLimit;
    while (coreEnd > coreBegin && isSpace(text[coreEnd - 1]))
        --coreEnd;
    if (!shorthand) {
        if (coreBegin >= coreEnd) {
            edits.push_back({valueBegin, valueBegin, context.picks.sans});
            return;
        }
        if (const auto resolved = resolveDeclaration(text.substr(coreBegin, coreEnd - coreBegin), context, root))
            edits.push_back({coreBegin, coreEnd, *resolved});
        return;
    }

    const std::vector<CssToken> tokens = shorthandTokens(text, coreBegin, coreEnd);
    std::size_t at = 0;
    SizeWord size;
    bool found = false;
    for (; at < tokens.size(); ++at) {
        const CssToken& token = tokens[at];
        if (token.comment)
            continue;
        const std::string_view word = text.substr(token.begin, token.end - token.begin);
        if (functionToken(word, "calc") || functionToken(word, "var"))
            return; // a computed size or a substituted shorthand: not read here
        size = sizeWord(word);
        if (size.zero)
            return;
        if (size.size) {
            found = true;
            break;
        }
        // Style, variant, weight and stretch words before the size are
        // not interpreted; only the size word's shape is recognised.
    }
    if (!found)
        return;
    std::size_t family = at + 1;
    const auto lineHeightIsComputed = [&](std::string_view word) {
        return functionToken(word, "calc") || functionToken(word, "var");
    };
    if (size.slash != std::string_view::npos) {
        const CssToken& token = tokens[at];
        const std::string_view after = text.substr(token.begin + size.slash + 1,
            token.end - token.begin - size.slash - 1);
        if (!after.empty()) {
            if (lineHeightIsComputed(after))
                return;
        } else {
            if (family >= tokens.size())
                return;
            const CssToken& height = tokens[family];
            if (lineHeightIsComputed(text.substr(height.begin, height.end - height.begin)))
                return;
            ++family; // the line-height word, spaced from its slash
        }
    } else if (family < tokens.size() && text[tokens[family].begin] == '/') {
        const CssToken& slash = tokens[family];
        const std::string_view after = text.substr(slash.begin + 1, slash.end - slash.begin - 1);
        if (!after.empty()) {
            if (lineHeightIsComputed(after))
                return;
            ++family;
        } else {
            ++family;
            if (family >= tokens.size())
                return;
            const CssToken& height = tokens[family];
            if (lineHeightIsComputed(text.substr(height.begin, height.end - height.begin)))
                return;
            ++family;
        }
    }
    if (family >= tokens.size())
        return;
    bool onlyComments = true;
    for (std::size_t i = family; i < tokens.size(); ++i)
        onlyComments = onlyComments && tokens[i].comment;
    if (onlyComments)
        return; // no family part to resolve
    const std::size_t familyBegin = tokens[family].begin;
    const std::string resolved = coreEnd - coreBegin > 8192
        ? context.picks.sans
        : resolveFamilyList(text.substr(familyBegin, coreEnd - familyBegin), context);
    edits.push_back({familyBegin, coreEnd, resolved});
}

// Declarations in a style attribute's value. A property counts only
// where a declaration starts -- the value's head or after a ';' outside
// strings, comments and parentheses -- which is the same boundary
// discipline as <style> content, minus the braces.
void rewriteStyleAttribute(std::string_view text, std::size_t begin, std::size_t end, bool root,
    const FontContext& context, std::vector<FontEdit>& edits)
{
    bool atStart = true;
    char quote = 0;
    bool comment = false;
    int parens = 0;
    for (std::size_t i = begin; i < end;) {
        const char c = text[i];
        if (comment) {
            if (c == '*' && i + 1 < end && text[i + 1] == '/') {
                comment = false;
                i += 2;
            } else {
                ++i;
            }
            continue;
        }
        if (quote) {
            if (c == '\\')
                i += 2;
            else {
                if (c == quote || c == '\n' || c == '\r')
                    quote = 0;
                ++i;
            }
            continue;
        }
        if (c == '/' && i + 1 < end && text[i + 1] == '*') {
            comment = true;
            i += 2;
            continue;
        }
        if (c == '"' || c == '\'') {
            quote = c;
            atStart = false;
            ++i;
            continue;
        }
        if (c == '(') {
            ++parens;
            atStart = false;
            ++i;
            continue;
        }
        if (c == ')') {
            parens = std::max(0, parens - 1);
            atStart = false;
            ++i;
            continue;
        }
        if (parens == 0 && c == ';') {
            atStart = true;
            ++i;
            continue;
        }
        if (isSpace(c)) {
            ++i;
            continue;
        }
        if (atStart && parens == 0 && (c == 'f' || c == 'F')) {
            if (const auto property = matchProperty(text, i, end, {})) {
                const ValueSpan value = scanValue(text, property->valueBegin, end, {}, false);
                rewriteDeclaration(text, property->valueBegin, value.at, property->shorthand, root, context,
                    edits);
                i = value.at;
                atStart = false;
                continue;
            }
        }
        atStart = false;
        ++i;
    }
}

// <style> content from `begin`, returning just past the closing tag (or
// the end of the text). Termination follows the XML layer, not the CSS:
// a </style> inside a CSS string or comment still ends the element,
// exactly as the renderer cuts it, while one inside CDATA or an XML
// comment does not. Declarations count only inside braces, where a
// declaration starts, so selectors are never rewritten; @media and
// other nesting simply raise the depth. CDATA content is CSS and is
// rewritten; XML comments and instructions are skipped whole.
std::size_t rewriteStyleContent(std::string_view text, std::size_t begin, std::string_view qualifiedName,
    const FontContext& context, std::vector<FontEdit>& edits)
{
    int depth = 0;
    bool atStart = false;
    char quote = 0;
    bool comment = false;
    bool cdata = false;
    bool xmlComment = false;
    bool instruction = false;
    int parens = 0;
    std::size_t i = begin;
    while (i < text.size()) {
        if (xmlComment) {
            if (text.compare(i, 3, "-->") == 0) {
                xmlComment = false;
                i += 3;
            } else {
                ++i;
            }
            continue;
        }
        if (instruction) {
            if (text.compare(i, 2, "?>") == 0) {
                instruction = false;
                i += 2;
            } else {
                ++i;
            }
            continue;
        }
        if (cdata) {
            if (text.compare(i, 3, "]]>") == 0) {
                cdata = false;
                i += 3;
                continue;
            }
        } else if (text[i] == '<') {
            if (closeTagAt(text, i, qualifiedName))
                return tagEnd(text, i + 2);
            if (text.compare(i, 9, "<![CDATA[") == 0) {
                cdata = true;
                i += 9;
                continue;
            }
            if (text.compare(i, 4, "<!--") == 0) {
                xmlComment = true;
                i += 4;
                continue;
            }
            if (text.compare(i, 2, "<?") == 0) {
                instruction = true;
                i += 2;
                continue;
            }
        }
        const char c = text[i];
        if (comment) {
            if (c == '*' && i + 1 < text.size() && text[i + 1] == '/') {
                comment = false;
                i += 2;
            } else {
                ++i;
            }
            continue;
        }
        if (quote) {
            if (c == '\\')
                i += 2;
            else {
                if (c == quote || c == '\n' || c == '\r')
                    quote = 0;
                ++i;
            }
            continue;
        }
        if (c == '/' && i + 1 < text.size() && text[i + 1] == '*') {
            comment = true;
            i += 2;
            continue;
        }
        if (c == '"' || c == '\'') {
            quote = c;
            atStart = false;
            ++i;
            continue;
        }
        if (c == '(') {
            ++parens;
            atStart = false;
            ++i;
            continue;
        }
        if (c == ')') {
            parens = std::max(0, parens - 1);
            atStart = false;
            ++i;
            continue;
        }
        if (parens == 0 && c == '{') {
            ++depth;
            atStart = true;
            ++i;
            continue;
        }
        if (parens == 0 && c == '}') {
            depth = std::max(0, depth - 1);
            atStart = true;
            ++i;
            continue;
        }
        if (parens == 0 && c == ';') {
            atStart = true;
            ++i;
            continue;
        }
        if (isSpace(c)) {
            ++i;
            continue;
        }
        if (atStart && depth >= 1 && parens == 0 && (c == 'f' || c == 'F')) {
            if (const auto property = matchProperty(text, i, text.size(), qualifiedName)) {
                const ValueSpan value = scanValue(text, property->valueBegin, text.size(), qualifiedName, cdata);
                if (value.kind == ValueEnd::BraceOpen || value.kind == ValueEnd::Boundary) {
                    // A nested selector, or a value the XML layer cuts
                    // across: leave it, and let the scanner meet the
                    // brace or construct itself. Jumping there keeps
                    // the pass linear however often the shape repeats.
                    i = value.at;
                    atStart = false;
                    continue;
                }
                rewriteDeclaration(text, property->valueBegin, value.at, property->shorthand, false, context,
                    edits);
                i = value.at;
                atStart = false;
                continue;
            }
        }
        atStart = false;
        ++i;
    }
    return text.size();
}

// Script content is not read at all: straight to its closing tag, with
// CDATA and XML comments stepped over as the XML layer steps over them
// (a </script> inside either does not end the element; one inside a
// script string does, as it does for the renderer).
std::size_t skipScriptContent(std::string_view text, std::size_t begin, std::string_view qualifiedName)
{
    bool cdata = false;
    bool xmlComment = false;
    bool instruction = false;
    std::size_t i = begin;
    while (i < text.size()) {
        if (xmlComment) {
            if (text.compare(i, 3, "-->") == 0) {
                xmlComment = false;
                i += 3;
            } else {
                ++i;
            }
            continue;
        }
        if (instruction) {
            if (text.compare(i, 2, "?>") == 0) {
                instruction = false;
                i += 2;
            } else {
                ++i;
            }
            continue;
        }
        if (cdata) {
            if (text.compare(i, 3, "]]>") == 0) {
                cdata = false;
                i += 3;
            } else {
                ++i;
            }
            continue;
        }
        if (text[i] == '<') {
            if (closeTagAt(text, i, qualifiedName))
                return tagEnd(text, i + 2);
            if (text.compare(i, 9, "<![CDATA[") == 0) {
                cdata = true;
                i += 9;
                continue;
            }
            if (text.compare(i, 4, "<!--") == 0) {
                xmlComment = true;
                i += 4;
                continue;
            }
            if (text.compare(i, 2, "<?") == 0) {
                instruction = true;
                i += 2;
                continue;
            }
        }
        ++i;
    }
    return text.size();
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

    // The root element, and it must be <svg>.
    const RootTag root = findRoot(text);
    const std::size_t rootAt = root.at;
    const std::size_t rootEnd = root.end;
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

FontPicks fontPicks(const std::vector<std::string>& families)
{
    const FamilyIndex index(families);
    const auto& groups = preferenceGroups();
    const auto firstPresent = [&index](const std::vector<std::string_view>& group) -> std::string {
        for (const std::string_view name : group)
            if (const std::string* present = index.find(name))
                return *present;
        return {};
    };
    FontPicks picks;
    picks.cjkSans = firstPresent(groups[5]);
    picks.cjkSerif = firstPresent(groups[6]);
    picks.sans = firstPresent(groups[0]);
    if (picks.sans.empty())
        // A present CJK face beats a literal name that is not there
        // and would land on the first enumerated family again; with
        // neither, the literal is the floor and no worse than today.
        picks.sans = picks.cjkSans.empty() ? "Arial" : picks.cjkSans;
    // The other kinds fall back to the resolved sans pick, never to an
    // absent literal: rewriting a generic family to a family that is
    // not there would put it back on the first enumerated face.
    const auto orSans = [&picks, &firstPresent, &groups](std::size_t group) {
        std::string pick = firstPresent(groups[group]);
        return pick.empty() ? picks.sans : pick;
    };
    picks.serif = orSans(1);
    picks.mono = orSans(2);
    picks.cursive = orSans(3);
    picks.fantasy = orSans(4);
    return picks;
}

std::vector<std::pair<std::string, std::vector<std::string>>> fontSubstitutions(const FontPicks& picks,
    const std::vector<std::string>& families)
{
    const FamilyIndex index(families);
    std::vector<std::pair<std::string, std::vector<std::string>>> out;
    for (const AliasEntry& entry : aliasTable(picks, index)) {
        std::vector<std::string> targets;
        for (const std::string& target : entry.targets) {
            if (target.empty())
                continue;
            bool seen = false;
            for (const std::string& kept : targets)
                seen = seen || equalCI(kept, target);
            if (!seen)
                targets.push_back(target);
        }
        if (!targets.empty())
            out.emplace_back(entry.key, std::move(targets));
    }
    return out;
}

std::string applyFontFallback(std::string_view text, const std::vector<std::string>& families,
    const FontPicks& picks)
{
    const FamilyIndex index(families);
    const FontContext context(index, picks);
    const RootTag root = findRoot(text);
    // The root prepare() settled on, judged the same way: an <svg>
    // opening (a namespace prefix after it is prepare()'s business,
    // already settled). Only that tag takes the injected default and
    // the root reading of inherit.
    const bool rootIsSvg = root.at != std::string_view::npos
        && equalCI(text.substr(root.at + 1, std::min<std::size_t>(3, text.size() - root.at - 1)), "svg")
        && (root.at + 4 >= text.size() || !isNameChar(text[root.at + 4]));

    std::vector<FontEdit> edits;
    for (std::size_t i = 0; i < text.size();) {
        const std::size_t lt = text.find('<', i);
        if (lt == std::string_view::npos)
            break;
        i = lt;
        if (text.compare(i, 4, "<!--") == 0) {
            const std::size_t close = text.find("-->", i + 4);
            i = close == std::string_view::npos ? text.size() : close + 3;
            continue;
        }
        if (text.compare(i, 9, "<![CDATA[") == 0) {
            const std::size_t close = text.find("]]>", i + 9);
            i = close == std::string_view::npos ? text.size() : close + 3;
            continue;
        }
        if (text.compare(i, 2, "<?") == 0) {
            const std::size_t close = text.find("?>", i + 2);
            i = close == std::string_view::npos ? text.size() : close + 2;
            continue;
        }
        if (text.compare(i, 2, "</") == 0 || text.compare(i, 2, "<!") == 0) {
            i = tagEnd(text, i + 2);
            continue;
        }
        if (i + 1 >= text.size() || !nameStart(text[i + 1])) {
            ++i; // a stray '<' in text names no element
            continue;
        }
        const Tag tag = parseTag(text, i);
        const bool isRoot = rootIsSvg && i == root.at;
        for (const TagAttr& attr : tag.attrs) {
            if (!attr.hasValue)
                continue;
            if (equalCI(attr.name, "font-family")) {
                const std::string_view value = text.substr(attr.valueBegin, attr.valueEnd - attr.valueBegin);
                if (const auto resolved = resolveDeclaration(value, context, isRoot)) {
                    // An unquoted value gains quotes: a family name
                    // with a space would otherwise split into further
                    // attributes.
                    edits.push_back({attr.valueBegin, attr.valueEnd,
                        attr.quoted ? *resolved : "\"" + *resolved + "\""});
                }
            } else if (equalCI(attr.name, "style")) {
                const std::size_t editsBefore = edits.size();
                rewriteStyleAttribute(text, attr.valueBegin, attr.valueEnd, isRoot, context, edits);
                if (!attr.quoted && edits.size() > editsBefore) {
                    // Same split as an unquoted font-family value: a
                    // resolved family with a space (Times New Roman)
                    // would end the unquoted style value mid-name and
                    // leave the rest as further attributes, so the
                    // whole value gains quotes -- the quote character
                    // the value does not already carry, if either.
                    const std::string_view value
                        = text.substr(attr.valueBegin, attr.valueEnd - attr.valueBegin);
                    const char quote = value.find('"') == std::string_view::npos ? '"'
                        : value.find('\'') == std::string_view::npos          ? '\''
                                                                               : '\0';
                    if (quote != '\0') {
                        edits.push_back({attr.valueBegin, attr.valueBegin, std::string(1, quote)});
                        edits.push_back({attr.valueEnd, attr.valueEnd, std::string(1, quote)});
                    }
                }
            }
        }
        i = tag.end;
        if (!tag.closed || tag.selfClosing)
            continue;
        if (tag.localName == "style")
            i = rewriteStyleContent(text, i, tag.qualifiedName, context, edits);
        else if (tag.localName == "script")
            i = skipScriptContent(text, i, tag.qualifiedName);
    }

    // The default family on the root, for text that names none: the
    // presentation attribute is the weakest word in the cascade, so
    // every declaration of the drawing's own still overrides it, and it
    // only settles the wholly unspecified chain. The root is re-read
    // here rather than trusted from the scan, and an existing
    // font-family attribute in any case -- even a valueless one, even
    // duplicated -- blocks the injection: a second attribute of the
    // name would fail the whole drawing's parse, the one regression
    // this layer must not introduce. A namespaced x:font-family is not
    // that attribute and does not block it. An unclosed root tag takes
    // no injection; the renderer fails it as written.
    if (rootIsSvg) {
        const Tag tag = parseTag(text, root.at);
        bool hasFamily = false;
        for (const TagAttr& attr : tag.attrs)
            hasFamily = hasFamily || equalCI(attr.name, "font-family");
        if (!hasFamily && tag.closed) {
            const std::size_t at = tag.selfClosing ? tag.slashAt : tag.gtAt;
            edits.push_back({at, at, " font-family=\"" + context.picks.sans + "\""});
        }
    }

    if (edits.empty())
        return std::string(text);
    std::ranges::stable_sort(edits, [](const FontEdit& a, const FontEdit& b) { return a.begin < b.begin; });
    std::string out;
    out.reserve(text.size());
    std::size_t at = 0;
    for (const FontEdit& edit : edits) {
        if (edit.begin < at)
            continue; // overlapping the last edit kept: the plainer text stands
        out.append(text.substr(at, edit.begin - at));
        out += edit.replacement;
        at = edit.end;
    }
    out.append(text.substr(at));
    // The second lock: what leaves here clears the same verification
    // prepare() applied, or the verified input leaves instead.
    if (!verified(out))
        return std::string(text);
    return out;
}

} // namespace ws::svgtext
