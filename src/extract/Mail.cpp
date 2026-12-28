#include "Mail.h"

#include "Formats.h"

#include <algorithm>
#include <cctype>
#include <utility>
#include <vector>

namespace ws::extract {

namespace {

// The caps (the preview's plan): a mail is anyone's, and MIME nests and
// inflates. Anything past a cap is cut and said (Mail::truncated), never
// followed.
constexpr int kMaxDepth = 8; // multipart / message/rfc822 nesting
constexpr int kMaxParts = 200; // parts in all, the message itself one
constexpr std::size_t kMaxPartDecoded = 16u << 20; // one part, decoded
constexpr std::size_t kMaxDecoded = 32u << 20; // decoded bytes in all (the intermediate)
constexpr std::size_t kMaxHeaderBlock = 1u << 20; // one part's headers
constexpr std::size_t kMaxBoundary = 200; // RFC 2046 says 70; room for the sloppy

struct Budget {
    int parts = 0;
    std::size_t decoded = 0;
    bool truncated = false;
};

std::string lower(std::string_view s)
{
    std::string out(s);
    for (char& c : out)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

std::string_view trimmed(std::string_view s)
{
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n'))
        s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n'))
        s.remove_suffix(1);
    return s;
}

void appendUtf8(std::string& out, char32_t c)
{
    if (c < 0x80) {
        out += static_cast<char>(c);
    } else if (c < 0x800) {
        out += static_cast<char>(0xC0 | (c >> 6));
        out += static_cast<char>(0x80 | (c & 0x3F));
    } else if (c < 0x10000) {
        out += static_cast<char>(0xE0 | (c >> 12));
        out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (c & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (c >> 18));
        out += static_cast<char>(0x80 | ((c >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (c & 0x3F));
    }
}

std::string utf8Of(std::u16string_view wide)
{
    std::string out;
    out.reserve(wide.size());
    for (std::size_t i = 0; i < wide.size(); ++i) {
        char32_t c = wide[i];
        if (c >= 0xD800 && c <= 0xDBFF && i + 1 < wide.size() && wide[i + 1] >= 0xDC00 && wide[i + 1] <= 0xDFFF) {
            c = 0x10000 + ((c - 0xD800) << 10) + (wide[i + 1] - 0xDC00);
            ++i;
        } else if (c >= 0xD800 && c <= 0xDFFF) {
            c = 0xFFFD;
        }
        appendUtf8(out, c);
    }
    return out;
}

// A MIME charset's Windows code page; 0: one this does not know (the
// caller's code page is used, as for a legacy document). UTF-16 is decoded
// by hand below (MultiByteToWideChar has no such page).
unsigned codePageOf(std::string_view charset)
{
    const std::string name = lower(trimmed(charset));
    static constexpr std::pair<std::string_view, unsigned> kPages[] = {
        {"utf-8", 65001}, {"utf8", 65001}, {"us-ascii", 1252}, {"ascii", 1252},
        {"gb2312", 936}, {"gbk", 936}, {"gb_2312-80", 936}, {"x-gbk", 936}, {"gb18030", 54936},
        {"big5", 950}, {"big5-hkscs", 950}, {"shift_jis", 932}, {"shift-jis", 932}, {"sjis", 932},
        {"euc-jp", 20932}, {"iso-2022-jp", 50220}, {"euc-kr", 949}, {"iso-2022-kr", 50225},
        {"iso-8859-1", 28591}, {"iso-8859-2", 28592}, {"iso-8859-5", 28595}, {"iso-8859-7", 28597},
        {"iso-8859-8", 28598}, {"iso-8859-9", 28599}, {"iso-8859-15", 28605},
        {"windows-1250", 1250}, {"windows-1251", 1251}, {"windows-1252", 1252}, {"windows-1253", 1253},
        {"windows-1254", 1254}, {"windows-1255", 1255}, {"windows-1256", 1256}, {"windows-1257", 1257},
        {"windows-1258", 1258}, {"windows-874", 874}, {"koi8-r", 20866}, {"koi8-u", 21866},
        {"macintosh", 10000}, {"x-mac-cyrillic", 10007},
    };
    for (const auto& [known, page] : kPages) {
        if (name == known)
            return page;
    }
    return 0;
}

// Bytes in a charset as UTF-8. An unknown charset: the caller's code page.
std::string decodeCharset(std::string_view bytes, std::string_view charset, unsigned codePage)
{
    const std::string name = lower(trimmed(charset));
    if (name == "utf-16" || name == "utf-16le" || name == "utf-16be" || name == "unicode") {
        const bool bigEndian = name == "utf-16be"
            || (bytes.size() >= 2 && static_cast<unsigned char>(bytes[0]) == 0xFE
                && static_cast<unsigned char>(bytes[1]) == 0xFF);
        std::u16string wide;
        wide.reserve(bytes.size() / 2);
        for (std::size_t i = 0; i + 1 < bytes.size(); i += 2) {
            const auto a = static_cast<unsigned char>(bytes[i]);
            const auto b = static_cast<unsigned char>(bytes[i + 1]);
            wide += static_cast<char16_t>(bigEndian ? (a << 8) | b : (b << 8) | a);
        }
        if (!wide.empty() && wide.front() == 0xFEFF)
            wide.erase(wide.begin());
        return utf8Of(wide);
    }
    unsigned page = codePageOf(name);
    if (page == 0) {
        // No charset said (or none known): UTF-8 when the bytes are, else
        // the caller's code page, as a legacy document's text is read.
        page = 65001;
        for (std::size_t i = 0; i < bytes.size();) {
            const auto c = static_cast<unsigned char>(bytes[i]);
            const std::size_t n = c < 0x80 ? 1 : (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 ? 4 : 0;
            if (n == 0 || i + n > bytes.size()) {
                page = codePage != 0 ? codePage : 65001;
                break;
            }
            for (std::size_t k = 1; k < n; ++k) {
                if ((static_cast<unsigned char>(bytes[i + k]) & 0xC0) != 0x80)
                    page = codePage != 0 ? codePage : 65001;
            }
            if (page != 65001)
                break;
            i += n;
        }
    }
    return utf8Of(decodeCodePage(bytes, page));
}

int base64Value(char c)
{
    if (c >= 'A' && c <= 'Z')
        return c - 'A';
    if (c >= 'a' && c <= 'z')
        return c - 'a' + 26;
    if (c >= '0' && c <= '9')
        return c - '0' + 52;
    if (c == '+')
        return 62;
    if (c == '/')
        return 63;
    return -1;
}

// Base64 or quoted-printable (headerWord: '_' is a space, RFC 2047's Q),
// stopping at `most` decoded bytes (`cut`: there was more). Anything else
// (7bit, 8bit, binary, none): the bytes as they are, likewise stopped.
std::string decodeTransfer(std::string_view bytes, std::string_view encoding, std::size_t most, bool& cut,
    bool headerWord = false)
{
    cut = false;
    const std::string how = lower(trimmed(encoding));
    std::string out;
    if (how == "base64") {
        out.reserve(std::min(most, bytes.size() / 4 * 3 + 3));
        int group[4];
        int held = 0;
        for (const char c : bytes) {
            if (c == '=')
                break;
            const int value = base64Value(c);
            if (value < 0)
                continue; // whitespace and the stray
            group[held++] = value;
            if (held == 4) {
                const std::uint32_t bits = static_cast<std::uint32_t>(group[0] << 18 | group[1] << 12 | group[2] << 6 | group[3]);
                for (int shift = 16; shift >= 0; shift -= 8) {
                    if (out.size() >= most) {
                        cut = true;
                        return out;
                    }
                    out += static_cast<char>(bits >> shift);
                }
                held = 0;
            }
        }
        if (held >= 2) {
            const std::uint32_t bits = static_cast<std::uint32_t>(group[0] << 18 | group[1] << 12
                | (held > 2 ? group[2] << 6 : 0));
            for (int shift = 16; shift >= (held > 2 ? 0 : 8); shift -= 8) {
                if (out.size() >= most) {
                    cut = true;
                    return out;
                }
                out += static_cast<char>(bits >> shift);
            }
        }
        return out;
    }
    if (how == "quoted-printable" || how == "q") {
        out.reserve(std::min(most, bytes.size()));
        const auto hex = [](char c) {
            if (c >= '0' && c <= '9')
                return c - '0';
            if (c >= 'a' && c <= 'f')
                return c - 'a' + 10;
            if (c >= 'A' && c <= 'F')
                return c - 'A' + 10;
            return -1;
        };
        for (std::size_t i = 0; i < bytes.size(); ++i) {
            char c = bytes[i];
            if (c == '=' && i + 1 < bytes.size()) {
                if (bytes[i + 1] == '\r' || bytes[i + 1] == '\n') { // a soft line end
                    i += bytes[i + 1] == '\r' && i + 2 < bytes.size() && bytes[i + 2] == '\n' ? 2 : 1;
                    continue;
                }
                if (i + 2 < bytes.size() && hex(bytes[i + 1]) >= 0 && hex(bytes[i + 2]) >= 0) {
                    c = static_cast<char>(hex(bytes[i + 1]) * 16 + hex(bytes[i + 2]));
                    i += 2;
                }
            } else if (headerWord && c == '_') {
                c = ' ';
            }
            if (out.size() >= most) {
                cut = true;
                return out;
            }
            out += c;
        }
        return out;
    }
    if (bytes.size() > most) {
        cut = true;
        bytes = bytes.substr(0, most);
    }
    return std::string(bytes);
}

// How many bytes a part decodes to, near enough for its list entry, without
// decoding it (an attachment is never decoded here).
std::uint64_t decodedSize(std::string_view bytes, std::string_view encoding)
{
    const std::string how = lower(trimmed(encoding));
    if (how == "base64") {
        std::uint64_t letters = 0;
        for (const char c : bytes) {
            if (base64Value(c) >= 0)
                ++letters;
        }
        return letters / 4 * 3 + (letters % 4 >= 2 ? letters % 4 - 1 : 0);
    }
    if (how == "quoted-printable") {
        std::uint64_t size = 0;
        for (std::size_t i = 0; i < bytes.size(); ++i) {
            if (bytes[i] == '=' && i + 2 < bytes.size())
                i += 2;
            ++size;
        }
        return size;
    }
    return bytes.size();
}

// One header block: name (lower-case) to value, unfolded. The first of a
// repeated name wins, as a reader shows it.
struct Headers {
    std::vector<std::pair<std::string, std::string>> fields;
    std::string_view get(std::string_view name) const
    {
        for (const auto& [field, value] : fields) {
            if (field == name)
                return value;
        }
        return {};
    }
    bool has(std::string_view name) const
    {
        for (const auto& [field, value] : fields) {
            if (field == name)
                return true;
        }
        return false;
    }
};

// Splits a part into its headers and its body. False: no header block (the
// first line is not a field) — not a mail, or not a part of one.
bool splitPart(std::string_view bytes, Headers& headers, std::string_view& body)
{
    std::size_t at = 0;
    bool any = false;
    while (at < bytes.size()) {
        if (at > kMaxHeaderBlock)
            return false;
        std::size_t end = bytes.find('\n', at);
        if (end == std::string_view::npos)
            end = bytes.size();
        std::string_view line = bytes.substr(at, end - at);
        if (!line.empty() && line.back() == '\r')
            line.remove_suffix(1);
        const std::size_t next = end < bytes.size() ? end + 1 : end;
        if (line.empty()) { // the blank line: the body follows
            body = bytes.substr(next);
            return any;
        }
        if ((line.front() == ' ' || line.front() == '\t') && !headers.fields.empty()) {
            headers.fields.back().second += ' ';
            headers.fields.back().second += trimmed(line);
        } else {
            const std::size_t colon = line.find(':');
            if (colon == std::string_view::npos || colon == 0)
                return false;
            const std::string_view name = trimmed(line.substr(0, colon));
            if (name.find_first_of(" \t") != std::string_view::npos)
                return false;
            headers.fields.emplace_back(lower(name), std::string(trimmed(line.substr(colon + 1))));
            any = true;
        }
        at = next;
    }
    body = {}; // headers to the end, no body
    return any;
}

// A header value's parameters ("text/plain; charset=\"utf-8\"; name=x.pdf"):
// the main value (lower-case) and each name=value (unquoted; an RFC 2231
// name*=charset''percent form is decoded and wins over the plain name).
struct Parameters {
    std::string main;
    std::vector<std::pair<std::string, std::string>> values;
    std::string_view get(std::string_view name) const
    {
        std::string_view found;
        for (const auto& [field, value] : values) {
            if (field == name)
                found = value; // the last: an RFC 2231 form comes after the plain one it replaces
        }
        return found;
    }
};

std::string percentDecoded(std::string_view s)
{
    const auto hex = [](char c) {
        if (c >= '0' && c <= '9')
            return c - '0';
        if (c >= 'a' && c <= 'f')
            return c - 'a' + 10;
        if (c >= 'A' && c <= 'F')
            return c - 'A' + 10;
        return -1;
    };
    std::string out;
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size() && hex(s[i + 1]) >= 0 && hex(s[i + 2]) >= 0) {
            out += static_cast<char>(hex(s[i + 1]) * 16 + hex(s[i + 2]));
            i += 2;
        } else {
            out += s[i];
        }
    }
    return out;
}

Parameters parametersOf(std::string_view value, unsigned codePage)
{
    Parameters out;
    std::size_t at = 0;
    bool first = true;
    while (at <= value.size()) {
        // One piece, to the next ';' outside quotes.
        std::size_t end = at;
        bool quoted = false;
        while (end < value.size() && (quoted || value[end] != ';')) {
            if (value[end] == '"' && (end == 0 || value[end - 1] != '\\'))
                quoted = !quoted;
            ++end;
        }
        const std::string_view piece = trimmed(value.substr(at, end - at));
        at = end + 1;
        if (first) {
            out.main = lower(piece);
            first = false;
            continue;
        }
        const std::size_t equal = piece.find('=');
        if (equal == std::string_view::npos)
            continue;
        std::string name = lower(trimmed(piece.substr(0, equal)));
        std::string_view raw = trimmed(piece.substr(equal + 1));
        if (raw.size() >= 2 && raw.front() == '"' && raw.back() == '"') {
            raw = raw.substr(1, raw.size() - 2);
            std::string unescaped;
            for (std::size_t i = 0; i < raw.size(); ++i) {
                if (raw[i] == '\\' && i + 1 < raw.size())
                    ++i;
                unescaped += raw[i];
            }
            out.values.emplace_back(std::move(name), std::move(unescaped));
            continue;
        }
        if (!name.empty() && name.back() == '*') { // RFC 2231: name*=charset'lang'percent
            name.pop_back();
            const std::size_t tick = raw.find('\'');
            const std::size_t tick2 = tick == std::string_view::npos ? tick : raw.find('\'', tick + 1);
            if (tick2 != std::string_view::npos) {
                out.values.emplace_back(std::move(name),
                    decodeCharset(percentDecoded(raw.substr(tick2 + 1)), raw.substr(0, tick), codePage));
                continue;
            }
        }
        out.values.emplace_back(std::move(name), std::string(raw));
    }
    return out;
}

// A header value for showing: RFC 2047 encoded-words decoded (the space
// between two of them is not shown), the rest as it is (8-bit bytes read in
// the caller's code page, as a legacy document's are).
std::string headerText(std::string_view value, unsigned codePage)
{
    std::string out;
    std::size_t at = 0;
    bool lastWasWord = false;
    while (at < value.size()) {
        const std::size_t open = value.find("=?", at);
        if (open == std::string_view::npos)
            break;
        const std::size_t q1 = value.find('?', open + 2);
        const std::size_t q2 = q1 == std::string_view::npos ? q1 : value.find('?', q1 + 1);
        const std::size_t close = q2 == std::string_view::npos ? q2 : value.find("?=", q2 + 1);
        if (close == std::string_view::npos || q1 - open > 40 || q2 - q1 != 2)
            break; // not an encoded-word: the rest as it is
        std::string_view between = value.substr(at, open - at);
        if (!(lastWasWord && trimmed(between).empty()))
            out += decodeCharset(between, {}, codePage);
        bool cut = false;
        const std::string bytes = decodeTransfer(value.substr(q2 + 1, close - q2 - 1),
            value[q1 + 1] == 'b' || value[q1 + 1] == 'B' ? "base64" : "q", mailproto::kMaxHeaderBytes, cut, true);
        out += decodeCharset(bytes, value.substr(open + 2, q1 - open - 2), codePage);
        lastWasWord = true;
        at = close + 2;
    }
    out += decodeCharset(value.substr(at), {}, codePage);
    // One line, of a bounded length.
    std::string line;
    for (const char c : out) {
        if (c == '\r' || c == '\n' || c == '\t')
            line += ' ';
        else if (static_cast<unsigned char>(c) >= 0x20 || static_cast<unsigned char>(c) >= 0x80)
            line += c;
        if (line.size() >= mailproto::kMaxHeaderBytes)
            break;
    }
    return std::string(trimmed(line));
}

void appendBody(mailproto::Mail& mail, std::string text, Budget& budget)
{
    // '\n' line ends, no blank run at either end.
    std::string clean;
    clean.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '\r') {
            if (i + 1 < text.size() && text[i + 1] == '\n')
                continue;
            clean += '\n';
        } else if (text[i] != '\0') {
            clean += text[i];
        }
    }
    const std::string_view view = trimmed(clean);
    if (view.empty())
        return;
    if (!mail.body.empty())
        mail.body += "\n\n";
    const std::size_t room = mailproto::kMaxBodyBytes > mail.body.size() ? mailproto::kMaxBodyBytes - mail.body.size() : 0;
    if (view.size() > room)
        budget.truncated = true;
    mail.body.append(view.substr(0, room));
}

// One part (or the message itself): its text joins the body, its attachments
// the list, a multipart's or a nested message's parts are walked.
void walkPart(std::string_view bytes, int depth, unsigned codePage, mailproto::Mail& mail, Budget& budget,
    bool& sawPlain, std::string& htmlFallback)
{
    if (++budget.parts > kMaxParts || depth > kMaxDepth) {
        budget.truncated = true;
        return;
    }
    Headers headers;
    std::string_view body;
    if (!splitPart(bytes, headers, body)) {
        // A part with no headers of its own is plain text (a sloppy sender).
        if (depth > 0) {
            bool cut = false;
            const std::size_t most = std::min(kMaxPartDecoded, kMaxDecoded - std::min(budget.decoded, kMaxDecoded));
            std::string text = decodeTransfer(bytes, {}, most, cut);
            budget.decoded += text.size();
            budget.truncated = budget.truncated || cut;
            appendBody(mail, decodeCharset(text, {}, codePage), budget);
            sawPlain = true;
        }
        return;
    }
    const Parameters type = parametersOf(headers.get("content-type"), codePage);
    const Parameters disposition = parametersOf(headers.get("content-disposition"), codePage);
    const std::string_view encoding = headers.get("content-transfer-encoding");
    const bool attached = disposition.main == "attachment";

    if (!attached && type.main.starts_with("multipart/")) {
        const std::string_view boundary = type.get("boundary");
        if (boundary.empty() || boundary.size() > kMaxBoundary) {
            budget.truncated = true;
            return;
        }
        // The parts between "--boundary" lines; the preamble and epilogue
        // are not parts. A boundary inside a part's text is the sender's
        // error and ends the part, as every reader has it.
        const std::string mark = "--" + std::string(boundary);
        std::size_t at = 0;
        std::size_t partStart = std::string_view::npos;
        while (at <= body.size()) {
            std::size_t end = body.find('\n', at);
            if (end == std::string_view::npos)
                end = body.size();
            std::string_view line = body.substr(at, end - at);
            if (!line.empty() && line.back() == '\r')
                line.remove_suffix(1);
            const bool isMark = line.starts_with(mark)
                && (line.size() == mark.size() || line.substr(mark.size()) == "--"
                    || trimmed(line.substr(mark.size())).empty()
                    || trimmed(line.substr(mark.size())) == "--");
            if (isMark) {
                if (partStart != std::string_view::npos) {
                    std::string_view part = body.substr(partStart, at - partStart);
                    if (part.ends_with("\r\n"))
                        part.remove_suffix(2);
                    else if (part.ends_with('\n'))
                        part.remove_suffix(1);
                    walkPart(part, depth + 1, codePage, mail, budget, sawPlain, htmlFallback);
                }
                if (trimmed(line.substr(mark.size())) == "--")
                    return; // the closing boundary
                partStart = end < body.size() ? end + 1 : end;
            }
            if (end >= body.size())
                break;
            at = end + 1;
        }
        if (partStart != std::string_view::npos && partStart < body.size())
            walkPart(body.substr(partStart), depth + 1, codePage, mail, budget, sawPlain, htmlFallback);
        return;
    }

    if (!attached && type.main == "message/rfc822") {
        bool cut = false;
        const std::size_t most = std::min(kMaxPartDecoded, kMaxDecoded - std::min(budget.decoded, kMaxDecoded));
        std::string inner = decodeTransfer(body, encoding, most, cut);
        budget.decoded += inner.size();
        budget.truncated = budget.truncated || cut;
        // The nested mail's own subject, then its body (its attachments join
        // the list): a forwarded mail read where it lies.
        Headers innerHeaders;
        std::string_view innerBody;
        if (splitPart(inner, innerHeaders, innerBody) && innerHeaders.has("subject"))
            appendBody(mail, headerText(innerHeaders.get("subject"), codePage), budget);
        walkPart(inner, depth + 1, codePage, mail, budget, sawPlain, htmlFallback);
        return;
    }

    const bool textPlain = type.main.empty() || type.main == "text/plain";
    const bool textHtml = type.main == "text/html";
    if (!attached && (textPlain || textHtml)) {
        bool cut = false;
        const std::size_t most = std::min(kMaxPartDecoded, kMaxDecoded - std::min(budget.decoded, kMaxDecoded));
        std::string decoded = decodeTransfer(body, encoding, most, cut);
        budget.decoded += decoded.size();
        budget.truncated = budget.truncated || cut;
        if (textPlain) {
            appendBody(mail, decodeCharset(decoded, type.get("charset"), codePage), budget);
            sawPlain = true;
        } else if (htmlFallback.empty()) {
            // Kept only in case no plain part comes: its text, as a
            // document's HTML is read (scripts and styles are not text).
            doctext::DocText doc;
            Writer writer(doc, mailproto::kMaxBodyBytes);
            if (extractMarkup(decoded, writer, codePage) == Status::Ok)
                htmlFallback = doc.text;
        }
        return;
    }

    // Anything else is an attachment: listed, never decoded or opened. An
    // inline picture of an HTML body is listed too (it is not shown).
    if (mail.attachments.size() >= mailproto::kMaxAttachments) {
        budget.truncated = true;
        return;
    }
    mailproto::Attachment attachment;
    std::string_view name = disposition.get("filename");
    if (name.empty())
        name = type.get("name");
    attachment.name = headerText(name, codePage);
    attachment.type = type.main;
    attachment.size = decodedSize(body, encoding);
    mail.attachments.push_back(std::move(attachment));
}

} // namespace

Status parseMail(Source& source, unsigned codePage, mailproto::Mail& out)
{
    out = {};
    const std::uint64_t size = source.size();
    if (size == 0 || size > kMailBytes)
        return size == 0 ? Status::Broken : Status::Unsupported;
    std::string bytes(static_cast<std::size_t>(size), '\0');
    if (!source.readExact(0, bytes.data(), bytes.size()))
        return Status::Broken;
    Headers headers;
    std::string_view body;
    if (!splitPart(bytes, headers, body))
        return Status::Broken;
    // A mail says who or what: a file of "key: value" lines with none of
    // these is not one (a .eml that is really a log or a config).
    if (!headers.has("from") && !headers.has("to") && !headers.has("subject") && !headers.has("date")
        && !headers.has("mime-version") && !headers.has("content-type"))
        return Status::Broken;
    out.from = headerText(headers.get("from"), codePage);
    out.to = headerText(headers.get("to"), codePage);
    out.cc = headerText(headers.get("cc"), codePage);
    out.subject = headerText(headers.get("subject"), codePage);
    out.date = headerText(headers.get("date"), codePage);
    Budget budget;
    bool sawPlain = false;
    std::string htmlFallback;
    walkPart(bytes, 0, codePage, out, budget, sawPlain, htmlFallback);
    if (!sawPlain && out.body.empty() && !htmlFallback.empty())
        appendBody(out, std::move(htmlFallback), budget);
    out.truncated = budget.truncated;
    return Status::Ok;
}

} // namespace ws::extract
