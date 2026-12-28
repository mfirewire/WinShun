// An Outlook mail (.msg, [MS-OXMSG]): a compound file whose properties
// are streams named __substg1.0_<id><type> in the root storage, its
// recipients and attachments sub-storages (__recip_version1.0_#...,
// __attach_version1.0_#...). Shown as an .eml is: subject, sender,
// recipients and date, then the body (the plain text, else the HTML's
// text, else the compressed RTF decompressed and read for its
// structure), then the attachments listed, never opened. The tree walk
// is capped (4,096 entries), every stream read is capped, and the RTF
// decompression is capped both ways (8 MiB in, 16 MiB out): a body past
// a cap, or a dictionary reference out of what was written, fails that
// body and the next form is tried, else the mail's facts are shown.

#include "Cfb.h"
#include "ExcelDate.h"
#include "Formats.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>
#include <optional>
#include <vector>

namespace ws::extract {

namespace {

constexpr std::size_t kMaxEntries = 4096; // of the compound file's tree
constexpr std::size_t kMaxHeaderBytes = 256u << 10; // one header string's stream
constexpr std::size_t kMaxBodyBytes = 16u << 20; // a plain or HTML body
constexpr std::size_t kMaxCompressedRtf = 8u << 20; // the compressed RTF stream
constexpr std::size_t kMaxRtfBytes = 16u << 20; // decompressed

std::uint32_t u32At(std::string_view s, std::size_t at)
{
    std::uint32_t v = 0;
    if (at + 4 <= s.size())
        std::memcpy(&v, s.data() + at, 4);
    return v;
}

int hexVal(char16_t c)
{
    if (c >= u'0' && c <= u'9')
        return c - u'0';
    if (c >= u'a' && c <= u'f')
        return c - u'a' + 10;
    if (c >= u'A' && c <= u'F')
        return c - u'A' + 10;
    return -1;
}

bool startsWithFolded(std::u16string_view s, std::u16string_view prefix)
{
    if (s.size() < prefix.size())
        return false;
    for (std::size_t i = 0; i < prefix.size(); ++i) {
        char16_t a = s[i];
        char16_t b = prefix[i];
        if (a >= u'A' && a <= u'Z')
            a = static_cast<char16_t>(a - u'A' + u'a');
        if (b >= u'A' && b <= u'Z')
            b = static_cast<char16_t>(b - u'A' + u'a');
        if (a != b)
            return false;
    }
    return true;
}

// "__substg1.0_0037001F" -> id 0x0037, type 0x001F; false for other names.
bool substgTag(std::u16string_view name, std::uint16_t& id, std::uint16_t& type)
{
    constexpr std::u16string_view kPrefix = u"__substg1.0_";
    if (!startsWithFolded(name, kPrefix) || name.size() != kPrefix.size() + 8)
        return false;
    std::uint32_t value = 0;
    for (std::size_t i = kPrefix.size(); i < name.size(); ++i) {
        const int digit = hexVal(name[i]);
        if (digit < 0)
            return false;
        value = (value << 4) | static_cast<std::uint32_t>(digit);
    }
    id = static_cast<std::uint16_t>(value >> 16);
    type = static_cast<std::uint16_t>(value);
    return true;
}

std::string trimmed(std::string_view text)
{
    while (!text.empty()
        && (text.front() == ' ' || text.front() == '\t' || text.front() == '\r' || text.front() == '\n'))
        text.remove_prefix(1);
    while (!text.empty()
        && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r' || text.back() == '\n'))
        text.remove_suffix(1);
    return std::string(text);
}

// A FILETIME (100 ns since 1601) as "2026-12-28 14:36 UTC"; empty when
// it is not a date a mail could carry.
std::string dateText(std::uint64_t fileTime)
{
    constexpr std::uint64_t kTicksPerSecond = 10'000'000;
    const std::uint64_t seconds = fileTime / kTicksPerSecond;
    // 1601-01-01 to 1970-01-01 is 11,644,473,600 seconds.
    if (seconds < 11'644'473'600ull || seconds > 11'644'473'600ull + 200ull * 366 * 86400)
        return {};
    std::uint64_t rest = seconds - 11'644'473'600ull; // Unix seconds
    const std::uint64_t minute = (rest / 60) % 60;
    const std::uint64_t hour = (rest / 3600) % 24;
    std::int64_t days = static_cast<std::int64_t>(rest / 86400);
    // Civil from days (Howard Hinnant's algorithm).
    days += 719468;
    const std::int64_t era = (days >= 0 ? days : days - 146096) / 146097;
    const std::uint64_t doe = static_cast<std::uint64_t>(days - era * 146097);
    const std::uint64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    std::int64_t year = static_cast<std::int64_t>(yoe) + era * 400;
    const std::uint64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const std::uint64_t mp = (5 * doy + 2) / 153;
    const std::uint64_t day = doy - (153 * mp + 2) / 5 + 1;
    const std::uint64_t month = mp < 10 ? mp + 3 : mp - 9;
    year += month <= 2 ? 1 : 0;
    char buf[32];
    std::snprintf(buf, sizeof buf, "%04d-%02u-%02u %02u:%02u UTC", static_cast<int>(year),
        static_cast<unsigned>(month), static_cast<unsigned>(day), static_cast<unsigned>(hour),
        static_cast<unsigned>(minute));
    return buf;
}

std::string sizeText(std::uint64_t size)
{
    char buf[32];
    if (size < 1024)
        std::snprintf(buf, sizeof buf, "%llu B", static_cast<unsigned long long>(size));
    else if (size < 1024 * 1024)
        std::snprintf(buf, sizeof buf, "%.1f KB", static_cast<double>(size) / 1024);
    else
        std::snprintf(buf, sizeof buf, "%.1f MB", static_cast<double>(size) / (1024 * 1024));
    return buf;
}

// The compressed RTF of [MS-OXRTFCP] (LZFu): a 16-byte header (sizes,
// kind, CRC -- not checked, as other readers do not), then literals and
// dictionary references under control bytes, least significant bit
// first. The dictionary is 4,096 bytes, seeded with the 207 bytes below
// and written round as output is made; a reference to the write position
// ends it. Nullopt past a cap or on a reference into what was never
// written: the caller tries the mail's other body forms.
std::optional<std::string> decompressRtf(std::string_view stream)
{
    if (stream.size() < 16 || stream.size() > kMaxCompressedRtf)
        return std::nullopt;
    const std::uint32_t rawSize = u32At(stream, 4);
    const std::uint32_t kind = u32At(stream, 8);
    if (rawSize > kMaxRtfBytes)
        return std::nullopt;
    if (kind == 0x414C454E) { // stored whole after the header
        if (stream.size() - 16 < rawSize)
            return std::nullopt;
        return std::string(stream.substr(16, rawSize));
    }
    if (kind != 0x414C454D)
        return std::nullopt;
    static constexpr char kSeed[] = "{\\rtf1\\ansi\\mac\\deff0\\deftab720{\\fonttbl;}{\\f0\\fnil \\froman \\fswiss "
        "\\fmodern \\fscript \\fdecor MS Sans SerifSymbolArialTimes New RomanCourier{\\colortbl\\red0\\green0\\blue0\r\n"
        "\\par \\pard\\plain\\f0\\fs24\\b\\i\\u\\tab\\tx";
    static_assert(sizeof kSeed - 1 == 207);
    std::string dictionary(4096, '\0');
    std::memcpy(dictionary.data(), kSeed, sizeof kSeed - 1);
    std::size_t writeAt = sizeof kSeed - 1;
    std::string out;
    out.reserve(rawSize);
    std::size_t at = 16;
    const auto put = [&](char c) {
        out.push_back(c);
        dictionary[writeAt] = c;
        writeAt = (writeAt + 1) % dictionary.size();
    };
    while (at < stream.size() && out.size() < rawSize) {
        const auto control = static_cast<unsigned char>(stream[at++]);
        for (int bit = 0; bit < 8 && out.size() < rawSize; ++bit) {
            if ((control & (1 << bit)) == 0) { // a literal byte
                if (at >= stream.size())
                    return std::nullopt;
                put(stream[at++]);
                continue;
            }
            if (at + 2 > stream.size())
                return std::nullopt;
            const auto hi = static_cast<unsigned char>(stream[at]);
            const auto lo = static_cast<unsigned char>(stream[at + 1]);
            at += 2;
            const std::size_t offset = (static_cast<std::size_t>(hi) << 4) | (lo >> 4);
            const std::size_t length = (lo & 0x0F) + 2;
            if (offset == writeAt) // the end marker: whole only at the size promised
                return out.size() == rawSize ? std::optional<std::string>(std::move(out)) : std::nullopt;
            // How far back the reference reaches, round the dictionary:
            // past the seed and what has been written is never-written.
            const std::size_t back = (writeAt + dictionary.size() - offset) % dictionary.size();
            const std::size_t written = std::min<std::size_t>(dictionary.size(), (sizeof kSeed - 1) + out.size());
            if (back == 0 || back > written)
                return std::nullopt;
            if (length > rawSize - out.size())
                return std::nullopt;
            for (std::size_t i = 0; i < length; ++i)
                put(dictionary[(offset + i) % dictionary.size()]);
        }
    }
    if (out.size() != rawSize)
        return std::nullopt;
    return out;
}

struct Property {
    std::u16string path; // the stream's path in the compound file
    std::uint16_t type = 0;
    std::uint64_t size = 0;
};

} // namespace

Status extractMsgStruct(Cfb& cfb, unsigned codePage, structproto::Document& out)
{
    out = {};
    std::vector<Cfb::EntryInfo> entries;
    const bool whole = cfb.entries(entries, kMaxEntries);

    // Properties by storage path ("" for the root) and id.
    std::map<std::pair<std::u16string, std::uint16_t>, Property> properties;
    std::vector<std::u16string> recipients;
    std::vector<std::u16string> attachments;
    bool isMail = false;
    for (const Cfb::EntryInfo& entry : entries) {
        const std::size_t slash = entry.path.rfind(u'/');
        const std::u16string parent = slash == std::u16string::npos ? std::u16string() : entry.path.substr(0, slash);
        const std::u16string_view name = slash == std::u16string::npos
            ? std::u16string_view(entry.path)
            : std::u16string_view(entry.path).substr(slash + 1);
        if (entry.type == 1 && parent.empty()) {
            if (startsWithFolded(name, u"__recip_version1.0_#"))
                recipients.push_back(entry.path);
            else if (startsWithFolded(name, u"__attach_version1.0_#"))
                attachments.push_back(entry.path);
            continue;
        }
        if (entry.type != 2)
            continue;
        if (parent.empty() && startsWithFolded(name, u"__properties_version1.0"))
            isMail = true;
        std::uint16_t id = 0;
        std::uint16_t type = 0;
        if (!substgTag(name, id, type))
            continue;
        if (parent.empty())
            isMail = true;
        properties.emplace(std::make_pair(parent, id), Property {entry.path, type, entry.size});
    }
    if (!isMail)
        return Status::Unsupported; // some other compound file

    structproto::Builder made;
    StructImages images(made);
    if (!whole)
        made.document().truncated = true; // the tree past the entry cap is not read

    // The fixed-size properties of the root: the message code page and
    // the sent/delivered times, which have no stream of their own.
    unsigned messageCodePage = codePage;
    std::uint64_t sentAt = 0;
    std::uint64_t deliveredAt = 0;
    {
        std::string fixed;
        if (cfb.read(u"__properties_version1.0", fixed, 1u << 20) && fixed.size() >= 32) {
            for (std::size_t at = 32; at + 16 <= fixed.size(); at += 16) {
                const std::uint32_t tag = u32At(fixed, at);
                const std::uint16_t id = static_cast<std::uint16_t>(tag >> 16);
                const std::uint16_t type = static_cast<std::uint16_t>(tag);
                if (id == 0x3FFD && type == 0x0003) {
                    const std::uint32_t page = u32At(fixed, at + 8);
                    if (page != 0 && page <= 65535)
                        messageCodePage = page;
                } else if (type == 0x0040 && (id == 0x0039 || id == 0x0E06)) {
                    std::uint64_t when = 0;
                    std::memcpy(&when, fixed.data() + at + 8, 8);
                    (id == 0x0039 ? sentAt : deliveredAt) = when;
                }
            }
        }
    }

    const auto property = [&](const std::u16string& storage, std::uint16_t id) -> const Property* {
        const auto it = properties.find({storage, id});
        return it == properties.end() ? nullptr : &it->second;
    };
    // A string property as UTF-8, trimmed; empty when there is none.
    const auto stringProperty = [&](const std::u16string& storage, std::uint16_t id) -> std::string {
        const Property* prop = property(storage, id);
        if (!prop || (prop->type != 0x001F && prop->type != 0x001E))
            return {};
        std::string bytes;
        if (!cfb.readPath(prop->path, bytes, kMaxHeaderBytes))
            return {};
        if (prop->type == 0x001E)
            return trimmed(utf16ToUtf8(decodeCodePage(bytes, messageCodePage)));
        std::u16string wide;
        for (std::size_t i = 0; i + 1 < bytes.size(); i += 2) {
            char16_t c;
            std::memcpy(&c, bytes.data() + i, 2);
            if (c == 0)
                break;
            wide.push_back(c);
        }
        return trimmed(utf16ToUtf8(wide));
    };
    const std::u16string root;
    const auto header = [&](const char* label, const std::string& value) {
        if (!value.empty())
            made.add(structproto::Kind::Para, 0, label + value);
    };

    const std::string subject = stringProperty(root, 0x0037);
    if (!subject.empty())
        made.add(structproto::Kind::Heading, 1, subject);
    std::string sender = stringProperty(root, 0x0C1A);
    if (sender.empty())
        sender = stringProperty(root, 0x0042);
    const std::string senderMail = stringProperty(root, 0x0C1F);
    if (!senderMail.empty() && senderMail != sender)
        sender = sender.empty() ? senderMail : sender + " <" + senderMail + ">";
    header("\xE5\x8F\x91\xE4\xBB\xB6\xE4\xBA\xBA\xEF\xBC\x9A", sender); // sender:
    std::string to = stringProperty(root, 0x0E04);
    if (to.empty()) { // the recipient storages' display names
        for (const std::u16string& storage : recipients) {
            const std::string name = stringProperty(storage, 0x3001);
            if (!name.empty())
                to = to.empty() ? name : to + "; " + name;
        }
    }
    header("\xE6\x94\xB6\xE4\xBB\xB6\xE4\xBA\xBA\xEF\xBC\x9A", to); // to:
    header("\xE6\x8A\x84\xE9\x80\x81\xEF\xBC\x9A", stringProperty(root, 0x0E03)); // cc:
    header("\xE6\x97\xA5\xE6\x9C\x9F\xEF\xBC\x9A", dateText(sentAt != 0 ? sentAt : deliveredAt)); // date:

    // The body: plain text, else the HTML's text, else the RTF's
    // structure. One past its cap or malformed falls to the next.
    bool body = false;
    if (const Property* plain = property(root, 0x1000);
        plain && (plain->type == 0x001F || plain->type == 0x001E) && plain->size <= kMaxBodyBytes) {
        std::string bytes;
        if (cfb.readPath(plain->path, bytes, kMaxBodyBytes)) {
            std::string text;
            if (plain->type == 0x001E) {
                text = utf16ToUtf8(decodeCodePage(bytes, messageCodePage));
            } else {
                std::u16string wide;
                wide.reserve(bytes.size() / 2);
                for (std::size_t i = 0; i + 1 < bytes.size(); i += 2) {
                    char16_t c;
                    std::memcpy(&c, bytes.data() + i, 2);
                    if (c != 0)
                        wide.push_back(c);
                }
                text = utf16ToUtf8(wide);
            }
            std::string folded;
            folded.reserve(text.size());
            for (std::size_t i = 0; i < text.size(); ++i) {
                if (text[i] == '\r') {
                    folded.push_back('\n');
                    if (i + 1 < text.size() && text[i + 1] == '\n')
                        ++i;
                } else {
                    folded.push_back(text[i]);
                }
            }
            text = std::move(folded);
            // Paragraphs are blank-line separated; a lone newline stays
            // in its paragraph (the preview folds it to a space).
            std::size_t at = 0;
            while (at < text.size() && !made.full()) {
                std::size_t end = text.find("\n\n", at);
                if (end == std::string::npos)
                    end = text.size();
                std::string para = trimmed(std::string_view(text).substr(at, end - at));
                // A run of blank lines (with \r among them) is one break.
                std::size_t next = end;
                while (next < text.size() && (text[next] == '\n' || text[next] == '\r'))
                    ++next;
                if (!para.empty()) {
                    made.add(structproto::Kind::Para, 0, para);
                    body = true;
                }
                at = next;
            }
        }
    }
    if (!body) {
        if (const Property* plain = property(root, 0x1000); plain && plain->size > kMaxBodyBytes)
            made.document().truncated = true; // a body past the cap, said
        if (const Property* html = property(root, 0x1013); html && html->size <= kMaxBodyBytes) {
            std::string bytes;
            if (cfb.readPath(html->path, bytes, kMaxBodyBytes) && !bytes.empty()) {
                if (html->type == 0x001F) { // the HTML as UTF-16, not bytes
                    std::u16string wide;
                    for (std::size_t i = 0; i + 1 < bytes.size(); i += 2) {
                        char16_t c;
                        std::memcpy(&c, bytes.data() + i, 2);
                        if (c != 0)
                            wide.push_back(c);
                    }
                    bytes = utf16ToUtf8(wide);
                }
                const std::size_t before = made.blocks();
                extractMarkupStruct(bytes, messageCodePage, made);
                body = made.blocks() > before;
            }
        }
    }
    if (!body) {
        if (const Property* rtf = property(root, 0x1009); rtf && rtf->size <= kMaxCompressedRtf) {
            std::string bytes;
            structproto::Document structured;
            if (cfb.readPath(rtf->path, bytes, kMaxCompressedRtf)) {
                if (const auto raw = decompressRtf(bytes);
                    raw && extractRtfStruct(*raw, messageCodePage, structured, &images) == Status::Ok) {
                    for (const structproto::Block& block : structured.blocks) {
                        if (!made.add(block.kind, block.level, block.text, block.imageIndex, block.imageReason))
                            break;
                    }
                    made.document().truncated = made.document().truncated || structured.truncated;
                    body = !structured.blocks.empty();
                }
            }
        } else if (rtf) {
            made.document().truncated = true; // a body past the cap, said
        }
    }

    if (!attachments.empty()) {
        // "Attachments (N, listed only, never opened)", as an .eml says;
        // a picture among them is shown under its line all the same.
        made.add(structproto::Kind::Note, 0,
            "\xE9\x99\x84\xE4\xBB\xB6\xEF\xBC\x88" + std::to_string(attachments.size())
                + " \xE4\xB8\xAA\xEF\xBC\x8C\xE5\x8F\xAA\xE5\x88\x97\xE5\x87\xBA\xE4\xB8\x8D\xE6\x89\x93\xE5\xBC\x80\xEF\xBC\x89");
        int place = 0;
        for (const std::u16string& storage : attachments) {
            ++place;
            std::string name = stringProperty(storage, 0x3707);
            if (name.empty())
                name = stringProperty(storage, 0x3704);
            if (name.empty())
                name = "\xE9\x99\x84\xE4\xBB\xB6 " + std::to_string(place); // attachment N
            std::string line = name;
            const Property* data = property(storage, 0x3701);
            const std::string mime = stringProperty(storage, 0x370E);
            if (data || !mime.empty()) {
                line += "\xEF\xBC\x88";
                if (data)
                    line += sizeText(data->size);
                if (!mime.empty())
                    line += (data ? " \xC2\xB7 " : "") + mime;
                line += "\xEF\xBC\x89";
            }
            made.add(structproto::Kind::Note, 0, line);
            // A picture attachment (its data stream, 3701, under a
            // picture name) shown in place; a known picture kind not
            // decoded here is a placeholder. Anything else is only listed.
            if (data && data->type == 0x0102
                && (structImageHintDecoded(name) || structImageHintPlaceholder(name))) {
                StructImageRef ref;
                if (data->size > kMaxEncodedImageBytes) {
                    ref = StructImages::placeholder(structproto::ImageReason::Omitted);
                } else {
                    std::string bytes;
                    ref = cfb.readPath(data->path, bytes, kMaxEncodedImageBytes + 1)
                        ? images.add(bytes, name)
                        : StructImages::placeholder(structproto::ImageReason::Failed);
                }
                made.add(structproto::Kind::Image, 0, name, ref.index, ref.reason);
            }
        }
    }

    out = made.take();
    return out.blocks.empty() ? Status::NoText : Status::Ok;
}

} // namespace ws::extract
