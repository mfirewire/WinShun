// Rich Text Format (RTF) saved under a document's name (commonly ".doc" from
// WordPad, WPS, OA systems and report exporters). Decodes ANSI code page runs
// (\ansicpg, per-font \fcharset, \'xx hex escapes) and Unicode escapes (\uN),
// while skipping header/style/picture destinations and \binN binary runs.

#include "ExcelDate.h"
#include "Formats.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace ws::extract {

namespace {

constexpr std::size_t kMaxDepth = 256;

char lowerAscii(char c) noexcept
{
    return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
}

bool isAlpha(char c) noexcept
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

bool isDigit(char c) noexcept
{
    return c >= '0' && c <= '9';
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

unsigned charsetToCodePage(int charset) noexcept
{
    switch (charset) {
    case 0: return 1252; // ANSI
    case 77: return 10000; // Mac
    case 128: return 932; // Shift-JIS
    case 129: return 949; // Hangul
    case 130: return 1361; // Johab
    case 134: return 936; // GB2312 / GBK
    case 136: return 950; // Chinese Big5
    case 161: return 1253; // Greek
    case 162: return 1254; // Turkish
    case 163: return 1258; // Vietnamese
    case 177: return 1255; // Hebrew
    case 178: return 1256; // Arabic
    case 186: return 1257; // Baltic
    case 204: return 1251; // Cyrillic
    case 222: return 874; // Thai
    case 238: return 1250; // Eastern European
    default: return 0;
    }
}

bool isSkippedDestination(std::string_view word) noexcept
{
    static constexpr std::string_view kSkip[] = {
        "bkmkend", "bkmkstart", "blipuid", "colorschememapping", "colortbl", "datafield", "datastore",
        "fldinst", "fonttbl", "info", "latentstyles", "listoverridetable", "listtable", "mmathpr",
        "nonshppict", "objclass", "objdata", "object", "objname", "pgdsctbl", "pict", "private1",
        "revtbl", "rsidtbl", "rxe", "stylesheet", "tc", "themedata", "xe", "xmlnstbl",
    };
    return std::ranges::binary_search(kSkip, word);
}

struct State {
    unsigned uc = 1;
    unsigned codePage = 0; // 0: use document code page
    bool skip = false;
    bool inFontTbl = false;
    int fontId = -1;
};

} // namespace

bool looksLikeRtf(std::string_view head)
{
    std::size_t i = 0;
    if (head.starts_with("\xEF\xBB\xBF"))
        i = 3;
    while (i < head.size() && (head[i] == ' ' || head[i] == '\t' || head[i] == '\r' || head[i] == '\n'))
        ++i;
    if (i + 5 > head.size() || head[i] != '{' || head[i + 1] != '\\')
        return false;
    return lowerAscii(head[i + 2]) == 'r' && lowerAscii(head[i + 3]) == 't' && lowerAscii(head[i + 4]) == 'f';
}

Status extractRtf(std::string_view bytes, Writer& out, unsigned defaultCodePage)
{
    std::size_t i = 0;
    if (bytes.starts_with("\xEF\xBB\xBF"))
        i = 3;
    while (i < bytes.size() && (bytes[i] == ' ' || bytes[i] == '\t' || bytes[i] == '\r' || bytes[i] == '\n'))
        ++i;
    if (!looksLikeRtf(bytes.substr(i)))
        return Status::Unsupported;

    unsigned docCodePage = defaultCodePage != 0 ? defaultCodePage : 1252;
    bool explicitDocCodePage = false;
    int defaultFontId = -1;
    std::unordered_map<int, unsigned> fontCodePages;
    std::vector<State> stack;
    stack.reserve(32);
    State cur;
    std::string pending; // ANSI/DBCS bytes waiting to be decoded together

    const auto activeCodePage = [&]() -> unsigned {
        if (cur.codePage != 0)
            return cur.codePage;
        if (!explicitDocCodePage && defaultFontId >= 0) {
            if (const auto it = fontCodePages.find(defaultFontId); it != fontCodePages.end())
                return it->second;
        }
        return docCodePage;
    };
    const auto flushPending = [&]() {
        if (pending.empty())
            return;
        if (!cur.skip && !out.full())
            out.put(decodeCodePage(pending, activeCodePage()));
        pending.clear();
    };

    bool groupJustOpened = false;
    unsigned skipAnsiChars = 0; // fallback chars right after \uN

    while (i < bytes.size() && !out.full()) {
        const char ch = bytes[i];
        if (ch == '{') {
            flushPending();
            skipAnsiChars = 0;
            if (stack.size() < kMaxDepth)
                stack.push_back(cur);
            groupJustOpened = true;
            ++i;
            continue;
        }
        if (ch == '}') {
            flushPending();
            skipAnsiChars = 0;
            groupJustOpened = false;
            if (!stack.empty()) {
                cur = stack.back();
                stack.pop_back();
            }
            ++i;
            continue;
        }
        if (ch == '\r' || ch == '\n') {
            ++i;
            continue;
        }
        if (ch != '\\') {
            groupJustOpened = false;
            if (cur.inFontTbl && ch == ';') {
                cur.fontId = -1;
                ++i;
                continue;
            }
            if (skipAnsiChars > 0) {
                --skipAnsiChars;
                ++i;
                continue;
            }
            if (!cur.skip)
                pending.push_back(ch);
            ++i;
            continue;
        }

        // Backslash: control symbol or control word.
        ++i;
        if (i >= bytes.size())
            break;
        const char next = bytes[i];
        if (!isAlpha(next)) {
            ++i;
            if (next == '\'') {
                // \'hh: hex-encoded byte in the active code page.
                groupJustOpened = false;
                if (i + 1 < bytes.size()) {
                    const int hi = hexVal(bytes[i]);
                    const int lo = hexVal(bytes[i + 1]);
                    if (hi >= 0 && lo >= 0) {
                        i += 2;
                        if (skipAnsiChars > 0) {
                            --skipAnsiChars;
                        } else if (!cur.skip) {
                            pending.push_back(static_cast<char>((hi << 4) | lo));
                        }
                    }
                }
                continue;
            }
            flushPending();
            skipAnsiChars = 0;
            if (next == '*') {
                if (groupJustOpened)
                    cur.skip = true;
                groupJustOpened = false;
                continue;
            }
            groupJustOpened = false;
            if (cur.skip)
                continue;
            switch (next) {
            case '\\':
            case '{':
            case '}':
                out.put(static_cast<char32_t>(static_cast<unsigned char>(next)));
                break;
            case '~':
                out.space();
                break;
            case '_':
                out.put(char32_t {'-'});
                break;
            case '\r':
            case '\n':
                out.newline();
                break;
            case '-': // optional hyphen
            default:
                break;
            }
            continue;
        }

        // Control word: ASCII letters, optional signed integer parameter, optional single space delimiter.
        const std::size_t wordStart = i;
        while (i < bytes.size() && isAlpha(bytes[i]))
            ++i;
        std::string word;
        word.reserve(std::min<std::size_t>(i - wordStart, 32));
        for (std::size_t k = wordStart; k < i && word.size() < 32; ++k)
            word.push_back(lowerAscii(bytes[k]));

        bool hasParam = false;
        std::int64_t param = 0;
        if (i < bytes.size() && (bytes[i] == '-' || isDigit(bytes[i]))) {
            hasParam = true;
            const bool neg = bytes[i] == '-';
            if (neg)
                ++i;
            std::uint64_t mag = 0;
            while (i < bytes.size() && isDigit(bytes[i])) {
                if (mag < 1'000'000'000ull)
                    mag = mag * 10 + static_cast<std::uint64_t>(bytes[i] - '0');
                ++i;
            }
            param = neg ? -static_cast<std::int64_t>(mag) : static_cast<std::int64_t>(mag);
        }
        if (i < bytes.size() && bytes[i] == ' ')
            ++i;

        if (word == "bin") {
            flushPending();
            skipAnsiChars = 0;
            groupJustOpened = false;
            if (hasParam && param > 0) {
                const std::size_t skipBytes = static_cast<std::size_t>(
                    std::min<std::uint64_t>(static_cast<std::uint64_t>(param), bytes.size() - i));
                i += skipBytes;
            }
            continue;
        }

        const bool wasGroupStart = groupJustOpened;
        groupJustOpened = false;

        if (wasGroupStart && word == "fonttbl") {
            flushPending();
            cur.skip = true;
            cur.inFontTbl = true;
            cur.fontId = -1;
            continue;
        }
        if (wasGroupStart && isSkippedDestination(word)) {
            flushPending();
            cur.skip = true;
            continue;
        }

        if (cur.inFontTbl) {
            if (word == "f" && hasParam && param >= 0 && param <= 65535) {
                cur.fontId = static_cast<int>(param);
            } else if (word == "fcharset" && hasParam && cur.fontId >= 0) {
                if (const unsigned cp = charsetToCodePage(static_cast<int>(param)); cp != 0)
                    fontCodePages[cur.fontId] = cp;
            } else if (word == "cpg" && hasParam && param > 0 && cur.fontId >= 0) {
                fontCodePages[cur.fontId] = static_cast<unsigned>(param);
            }
            continue;
        }

        if (word == "ansicpg" && hasParam && param > 0) {
            flushPending();
            docCodePage = static_cast<unsigned>(param);
            explicitDocCodePage = true;
            continue;
        }
        if (word == "deff" && hasParam && param >= 0 && param <= 65535) {
            defaultFontId = static_cast<int>(param);
            continue;
        }
        if (word == "mac") {
            flushPending();
            docCodePage = 10000;
            continue;
        }
        if (word == "pc") {
            flushPending();
            docCodePage = 437;
            continue;
        }
        if (word == "pca") {
            flushPending();
            docCodePage = 850;
            continue;
        }
        if (word == "uc" && hasParam && param >= 0) {
            cur.uc = static_cast<unsigned>(std::min<std::int64_t>(param, 16));
            continue;
        }
        if (word == "f" && hasParam) {
            flushPending();
            if (const auto it = fontCodePages.find(static_cast<int>(param)); it != fontCodePages.end())
                cur.codePage = it->second;
            else
                cur.codePage = 0;
            continue;
        }

        if (cur.skip)
            continue;

        if (word == "u" && hasParam) {
            flushPending();
            const std::int64_t raw = param < 0 ? param + 65536 : param;
            if (raw >= 0 && raw <= 0xFFFF) {
                const char16_t u16 = static_cast<char16_t>(raw);
                out.put(std::u16string_view(&u16, 1));
            } else if (raw > 0xFFFF && raw <= 0x10FFFF) {
                out.put(static_cast<char32_t>(raw));
            }
            skipAnsiChars = cur.uc;
            continue;
        }

        flushPending();
        skipAnsiChars = 0;

        if (word == "par" || word == "line" || word == "page" || word == "sect" || word == "row")
            out.newline();
        else if (word == "tab" || word == "cell")
            out.tab();
        else if (word == "emdash")
            out.put(char32_t {0x2014});
        else if (word == "endash")
            out.put(char32_t {0x2013});
        else if (word == "lquote")
            out.put(char32_t {0x2018});
        else if (word == "rquote")
            out.put(char32_t {0x2019});
        else if (word == "ldblquote")
            out.put(char32_t {0x201C});
        else if (word == "rdblquote")
            out.put(char32_t {0x201D});
        else if (word == "bullet")
            out.put(char32_t {0x2022});
        else if (word == "enspace" || word == "emspace" || word == "qmspace")
            out.space();
    }

    flushPending();
    out.newline();
    return Status::Ok;
}


// ---- RTF structure -------------------------------------------------------------
//
// The structured preview of an RTF document: headings from its stylesheet
// (a style's outline level or heading name, followed through \sbasedon),
// a paragraph's own \outlinelevel over its style, list items from
// \ilvl, table rows from \intbl/\cell/\row, page breaks from \page, and
// footnotes, comments, headers and footers as notes. Bold and italic
// alone do not make a heading, and pictures are not shown yet. The scan
// is the text reader's, with a block sink: destinations that hold no
// document text are skipped the same way.

namespace {

struct RtfStyle {
    std::u16string name;
    int basedOn = -1;
    int outline = -1; // \outlinelevel in the definition: 0..8 a heading, 9 body
};

constexpr std::size_t kMaxRtfStyles = 65536;
constexpr int kMaxRtfStyleChain = 32; // \sbasedon hops; a cycle or longer is no heading
constexpr std::size_t kMaxRtfParaChars = 512u << 10; // accumulated before the block cap cuts it

// A built-in heading style by name, in English or Chinese Word/WPS:
// "heading 1", the Chinese heading names, and Title. 0: none.
int rtfBuiltInHeading(std::u16string_view raw)
{
    std::u16string name;
    for (const char16_t c : raw) {
        if (c != u' ' && c != u'\t')
            name.push_back(c >= u'A' && c <= u'Z' ? static_cast<char16_t>(c - u'A' + u'a') : c);
    }
    const std::u16string_view title = u"\u6807\u9898"; // the Chinese word for a title
    if (name == u"title" || name == title)
        return 1;
    for (const std::u16string_view head : {std::u16string_view(u"heading"), title}) {
        if (name.size() == head.size() + 1 && name.starts_with(head) && name.back() >= u'1' && name.back() <= u'9')
            return std::min(name.back() - u'0', 6);
    }
    return 0;
}

int rtfHeadingLevel(const std::unordered_map<int, RtfStyle>& styles, int styleId, int directOutline)
{
    if (directOutline >= 0 && directOutline <= 8)
        return std::min(directOutline + 1, 6);
    if (directOutline == 9)
        return 0; // body text, whatever its style says
    std::vector<int> visited;
    for (int id = styleId, depth = 0; id >= 0; ++depth) {
        if (std::find(visited.begin(), visited.end(), id) != visited.end())
            return 0; // a cycle
        visited.push_back(id);
        const auto it = styles.find(id);
        if (it == styles.end())
            return 0; // no stylesheet, or a style it does not hold
        const RtfStyle& style = it->second;
        if (style.outline >= 0 && style.outline <= 8)
            return std::min(style.outline + 1, 6);
        if (style.outline == 9)
            return 0;
        if (const int builtIn = rtfBuiltInHeading(style.name))
            return builtIn;
        if (style.basedOn < 0 || depth >= kMaxRtfStyleChain)
            return 0; // no parent, or a chain too long to trust
        id = style.basedOn;
    }
    return 0;
}

std::u16string_view trimmed16(std::u16string_view text)
{
    while (!text.empty() && (text.front() == u' ' || text.front() == u'\t'))
        text.remove_prefix(1);
    while (!text.empty() && (text.back() == u' ' || text.back() == u'\t'))
        text.remove_suffix(1);
    return text;
}

} // namespace

Status extractRtfStruct(std::string_view bytes, unsigned defaultCodePage, structproto::Document& out,
    StructImages* images)
{
    out = {};
    std::size_t i = 0;
    if (bytes.starts_with("\xEF\xBB\xBF"))
        i = 3;
    while (i < bytes.size() && (bytes[i] == ' ' || bytes[i] == '\t' || bytes[i] == '\r' || bytes[i] == '\n'))
        ++i;
    if (!looksLikeRtf(bytes.substr(i)))
        return Status::Unsupported;

    enum class Dest { Normal, Skip, FontTbl, Stylesheet, Footnote, Header, Footer, Pict };
    struct Frame {
        Dest dest = Dest::Normal;
        unsigned uc = 1;
        unsigned codePage = 0; // 0: the document's
        int fontId = -1;
        const char* noteLabel = ""; // a footnote's or comment's, for its first block
    };
    struct ParaProps {
        int style = -1;
        int outline = -1;
        int ilvl = -1;
        bool hasList = false;
        bool inTable = false;
    };

    unsigned docCodePage = defaultCodePage != 0 ? defaultCodePage : 1252;
    bool explicitDocCodePage = false;
    int defaultFontId = -1;
    std::unordered_map<int, unsigned> fontCodePages;
    std::unordered_map<int, RtfStyle> styles;
    structproto::Builder made;
    std::optional<StructImages> ownImages;
    if (!images)
        images = &ownImages.emplace(made);

    std::vector<Frame> stack;
    stack.reserve(32);
    Frame cur;
    std::string pending; // ANSI/DBCS bytes waiting to be decoded together

    std::u16string para;
    ParaProps props;
    std::vector<std::string> cells; // of the table row being read, UTF-8
    std::u16string cell; // the cell being read: its paragraphs joined
    bool inRow = false;
    std::vector<std::string> pendingNotes; // footnotes, after the paragraph they interrupt
    std::vector<std::string> headerParas;
    std::vector<std::string> footerParas;
    std::vector<StructImageRef> pendingImages; // the paragraph's pictures, after its block
    std::vector<StructImageRef> rowImages; // a table row's, after its block
    std::vector<StructImageRef> pendingNoteImages; // a footnote's, after its notes
    std::vector<StructImageRef> headerImages;
    std::vector<StructImageRef> footerImages;
    // The \pict group being read: hex (or \bin bytes), its kind word.
    struct Pict {
        std::string hex;
        std::string bin;
        std::string hint;
        Dest context = Dest::Normal; // where it stood
        std::size_t stackSize = 0; // the stack depth of its group
        bool tooLarge = false;
    };
    Pict pict;
    bool ignorablePending = false; // a \* whose destination word is next
    bool noteFirst = false;

    // The paragraph a footnote/header/footer interrupted, to resume after.
    struct SavedPara {
        std::u16string text;
        ParaProps props;
        std::vector<std::string> cells;
        std::u16string cell;
        bool inRow = false;
    };
    std::vector<SavedPara> saved;

    // A style definition inside the stylesheet.
    bool inStyleDef = false;
    std::size_t styleDefDepth = 0;
    int styleId = -1;
    bool styleIsChar = false;
    bool styleNameDone = false;
    RtfStyle styleDef;

    std::uint32_t page = 1;
    std::uint32_t startPage = 1;
    int breaks = 0;
    bool pendingBreak = false;
    bool textSinceBreak = false;

    const auto activeCodePage = [&]() -> unsigned {
        if (cur.codePage != 0)
            return cur.codePage;
        if (!explicitDocCodePage && defaultFontId >= 0) {
            if (const auto it = fontCodePages.find(defaultFontId); it != fontCodePages.end())
                return it->second;
        }
        return docCodePage;
    };
    const auto appendText = [&](std::u16string_view text) {
        if (cur.dest == Dest::Stylesheet) {
            if (inStyleDef && !styleNameDone) {
                for (const char16_t c : text) {
                    if (c == u';') {
                        styleNameDone = true;
                        break;
                    }
                    if (styleDef.name.size() < 256)
                        styleDef.name.push_back(c);
                }
            }
            return;
        }
        if (cur.dest == Dest::Skip || cur.dest == Dest::FontTbl || cur.dest == Dest::Pict)
            return;
        if (para.size() >= kMaxRtfParaChars) {
            made.document().truncated = true;
            return;
        }
        para.append(text.substr(0, kMaxRtfParaChars - para.size()));
        if (text.size() > kMaxRtfParaChars)
            made.document().truncated = true;
    };
    const auto flushPending = [&]() {
        if (pending.empty())
            return;
        appendText(decodeCodePage(pending, activeCodePage()));
        pending.clear();
    };
    const auto emit = [&](structproto::Kind kind, std::uint8_t level, const std::string& text) {
        if (pendingBreak) {
            pendingBreak = false;
            if (made.blocks() == 0) {
                startPage = page; // the first words are already on a later page
            } else {
                // "Page N", in Chinese.
                made.add(structproto::Kind::PageBreak, 0, "\xE7\xAC\xAC " + std::to_string(page) + " \xE9\xA1\xB5");
            }
        }
        made.add(kind, level, text);
        textSinceBreak = true;
    };
    const auto emitImage = [&](StructImageRef ref) {
        if (pendingBreak) {
            pendingBreak = false;
            if (made.blocks() == 0) {
                startPage = page;
            } else {
                made.add(structproto::Kind::PageBreak, 0,
                    "\xE7\xAC\xAC " + std::to_string(page) + " \xE9\xA1\xB5");
            }
        }
        made.add(structproto::Kind::Image, 0, "", ref.index, ref.reason);
        textSinceBreak = true;
    };
    const auto flushImages = [&](std::vector<StructImageRef>& queue) {
        for (const StructImageRef ref : queue)
            emitImage(ref);
        queue.clear();
    };
    const auto flushNotes = [&]() {
        for (const std::string& note : pendingNotes)
            emit(structproto::Kind::Note, 0, note);
        pendingNotes.clear();
        flushImages(pendingNoteImages);
    };
    // A \pict group closed: its hex (or binary) decoded in the sandbox,
    // queued where it stood. Past the encoded cap: an Omitted placeholder,
    // the rest of the group already skipped over.
    const auto finishPict = [&]() {
        StructImageRef ref;
        if (pict.tooLarge) {
            ref = StructImages::placeholder(structproto::ImageReason::Omitted);
        } else {
            std::string encoded = pict.bin;
            if (!pict.hex.empty()) {
                if (pict.hex.size() % 2 != 0) {
                    ref = StructImages::placeholder(structproto::ImageReason::Failed);
                } else {
                    encoded.reserve(encoded.size() + pict.hex.size() / 2);
                    for (std::size_t k = 0; k + 1 < pict.hex.size(); k += 2)
                        encoded.push_back(static_cast<char>((hexVal(pict.hex[k]) << 4) | hexVal(pict.hex[k + 1])));
                }
            }
            if (ref.reason == structproto::ImageReason::None && ref.index < 0) {
                if (encoded.empty()) {
                    ref = StructImages::placeholder(structproto::ImageReason::Failed);
                } else if (pict.hint == "bmp" && !encoded.starts_with("BM") && encoded.size() >= 16) {
                    // A DIB (\dibitmap/\wbitmap): give it the file header
                    // WIC's BMP decoder wants, palette and all.
                    std::uint32_t dibSize = 0;
                    std::memcpy(&dibSize, encoded.data(), 4);
                    std::uint16_t bitCount = 0;
                    std::uint32_t compression = 0;
                    std::uint32_t coloursUsed = 0;
                    if (dibSize >= 40 && encoded.size() >= dibSize) {
                        std::memcpy(&bitCount, encoded.data() + 14, 2);
                        std::memcpy(&compression, encoded.data() + 16, 4);
                        std::memcpy(&coloursUsed, encoded.data() + 32, 4);
                    } else if (dibSize == 12) {
                        std::memcpy(&bitCount, encoded.data() + 10, 2);
                    }
                    std::uint32_t colours = coloursUsed;
                    if (colours == 0 && bitCount > 0 && bitCount <= 8)
                        colours = 1u << bitCount;
                    const std::uint64_t palette = std::uint64_t {colours} * (dibSize == 12 ? 3 : 4);
                    const std::uint64_t masks = compression == 3 && dibSize == 40 ? 12 : 0;
                    const std::uint64_t offset = 14ull + dibSize + palette + masks;
                    if ((dibSize == 12 || dibSize >= 40) && offset <= encoded.size()) {
                        std::string bmp(14, '\0');
                        bmp[0] = 'B';
                        bmp[1] = 'M';
                        const std::uint32_t fileSize = static_cast<std::uint32_t>(14 + encoded.size());
                        const std::uint32_t dataAt = static_cast<std::uint32_t>(offset);
                        std::memcpy(&bmp[2], &fileSize, 4);
                        std::memcpy(&bmp[10], &dataAt, 4);
                        bmp += encoded;
                        encoded = std::move(bmp);
                    }
                    ref = images->add(encoded, pict.hint);
                } else {
                    ref = images->add(encoded, pict.hint);
                }
            }
        }
        switch (pict.context) {
        case Dest::Footnote: pendingNoteImages.push_back(ref); break;
        case Dest::Header: headerImages.push_back(ref); break;
        case Dest::Footer: footerImages.push_back(ref); break;
        default: pendingImages.push_back(ref); break;
        }
        pict = {};
    };
    const auto finishPara = [&]() {
        flushPending();
        const std::u16string whole = std::move(para);
        para.clear();
        const std::string text = utf16ToUtf8(trimmed16(whole));
        const ParaProps done = props;
        props = {};
        if (cur.dest == Dest::Header || cur.dest == Dest::Footer) {
            if (!text.empty())
                (cur.dest == Dest::Header ? headerParas : footerParas).push_back(text);
            return;
        }
        if (cur.dest == Dest::Footnote) {
            // After the paragraph it interrupts, not before it.
            if (!text.empty()) {
                pendingNotes.push_back(noteFirst ? cur.noteLabel + text : text);
                noteFirst = false;
            }
            return;
        }
        if (done.inTable) {
            inRow = true;
            for (const StructImageRef ref : pendingImages)
                rowImages.push_back(ref);
            pendingImages.clear();
            if (!text.empty()) {
                if (!cell.empty())
                    cell.push_back(u' ');
                cell.append(trimmed16(whole));
            }
            return;
        }
        if (text.empty()) {
            flushImages(pendingImages); // a paragraph that is only a picture
            flushNotes();
            return;
        }
        if (const int heading = rtfHeadingLevel(styles, done.style, done.outline))
            emit(structproto::Kind::Heading, static_cast<std::uint8_t>(heading), text);
        else if (done.hasList || done.ilvl >= 0)
            emit(structproto::Kind::ListItem,
                static_cast<std::uint8_t>(
                    std::clamp(done.ilvl + 1, 1, static_cast<int>(structproto::kMaxLevel))),
                text);
        else
            emit(structproto::Kind::Para, 0, text);
        flushImages(pendingImages);
        flushNotes();
    };
    const auto finishCell = [&]() {
        // The paragraph in hand is the cell's last (no \par before \cell).
        flushPending();
        const std::u16string_view text = trimmed16(para);
        if (!text.empty()) {
            if (!cell.empty())
                cell.push_back(u' ');
            cell.append(text);
        }
        para.clear();
        props = {};
        cells.push_back(utf16ToUtf8(trimmed16(cell)));
        cell.clear();
        inRow = true;
    };
    const auto finishRow = [&]() {
        if (!para.empty() || !cell.empty() || cells.empty())
            finishCell();
        const bool any = std::any_of(cells.begin(), cells.end(), [](const std::string& c) { return !c.empty(); });
        if (any && cur.dest == Dest::Normal) {
            std::string row;
            for (std::size_t k = 0; k < cells.size(); ++k) {
                if (k > 0)
                    row += '\t';
                row += cells[k];
            }
            emit(structproto::Kind::TableRow, 0, row);
        }
        flushImages(rowImages);
        flushNotes();
        cells.clear();
        inRow = false;
    };
    const auto pageBreak = [&]() {
        if (pendingBreak || (breaks > 0 && !textSinceBreak))
            return; // the same break twice
        ++page;
        ++breaks;
        pendingBreak = true;
        textSinceBreak = false;
    };

    bool groupJustOpened = false;
    unsigned skipAnsiChars = 0; // fallback chars right after \uN

    while (i < bytes.size() && !made.full()) {
        const char ch = bytes[i];
        if (ch == '{') {
            flushPending();
            skipAnsiChars = 0;
            if (stack.size() < kMaxDepth)
                stack.push_back(cur);
            if (cur.dest == Dest::Stylesheet && !inStyleDef) {
                inStyleDef = true;
                styleDefDepth = stack.size();
                styleId = -1;
                styleIsChar = false;
                styleNameDone = false;
                styleDef = {};
            }
            groupJustOpened = true;
            ++i;
            continue;
        }
        if (ch == '}') {
            flushPending();
            skipAnsiChars = 0;
            groupJustOpened = false;
            ignorablePending = false;
            if (cur.dest == Dest::Pict && stack.size() == pict.stackSize)
                finishPict();
            if (inStyleDef && stack.size() == styleDefDepth) {
                if (styleId >= 0 && !styleIsChar && styles.size() < kMaxRtfStyles)
                    styles.emplace(styleId, std::move(styleDef)); // the first of an id wins
                inStyleDef = false;
                styleDef = {};
            }
            if (!stack.empty()) {
                const Frame leaving = cur;
                cur = stack.back();
                stack.pop_back();
                if ((leaving.dest == Dest::Footnote || leaving.dest == Dest::Header || leaving.dest == Dest::Footer)
                    && cur.dest == Dest::Normal && !saved.empty()) {
                    // Its last paragraph, then the interrupted one resumes.
                    Frame noteFrame = leaving;
                    std::swap(cur, noteFrame);
                    finishPara();
                    cur = noteFrame;
                    SavedPara resume = std::move(saved.back());
                    saved.pop_back();
                    para = std::move(resume.text);
                    props = resume.props;
                    cells = std::move(resume.cells);
                    cell = std::move(resume.cell);
                    inRow = resume.inRow;
                }
            }
            ++i;
            continue;
        }
        if (ch == '\r' || ch == '\n') {
            ++i;
            continue;
        }
        if (ch != '\\') {
            groupJustOpened = false;
            if (ignorablePending) { // a \* not followed by its destination word
                ignorablePending = false;
                cur.dest = Dest::Skip;
            }
            if (cur.dest == Dest::Pict) {
                if (hexVal(ch) >= 0) {
                    if (pict.hex.size() >= 2 * kMaxEncodedImageBytes)
                        pict.tooLarge = true;
                    else
                        pict.hex.push_back(ch);
                }
                ++i;
                continue;
            }
            if (cur.dest == Dest::FontTbl && ch == ';') {
                cur.fontId = -1;
                ++i;
                continue;
            }
            if (skipAnsiChars > 0) {
                --skipAnsiChars;
                ++i;
                continue;
            }
            if (cur.dest != Dest::Skip)
                pending.push_back(ch);
            ++i;
            continue;
        }

        // Backslash: control symbol or control word.
        ++i;
        if (i >= bytes.size())
            break;
        const char next = bytes[i];
        if (!isAlpha(next)) {
            ++i;
            if (next == '\'') {
                // \'hh: hex-encoded byte in the active code page.
                groupJustOpened = false;
                if (i + 1 < bytes.size()) {
                    const int hi = hexVal(bytes[i]);
                    const int lo = hexVal(bytes[i + 1]);
                    if (hi >= 0 && lo >= 0) {
                        i += 2;
                        if (skipAnsiChars > 0) {
                            --skipAnsiChars;
                        } else if (cur.dest == Dest::Pict) {
                            if (pict.bin.size() >= kMaxEncodedImageBytes)
                                pict.tooLarge = true;
                            else
                                pict.bin.push_back(static_cast<char>((hi << 4) | lo));
                        } else if (cur.dest != Dest::Skip) {
                            pending.push_back(static_cast<char>((hi << 4) | lo));
                        }
                    }
                }
                continue;
            }
            flushPending();
            skipAnsiChars = 0;
            if (next == '*') {
                // An ignorable destination: skipped, unless the word
                // after it is one read here (\shppict, whose \pict is
                // the picture; \nonshppict, its fallback, stays skipped).
                if (groupJustOpened && (cur.dest == Dest::Normal || cur.dest == Dest::Footnote
                        || cur.dest == Dest::Header || cur.dest == Dest::Footer || cur.dest == Dest::Pict))
                    ignorablePending = true;
                groupJustOpened = false;
                continue;
            }
            groupJustOpened = false;
            if (cur.dest == Dest::Skip || cur.dest == Dest::FontTbl || cur.dest == Dest::Stylesheet
                || cur.dest == Dest::Pict)
                continue;
            switch (next) {
            case '\\':
            case '{':
            case '}':
                para.push_back(static_cast<char16_t>(static_cast<unsigned char>(next)));
                break;
            case '~':
                para.push_back(u' ');
                break;
            case '_':
                para.push_back(u'-');
                break;
            case '\r':
            case '\n':
                finishPara();
                break;
            case '-': // optional hyphen
            default:
                break;
            }
            continue;
        }

        // Control word: ASCII letters, optional signed integer parameter, optional single space delimiter.
        const std::size_t wordStart = i;
        while (i < bytes.size() && isAlpha(bytes[i]))
            ++i;
        std::string word;
        word.reserve(std::min<std::size_t>(i - wordStart, 32));
        for (std::size_t k = wordStart; k < i && word.size() < 32; ++k)
            word.push_back(lowerAscii(bytes[k]));

        bool hasParam = false;
        std::int64_t param = 0;
        if (i < bytes.size() && (bytes[i] == '-' || isDigit(bytes[i]))) {
            hasParam = true;
            const bool neg = bytes[i] == '-';
            if (neg)
                ++i;
            std::uint64_t mag = 0;
            while (i < bytes.size() && isDigit(bytes[i])) {
                if (mag < 1'000'000'000ull)
                    mag = mag * 10 + static_cast<std::uint64_t>(bytes[i] - '0');
                ++i;
            }
            param = neg ? -static_cast<std::int64_t>(mag) : static_cast<std::int64_t>(mag);
        }
        if (i < bytes.size() && bytes[i] == ' ')
            ++i;

        if (word == "bin") {
            flushPending();
            skipAnsiChars = 0;
            groupJustOpened = false;
            if (hasParam && param > 0) {
                const std::size_t skipBytes = static_cast<std::size_t>(
                    std::min<std::uint64_t>(static_cast<std::uint64_t>(param), bytes.size() - i));
                if (cur.dest == Dest::Pict) { // a picture's bytes, raw
                    if (pict.bin.size() + skipBytes > kMaxEncodedImageBytes)
                        pict.tooLarge = true;
                    else
                        pict.bin.append(bytes.substr(i, skipBytes));
                }
                i += skipBytes;
            }
            continue;
        }

        const bool wasGroupStart = groupJustOpened;
        groupJustOpened = false;

        if (ignorablePending) {
            ignorablePending = false;
            if (word != "shppict") {
                cur.dest = Dest::Skip; // an ignorable destination not read here
                continue;
            }
            continue; // the shape picture: its \pict group follows
        }
        if (wasGroupStart && word == "pict"
            && (cur.dest == Dest::Normal || cur.dest == Dest::Footnote || cur.dest == Dest::Header
                || cur.dest == Dest::Footer)) {
            flushPending();
            pict = {};
            pict.context = cur.dest;
            pict.stackSize = stack.size();
            cur.dest = Dest::Pict;
            continue;
        }
        if (cur.dest == Dest::Pict) {
            if (word == "pngblip")
                pict.hint = "png";
            else if (word == "jpegblip")
                pict.hint = "jpg";
            else if (word == "emfblip")
                pict.hint = "emf";
            else if (word == "wmetafile")
                pict.hint = "wmf";
            else if (word == "macpict")
                pict.hint = "pict";
            else if (word == "pmmetafile")
                pict.hint = "wmf";
            else if (word == "dibitmap" || word == "wbitmap")
                pict.hint = "bmp";
            else if (wasGroupStart && word == "blipuid")
                cur.dest = Dest::Skip; // the picture's id, not its bytes
            continue;
        }


        if (wasGroupStart && cur.dest == Dest::Normal) {
            const auto capture = [&](Dest dest, const char* label) {
                flushPending();
                saved.push_back({std::move(para), props, std::move(cells), std::move(cell), inRow});
                para.clear();
                props = {};
                cells.clear();
                cell.clear();
                inRow = false;
                cur.dest = dest;
                cur.noteLabel = label;
                noteFirst = true;
            };
            if (word == "fonttbl") {
                flushPending();
                cur.dest = Dest::FontTbl;
                cur.fontId = -1;
                continue;
            }
            if (word == "stylesheet") {
                flushPending();
                cur.dest = Dest::Stylesheet;
                continue;
            }
            if (word == "footnote") {
                capture(Dest::Footnote, "\xE8\x84\x9A\xE6\xB3\xA8\xEF\xBC\x9A"); // footnote:
                continue;
            }
            if (word == "annotation") {
                capture(Dest::Footnote, "\xE6\x89\xB9\xE6\xB3\xA8\xEF\xBC\x9A"); // comment:
                continue;
            }
            if (word == "header" || word == "headerl" || word == "headerr" || word == "headerf") {
                capture(Dest::Header, "");
                continue;
            }
            if (word == "footer" || word == "footerl" || word == "footerr" || word == "footerf") {
                capture(Dest::Footer, "");
                continue;
            }
            if (isSkippedDestination(word) || word == "pntext" || word == "listtext") {
                flushPending();
                cur.dest = Dest::Skip;
                continue;
            }
        }

        if (cur.dest == Dest::FontTbl) {
            if (word == "f" && hasParam && param >= 0 && param <= 65535) {
                cur.fontId = static_cast<int>(param);
            } else if (word == "fcharset" && hasParam && cur.fontId >= 0) {
                if (const unsigned cp = charsetToCodePage(static_cast<int>(param)); cp != 0)
                    fontCodePages[cur.fontId] = cp;
            } else if (word == "cpg" && hasParam && param > 0 && cur.fontId >= 0) {
                fontCodePages[cur.fontId] = static_cast<unsigned>(param);
            }
            continue;
        }
        if (cur.dest == Dest::Stylesheet) {
            if (inStyleDef) {
                if (word == "s" && hasParam && param >= 0 && param <= 65535)
                    styleId = static_cast<int>(param);
                else if (word == "cs")
                    styleIsChar = true;
                else if (word == "sbasedon" && hasParam)
                    styleDef.basedOn = static_cast<int>(param);
                else if (word == "outlinelevel" && hasParam)
                    styleDef.outline = static_cast<int>(param);
            }
            continue;
        }
        if (word == "ansicpg" && hasParam && param > 0) {
            flushPending();
            docCodePage = static_cast<unsigned>(param);
            explicitDocCodePage = true;
            continue;
        }
        if (word == "deff" && hasParam && param >= 0 && param <= 65535) {
            defaultFontId = static_cast<int>(param);
            continue;
        }
        if (word == "mac" || word == "pc" || word == "pca") {
            flushPending();
            docCodePage = word == "mac" ? 10000 : word == "pc" ? 437 : 850;
            continue;
        }
        if (word == "uc" && hasParam && param >= 0) {
            cur.uc = static_cast<unsigned>(std::min<std::int64_t>(param, 16));
            continue;
        }
        if (word == "f" && hasParam) {
            flushPending();
            if (const auto it = fontCodePages.find(static_cast<int>(param)); it != fontCodePages.end())
                cur.codePage = it->second;
            else
                cur.codePage = 0;
            continue;
        }

        if (cur.dest == Dest::Skip)
            continue;

        if (word == "u" && hasParam) {
            flushPending();
            const std::int64_t raw = param < 0 ? param + 65536 : param;
            if (raw >= 0 && raw <= 0xFFFF) {
                const char16_t u16 = static_cast<char16_t>(raw);
                appendText(std::u16string_view(&u16, 1));
            }
            skipAnsiChars = cur.uc;
            continue;
        }

        flushPending();
        skipAnsiChars = 0;

        if (word == "par" || word == "sect")
            finishPara();
        else if (word == "page") {
            finishPara();
            if (cur.dest == Dest::Normal)
                pageBreak();
        } else if (word == "pard")
            props = {};
        else if (word == "s" && hasParam)
            props.style = static_cast<int>(param);
        else if (word == "outlinelevel" && hasParam)
            props.outline = static_cast<int>(param);
        else if (word == "ilvl" && hasParam)
            props.ilvl = static_cast<int>(param);
        else if (word == "ls" || word == "pnlvlblt" || word == "pnlvlbody")
            props.hasList = true;
        else if (word == "intbl")
            props.inTable = true;
        else if (word == "cell" || word == "nestcell") {
            if (cur.dest == Dest::Normal)
                finishCell();
        } else if (word == "row" || word == "nestrow") {
            if (cur.dest == Dest::Normal)
                finishRow();
        } else if (word == "line")
            para.push_back(u' ');
        else if (word == "tab")
            para.push_back(u'\t');
        else if (word == "emdash")
            para.push_back(char16_t {0x2014});
        else if (word == "endash")
            para.push_back(char16_t {0x2013});
        else if (word == "lquote")
            para.push_back(char16_t {0x2018});
        else if (word == "rquote")
            para.push_back(char16_t {0x2019});
        else if (word == "ldblquote")
            para.push_back(char16_t {0x201C});
        else if (word == "rdblquote")
            para.push_back(char16_t {0x201D});
        else if (word == "bullet")
            para.push_back(char16_t {0x2022});
        else if (word == "enspace" || word == "emspace" || word == "qmspace")
            para.push_back(u' ');
    }

    if (cur.dest == Dest::Pict)
        finishPict(); // a group the file left unclosed
    if (cur.dest == Dest::Normal || cur.dest == Dest::Pict) {
        if (inRow || !cells.empty())
            finishRow();
        else
            finishPara();
    }
    flushNotes(); // a footnote the file left unclosed
    // Headers and footers after the body, labelled, as a Word document's are.
    const auto appendNotes = [&](const std::vector<std::string>& paras,
                                 const std::vector<StructImageRef>& pictures, const char* label) {
        if ((paras.empty() && pictures.empty()) || made.full())
            return;
        made.add(structproto::Kind::Note, 0, label);
        for (const std::string& text : paras)
            made.add(structproto::Kind::Note, 0, text);
        for (const StructImageRef ref : pictures)
            made.add(structproto::Kind::Image, 0, "", ref.index, ref.reason);
    };
    appendNotes(headerParas, headerImages, "\xE9\xA1\xB5\xE7\x9C\x89\xEF\xBC\x9A"); // header:
    appendNotes(footerParas, footerImages, "\xE9\xA1\xB5\xE8\x84\x9A\xEF\xBC\x9A"); // footer:

    auto& blocks = made.document().blocks;
    while (!blocks.empty() && blocks.back().kind == structproto::Kind::PageBreak)
        blocks.pop_back();
    const bool anyBreak = startPage > 1
        || std::any_of(blocks.begin(), blocks.end(),
            [](const structproto::Block& b) { return b.kind == structproto::Kind::PageBreak; });
    if (anyBreak && !blocks.empty() && blocks.size() < structproto::kMaxBlocks) {
        // "Page N (paging as marked when the file was saved)", in Chinese.
        structproto::Block first;
        first.kind = structproto::Kind::PageBreak;
        first.text = "\xE7\xAC\xAC " + std::to_string(startPage)
            + " \xE9\xA1\xB5\xEF\xBC\x88\xE5\x88\x86\xE9\xA1\xB5\xE6\x8C\x89\xE6\x96\x87\xE4\xBB\xB6"
              "\xE4\xBF\x9D\xE5\xAD\x98\xE6\x97\xB6\xE7\x9A\x84\xE6\xA0\x87\xE8\xAE\xB0\xEF\xBC\x89";
        blocks.insert(blocks.begin(), std::move(first));
    }
    out = made.take();
    return out.blocks.empty() ? Status::NoText : Status::Ok;
}

} // namespace ws::extract
