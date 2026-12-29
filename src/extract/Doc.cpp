// Word 97–2003 and Word 6.0/95 (.doc, and WPS's .wps saved in it), by [MS-DOC]:
// in Word 97–2003 the text is in the WordDocument stream, in pieces listed by
// the piece table (the Clx in the table stream). A piece is either UTF-16 or
// "compressed": one byte per character in code page 1252. Word 6.0/95 stores
// text in the document's code page directly (or via a Clx in WordDocument).

#include "Cfb.h"
#include "ExcelDate.h"
#include "Formats.h"

#include <algorithm>
#include <cstring>
#include <vector>

namespace ws::extract {

namespace {

constexpr std::size_t kMaxStream = 512u << 20;

std::uint32_t u32At(const std::string& s, std::size_t at)
{
    std::uint32_t v = 0;
    if (at + 4 <= s.size())
        std::memcpy(&v, s.data() + at, 4);
    return v;
}

std::uint16_t u16At(const std::string& s, std::size_t at)
{
    std::uint16_t v = 0;
    if (at + 2 <= s.size())
        std::memcpy(&v, s.data() + at, 2);
    return v;
}

// Code page 1252's 0x80–0x9F (the rest of the byte range is Latin-1).
constexpr char16_t kCp1252High[32] = {0x20AC, 0xFFFD, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030,
    0x0160, 0x2039, 0x0152, 0xFFFD, 0x017D, 0xFFFD, 0xFFFD, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,
    0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0xFFFD, 0x017E, 0x0178};

// Word's special characters, and fields: { code \x14 result } where only the
// result shows (the code is like "HYPERLINK http://..." or "PAGE").
// Field nesting is capped: a crafted document can repeat 0x13 without bound
// (pieces may point at the same bytes again), and field characters produce
// no output, so the writer never fills to stop it. Begins past the cap are
// counted, not stacked, and count as in-code until their ends arrive --
// separators inside the overflow are ignored, so a field nested deeper than
// the cap shows nothing rather than leaking its code. Real fields nest a
// few deep at most.
class WordChars {
public:
    explicit WordChars(Writer& out)
        : m_out(out)
    {
    }

    void put(char16_t c)
    {
        switch (c) {
        case 0x13: // field begin
            if (m_fields.size() < kMaxFieldDepth) {
                m_fields.push_back(true); // in its code
                ++m_codeDepth;
            } else {
                ++m_overflow;
            }
            return;
        case 0x14: // field separator: the result follows
            if (m_overflow == 0 && !m_fields.empty() && m_fields.back()) {
                m_fields.back() = false;
                --m_codeDepth;
            }
            return;
        case 0x15: // field end
            if (m_overflow > 0) {
                --m_overflow;
            } else if (!m_fields.empty()) {
                if (m_fields.back())
                    --m_codeDepth;
                m_fields.pop_back();
            }
            return;
        default:
            break;
        }
        if (inCode())
            return;
        switch (c) {
        case 0x0D: // paragraph end
        case 0x0C: // page or section break
            m_out.newline();
            break;
        case 0x0B: // line break
            m_out.space();
            break;
        case 0x07: // end of a table cell, or of a row
            m_out.tab();
            break;
        case 0x09:
            m_out.tab();
            break;
        case 0x1E: // non-breaking hyphen
            m_out.put(char32_t {'-'});
            break;
        case 0x1F: // optional hyphen
        case 0x01: // picture
        case 0x02: // footnote mark
        case 0x03: // footnote separator
        case 0x04: // footnote continuation
        case 0x05: // comment mark
        case 0x08: // drawn object
            break;
        default:
            m_out.put(std::u16string_view(&c, 1));
            break;
        }
    }

    void resetStory()
    {
        m_fields.clear();
        m_codeDepth = 0;
        m_overflow = 0;
        m_out.newline();
    }

private:
    bool inCode() const { return m_overflow > 0 || m_codeDepth > 0; }

    static constexpr std::size_t kMaxFieldDepth = 64;

    Writer& m_out;
    std::vector<bool> m_fields; // open fields, innermost last: still in the code?
    std::size_t m_codeDepth = 0; // of m_fields, how many are still in their code
    std::size_t m_overflow = 0; // begins past the cap, awaiting their ends
};

unsigned codePageForLid(std::uint16_t lid, unsigned fallback) noexcept
{
    switch (lid & 0x03FFu) {
    case 0x04: // Chinese
        return (lid == 0x0404 || lid == 0x0C04 || lid == 0x1404) ? 950u : 936u;
    case 0x11: return 932u; // Japanese
    case 0x12: return 949u; // Korean
    case 0x19: return 1251u; // Russian
    case 0x1E: return 874u; // Thai
    case 0x08: return 1253u; // Greek
    case 0x1F: return 1254u; // Turkish
    case 0x0D: return 1255u; // Hebrew
    case 0x01: return 1256u; // Arabic
    case 0x2A: return 1258u; // Vietnamese
    case 0x09: case 0x07: case 0x0C: case 0x0A: case 0x10: case 0x16: case 0x13:
        return 1252u; // Western European
    default:
        return fallback != 0 ? fallback : 1252u;
    }
}

Status extractDoc95(const std::string& word, Writer& out, unsigned fallbackCodePage)
{
    const std::uint16_t flags = u16At(word, 0x0A);
    if (flags & 0x0100)
        return Status::Encrypted;
    const unsigned cp = codePageForLid(u16At(word, 0x06), fallbackCodePage);
    WordChars text(out);
    const auto emitBytes = [&](std::size_t offset, std::size_t count) {
        if (offset >= word.size() || count == 0)
            return;
        const std::size_t avail = std::min<std::size_t>(count, word.size() - offset);
        // Decode in chunks: a piece can span the whole stream, and decoding
        // it whole first would hold a second copy of it (wider, in UTF-16)
        // even when the writer is nearly full. Chunks end on a character
        // boundary for double-byte code pages.
        constexpr std::size_t kChunk = 64u << 10;
        for (std::size_t done = 0; done < avail && !out.full();) {
            std::size_t n = std::min(kChunk, avail - done);
            if (done + n < avail) { // n is kChunk here, so trimming keeps it positive
                std::size_t k = 0;
                while (k < n)
                    k += ::IsDBCSLeadByteEx(cp, static_cast<BYTE>(word[offset + done + k])) ? 2 : 1;
                if (k > n)
                    n -= 1; // the last byte starts a double-byte character
            }
            const std::u16string decoded = decodeCodePage(std::string_view(word).substr(offset + done, n), cp);
            for (const char16_t c : decoded) {
                if (out.full())
                    break;
                text.put(c);
            }
            done += n;
        }
    };
    if ((flags & 0x0004) == 0) {
        // Non-complex Word 6.0 / 95: contiguous text in [fcMin, fcMac).
        const std::uint32_t fcMin = u32At(word, 0x18);
        const std::uint32_t fcMac = u32At(word, 0x1C);
        if (fcMac <= fcMin || fcMin >= word.size())
            return Status::Broken;
        emitBytes(fcMin, fcMac - fcMin);
        out.newline();
        return Status::Ok;
    }
    // Complex Word 6.0 / 95: Clx lives inside WordDocument at 0x160 / 0x164.
    const std::uint32_t fcClx = u32At(word, 0x160);
    const std::uint32_t lcbClx = u32At(word, 0x164);
    if (std::uint64_t {fcClx} + lcbClx > word.size() || lcbClx == 0)
        return Status::Broken;
    std::size_t at = fcClx;
    const std::size_t end = std::size_t {fcClx} + lcbClx;
    std::size_t plcAt = 0;
    std::uint32_t plcBytes = 0;
    while (at < end) {
        const auto kind = static_cast<unsigned char>(word[at]);
        if (kind == 0x01) {
            at += 3 + u16At(word, at + 1);
        } else if (kind == 0x02) {
            plcBytes = u32At(word, at + 1);
            plcAt = at + 5;
            break;
        } else {
            return Status::Broken;
        }
    }
    if (plcAt == 0 || plcAt + plcBytes > end || plcBytes < 4 + 12)
        return Status::Broken;
    const std::size_t pieces = (plcBytes - 4) / 12;
    for (std::size_t i = 0; i < pieces && !out.full(); ++i) {
        const std::uint32_t cpStart = u32At(word, plcAt + 4 * i);
        const std::uint32_t cpEnd = u32At(word, plcAt + 4 * (i + 1));
        if (cpEnd <= cpStart)
            continue;
        const std::size_t pcd = plcAt + 4 * (pieces + 1) + 8 * i;
        const std::uint32_t fc = u32At(word, pcd + 2);
        emitBytes(fc, cpEnd - cpStart);
    }
    out.newline();
    return Status::Ok;
}

} // namespace

Status extractDoc(Cfb& cfb, Writer& out, unsigned codePage)
{
    std::string word;
    if (!cfb.read(u"WordDocument", word, kMaxStream) || word.size() < 0x180)
        return Status::Broken;
    const std::uint16_t ident = u16At(word, 0);
    const std::uint16_t nFib = u16At(word, 2);
    if (ident == 0xA5DC || (ident == 0xA5EC && nFib < 0x00C1))
        return extractDoc95(word, out, codePage);
    if (ident != 0xA5EC || word.size() < 0x200)
        return Status::Broken;
    const std::uint16_t flags = u16At(word, 0x0A);
    if (flags & 0x0100)
        return Status::Encrypted; // fEncrypted
    // The FIB: a fixed base, then counted arrays of 16-bit and 32-bit values,
    // then fc/lcb pairs.
    const std::uint16_t csw = u16At(word, 0x20);
    const std::size_t lwAt = 0x22 + std::size_t {csw} * 2;
    if (lwAt + 2 > word.size())
        return Status::Broken;
    const std::uint16_t cslw = u16At(word, lwAt);
    const std::size_t fcLcbAt = lwAt + 2 + std::size_t {cslw} * 4;
    if (fcLcbAt + 2 > word.size())
        return Status::Broken;
    const std::uint16_t fcLcbCount = u16At(word, fcLcbAt);
    if (csw != 14 || cslw < 22 || fcLcbCount <= 33)
        return Status::Unsupported;
    const std::size_t blob = fcLcbAt + 2;
    if (blob + 34 * 8 > word.size())
        return Status::Broken;
    const std::uint32_t fcClx = u32At(word, blob + 33 * 8);
    const std::uint32_t lcbClx = u32At(word, blob + 33 * 8 + 4);

    // Story boundaries from FibRgLw (ccpText, ccpFtn, ccpHdd, ...): resetting
    // open field state at each boundary keeps a broken 0x13 in one story from
    // swallowing the stories that follow.
    std::vector<std::uint64_t> storyEnds;
    std::uint64_t storySum = 0;
    for (int s = 3; s <= 10; ++s) {
        const std::uint32_t ccp = u32At(word, lwAt + 2 + static_cast<std::size_t>(s) * 4);
        if (ccp > 0) {
            storySum += ccp;
            storyEnds.push_back(storySum);
        }
    }

    const std::u16string_view primaryTable = (flags & 0x0200) ? u"1Table" : u"0Table";
    const std::u16string_view fallbackTable = (flags & 0x0200) ? u"0Table" : u"1Table";
    std::string table;
    if (!cfb.read(primaryTable, table, kMaxStream) && !cfb.read(fallbackTable, table, kMaxStream))
        return Status::Broken;
    if (std::uint64_t {fcClx} + lcbClx > table.size() || lcbClx == 0)
        return Status::Broken;

    // The Clx: property runs (skipped), then the piece table.
    std::size_t at = fcClx;
    const std::size_t end = std::size_t {fcClx} + lcbClx;
    std::size_t plcAt = 0;
    std::uint32_t plcBytes = 0;
    while (at < end) {
        const auto kind = static_cast<unsigned char>(table[at]);
        if (kind == 0x01) {
            at += 3 + u16At(table, at + 1);
        } else if (kind == 0x02) {
            plcBytes = u32At(table, at + 1);
            plcAt = at + 5;
            break;
        } else {
            return Status::Broken;
        }
    }
    if (plcAt == 0 || plcAt + plcBytes > end || plcBytes < 4 + 12)
        return Status::Broken;

    // PlcPcd: n + 1 character positions, then n piece descriptors of 8 bytes.
    const std::size_t pieces = (plcBytes - 4) / 12;
    WordChars text(out);
    std::size_t nextStory = 0;
    const auto checkStory = [&](std::uint64_t cp) {
        while (nextStory < storyEnds.size() && cp >= storyEnds[nextStory]) {
            text.resetStory();
            ++nextStory;
        }
    };
    for (std::size_t i = 0; i < pieces && !out.full(); ++i) {
        const std::uint32_t cpStart = u32At(table, plcAt + 4 * i);
        const std::uint32_t cpEnd = u32At(table, plcAt + 4 * (i + 1));
        if (cpEnd <= cpStart)
            continue;
        const std::size_t pcd = plcAt + 4 * (pieces + 1) + 8 * i;
        const std::uint32_t fc = u32At(table, pcd + 2);
        const bool compressed = (fc & 0x40000000) != 0;
        const std::uint64_t offset = compressed ? (fc & 0x3FFFFFFF) / 2 : (fc & 0x3FFFFFFF);
        const std::uint64_t count = cpEnd - cpStart;
        const std::uint64_t bytes = compressed ? count : count * 2;
        if (offset >= word.size())
            continue;
        const std::uint64_t available = std::min<std::uint64_t>(bytes, word.size() - offset);
        const char* p = word.data() + offset;
        std::uint64_t cp = cpStart;
        if (compressed) {
            for (std::uint64_t k = 0; k < available && !out.full(); ++k, ++cp) {
                checkStory(cp);
                const auto b = static_cast<unsigned char>(p[k]);
                text.put(b >= 0x80 && b < 0xA0 ? kCp1252High[b - 0x80] : static_cast<char16_t>(b));
            }
        } else {
            for (std::uint64_t k = 0; k + 1 < available && !out.full(); k += 2, ++cp) {
                checkStory(cp);
                char16_t c;
                std::memcpy(&c, p + k, 2);
                text.put(c);
            }
        }
    }
    out.newline();
    return Status::Ok;
}



// ---- Word 97–2003 structure ----------------------------------------------------
//
// The structured preview of a Word 97–2003 document: paragraphs, table
// rows (cell marks split the cells; a cell of several paragraphs shows
// its last with the row, the rest as paragraphs before it), page breaks
// where the file marks them, and the stories after the body (footnotes,
// headers, footers) as notes. Headings come from the style table (STSH)
// and each paragraph's style index (the PAPX runs): a heading style by
// its built-in identifier or name, followed through based-on styles.
// That reading is best-effort -- a style table or PAPX that does not
// parse leaves paragraphs, never a failed preview. A paragraph's own
// outline level (a sprm in its PAPX) is not read. Word 6.0/95 answers
// Unsupported and its text is shown instead. The text reader above is
// untouched: this walks the same pieces with a block sink.

namespace {

struct DocStyle {
    std::u16string name;
    int basedOn = -1; // an istd, -1 for none
    int sti = -1; // the built-in style identifier, 1..9 the heading styles
};

constexpr std::size_t kMaxDocStyles = 65536;
constexpr int kMaxDocStyleChain = 32;
constexpr std::size_t kMaxParaRuns = 1u << 20;
constexpr std::size_t kMaxDocParaChars = 512u << 10;

// A built-in heading style by name, in English or Chinese Word/WPS.
int docBuiltInHeading(std::u16string_view raw)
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

int docHeadingLevel(const std::vector<DocStyle>& styles, int istd)
{
    std::vector<int> visited;
    for (int id = istd, depth = 0; id > 0 && id < static_cast<int>(styles.size()); ++depth) {
        if (std::find(visited.begin(), visited.end(), id) != visited.end())
            return 0; // a cycle
        visited.push_back(id);
        const DocStyle& style = styles[static_cast<std::size_t>(id)];
        if (style.sti >= 1 && style.sti <= 9)
            return std::min(style.sti, 6);
        if (const int builtIn = docBuiltInHeading(style.name))
            return builtIn;
        if (style.basedOn <= 0 || depth >= kMaxDocStyleChain)
            return 0; // based on Normal or nothing, or a chain too long to trust
        id = style.basedOn;
    }
    return 0;
}

// The style table (STSH in the table stream): a header, then a counted
// array of length-prefixed style definitions. Only each style's
// built-in identifier, based-on index and name are read; anything out
// of bounds ends the table there.
std::vector<DocStyle> readDocStyles(const std::string& table, std::uint32_t fc, std::uint32_t lcb)
{
    std::vector<DocStyle> styles;
    if (lcb < 18 || std::uint64_t {fc} + lcb > table.size())
        return styles;
    const std::size_t end = std::size_t {fc} + lcb;
    const std::uint16_t cstd = u16At(table, fc);
    const std::uint16_t baseBytes = u16At(table, fc + 2);
    if (cstd > kMaxDocStyles || baseBytes < 4)
        return styles;
    std::size_t at = std::size_t {fc} + 18; // Stshif
    for (std::uint32_t i = 0; i < cstd && at + 2 <= end; ++i) {
        const std::uint16_t cbStd = u16At(table, at);
        at += 2;
        if (cbStd == 0) {
            styles.emplace_back(); // an empty slot keeps the numbering
            continue;
        }
        if (at + cbStd > end)
            break;
        DocStyle style;
        if (cbStd >= 4) {
            style.sti = u16At(table, at) & 0x0FFF;
            const int basedOn = u16At(table, at + 2) & 0x0FFF;
            style.basedOn = basedOn == 0x0FFF ? -1 : basedOn;
        }
        const std::size_t nameAt = at + baseBytes;
        if (baseBytes < cbStd && nameAt + 2 <= at + cbStd) {
            const std::uint16_t cch = u16At(table, nameAt);
            const std::size_t room = (at + cbStd - (nameAt + 2)) / 2;
            const std::size_t count = std::min<std::size_t>(cch, room);
            for (std::size_t k = 0; k < count; ++k) {
                const char16_t c = u16At(table, nameAt + 2 + 2 * k);
                if (c == 0)
                    break;
                style.name.push_back(c);
            }
        }
        styles.push_back(std::move(style));
        at += cbStd;
    }
    return styles;
}

struct ParaRun {
    std::uint32_t cpStart = 0;
    std::uint32_t cpEnd = 0;
    int istd = 0;
};

// Which style each run of paragraphs has, from PlcBtePapx (in the table
// stream) and the PAPX FKP pages it points into (in the WordDocument
// stream). Malformed pages are skipped, not fatal.
std::vector<ParaRun> readParaRuns(const std::string& table, std::uint32_t fc, std::uint32_t lcb,
    const std::string& word)
{
    std::vector<ParaRun> runs;
    if (lcb < 12 || std::uint64_t {fc} + lcb > table.size())
        return runs;
    const std::size_t pages = (lcb - 4) / 8; // n + 1 positions, n page numbers
    for (std::size_t i = 0; i < pages && runs.size() < kMaxParaRuns; ++i) {
        const std::uint32_t pn = u32At(table, std::size_t {fc} + 4 * (pages + 1) + 4 * i) & 0x3FFFFF;
        const std::uint64_t at = std::uint64_t {pn} * 512;
        if (at + 512 > word.size())
            continue;
        const char* fkp = word.data() + at;
        const auto byteAt = [&](std::size_t k) { return static_cast<unsigned char>(fkp[k]); };
        const std::size_t crun = byteAt(511);
        if (crun == 0 || (crun + 1) * 4 + crun * 13 > 511)
            continue;
        for (std::size_t j = 0; j < crun && runs.size() < kMaxParaRuns; ++j) {
            std::uint32_t cpStart, cpEnd;
            std::memcpy(&cpStart, fkp + 4 * j, 4);
            std::memcpy(&cpEnd, fkp + 4 * (j + 1), 4);
            const std::size_t papxAt = std::size_t {byteAt((crun + 1) * 4 + j * 13)} * 2;
            int istd = 0;
            if (papxAt > 0 && papxAt + 3 < 512) {
                // PapxInFkp: a length byte (0: the length is the next
                // byte), then the Papx, whose first word is the istd.
                const std::size_t grpprl = papxAt + (byteAt(papxAt) == 0 ? 2 : 1);
                if (grpprl + 2 <= 512) {
                    std::uint16_t value;
                    std::memcpy(&value, fkp + grpprl, 2);
                    istd = value & 0x0FFF;
                }
            }
            if (cpEnd > cpStart)
                runs.push_back({cpStart, cpEnd, istd});
        }
    }
    std::sort(runs.begin(), runs.end(), [](const ParaRun& a, const ParaRun& b) { return a.cpStart < b.cpStart; });
    return runs;
}

class DocStructChars {
public:
    DocStructChars(structproto::Builder& out, const std::vector<DocStyle>& styles, const std::vector<ParaRun>& runs)
        : m_out(out)
        , m_styles(styles)
        , m_runs(runs)
    {
    }

    void put(char16_t c, std::uint64_t cp)
    {
        switch (c) {
        case 0x13: // field begin
            if (m_fields.size() < kMaxFieldDepth) {
                m_fields.push_back(true);
                ++m_codeDepth;
            } else {
                ++m_overflow;
            }
            return;
        case 0x14: // field separator: the result follows
            if (m_overflow == 0 && !m_fields.empty() && m_fields.back()) {
                m_fields.back() = false;
                --m_codeDepth;
            }
            return;
        case 0x15: // field end
            if (m_overflow > 0) {
                --m_overflow;
            } else if (!m_fields.empty()) {
                if (m_fields.back())
                    --m_codeDepth;
                m_fields.pop_back();
            }
            return;
        default:
            break;
        }
        if (inCode())
            return;
        if (m_para.empty())
            m_paraCp = cp;
        switch (c) {
        case 0x0D: // paragraph end
            finishPara();
            break;
        case 0x0C: // page or section break
            finishPara();
            if (!m_notes)
                pageBreak();
            break;
        case 0x0B: // line break
            append(u' ');
            break;
        case 0x07: // end of a table cell, or of a row
            append(char16_t {0x07});
            break;
        case 0x09:
            append(u'\t');
            break;
        case 0x1E: // non-breaking hyphen
            append(u'-');
            break;
        case 0x1F: // optional hyphen
            break;
        case 0x01: // a picture: not decoded from the binary form, a placeholder in place
        case 0x08: // a drawn object, likewise
            // Aliased pieces can feed marks without bound; past the block
            // cap more placeholders show nothing.
            if (m_pictures < static_cast<int>(structproto::kMaxBlocks))
                ++m_pictures;
            break;
        case 0x02: // footnote mark
        case 0x03: // footnote separator
        case 0x04: // footnote continuation
        case 0x05: // comment mark
            break;
        default:
            append(c);
            break;
        }
    }

    // The body ends: what follows (footnotes, headers, footers) is notes.
    void storyBoundary()
    {
        finishPara();
        m_fields.clear();
        m_codeDepth = 0;
        m_overflow = 0;
        m_notes = true;
    }

    void finish()
    {
        finishPara();
        auto& blocks = m_out.document().blocks;
        while (!blocks.empty() && blocks.back().kind == structproto::Kind::PageBreak)
            blocks.pop_back();
        const bool anyBreak = m_startPage > 1
            || std::any_of(blocks.begin(), blocks.end(),
                [](const structproto::Block& b) { return b.kind == structproto::Kind::PageBreak; });
        if (anyBreak && !blocks.empty() && blocks.size() < structproto::kMaxBlocks) {
            // "Page N (paging as marked when the file was saved)", in Chinese.
            structproto::Block first;
            first.kind = structproto::Kind::PageBreak;
            first.text = "\xE7\xAC\xAC " + std::to_string(m_startPage)
                + " \xE9\xA1\xB5\xEF\xBC\x88\xE5\x88\x86\xE9\xA1\xB5\xE6\x8C\x89\xE6\x96\x87\xE4\xBB\xB6"
                  "\xE4\xBF\x9D\xE5\xAD\x98\xE6\x97\xB6\xE7\x9A\x84\xE6\xA0\x87\xE8\xAE\xB0\xEF\xBC\x89";
            blocks.insert(blocks.begin(), std::move(first));
        }
    }

private:
    bool inCode() const { return m_overflow > 0 || m_codeDepth > 0; }

    void append(char16_t c)
    {
        if (m_para.size() >= kMaxDocParaChars) {
            m_out.document().truncated = true;
            return;
        }
        m_para.push_back(c);
    }

    void pageBreak()
    {
        if (m_pendingBreak || (m_breaks > 0 && !m_textSinceBreak))
            return; // the same break twice
        ++m_page;
        if (m_breaks < static_cast<int>(structproto::kMaxBlocks))
            ++m_breaks;
        m_pendingBreak = true;
        m_textSinceBreak = false;
    }

    void emit(structproto::Kind kind, std::uint8_t level, const std::string& text)
    {
        if (m_pendingBreak) {
            m_pendingBreak = false;
            if (m_out.blocks() == 0) {
                m_startPage = m_page; // the first words are already on a later page
            } else {
                // "Page N", in Chinese.
                m_out.add(structproto::Kind::PageBreak, 0,
                    "\xE7\xAC\xAC " + std::to_string(m_page) + " \xE9\xA1\xB5");
            }
        }
        m_out.add(kind, level, text);
        m_textSinceBreak = true;
    }

    int istdAt(std::uint64_t cp) const
    {
        // The last run starting at or before cp, if it covers cp.
        std::size_t lo = 0;
        std::size_t hi = m_runs.size();
        while (lo < hi) {
            const std::size_t mid = lo + (hi - lo) / 2;
            if (m_runs[mid].cpStart <= cp)
                lo = mid + 1;
            else
                hi = mid;
        }
        if (lo == 0)
            return 0;
        const ParaRun& run = m_runs[lo - 1];
        return cp < run.cpEnd ? run.istd : 0;
    }

    void finishPara()
    {
        std::u16string whole = std::move(m_para);
        m_para.clear();
        std::size_t first = 0;
        std::size_t last = whole.size();
        while (first < last && (whole[first] == u' ' || whole[first] == u'\t'))
            ++first;
        while (last > first && (whole[last - 1] == u' ' || whole[last - 1] == u'\t'))
            --last;
        const std::u16string_view text = std::u16string_view(whole).substr(first, last - first);
        if (text.empty()) {
            flushPictures(); // a paragraph that is only a picture
            return;
        }
        if (text.find(char16_t {0x07}) != std::u16string_view::npos) {
            // A table row: cells apart by their marks, the row's own
            // trailing marks making empty cells that are dropped.
            std::vector<std::string> cells;
            std::size_t at = 0;
            while (true) {
                const std::size_t mark = text.find(char16_t {0x07}, at);
                std::u16string_view cell = text.substr(at, mark == std::u16string_view::npos ? mark : mark - at);
                while (!cell.empty() && (cell.front() == u' ' || cell.front() == u'\t'))
                    cell.remove_prefix(1);
                while (!cell.empty() && (cell.back() == u' ' || cell.back() == u'\t'))
                    cell.remove_suffix(1);
                cells.push_back(utf16ToUtf8(cell));
                if (mark == std::u16string_view::npos)
                    break;
                at = mark + 1;
            }
            while (cells.size() > 1 && cells.back().empty())
                cells.pop_back();
            const bool any = std::any_of(cells.begin(), cells.end(),
                [](const std::string& c) { return !c.empty(); });
            if (!any)
                return;
            std::string row;
            for (std::size_t k = 0; k < cells.size(); ++k) {
                if (k > 0)
                    row += '\t';
                row += cells[k];
            }
            emit(m_notes ? structproto::Kind::Note : structproto::Kind::TableRow, 0, row);
            flushPictures();
            return;
        }
        const std::string shown = utf16ToUtf8(text);
        if (m_notes) {
            emit(structproto::Kind::Note, 0, shown);
        } else if (const int heading = docHeadingLevel(m_styles, istdAt(m_paraCp))) {
            emit(structproto::Kind::Heading, static_cast<std::uint8_t>(heading), shown);
        } else {
            emit(structproto::Kind::Para, 0, shown);
        }
        flushPictures();
    }

    void flushPictures()
    {
        for (int i = 0; i < m_pictures; ++i) {
            if (m_pendingBreak) {
                m_pendingBreak = false;
                if (m_out.blocks() == 0) {
                    m_startPage = m_page;
                } else {
                    m_out.add(structproto::Kind::PageBreak, 0,
                        "\xE7\xAC\xAC " + std::to_string(m_page) + " \xE9\xA1\xB5");
                }
            }
            m_out.add(structproto::Kind::Image, 0, "", -1, structproto::ImageReason::Legacy);
            m_textSinceBreak = true;
        }
        m_pictures = 0;
    }

    static constexpr std::size_t kMaxFieldDepth = 64;

    structproto::Builder& m_out;
    const std::vector<DocStyle>& m_styles;
    const std::vector<ParaRun>& m_runs;
    std::u16string m_para;
    std::uint64_t m_paraCp = 0;
    bool m_notes = false;
    std::vector<bool> m_fields;
    std::size_t m_codeDepth = 0;
    std::size_t m_overflow = 0;
    std::uint32_t m_page = 1;
    std::uint32_t m_startPage = 1;
    int m_breaks = 0;
    bool m_pendingBreak = false;
    bool m_textSinceBreak = false;
    int m_pictures = 0; // picture/drawing marks in the paragraph being read
};

} // namespace

Status extractDocStruct(Cfb& cfb, structproto::Document& out)
{
    out = {};
    std::string word;
    if (!cfb.read(u"WordDocument", word, kMaxStream) || word.size() < 0x180)
        return Status::Broken;
    const std::uint16_t ident = u16At(word, 0);
    const std::uint16_t nFib = u16At(word, 2);
    if (ident == 0xA5DC || (ident == 0xA5EC && nFib < 0x00C1))
        return Status::Unsupported; // Word 6.0/95: its text is shown instead
    if (ident != 0xA5EC || word.size() < 0x200)
        return Status::Broken;
    const std::uint16_t flags = u16At(word, 0x0A);
    if (flags & 0x0100)
        return Status::Encrypted; // fEncrypted
    const std::uint16_t csw = u16At(word, 0x20);
    const std::size_t lwAt = 0x22 + std::size_t {csw} * 2;
    if (lwAt + 2 > word.size())
        return Status::Broken;
    const std::uint16_t cslw = u16At(word, lwAt);
    const std::size_t fcLcbAt = lwAt + 2 + std::size_t {cslw} * 4;
    if (fcLcbAt + 2 > word.size())
        return Status::Broken;
    const std::uint16_t fcLcbCount = u16At(word, fcLcbAt);
    if (csw != 14 || cslw < 22 || fcLcbCount <= 33)
        return Status::Unsupported;
    const std::size_t blob = fcLcbAt + 2;
    if (blob + 34 * 8 > word.size())
        return Status::Broken;
    const auto fcLcb = [&](std::size_t index, std::uint32_t& fc, std::uint32_t& lcb) {
        fc = u32At(word, blob + index * 8);
        lcb = u32At(word, blob + index * 8 + 4);
    };
    std::uint32_t fcClx = 0, lcbClx = 0, fcStshf = 0, lcbStshf = 0, fcPapx = 0, lcbPapx = 0;
    fcLcb(33, fcClx, lcbClx);
    fcLcb(1, fcStshf, lcbStshf); // the style table
    fcLcb(13, fcPapx, lcbPapx); // PlcBtePapx
    const std::uint32_t ccpText = u32At(word, lwAt + 2 + 3 * 4);

    const std::u16string_view primaryTable = (flags & 0x0200) ? u"1Table" : u"0Table";
    const std::u16string_view fallbackTable = (flags & 0x0200) ? u"0Table" : u"1Table";
    std::string table;
    if (!cfb.read(primaryTable, table, kMaxStream) && !cfb.read(fallbackTable, table, kMaxStream))
        return Status::Broken;
    if (std::uint64_t {fcClx} + lcbClx > table.size() || lcbClx == 0)
        return Status::Broken;

    // The Clx: property runs (skipped), then the piece table.
    std::size_t at = fcClx;
    const std::size_t end = std::size_t {fcClx} + lcbClx;
    std::size_t plcAt = 0;
    std::uint32_t plcBytes = 0;
    while (at < end) {
        const auto kind = static_cast<unsigned char>(table[at]);
        if (kind == 0x01) {
            at += 3 + u16At(table, at + 1);
        } else if (kind == 0x02) {
            plcBytes = u32At(table, at + 1);
            plcAt = at + 5;
            break;
        } else {
            return Status::Broken;
        }
    }
    if (plcAt == 0 || plcAt + plcBytes > end || plcBytes < 4 + 12)
        return Status::Broken;

    const std::vector<DocStyle> styles = readDocStyles(table, fcStshf, lcbStshf);
    const std::vector<ParaRun> runs = readParaRuns(table, fcPapx, lcbPapx, word);

    structproto::Builder made;
    DocStructChars text(made, styles, runs);
    bool boundaryDone = ccpText == 0;
    // Pieces may alias the same bytes, so what is fed needs its own cap:
    // twice the builder's text cap, which honest text reaches first --
    // only marks and blanks can run into this one.
    constexpr std::uint64_t kMaxFedChars = 32u << 20;
    std::uint64_t fed = 0;
    const std::size_t pieces = (plcBytes - 4) / 12;
    for (std::size_t i = 0; i < pieces && !made.full() && fed < kMaxFedChars; ++i) {
        const std::uint32_t cpStart = u32At(table, plcAt + 4 * i);
        const std::uint32_t cpEnd = u32At(table, plcAt + 4 * (i + 1));
        if (cpEnd <= cpStart)
            continue;
        const std::size_t pcd = plcAt + 4 * (pieces + 1) + 8 * i;
        const std::uint32_t fc = u32At(table, pcd + 2);
        const bool compressed = (fc & 0x40000000) != 0;
        const std::uint64_t offset = compressed ? (fc & 0x3FFFFFFF) / 2 : (fc & 0x3FFFFFFF);
        const std::uint64_t count = cpEnd - cpStart;
        const std::uint64_t bytes = compressed ? count : count * 2;
        if (offset >= word.size())
            continue;
        const std::uint64_t available = std::min<std::uint64_t>(bytes, word.size() - offset);
        const char* p = word.data() + offset;
        std::uint64_t cp = cpStart;
        const auto feed = [&](char16_t c) {
            if (!boundaryDone && cp >= ccpText) {
                text.storyBoundary();
                boundaryDone = true;
            }
            text.put(c, cp);
            ++cp;
            ++fed;
        };
        if (compressed) {
            for (std::uint64_t k = 0; k < available && !made.full() && fed < kMaxFedChars; ++k) {
                const auto b = static_cast<unsigned char>(p[k]);
                feed(b >= 0x80 && b < 0xA0 ? kCp1252High[b - 0x80] : static_cast<char16_t>(b));
            }
        } else {
            for (std::uint64_t k = 0; k + 1 < available && !made.full() && fed < kMaxFedChars; k += 2) {
                char16_t c;
                std::memcpy(&c, p + k, 2);
                feed(c);
            }
        }
    }
    if (fed >= kMaxFedChars)
        made.document().truncated = true;
    text.finish();
    out = made.take();
    return out.blocks.empty() ? Status::NoText : Status::Ok;
}

} // namespace ws::extract
