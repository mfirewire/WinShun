// MHTML / MIME HTML (Single File Web Page) saved under a document's name
// (commonly ".doc" or ".xls" exported by OA/ERP systems, FreeMarker templates,
// or Word/WPS "Save as Single File Web Page"). Splits multipart MIME bodies,
// decodes quoted-printable / base64 text parts and skips binary/style parts.

#include "Formats.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ws::extract {

namespace {

constexpr int kMaxMultipartDepth = 8;
constexpr std::size_t kMaxParts = 512;

char lowerAscii(char c) noexcept
{
    return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
}

std::string foldAscii(std::string_view s)
{
    std::string out;
    out.reserve(s.size());
    for (const char c : s)
        out.push_back(lowerAscii(c));
    return out;
}

std::string_view trim(std::string_view s) noexcept
{
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n'))
        s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n'))
        s.remove_suffix(1);
    return s;
}

int hexVal(char c) noexcept
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

struct Headers {
    std::string contentType;
    std::string transferEncoding;
    std::string contentLocation; // where the part was, for a page's <img src>
    std::string contentId; // ... or its cid: name, without the <>
    bool hasMimeVersion = false;
    std::size_t bodyOffset = 0;
};

// Parses RFC 822 / MIME headers up to the first blank line.
bool parseHeaders(std::string_view data, Headers& out)
{
    out = {};
    std::size_t pos = 0;
    if (data.starts_with("\xEF\xBB\xBF"))
        pos = 3;
    std::string curName;
    std::string curValue;
    bool anyHeader = false;

    const auto commit = [&]() {
        if (curName.empty())
            return;
        if (curName == "mime-version")
            out.hasMimeVersion = true;
        else if (curName == "content-type")
            out.contentType = std::string(trim(curValue));
        else if (curName == "content-transfer-encoding")
            out.transferEncoding = foldAscii(trim(curValue));
        else if (curName == "content-location")
            out.contentLocation = std::string(trim(curValue));
        else if (curName == "content-id") {
            std::string_view id = trim(curValue);
            if (id.size() >= 2 && id.front() == '<' && id.back() == '>')
                id = id.substr(1, id.size() - 2);
            out.contentId = std::string(trim(id));
        }
        curName.clear();
        curValue.clear();
    };

    while (pos < data.size()) {
        const std::size_t nl = data.find('\n', pos);
        const std::size_t lineEnd = nl == std::string_view::npos ? data.size() : nl;
        std::string_view line = data.substr(pos, lineEnd - pos);
        if (!line.empty() && line.back() == '\r')
            line.remove_suffix(1);
        pos = nl == std::string_view::npos ? data.size() : nl + 1;

        if (line.empty()) {
            commit();
            out.bodyOffset = pos;
            return anyHeader;
        }
        if ((line.front() == ' ' || line.front() == '\t') && !curName.empty()) {
            curValue.push_back(' ');
            curValue.append(trim(line));
            continue;
        }
        const std::size_t colon = line.find(':');
        if (colon == std::string_view::npos || colon == 0) {
            if (nl == std::string_view::npos && anyHeader)
                break; // probe buffer ended mid-header
            return false;
        }
        for (std::size_t k = 0; k < colon; ++k) {
            const auto c = static_cast<unsigned char>(line[k]);
            if (c <= 0x20 || c >= 0x7F)
                return false;
        }
        commit();
        curName = foldAscii(line.substr(0, colon));
        curValue = std::string(trim(line.substr(colon + 1)));
        anyHeader = true;
    }
    commit();
    out.bodyOffset = pos;
    return anyHeader;
}

std::string mediaTypeOf(std::string_view contentType)
{
    const std::size_t semi = contentType.find(';');
    return foldAscii(trim(semi == std::string_view::npos ? contentType : contentType.substr(0, semi)));
}

// Extracts a parameter like boundary="..." or charset=... from a Content-Type header.
std::string headerParam(std::string_view contentType, std::string_view keyLower)
{
    std::size_t pos = contentType.find(';');
    while (pos != std::string_view::npos) {
        ++pos;
        while (pos < contentType.size() && (contentType[pos] == ' ' || contentType[pos] == '\t'))
            ++pos;
        const std::size_t eq = contentType.find('=', pos);
        if (eq == std::string_view::npos)
            break;
        const std::string name = foldAscii(trim(contentType.substr(pos, eq - pos)));
        std::size_t valStart = eq + 1;
        while (valStart < contentType.size() && (contentType[valStart] == ' ' || contentType[valStart] == '\t'))
            ++valStart;
        std::string value;
        if (valStart < contentType.size() && (contentType[valStart] == '"' || contentType[valStart] == '\'')) {
            const char quote = contentType[valStart++];
            const std::size_t valEnd = contentType.find(quote, valStart);
            if (valEnd == std::string_view::npos) {
                value = std::string(contentType.substr(valStart));
                pos = std::string_view::npos;
            } else {
                value = std::string(contentType.substr(valStart, valEnd - valStart));
                pos = contentType.find(';', valEnd + 1);
            }
        } else {
            const std::size_t nextSemi = contentType.find(';', valStart);
            const std::size_t valEnd = nextSemi == std::string_view::npos ? contentType.size() : nextSemi;
            value = std::string(trim(contentType.substr(valStart, valEnd - valStart)));
            pos = nextSemi;
        }
        if (name == keyLower)
            return value;
    }
    return {};
}

unsigned charsetCodePage(std::string_view contentType, unsigned fallback) noexcept
{
    const std::string cs = foldAscii(headerParam(contentType, "charset"));
    if (cs.empty())
        return fallback;
    if (cs == "utf-8" || cs == "utf8")
        return 65001;
    if (cs == "gb2312" || cs == "gbk" || cs == "x-gbk")
        return 936;
    if (cs == "gb18030")
        return 54936;
    if (cs == "big5")
        return 950;
    if (cs == "shift_jis" || cs == "sjis" || cs == "shift-jis")
        return 932;
    if (cs == "euc-kr" || cs == "ks_c_5601-1987")
        return 949;
    if (cs == "windows-1252" || cs == "iso-8859-1" || cs == "us-ascii" || cs == "ascii")
        return 1252;
    if (cs == "windows-1251" || cs == "koi8-r")
        return cs == "koi8-r" ? 20866u : 1251u;
    return fallback;
}

std::string decodeQuotedPrintable(std::string_view in)
{
    std::string out;
    out.reserve(in.size());
    for (std::size_t i = 0; i < in.size();) {
        if (in[i] == '=') {
            // Soft line break: "=" followed by optional spaces/tabs then CRLF or LF.
            std::size_t j = i + 1;
            while (j < in.size() && (in[j] == ' ' || in[j] == '\t'))
                ++j;
            if (j < in.size() && in[j] == '\r') {
                ++j;
                if (j < in.size() && in[j] == '\n')
                    ++j;
                i = j;
                continue;
            }
            if (j < in.size() && in[j] == '\n') {
                i = j + 1;
                continue;
            }
            if (i + 2 < in.size()) {
                const int hi = hexVal(in[i + 1]);
                const int lo = hexVal(in[i + 2]);
                if (hi >= 0 && lo >= 0) {
                    out.push_back(static_cast<char>((hi << 4) | lo));
                    i += 3;
                    continue;
                }
            }
        }
        out.push_back(in[i++]);
    }
    return out;
}

std::string decodeBody(std::string_view body, std::string_view encoding)
{
    if (encoding == "quoted-printable")
        return decodeQuotedPrintable(body);
    if (encoding == "base64")
        return decodeBase64(body);
    return std::string(body);
}

bool isMarkupMedia(std::string_view media) noexcept
{
    return media == "text/html" || media == "text/xml" || media == "application/xml" || media == "application/xhtml+xml";
}

bool isPlainMedia(std::string_view media) noexcept
{
    return media == "text/plain";
}

// Calls `onPart(partBytes)` for each part delimited by `--<boundary>`.
template <typename F>
void forEachPart(std::string_view body, std::string_view boundary, F&& onPart)
{
    if (boundary.empty())
        return;
    const std::string delim = "--" + std::string(boundary);
    std::size_t pos = body.find(delim);
    std::size_t count = 0;
    while (pos != std::string_view::npos && count < kMaxParts) {
        pos += delim.size();
        if (pos + 1 < body.size() && body[pos] == '-' && body[pos + 1] == '-')
            break; // closing boundary
        // Skip optional whitespace and end-of-line after boundary.
        while (pos < body.size() && (body[pos] == ' ' || body[pos] == '\t'))
            ++pos;
        if (pos < body.size() && body[pos] == '\r')
            ++pos;
        if (pos < body.size() && body[pos] == '\n')
            ++pos;

        const std::size_t next = body.find(delim, pos);
        std::size_t partEnd = next == std::string_view::npos ? body.size() : next;
        // Strip the CRLF/LF immediately preceding the next boundary.
        if (partEnd > pos && body[partEnd - 1] == '\n') {
            --partEnd;
            if (partEnd > pos && body[partEnd - 1] == '\r')
                --partEnd;
        }
        onPart(body.substr(pos, partEnd - pos));
        ++count;
        pos = next;
    }
}

bool extractEntity(std::string_view data, Writer& out, unsigned defaultCodePage, int depth)
{
    if (depth > kMaxMultipartDepth || out.full())
        return false;
    Headers hdr;
    if (!parseHeaders(data, hdr))
        return false;
    const std::string media = mediaTypeOf(hdr.contentType);
    const std::string_view body = data.substr(hdr.bodyOffset);
    if (media.starts_with("multipart/")) {
        const std::string boundary = headerParam(hdr.contentType, "boundary");
        if (boundary.empty())
            return false;
        bool any = false;
        forEachPart(body, boundary, [&](std::string_view part) {
            if (!out.full() && extractEntity(part, out, defaultCodePage, depth + 1))
                any = true;
        });
        return any;
    }
    if (isMarkupMedia(media)) {
        const std::string decoded = decodeBody(body, hdr.transferEncoding);
        const unsigned cp = charsetCodePage(hdr.contentType, defaultCodePage);
        extractMarkup(decoded, out, cp);
        return true;
    }
    if (isPlainMedia(media)) {
        const std::string decoded = decodeBody(body, hdr.transferEncoding);
        const unsigned cp = charsetCodePage(hdr.contentType, defaultCodePage);
        extractPlain(decoded, out, cp);
        return true;
    }
    return false;
}

// ---- The structure: the page and the parts its pictures name -------------

constexpr std::size_t kMaxPartBytes = 32u << 20; // one part decoded (the encoded cap)
constexpr std::size_t kMaxPartsBytes = 64u << 20; // all of them kept, in all

struct Part {
    std::string type;
    std::string location;
    std::string id;
    std::string bytes; // decoded, when kept
    bool kept = false;
    bool overCap = false; // past a cap: its picture is an Omitted placeholder
};

struct Collected {
    std::vector<Part> parts;
    std::size_t html = std::string::npos; // the first text/html part, in parts
    unsigned htmlCodePage = 0;
    int htmlParts = 0;
    std::size_t keptBytes = 0;
    bool truncated = false; // a part past a cap was left out, and said
};

void collectParts(std::string_view data, unsigned defaultCodePage, int depth, Collected& out)
{
    if (depth > kMaxMultipartDepth)
        return;
    Headers hdr;
    if (!parseHeaders(data, hdr))
        return;
    const std::string media = mediaTypeOf(hdr.contentType);
    const std::string_view body = data.substr(hdr.bodyOffset);
    if (media.starts_with("multipart/")) {
        const std::string boundary = headerParam(hdr.contentType, "boundary");
        if (!boundary.empty())
            forEachPart(body, boundary, [&](std::string_view part) {
                collectParts(part, defaultCodePage, depth + 1, out);
            });
        return;
    }
    if (out.parts.size() >= kMaxParts) {
        out.truncated = true;
        return;
    }
    Part part;
    part.type = media;
    part.location = hdr.contentLocation;
    if (part.location.size() >= 2 && part.location.front() == '"' && part.location.back() == '"')
        part.location = part.location.substr(1, part.location.size() - 2);
    part.id = hdr.contentId;
    const bool html = media == "text/html" || media == "application/xhtml+xml";
    if (html) {
        ++out.htmlParts;
        if (out.html == std::string::npos) {
            part.bytes = decodeBody(body, hdr.transferEncoding);
            part.kept = true;
            out.keptBytes += part.bytes.size();
            out.html = out.parts.size();
            out.htmlCodePage = charsetCodePage(hdr.contentType, defaultCodePage);
        } // a later page part is counted, not kept: the first is shown
    } else if (media.starts_with("text/")) {
        // A stylesheet or the plain alternative: not read, not kept.
    } else {
        std::string decoded = decodeBody(body, hdr.transferEncoding);
        if (decoded.size() > kMaxPartBytes
            || decoded.size() > kMaxPartsBytes - std::min(out.keptBytes, kMaxPartsBytes)) {
            part.overCap = true;
            out.truncated = true;
        } else {
            out.keptBytes += decoded.size();
            part.bytes = std::move(decoded);
            part.kept = true;
        }
    }
    out.parts.push_back(std::move(part));
}

// The last segment of a location ("http://x/a/b.png?v=1" -> "b.png"),
// percent-escapes read, for matching a relative src to its part.
std::string tailOf(std::string_view location)
{
    const std::size_t cut = location.find_first_of("#?");
    if (cut != std::string_view::npos)
        location = location.substr(0, cut);
    const std::size_t slash = location.find_last_of('/');
    if (slash != std::string_view::npos)
        location = location.substr(slash + 1);
    std::string out;
    out.reserve(location.size());
    for (std::size_t i = 0; i < location.size(); ++i) {
        if (location[i] == '%' && i + 2 < location.size() && hexVal(location[i + 1]) >= 0
            && hexVal(location[i + 2]) >= 0) {
            out.push_back(static_cast<char>(hexVal(location[i + 1]) * 16 + hexVal(location[i + 2])));
            i += 2;
        } else {
            out.push_back(location[i]);
        }
    }
    return out;
}
} // namespace

std::string decodeBase64(std::string_view in)
{
    static constexpr std::array<std::int8_t, 256> kTable = [] {
        std::array<std::int8_t, 256> t {};
        t.fill(-1);
        for (int c = 'A'; c <= 'Z'; ++c) t[static_cast<std::size_t>(c)] = static_cast<std::int8_t>(c - 'A');
        for (int c = 'a'; c <= 'z'; ++c) t[static_cast<std::size_t>(c)] = static_cast<std::int8_t>(c - 'a' + 26);
        for (int c = '0'; c <= '9'; ++c) t[static_cast<std::size_t>(c)] = static_cast<std::int8_t>(c - '0' + 52);
        t['+'] = 62;
        t['/'] = 63;
        return t;
    }();
    std::string out;
    out.reserve(in.size() * 3 / 4);
    std::uint32_t acc = 0;
    int bits = 0;
    for (const char ch : in) {
        if (ch == '=')
            break;
        const std::int8_t v = kTable[static_cast<unsigned char>(ch)];
        if (v < 0)
            continue;
        acc = (acc << 6) | static_cast<std::uint32_t>(v);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<char>((acc >> bits) & 0xFF));
        }
    }
    return out;
}

bool looksLikeMhtml(std::string_view head)
{
    Headers hdr;
    if (!parseHeaders(head, hdr))
        return false;
    const std::string media = mediaTypeOf(hdr.contentType);
    if (media.starts_with("multipart/"))
        return !headerParam(hdr.contentType, "boundary").empty();
    return isMarkupMedia(media)
        && (hdr.hasMimeVersion || hdr.transferEncoding == "quoted-printable" || hdr.transferEncoding == "base64");
}

Status extractMhtml(std::string_view bytes, Writer& out, unsigned defaultCodePage)
{
    return extractEntity(bytes, out, defaultCodePage, 0) ? Status::Ok : Status::Broken;
}


Status extractMhtmlStruct(std::string_view bytes, unsigned codePage, structproto::Document& out)
{
    out = {};
    Collected collected;
    collectParts(bytes, codePage, 0, collected);
    if (collected.html == std::string::npos)
        return Status::Unsupported; // no page in it: its text face instead
    structproto::Builder made;
    StructImages images(made);
    const auto partPicture = [&](std::size_t index) -> StructImageRef {
        const Part& part = collected.parts[index];
        if (part.overCap)
            return StructImages::placeholder(structproto::ImageReason::Omitted);
        if (!part.kept || part.bytes.empty())
            return StructImages::placeholder(structproto::ImageReason::Failed);
        return images.addKeyed("part:" + std::to_string(index), part.bytes, part.type);
    };
    const StructImageFn picture = [&](std::string_view src, std::string_view) -> StructImageRef {
        while (!src.empty() && (src.front() == ' ' || src.front() == '\t'))
            src.remove_prefix(1);
        while (!src.empty() && (src.back() == ' ' || src.back() == '\t'))
            src.remove_suffix(1);
        if (foldAscii(src.substr(0, 4)) == "cid:") {
            std::string_view id = trim(src.substr(4));
            if (id.size() >= 2 && id.front() == '<' && id.back() == '>')
                id = id.substr(1, id.size() - 2);
            for (std::size_t i = 0; i < collected.parts.size(); ++i) {
                if (!collected.parts[i].id.empty() && collected.parts[i].id == id)
                    return partPicture(i);
            }
            return StructImages::placeholder(structproto::ImageReason::External);
        }
        // The whole Content-Location first, then its last segment (the
        // first part of that name, when two share it).
        for (std::size_t i = 0; i < collected.parts.size(); ++i) {
            if (!collected.parts[i].location.empty() && collected.parts[i].location == src)
                return partPicture(i);
        }
        const std::string tail = tailOf(src);
        if (!tail.empty()) {
            for (std::size_t i = 0; i < collected.parts.size(); ++i) {
                if (!collected.parts[i].location.empty() && tailOf(collected.parts[i].location) == tail)
                    return partPicture(i);
            }
        }
        return webImage(images, src); // data: in place, anything else external
    };
    extractMarkupStruct(collected.parts[collected.html].bytes, collected.htmlCodePage, made, picture, true);
    if (collected.htmlParts > 1)
        made.add(structproto::Kind::Note, 0,
            "\xEF\xBC\x88\xE5\x8F\xA6\xE6\x9C\x89\xE7\xBD\x91\xE9\xA1\xB5\xE9\x83\xA8\xE5\x88\x86\xE6\x9C\xAA\xE6\x98\xBE\xE7\xA4\xBA\xEF\xBC\x89"); // （另有网页部分未显示）
    if (collected.truncated)
        made.document().truncated = true;
    out = made.take();
    return out.blocks.empty() ? Status::NoText : Status::Ok;
}

} // namespace ws::extract
