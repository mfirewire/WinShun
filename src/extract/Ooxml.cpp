// Office Open XML: Word (docx), Excel (xlsx) and PowerPoint (pptx), with
// their macro-enabled and template kinds, and WPS files saved in them.

#include "ExcelDate.h"
#include "Formats.h"
#include "Xml.h"
#include "Zip.h"

#include <algorithm>
#include <charconv>
#include <unordered_map>

namespace ws::extract {

namespace {

using doctext::PlaceKind;
using Token = XmlReader::Token;

// Text in a Word body beyond this many bytes, without a page break in it,
// is more than a page: the document was not laid out by Word (generated, or
// saved by another program), so its pages are not known.
constexpr std::size_t kOnePageBytes = 5000;
constexpr std::size_t kMaxRelationships = 100000;
constexpr std::size_t kMaxSharedStringBytes = 64u << 20;

struct Relationship {
    std::string id;
    std::string type;
    std::string target; // part path, resolved
    bool external = false; // TargetMode=External: outside the package
};

XmlReader::Fill fillFrom(Zip::Entry& entry)
{
    return [&entry](char* buffer, std::size_t capacity) { return entry.read(buffer, capacity); };
}

std::string relationshipsPathOf(std::string_view part)
{
    const std::size_t slash = part.rfind('/');
    const std::string_view folder = slash == std::string_view::npos ? std::string_view() : part.substr(0, slash + 1);
    const std::string_view file = slash == std::string_view::npos ? part : part.substr(slash + 1);
    std::string out(folder);
    out += "_rels/";
    out += file;
    out += ".rels";
    return out;
}

// "http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument"
// (or the Strict namespace) is of kind "officeDocument".
bool isKind(std::string_view type, std::string_view kind)
{
    return type.size() > kind.size() && type.ends_with(kind) && type[type.size() - kind.size() - 1] == '/';
}

// The relationships of a part ("" for the package's own), targets resolved.
// External ones are left out unless asked for (a linked picture is a
// placeholder, never fetched; nothing else may follow one).
std::vector<Relationship> readRelationships(Zip& zip, std::string_view part, bool keepExternal = false)
{
    std::vector<Relationship> out;
    const auto index = zip.find(relationshipsPathOf(part));
    if (!index)
        return out;
    const auto entry = zip.open(*index);
    if (!entry)
        return out;
    XmlReader xml(fillFrom(*entry));
    for (Token t = xml.next(); t != Token::Done && out.size() < kMaxRelationships; t = xml.next()) {
        if (t != Token::Start || xml.name() != "Relationship")
            continue;
        const bool external = xml.attribute("TargetMode") == "External";
        if (external && !keepExternal)
            continue;
        out.push_back({xml.attribute("Id"), xml.attribute("Type"),
            external ? xml.attribute("Target") : resolvePartPath(part, xml.attribute("Target")), external});
    }
    return out;
}

const Relationship* byId(const std::vector<Relationship>& rels, std::string_view id)
{
    for (const Relationship& r : rels) {
        if (r.id == id)
            return &r;
    }
    return nullptr;
}

// A picture a part references (a:blip r:embed, v:imagedata r:id), through
// its relationships to the media part, decoded in the sandbox. A linked
// (external) picture is never fetched; a macro or embedded-object part is
// never read as a picture; a missing part is a placeholder, not a failure
// of the document.
StructImageRef resolveOoxmlImage(Zip& zip, const std::vector<Relationship>& rels, std::string_view id,
    StructImages& images)
{
    using structproto::ImageReason;
    const Relationship* rel = id.empty() ? nullptr : byId(rels, id);
    if (!rel)
        return StructImages::placeholder(ImageReason::Failed);
    if (rel->external)
        return StructImages::placeholder(ImageReason::External);
    std::string target = rel->target;
    for (char& c : target) {
        if (c >= 'A' && c <= 'Z')
            c = static_cast<char>(c - 'A' + 'a');
    }
    if (isKind(rel->type, "vbaProject") || isKind(rel->type, "oleObject") || isKind(rel->type, "package")
        || target.find("vbaproject") != std::string::npos || target.find("/embeddings/") != std::string::npos
        || target.starts_with("embeddings/"))
        return StructImages::placeholder(ImageReason::Unsupported); // a macro/embedded part: not read
    if (!isKind(rel->type, "image") && !structImageHintDecoded(rel->target)
        && !structImageHintPlaceholder(rel->target))
        return StructImages::placeholder(ImageReason::Unsupported); // not a picture part
    if (const auto hit = images.cached(rel->target))
        return *hit;
    const auto entry = zip.find(rel->target);
    std::string bytes;
    if (!entry || !zip.readAll(*entry, bytes, kMaxEncodedImageBytes + 1))
        return StructImages::placeholder(ImageReason::Failed);
    return images.addKeyed(rel->target, bytes, rel->target);
}

// The alt words of a picture's properties element (wp:docPr, pic:cNvPr):
// descr, else title, else name.
std::string pictureAlt(XmlReader& xml)
{
    std::string alt = xml.attribute("descr");
    if (alt.empty())
        alt = xml.attribute("title");
    if (alt.empty())
        alt = xml.attribute("name");
    return alt;
}

// The local name of a part's first element: what kind of part it is.
std::string rootElementOf(Zip& zip, std::size_t index)
{
    const auto entry = zip.open(index);
    if (!entry)
        return {};
    XmlReader xml(fillFrom(*entry));
    for (Token t = xml.next(); t != Token::Done; t = xml.next()) {
        if (t == Token::Start)
            return std::string(xml.name());
    }
    return {};
}

template <typename F> bool readPart(Zip& zip, std::string_view part, F&& f)
{
    const auto index = zip.find(part);
    if (!index)
        return false;
    const auto entry = zip.open(*index);
    if (!entry)
        return false;
    XmlReader xml(fillFrom(*entry));
    f(xml);
    return true;
}

// Cell text on one line: line breaks in a cell (Alt+Enter) and tabs become spaces.
void putCell(Writer& out, std::string_view text)
{
    std::string flat(text);
    for (char& c : flat) {
        if (c == '\n' || c == '\r' || c == '\t')
            c = ' ';
    }
    out.putUtf8(flat);
}

// ---- Word and DrawingML text ---------------------------------------------------

// The text of WordprocessingML (Word) and DrawingML (slides, text boxes):
// paragraphs, the text of runs, tabs and breaks, tables row by row (cells
// apart by tabs). With `pages`, Word's page breaks advance the page: the
// ones it laid out when last saving (lastRenderedPageBreak) and the hard
// ones. A paragraph counts as on the page it starts on, so that it stays one
// line and a phrase across the break is still found.
class FlowText {
public:
    FlowText(Writer& out, bool pages)
        : m_out(out)
        , m_pages(pages)
        , m_bytesAtBreak(out.bytes())
    {
    }

    void read(XmlReader& xml)
    {
        std::vector<std::string> stack; // local names of the open elements
        int inText = 0; // inside <t>: run text (w:t, a:t, m:t)
        int skip = 0; // inside an element left out with all it holds
        int tables = 0;
        for (Token t = xml.next(); t != Token::Done && !m_out.full(); t = xml.next()) {
            if (t == Token::Start) {
                const std::string_view name = xml.name();
                const std::string parent = stack.empty() ? std::string() : stack.back();
                stack.emplace_back(name);
                if (skip > 0 || name == "Fallback") { // mc:Fallback repeats mc:Choice for older readers
                    ++skip;
                } else if (name == "t") {
                    ++inText;
                } else if (name == "tbl") {
                    ++tables;
                } else if ((name == "tab" || name == "ptab") && parent == "r") {
                    m_out.tab(); // a tab in the text; <w:tab> elsewhere is a tab stop
                } else if (name == "br") {
                    if (m_pages && xml.attribute("type") == "page")
                        pageBreak();
                    else
                        m_out.put(char32_t {' '}); // a line break within the paragraph
                } else if (name == "cr") {
                    m_out.put(char32_t {' '});
                } else if (name == "lastRenderedPageBreak") {
                    if (m_pages)
                        pageBreak();
                } else if (name == "noBreakHyphen") {
                    m_out.put(char32_t {'-'});
                }
            } else if (t == Token::End) {
                const std::string_view name = xml.name();
                if (!stack.empty())
                    stack.pop_back();
                if (skip > 0) {
                    --skip;
                } else if (name == "t") {
                    inText = std::max(0, inText - 1);
                } else if (name == "p") {
                    if (tables > 0) {
                        m_out.space();
                    } else {
                        m_out.newline();
                        lineEnded();
                    }
                } else if (name == "tc") {
                    m_out.tab();
                } else if (name == "tr") {
                    m_out.newline();
                    lineEnded();
                } else if (name == "tbl") {
                    tables = std::max(0, tables - 1);
                    m_out.newline();
                    lineEnded();
                }
            } else if (inText > 0 && skip == 0) {
                m_out.putUtf8(xml.text());
            }
        }
    }

    bool sawPageBreak() const noexcept { return m_breaks > 0; }

private:
    void pageBreak()
    {
        if (m_out.bytes() == m_bytesAtBreak)
            return; // nothing since the last one: the same break twice (hard, then as laid out)
        m_bytesAtBreak = m_out.bytes();
        ++m_page;
        ++m_breaks;
        if (m_out.lineEmpty())
            m_out.place(PlaceKind::Page, m_page);
        else
            m_pendingPage = true;
    }

    void lineEnded()
    {
        if (m_pendingPage) {
            m_pendingPage = false;
            m_out.place(PlaceKind::Page, m_page);
        }
    }

    Writer& m_out;
    bool m_pages;
    std::uint32_t m_page = 1;
    int m_breaks = 0;
    std::size_t m_bytesAtBreak;
    bool m_pendingPage = false;
};

Status readWord(Zip& zip, const std::string& main, Writer& out, doctext::DocText& doc)
{
    const std::size_t placesBefore = doc.places.size();
    const std::size_t bytesBefore = out.bytes();
    out.place(PlaceKind::Page, 1);
    FlowText body(out, true);
    if (!readPart(zip, main, [&](XmlReader& xml) { body.read(xml); }))
        return Status::Broken;
    out.newline();
    if (!body.sawPageBreak() && out.bytes() - bytesBefore > kOnePageBytes) {
        doc.places.erase(std::remove_if(doc.places.begin() + static_cast<std::ptrdiff_t>(placesBefore),
                             doc.places.end(), [](const doctext::Place& p) { return p.kind == PlaceKind::Page; }),
            doc.places.end());
    }

    // Then what is outside the body: notes, comments, headers and footers.
    out.place(PlaceKind::None, 0);
    const std::vector<Relationship> rels = readRelationships(zip, main);
    for (const std::string_view kind : {"footnotes", "endnotes", "comments", "header", "footer"}) {
        for (const Relationship& r : rels) {
            if (!isKind(r.type, kind) || out.full())
                continue;
            FlowText part(out, false);
            readPart(zip, r.target, [&](XmlReader& xml) { part.read(xml); });
            out.newline();
        }
    }
    return Status::Ok;
}

// ---- Word structure ------------------------------------------------------------
//
// The structured preview of a Word document (docx and its kin, WPS files
// saved in them): headings, paragraphs, list items and table rows as
// blocks (StructProtocol.h), page breaks where the file marks them (the
// breaks Word laid out when last saving, hard breaks, pageBreakBefore and
// section breaks; the first label says the paging is as saved), then
// footnotes, endnotes, comments, headers and footers set after the body,
// each labelled. No fonts or layout: structure only.

struct WordStyle {
    std::string name;
    std::string basedOn;
    int outline = -1; // w:outlineLvl in its pPr: 0..8 a heading, 9 body text
    int ilvl = -1; // w:numPr/w:ilvl in its pPr
    bool hasNum = false;
};

using WordStyles = std::unordered_map<std::string, WordStyle>;

constexpr std::size_t kMaxWordStyles = 65536;
constexpr int kMaxStyleChain = 32; // basedOn hops followed; a cycle or a longer chain is no heading
constexpr std::size_t kMaxParaBytes = 1u << 20; // accumulated before the block cap cuts it, and says so

int parseSigned(std::string_view s)
{
    int v = -1;
    const auto res = std::from_chars(s.data(), s.data() + s.size(), v);
    return res.ec == std::errc {} && res.ptr == s.data() + s.size() ? v : -1;
}

// An on/off property (w:pageBreakBefore): present without a value is on.
bool onOff(XmlReader& xml)
{
    const std::string val = xml.attribute("val");
    return val.empty() || !(val == "0" || val == "false" || val == "off");
}

// A built-in heading style by id or name, in English or Chinese Word/WPS:
// "Heading1", "heading 1", the Chinese heading names, and Title. 0: none.
int builtInHeading(std::string_view raw)
{
    std::string name;
    for (const char c : raw) {
        if (c != ' ' && c != '\t')
            name += c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
    }
    const std::string_view title = "\xE6\xA0\x87\xE9\xA2\x98"; // the Chinese word for a title
    if (name == "title" || name == title)
        return 1;
    for (const std::string_view head : {std::string_view("heading"), title}) {
        if (name.size() == head.size() + 1 && name.starts_with(head) && name.back() >= '1' && name.back() <= '9')
            return std::min(name.back() - '0', 6);
    }
    return 0;
}

// The paragraph styles of styles.xml, by styleId.
WordStyles readWordStyles(Zip& zip, std::string_view part)
{
    WordStyles styles;
    readPart(zip, part, [&](XmlReader& xml) {
        std::vector<std::string> stack;
        std::string id;
        WordStyle current;
        bool inStyle = false;
        for (Token t = xml.next(); t != Token::Done; t = xml.next()) {
            if (t == Token::Start) {
                const std::string_view name = xml.name();
                const std::string parent = stack.empty() ? std::string() : stack.back();
                stack.emplace_back(name);
                if (name == "style" && parent == "styles") {
                    const std::string type = xml.attribute("type");
                    inStyle = type.empty() || type == "paragraph";
                    id = xml.attribute("styleId");
                    current = {};
                } else if (inStyle && parent == "style" && name == "name") {
                    current.name = xml.attribute("val");
                } else if (inStyle && parent == "style" && name == "basedOn") {
                    current.basedOn = xml.attribute("val");
                } else if (inStyle && parent == "pPr" && name == "outlineLvl") {
                    current.outline = parseSigned(xml.attribute("val"));
                } else if (inStyle && parent == "pPr" && name == "numPr") {
                    current.hasNum = true;
                } else if (inStyle && parent == "numPr" && name == "ilvl") {
                    current.ilvl = parseSigned(xml.attribute("val"));
                }
            } else if (t == Token::End) {
                const std::string_view name = xml.name();
                if (!stack.empty())
                    stack.pop_back();
                if (name == "style" && inStyle) {
                    if (!id.empty() && styles.size() < kMaxWordStyles)
                        styles.emplace(id, std::move(current)); // the first of an id wins
                    inStyle = false;
                    id.clear();
                    current = {};
                }
            }
        }
    });
    return styles;
}

// The heading level of a paragraph: its own outlineLvl first (9 is body
// text, whatever its style says), then its style and the styles it is
// based on. A basedOn cycle or a chain past kMaxStyleChain hops, met
// before any heading is found, is no heading.
int wordHeadingLevel(const WordStyles& styles, const std::string& styleId, int directOutline)
{
    if (directOutline >= 0 && directOutline <= 8)
        return std::min(directOutline + 1, 6);
    if (directOutline == 9)
        return 0;
    std::string id = styleId;
    std::vector<std::string> visited;
    for (int depth = 0; !id.empty(); ++depth) {
        if (std::find(visited.begin(), visited.end(), id) != visited.end())
            return 0; // a cycle
        visited.push_back(id);
        const auto it = styles.find(id);
        if (it == styles.end())
            return builtInHeading(id); // no styles.xml, or a style it does not hold
        const WordStyle& style = it->second;
        if (style.outline >= 0 && style.outline <= 8)
            return std::min(style.outline + 1, 6);
        if (style.outline == 9)
            return 0;
        if (const int builtIn = std::max(builtInHeading(style.name), builtInHeading(id)))
            return builtIn;
        if (style.basedOn.empty() || depth >= kMaxStyleChain)
            return 0; // no parent, or a chain too long to trust
        id = style.basedOn;
    }
    return 0;
}

// The list nesting of a paragraph (1..), from its own numPr or its
// style's; 0: not a list item. The chain is walked as for a heading.
int wordListLevel(const WordStyles& styles, const std::string& styleId, bool directNum, int directIlvl)
{
    if (directNum)
        return directIlvl >= 0 ? directIlvl + 1 : 1;
    std::string id = styleId;
    std::vector<std::string> visited;
    for (int depth = 0; !id.empty(); ++depth) {
        if (std::find(visited.begin(), visited.end(), id) != visited.end())
            return 0;
        visited.push_back(id);
        const auto it = styles.find(id);
        if (it == styles.end())
            return 0;
        if (it->second.hasNum)
            return it->second.ilvl >= 0 ? it->second.ilvl + 1 : 1;
        if (it->second.basedOn.empty() || depth >= kMaxStyleChain)
            return 0;
        id = it->second.basedOn;
    }
    return 0;
}

std::string trimmed(std::string_view text)
{
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t' || text.front() == '\r' || text.front() == '\n'))
        text.remove_prefix(1);
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r' || text.back() == '\n'))
        text.remove_suffix(1);
    return std::string(text);
}

// One Word part (the body, or a notes/header/footer part) as blocks.
// Paragraphs inside a table cell join the cell; a nested paragraph (a
// text box) is its own block. In a notes part every block is a Note, the
// first of a footnote/endnote/comment carrying its number or author.
class WordStruct {
public:
    WordStruct(structproto::Builder& out, const WordStyles& styles, bool notes, Zip& zip,
        const std::vector<Relationship>& rels, StructImages& images)
        : m_out(out)
        , m_styles(styles)
        , m_notes(notes)
        , m_zip(zip)
        , m_rels(rels)
        , m_images(images)
    {
    }

    void read(XmlReader& xml)
    {
        for (Token t = xml.next(); t != Token::Done && !m_out.full(); t = xml.next()) {
            if (t == Token::Start)
                start(xml);
            else if (t == Token::End)
                end(xml.name());
            else if (m_inText > 0 && m_skip == 0 && !m_paras.empty())
                append(m_paras.back().text, xml.text());
        }
    }

    // After the body: a page break with nothing after it is dropped, and
    // the first page is labelled (saying the paging is as saved) when
    // the file marks any page at all. A document with no page mark gets
    // no page labels: its pages are not known.
    void finishBody()
    {
        auto& blocks = m_out.document().blocks;
        while (!blocks.empty() && blocks.back().kind == structproto::Kind::PageBreak)
            blocks.pop_back();
        const bool anyBreak = m_startPage > 1
            || std::any_of(blocks.begin(), blocks.end(),
                [](const structproto::Block& b) { return b.kind == structproto::Kind::PageBreak; });
        if (anyBreak && !blocks.empty() && blocks.size() < structproto::kMaxBlocks) {
            // "Page N (paging as marked when the file was saved)", in Chinese.
            const std::string label = "\xE7\xAC\xAC " + std::to_string(m_startPage)
                + " \xE9\xA1\xB5\xEF\xBC\x88\xE5\x88\x86\xE9\xA1\xB5\xE6\x8C\x89\xE6\x96\x87\xE4\xBB\xB6"
                  "\xE4\xBF\x9D\xE5\xAD\x98\xE6\x97\xB6\xE7\x9A\x84\xE6\xA0\x87\xE8\xAE\xB0\xEF\xBC\x89";
            structproto::Block first;
            first.kind = structproto::Kind::PageBreak;
            first.text = label;
            blocks.insert(blocks.begin(), std::move(first));
        }
    }

private:
    struct PendingImage {
        StructImageRef ref;
        std::string alt;
    };
    struct Para {
        std::string text;
        std::vector<PendingImage> images; // in place after the paragraph's block
        std::string alt; // of the picture being read (wp:docPr/pic:cNvPr)
        std::string styleId;
        int outline = -1;
        int ilvl = -1;
        bool hasNum = false;
        bool pageBreakBefore = false;
        bool sectionBreak = false; // its pPr ends a section on a new page
        bool breakAfter = false; // a page break inside it: it counts on the page it starts
        bool inCell = false;
    };
    struct Table {
        std::vector<std::string> cells;
        std::size_t rowBytes = 0; // of cells, tab included; capped before collecting
        std::string cell;
        std::vector<PendingImage> images; // a row's pictures, after its block
        bool inRow = false;
        bool inCell = false;
    };
    static constexpr std::size_t kMaxCells = 16384; // of one table row, as in Odf.cpp

    void append(std::string& into, std::string_view text)
    {
        if (into.size() >= kMaxParaBytes) {
            m_out.document().truncated = true;
            return;
        }
        into.append(text.substr(0, kMaxParaBytes - into.size()));
        if (text.size() > kMaxParaBytes)
            m_out.document().truncated = true;
    }

    void pageBreak()
    {
        if (m_notes || m_pendingBreak || (m_breaks > 0 && !m_textSinceBreak))
            return; // the same break twice (hard, then as laid out), or one already waiting
        ++m_page;
        ++m_breaks;
        m_pendingBreak = true;
        m_textSinceBreak = false;
    }

    // A break inside a paragraph waits until the paragraph is out.
    void breakHere()
    {
        if (!m_paras.empty() && !m_paras.back().inCell)
            m_paras.back().breakAfter = true;
        else
            pageBreak();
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
        std::string shown = text;
        if (m_notes && !m_prefix.empty()) {
            shown = m_prefix + shown;
            m_prefix.clear();
        }
        m_out.add(kind, level, shown);
        m_textSinceBreak = true;
    }

    void emitImage(const PendingImage& image)
    {
        if (m_pendingBreak) {
            m_pendingBreak = false;
            if (m_out.blocks() == 0) {
                m_startPage = m_page;
            } else {
                m_out.add(structproto::Kind::PageBreak, 0,
                    "\xE7\xAC\xAC " + std::to_string(m_page) + " \xE9\xA1\xB5");
            }
        }
        std::string shown = image.alt;
        if (m_notes && !m_prefix.empty()) {
            shown = m_prefix + shown;
            m_prefix.clear();
        }
        m_out.add(structproto::Kind::Image, 0, shown, image.ref.index, image.ref.reason);
        m_textSinceBreak = true;
    }

    // A picture met in the XML: queued in its paragraph (shown after the
    // paragraph's words, in place), else shown where it stands.
    void picture(StructImageRef ref, std::string alt)
    {
        if (m_paras.empty()) {
            emitImage({ref, std::move(alt)});
            return;
        }
        // Queued pictures are pending blocks: count and alt bytes share
        // the builder's totals, across paragraph and table queues alike,
        // or a sea of large alt words gathers unbounded before emit.
        if (m_out.blocks() + m_pendingImages >= structproto::kMaxBlocks
            || m_out.textBytes() + m_pendingAltBytes + alt.size() > structproto::kMaxTextBytes) {
            m_out.document().truncated = true;
            return;
        }
        ++m_pendingImages;
        m_pendingAltBytes += alt.size();
        m_paras.back().images.push_back({ref, std::move(alt)});
    }

    // A queued picture leaves the pending pile as it is emitted.
    void unpend(const PendingImage& image)
    {
        --m_pendingImages;
        m_pendingAltBytes -= image.alt.size();
    }

    void start(XmlReader& xml)
    {
        const std::string_view name = xml.name();
        const std::string parent = m_stack.empty() ? std::string() : m_stack.back();
        const std::string grandparent = m_stack.size() >= 2 ? m_stack[m_stack.size() - 2] : std::string();
        m_stack.emplace_back(name);
        if (m_skip > 0 || name == "Fallback" || name == "del" || name == "moveFrom" || name == "rPh") {
            ++m_skip; // mc:Fallback repeats mc:Choice; deleted and phonetic text is not the document's
            return;
        }
        if ((name == "footnote" || name == "endnote") && m_notes) {
            const std::string type = xml.attribute("type");
            if (type == "separator" || type == "continuationSeparator" || type == "continuationNotice") {
                ++m_skip; // the rule above the notes, not a note
                return;
            }
            m_prefix = "[" + std::to_string(++m_noteNumber) + "] ";
        } else if (name == "comment" && m_notes) {
            const std::string author = xml.attribute("author");
            // "Author: ", with the fullwidth colon, when the comment names one.
            m_prefix = author.empty() ? std::string() : author + "\xEF\xBC\x9A";
        } else if (name == "t") {
            ++m_inText;
        } else if (name == "p") {
            Para para;
            para.inCell = !m_tables.empty() && m_tables.back().inCell;
            m_paras.push_back(std::move(para));
        } else if (name == "tbl") {
            m_tables.push_back({});
        } else if (name == "tr" && !m_tables.empty()) {
            m_tables.back().inRow = true;
            m_tables.back().cells.clear();
            m_tables.back().rowBytes = 0;
        } else if (name == "tc" && !m_tables.empty()) {
            m_tables.back().inCell = true;
            m_tables.back().cell.clear();
        } else if (!m_paras.empty() && parent == "pPr" && name == "pStyle") {
            m_paras.back().styleId = xml.attribute("val");
        } else if (!m_paras.empty() && parent == "pPr" && name == "outlineLvl") {
            m_paras.back().outline = parseSigned(xml.attribute("val"));
        } else if (!m_paras.empty() && parent == "pPr" && name == "numPr") {
            m_paras.back().hasNum = true;
        } else if (!m_paras.empty() && parent == "numPr" && grandparent == "pPr" && name == "ilvl") {
            m_paras.back().ilvl = parseSigned(xml.attribute("val"));
        } else if (!m_paras.empty() && parent == "pPr" && name == "pageBreakBefore") {
            m_paras.back().pageBreakBefore = onOff(xml);
        } else if (!m_paras.empty() && parent == "pPr" && name == "sectPr") {
            m_paras.back().sectionBreak = true; // a section ends here; its type may say otherwise
        } else if (!m_paras.empty() && parent == "sectPr" && grandparent == "pPr" && name == "type") {
            const std::string val = xml.attribute("val");
            m_paras.back().sectionBreak = val.empty() || val == "nextPage" || val == "oddPage" || val == "evenPage";
        } else if (name == "docPr" || name == "cNvPr") {
            if (!m_paras.empty())
                m_paras.back().alt = pictureAlt(xml);
        } else if (name == "blip") {
            const std::string embed = xml.prefixedAttribute("embed");
            const std::string link = xml.prefixedAttribute("link");
            const std::string alt = m_paras.empty() ? std::string() : m_paras.back().alt;
            if (!embed.empty())
                picture(resolveOoxmlImage(m_zip, m_rels, embed, m_images), alt);
            else if (!link.empty())
                picture(StructImages::placeholder(structproto::ImageReason::External), alt);
            else
                picture(StructImages::placeholder(structproto::ImageReason::Failed), alt);
            if (!m_paras.empty())
                m_paras.back().alt.clear();
        } else if (name == "imagedata") { // a VML picture (headers, watermarks)
            const std::string id = xml.prefixedAttribute("id");
            std::string alt = xml.attribute("title");
            if (alt.empty() && !m_paras.empty())
                alt = m_paras.back().alt;
            picture(id.empty() ? StructImages::placeholder(structproto::ImageReason::Failed)
                               : resolveOoxmlImage(m_zip, m_rels, id, m_images),
                alt);
        } else if ((name == "tab" || name == "ptab") && parent == "r" && !m_paras.empty()) {
            append(m_paras.back().text, "\t"); // a tab in the text; <w:tab> elsewhere is a tab stop
        } else if (name == "br") {
            if (xml.attribute("type") == "page")
                breakHere();
            else if (!m_paras.empty())
                append(m_paras.back().text, " "); // a line break within the paragraph
        } else if (name == "cr") {
            if (!m_paras.empty())
                append(m_paras.back().text, " ");
        } else if (name == "lastRenderedPageBreak") {
            breakHere();
        } else if (name == "noBreakHyphen" && !m_paras.empty()) {
            append(m_paras.back().text, "-");
        }
    }

    void end(std::string_view name)
    {
        if (!m_stack.empty())
            m_stack.pop_back();
        if (m_skip > 0) {
            --m_skip;
            return;
        }
        if (name == "t") {
            m_inText = std::max(0, m_inText - 1);
        } else if (name == "p" && !m_paras.empty()) {
            Para para = std::move(m_paras.back());
            m_paras.pop_back();
            const std::string text = trimmed(para.text);
            if (para.inCell) {
                if (!m_tables.empty() && m_tables.back().inCell) {
                    if (!text.empty()) {
                        if (!m_tables.back().cell.empty())
                            append(m_tables.back().cell, " ");
                        append(m_tables.back().cell, text);
                    }
                    for (PendingImage& image : para.images)
                        m_tables.back().images.push_back(std::move(image)); // still pending, now the row's
                }
                return;
            }
            if (para.pageBreakBefore)
                pageBreak();
            if (!text.empty()) {
                if (m_notes) {
                    emit(structproto::Kind::Note, 0, text);
                } else if (const int heading = wordHeadingLevel(m_styles, para.styleId, para.outline)) {
                    emit(structproto::Kind::Heading, static_cast<std::uint8_t>(heading), text);
                } else if (const int list = wordListLevel(m_styles, para.styleId, para.hasNum, para.ilvl)) {
                    emit(structproto::Kind::ListItem,
                        static_cast<std::uint8_t>(std::min(list, static_cast<int>(structproto::kMaxLevel))), text);
                } else {
                    emit(structproto::Kind::Para, 0, text);
                }
            }
            for (const PendingImage& image : para.images) {
                unpend(image);
                emitImage(image);
            }
            if (para.breakAfter || para.sectionBreak)
                pageBreak();
        } else if (name == "tc" && !m_tables.empty()) {
            // Count and bytes both: a sea of empty cells is bounded by
            // the count, a few huge ones by the bytes.
            const std::string cellText = trimmed(m_tables.back().cell);
            if (m_tables.back().cells.size() >= kMaxCells
                || m_tables.back().rowBytes + cellText.size() + 1 > structproto::kMaxTextBytes)
                m_out.document().truncated = true;
            else {
                m_tables.back().rowBytes += cellText.size() + 1;
                m_tables.back().cells.push_back(cellText);
            }
            m_tables.back().cell.clear();
            m_tables.back().inCell = false;
        } else if (name == "tr" && !m_tables.empty() && m_tables.back().inRow) {
            const std::vector<std::string> cells = std::move(m_tables.back().cells);
            const std::size_t rowBytes = m_tables.back().rowBytes;
            m_tables.back().cells.clear();
            m_tables.back().rowBytes = 0;
            m_tables.back().inRow = false;
            const bool any = std::any_of(cells.begin(), cells.end(),
                [](const std::string& c) { return !c.empty(); });
            if (any) {
                std::string row;
                row.reserve(rowBytes);
                for (std::size_t i = 0; i < cells.size(); ++i) {
                    if (i > 0)
                        row += '\t';
                    row += cells[i];
                }
                emit(structproto::Kind::TableRow, 0, row);
            }
            for (const PendingImage& image : m_tables.back().images) {
                unpend(image);
                emitImage(image);
            }
            m_tables.back().images.clear();
        } else if (name == "tbl" && !m_tables.empty()) {
            m_tables.pop_back();
        }
    }

    structproto::Builder& m_out;
    const WordStyles& m_styles;
    bool m_notes;
    Zip& m_zip;
    const std::vector<Relationship>& m_rels;
    StructImages& m_images;
    std::vector<std::string> m_stack;
    std::vector<Para> m_paras;
    std::vector<Table> m_tables;
    int m_skip = 0;
    int m_inText = 0;
    std::string m_prefix; // a note's number or author, for its first block
    int m_noteNumber = 0;
    std::uint32_t m_page = 1;
    std::uint32_t m_startPage = 1;
    int m_breaks = 0;
    bool m_pendingBreak = false;
    bool m_textSinceBreak = false;
    std::size_t m_pendingImages = 0; // queued in paragraphs/tables, not yet emitted
    std::size_t m_pendingAltBytes = 0;
};

// ---- PowerPoint ----------------------------------------------------------------

Status readPresentation(Zip& zip, const std::string& main, Writer& out)
{
    const std::vector<Relationship> rels = readRelationships(zip, main);
    std::vector<std::string> slides; // in show order
    if (!readPart(zip, main, [&](XmlReader& xml) {
            for (Token t = xml.next(); t != Token::Done; t = xml.next()) {
                if (t == Token::Start && xml.name() == "sldId") {
                    if (const Relationship* r = byId(rels, xml.prefixedAttribute("id")))
                        slides.push_back(r->target);
                }
            }
        }))
        return Status::Broken;
    std::uint32_t number = 0;
    for (const std::string& slide : slides) {
        if (out.full())
            break;
        out.place(PlaceKind::Slide, ++number);
        FlowText text(out, false);
        readPart(zip, slide, [&](XmlReader& xml) { text.read(xml); });
        out.newline();
        for (const Relationship& r : readRelationships(zip, slide)) { // the speaker's notes
            if (isKind(r.type, "notesSlide")) {
                FlowText notes(out, false);
                readPart(zip, r.target, [&](XmlReader& xml) { notes.read(xml); });
                out.newline();
            }
        }
    }
    return Status::Ok;
}


// ---- Presentation structure ----------------------------------------------------
//
// A presentation's slides as cards: a Slide block naming the slide, its
// title as a heading, its body as list items at their levels, other
// shapes' paragraphs as paragraphs, tables row by row, and the speaker's
// notes after the slide, labelled. Placeholder kinds come from p:ph;
// date, footer and slide-number placeholders are the master's furniture,
// not the slide's words, and are left out. Shape geometry is not read:
// within a slide, titles come first, then the rest in document order.

class SlideStruct {
public:
    SlideStruct(structproto::Builder& out, Zip& zip, const std::vector<Relationship>& rels, StructImages& images)
        : m_out(out)
        , m_zip(zip)
        , m_rels(rels)
        , m_images(images)
    {
    }

    // One slide (or its notes): title blocks and the rest apart, so the
    // title heads the card wherever its shape sits in the XML.
    void read(XmlReader& xml, bool notes)
    {
        m_notes = notes;
        std::vector<std::string> stack;
        std::vector<std::string> shapes; // placeholder kind of each open shape, "" for none
        int inText = 0;
        int skip = 0;
        int tables = 0;
        bool inPara = false;
        int paraLevel = 0;
        std::string para;
        std::vector<std::string> cells;
        std::size_t rowBytes = 0;
        std::string cell;
        bool inRow = false;
        bool inCell = false;
        std::string alt; // of the picture being read (pic:cNvPr/wp:docPr)
        const auto placeholder = [&]() -> std::string {
            for (auto it = shapes.rbegin(); it != shapes.rend(); ++it) {
                if (!it->empty())
                    return *it;
            }
            return {};
        };
        const auto appendPara = [&](std::string_view text) {
            if (para.size() >= kMaxParaBytes) {
                m_out.document().truncated = true;
                return;
            }
            para.append(text.substr(0, kMaxParaBytes - para.size()));
        };
        for (Token t = xml.next(); t != Token::Done && !m_out.full(); t = xml.next()) {
            if (t == Token::Start) {
                const std::string_view name = xml.name();
                const std::string parent = stack.empty() ? std::string() : stack.back();
                stack.emplace_back(name);
                if (skip > 0 || name == "Fallback") {
                    ++skip;
                } else if (name == "sp" || name == "pic" || name == "graphicFrame" || name == "cxnSp") {
                    shapes.emplace_back();
                } else if (name == "ph" && !shapes.empty()) {
                    // No type is a body placeholder (the default).
                    const std::string type = xml.attribute("type");
                    shapes.back() = type.empty() ? "body" : type;
                } else if (name == "tbl") {
                    ++tables;
                } else if (name == "tr" && tables > 0) {
                    inRow = true;
                    cells.clear();
                    rowBytes = 0;
                } else if (name == "tc" && tables > 0) {
                    inCell = true;
                    cell.clear();
                } else if (name == "p" && parent == "txBody") {
                    inPara = true;
                    paraLevel = 0;
                    para.clear();
                } else if (name == "pPr" && inPara) {
                    const int lvl = parseSigned(xml.attribute("lvl"));
                    paraLevel = lvl >= 0 ? lvl : 0;
                } else if (name == "t" && inPara) {
                    ++inText;
                } else if (name == "br" && inPara) {
                    appendPara(" ");
                } else if (name == "docPr" || name == "cNvPr") {
                    alt = pictureAlt(xml);
                } else if (name == "blip") {
                    const std::string embed = xml.prefixedAttribute("embed");
                    const std::string link = xml.prefixedAttribute("link");
                    const StructImageRef ref = !embed.empty()
                        ? resolveOoxmlImage(m_zip, m_rels, embed, m_images)
                        : StructImages::placeholder(link.empty() ? structproto::ImageReason::Failed
                                                                 : structproto::ImageReason::External);
                    structproto::Block block;
                    block.kind = structproto::Kind::Image;
                    block.imageIndex = ref.index;
                    block.imageReason = ref.reason;
                    block.text = alt;
                    alt.clear();
                    collect(m_rest, std::move(block));
                } else if (name == "imagedata") {
                    const std::string id = xml.prefixedAttribute("id");
                    const StructImageRef ref = id.empty()
                        ? StructImages::placeholder(structproto::ImageReason::Failed)
                        : resolveOoxmlImage(m_zip, m_rels, id, m_images);
                    structproto::Block block;
                    block.kind = structproto::Kind::Image;
                    block.imageIndex = ref.index;
                    block.imageReason = ref.reason;
                    block.text = xml.attribute("title");
                    collect(m_rest, std::move(block));
                }
            } else if (t == Token::End) {
                const std::string_view name = xml.name();
                if (!stack.empty())
                    stack.pop_back();
                if (skip > 0) {
                    --skip;
                    if (name == "sp" || name == "pic" || name == "graphicFrame" || name == "cxnSp") {
                        if (!shapes.empty())
                            shapes.pop_back();
                    }
                } else if (name == "t") {
                    inText = std::max(0, inText - 1);
                } else if (name == "p" && inPara) {
                    inPara = false;
                    const std::string text = trimmed(para);
                    para.clear();
                    if (inCell) {
                        if (!text.empty()) {
                            if (!cell.empty())
                                cell += ' ';
                            cell += text;
                        }
                    } else if (!text.empty()) {
                        const std::string kind = placeholder();
                        if (kind == "dt" || kind == "ftr" || kind == "sldNum" || kind == "sldImg") {
                            // The master's furniture, not the slide's words.
                        } else if (m_notes) {
                            collect(m_rest, {structproto::Kind::Note, 0, -1, text});
                        } else if (kind == "title" || kind == "ctrTitle") {
                            collect(m_titles, {structproto::Kind::Heading, 1, -1, text});
                        } else if (kind == "subTitle") {
                            collect(m_titles, {structproto::Kind::Heading, 2, -1, text});
                        } else if (kind == "body") {
                            collect(m_rest, {structproto::Kind::ListItem,
                                static_cast<std::uint8_t>(std::clamp(paraLevel + 1, 1,
                                    static_cast<int>(structproto::kMaxLevel))),
                                -1, text});
                        } else {
                            collect(m_rest, {structproto::Kind::Para, 0, -1, text});
                        }
                    }
                } else if (name == "tc" && tables > 0) {
                    const std::string cellText = trimmed(cell);
                    if (cells.size() >= 16384
                        || rowBytes + cellText.size() + 1 > structproto::kMaxTextBytes)
                        m_out.document().truncated = true;
                    else {
                        rowBytes += cellText.size() + 1;
                        cells.push_back(cellText);
                    }
                    cell.clear();
                    inCell = false;
                } else if (name == "tr" && tables > 0 && inRow) {
                    inRow = false;
                    const bool any = std::any_of(cells.begin(), cells.end(),
                        [](const std::string& c) { return !c.empty(); });
                    if (any) {
                        std::string row;
                        row.reserve(rowBytes);
                        for (std::size_t k = 0; k < cells.size(); ++k) {
                            if (k > 0)
                                row += '\t';
                            row += cells[k];
                        }
                        collect(m_rest, {structproto::Kind::TableRow, 0, -1, row});
                    }
                    cells.clear();
                    rowBytes = 0;
                } else if (name == "tbl") {
                    tables = std::max(0, tables - 1);
                } else if (name == "sp" || name == "pic" || name == "graphicFrame" || name == "cxnSp") {
                    if (!shapes.empty())
                        shapes.pop_back();
                }
            } else if (inText > 0 && skip == 0 && inPara) {
                appendPara(xml.text());
            }
        }
    }

    void emit()
    {
        for (const structproto::Block& block : m_titles)
            m_out.add(block.kind, block.level, block.text, block.imageIndex, block.imageReason);
        bool firstNote = m_notes;
        for (const structproto::Block& block : m_rest) {
            // "Notes: ", with the fullwidth colon, on the first of them
            // (a picture first keeps its alt words unlabelled).
            const bool label = firstNote && block.kind != structproto::Kind::Image;
            m_out.add(block.kind, block.level,
                label ? "\xE5\xA4\x87\xE6\xB3\xA8\xEF\xBC\x9A" + block.text : block.text, block.imageIndex,
                block.imageReason);
            firstNote = firstNote && !label && block.kind == structproto::Kind::Image;
        }
        m_titles.clear();
        m_rest.clear();
    }

private:
    // Titles and the rest gather before emit; cap the pile by the
    // builder's own totals (what is in plus what is pending), or one
    // slide of tiny paragraphs gathers without bound.
    void collect(std::vector<structproto::Block>& into, structproto::Block block)
    {
        if (m_out.blocks() + m_pending >= structproto::kMaxBlocks
            || m_out.textBytes() + m_pendingBytes + block.text.size() > structproto::kMaxTextBytes) {
            m_out.document().truncated = true;
            return;
        }
        ++m_pending;
        m_pendingBytes += block.text.size();
        into.push_back(std::move(block));
    }

    structproto::Builder& m_out;
    Zip& m_zip;
    const std::vector<Relationship>& m_rels;
    StructImages& m_images;
    bool m_notes = false;
    std::vector<structproto::Block> m_titles;
    std::vector<structproto::Block> m_rest;
    std::size_t m_pending = 0;
    std::size_t m_pendingBytes = 0;
};

Status readPresentationStruct(Zip& zip, const std::string& main, structproto::Document& out)
{
    const std::vector<Relationship> rels = readRelationships(zip, main);
    std::vector<std::string> slides; // in show order
    if (!readPart(zip, main, [&](XmlReader& xml) {
            for (Token t = xml.next(); t != Token::Done; t = xml.next()) {
                if (t == Token::Start && xml.name() == "sldId") {
                    if (const Relationship* r = byId(rels, xml.prefixedAttribute("id")))
                        slides.push_back(r->target);
                }
            }
        }))
        return Status::Broken;
    structproto::Builder made;
    StructImages images(made);
    if (slides.size() > 100'000) {
        slides.resize(100'000);
        made.document().truncated = true;
    }
    std::uint32_t number = 0;
    for (const std::string& slide : slides) {
        if (made.full())
            break;
        ++number;
        // "Slide N", in Chinese.
        made.add(structproto::Kind::Slide, 0, "\xE5\xB9\xBB\xE7\x81\xAF\xE7\x89\x87 " + std::to_string(number));
        const std::vector<Relationship> slideRels = readRelationships(zip, slide, true);
        SlideStruct card(made, zip, slideRels, images);
        readPart(zip, slide, [&](XmlReader& xml) { card.read(xml, false); });
        card.emit();
        for (const Relationship& r : slideRels) { // the speaker's notes
            if (!r.external && isKind(r.type, "notesSlide")) {
                const std::vector<Relationship> notesRels = readRelationships(zip, r.target, true);
                SlideStruct notes(made, zip, notesRels, images);
                readPart(zip, r.target, [&](XmlReader& xml) { notes.read(xml, true); });
                notes.emit();
            }
        }
    }
    out = made.take();
    return out.blocks.empty() ? Status::NoText : Status::Ok;
}

// ---- Excel ---------------------------------------------------------------------

// The shared strings: the text of most cells, by number. Phonetic runs
// (rPh, the readings above Japanese text) are left out.
std::vector<std::string> readSharedStrings(Zip& zip, const std::string& part, std::size_t maxBytes)
{
    std::vector<std::string> strings;
    std::size_t total = 0;
    readPart(zip, part, [&](XmlReader& xml) {
        std::string current;
        bool inItem = false;
        int inText = 0;
        int skip = 0;
        for (Token t = xml.next(); t != Token::Done; t = xml.next()) {
            if (t == Token::Start) {
                const std::string_view name = xml.name();
                if (skip > 0 || name == "rPh") {
                    ++skip;
                } else if (name == "si") {
                    inItem = true;
                    current.clear();
                } else if (name == "t") {
                    ++inText;
                }
            } else if (t == Token::End) {
                const std::string_view name = xml.name();
                if (skip > 0) {
                    --skip;
                } else if (name == "t") {
                    inText = std::max(0, inText - 1);
                } else if (name == "si") {
                    inItem = false;
                    total += current.size();
                    strings.push_back(total <= maxBytes ? std::move(current) : std::string());
                    current = std::string();
                }
            } else if (inItem && inText > 0 && skip == 0 && current.size() < maxBytes) {
                current.append(xml.text());
            }
        }
    });
    return strings;
}

std::uint32_t parseNumber(std::string_view s)
{
    std::uint32_t v = 0;
    std::from_chars(s.data(), s.data() + s.size(), v);
    return v;
}

// "B12" → 12.
std::uint32_t rowOfCellReference(std::string_view ref)
{
    std::size_t i = 0;
    while (i < ref.size() && !(ref[i] >= '0' && ref[i] <= '9'))
        ++i;
    return parseNumber(ref.substr(i));
}

// "A12" → 0, "AA12" → 26.
std::optional<std::uint16_t> colOfCellReference(std::string_view ref)
{
    std::uint32_t col = 0;
    bool any = false;
    for (const char ch : ref) {
        if (ch >= 'A' && ch <= 'Z') {
            any = true;
            col = col * 26 + static_cast<std::uint32_t>(ch - 'A' + 1);
        } else if (ch >= 'a' && ch <= 'z') {
            any = true;
            col = col * 26 + static_cast<std::uint32_t>(ch - 'a' + 1);
        } else {
            break;
        }
        if (col > tableproto::kMaxCol + 1)
            return std::nullopt;
    }
    if (!any)
        return std::nullopt;
    return static_cast<std::uint16_t>(col - 1);
}

std::vector<ExcelDateKind> readStyleDateKinds(Zip& zip, std::string_view part)
{
    std::unordered_map<std::uint32_t, ExcelDateKind> customFormats;
    std::vector<std::uint32_t> xfFormatIds;
    readPart(zip, part, [&](XmlReader& xml) {
        bool inNumFmts = false;
        bool inCellXfs = false;
        for (Token t = xml.next(); t != Token::Done; t = xml.next()) {
            if (t == Token::Start) {
                const std::string_view name = xml.name();
                if (name == "numFmts") {
                    inNumFmts = true;
                } else if (name == "cellXfs") {
                    inCellXfs = true;
                } else if (inNumFmts && name == "numFmt") {
                    const std::string idAttr = xml.attribute("numFmtId");
                    const std::string code = xml.attribute("formatCode");
                    if (!idAttr.empty())
                        customFormats[parseNumber(idAttr)] = excelDateKindForFormat(code);
                } else if (inCellXfs && name == "xf") {
                    const std::string idAttr = xml.attribute("numFmtId");
                    xfFormatIds.push_back(idAttr.empty() ? 0u : parseNumber(idAttr));
                }
            } else if (t == Token::End) {
                const std::string_view name = xml.name();
                if (name == "numFmts")
                    inNumFmts = false;
                else if (name == "cellXfs")
                    inCellXfs = false;
            }
        }
    });
    std::vector<ExcelDateKind> kinds;
    kinds.reserve(xfFormatIds.size());
    for (const std::uint32_t id : xfFormatIds) {
        const auto it = customFormats.find(id);
        kinds.push_back(it != customFormats.end() ? it->second : builtInExcelDateKind(id));
    }
    return kinds;
}

struct TableBudget {
    std::size_t maxText = tableproto::kMaxTextBytes;
    std::uint32_t rows = 0;
    std::uint32_t cells = 0;
    std::size_t textBytes = 0;
    bool truncated = false;
};

void readTableSheet(XmlReader& xml, const std::vector<std::string>& strings,
    const std::vector<ExcelDateKind>& styleDateKinds, bool date1904, tableproto::Sheet& sheet, TableBudget& budget)
{
    std::uint32_t rowNum = 0;
    std::uint32_t nextCol = 0;
    tableproto::Row currentRow;
    bool inRow = false;
    std::string type;
    std::uint32_t styleIndex = UINT32_MAX;
    std::uint32_t cellCol = 0;
    bool cellColValid = false;
    std::string value;
    bool inValue = false;
    bool inInline = false;
    int inText = 0;
    int skip = 0;

    const auto flushRow = [&] {
        if (!inRow || currentRow.cells.empty()) {
            currentRow.cells.clear();
            inRow = false;
            return;
        }
        // Keep cells in strictly ascending column order (deduplicating malformed repeats).
        bool ordered = true;
        for (std::size_t i = 1; i < currentRow.cells.size(); ++i) {
            if (currentRow.cells[i].col <= currentRow.cells[i - 1].col) {
                ordered = false;
                break;
            }
        }
        if (!ordered) {
            std::stable_sort(currentRow.cells.begin(), currentRow.cells.end(),
                [](const tableproto::Cell& a, const tableproto::Cell& b) { return a.col < b.col; });
            std::vector<tableproto::Cell> dedup;
            dedup.reserve(currentRow.cells.size());
            for (auto& cell : currentRow.cells) {
                if (!dedup.empty() && dedup.back().col == cell.col)
                    dedup.back().text = std::move(cell.text);
                else
                    dedup.push_back(std::move(cell));
            }
            currentRow.cells = std::move(dedup);
        }
        std::size_t rowBytes = 0;
        for (const auto& cell : currentRow.cells)
            rowBytes += cell.text.size();
        if (budget.rows + 1 > tableproto::kMaxRows
            || budget.cells + currentRow.cells.size() > tableproto::kMaxCells
            || budget.textBytes + rowBytes > budget.maxText) {
            budget.truncated = true;
            currentRow.cells.clear();
            inRow = false;
            return;
        }
        const std::uint16_t lastCol = static_cast<std::uint16_t>(currentRow.cells.back().col + 1);
        if (lastCol > sheet.maxCol)
            sheet.maxCol = lastCol;
        ++budget.rows;
        budget.cells += static_cast<std::uint32_t>(currentRow.cells.size());
        budget.textBytes += rowBytes;
        sheet.rows.push_back(std::move(currentRow));
        currentRow = {};
        inRow = false;
    };

    for (Token t = xml.next(); t != Token::Done && !budget.truncated; t = xml.next()) {
        if (t == Token::Start) {
            const std::string_view name = xml.name();
            if (skip > 0 || name == "rPh" || name == "f") {
                ++skip;
            } else if (name == "row") {
                flushRow();
                const std::string r = xml.attribute("r");
                rowNum = r.empty() ? rowNum + 1 : parseNumber(r);
                currentRow = {};
                currentRow.number = rowNum;
                inRow = true;
                nextCol = 0;
            } else if (name == "c") {
                type = xml.attribute("t");
                const std::string sAttr = xml.attribute("s");
                styleIndex = sAttr.empty() ? UINT32_MAX : parseNumber(sAttr);
                const std::string r = xml.attribute("r");
                if (!r.empty()) {
                    const std::uint32_t refRow = rowOfCellReference(r);
                    if (refRow > 0) {
                        rowNum = std::max(rowNum, refRow);
                        currentRow.number = rowNum;
                    }
                }
                if (const auto colOpt = colOfCellReference(r)) {
                    cellCol = *colOpt;
                    cellColValid = true;
                } else if (nextCol <= tableproto::kMaxCol) {
                    cellCol = nextCol;
                    cellColValid = true;
                } else {
                    cellColValid = false;
                }
                if (cellColValid)
                    nextCol = cellCol + 1;
                value.clear();
            } else if (name == "v") {
                inValue = true;
            } else if (name == "is") {
                inInline = true;
            } else if (name == "t") {
                ++inText;
            }
        } else if (t == Token::End) {
            const std::string_view name = xml.name();
            if (skip > 0) {
                --skip;
            } else if (name == "v") {
                inValue = false;
            } else if (name == "is") {
                inInline = false;
            } else if (name == "t") {
                inText = std::max(0, inText - 1);
            } else if (name == "c") {
                if (inRow && cellColValid) {
                    std::string resolved;
                    if (type == "s") {
                        const std::uint32_t i = parseNumber(value);
                        if (i < strings.size())
                            resolved = cleanCellText(strings[i]);
                    } else if (type == "b") {
                        if (!value.empty())
                            resolved = (value == "1" || value == "true" || value == "TRUE") ? "TRUE" : "FALSE";
                    } else if (type == "e" || type == "str" || type == "inlineStr" || type == "d") {
                        resolved = cleanCellText(value);
                    } else {
                        // Numeric cell (or empty type): format Excel date serials when styled as date/time.
                        const ExcelDateKind dk = styleIndex < styleDateKinds.size()
                            ? styleDateKinds[styleIndex]
                            : ExcelDateKind::None;
                        if (dk != ExcelDateKind::None && !value.empty()) {
                            double num = 0.0;
                            const auto res = std::from_chars(value.data(), value.data() + value.size(), num);
                            if (res.ec == std::errc {}) {
                                if (auto formatted = formatExcelDate(num, date1904, dk))
                                    resolved = std::move(*formatted);
                            }
                        }
                        if (resolved.empty())
                            resolved = cleanCellText(value);
                    }
                    if (!resolved.empty())
                        currentRow.cells.push_back({static_cast<std::uint16_t>(cellCol), std::move(resolved)});
                }
            } else if (name == "row") {
                flushRow();
            }
        } else if (skip == 0 && (inValue || (inInline && inText > 0))) {
            value.append(xml.text());
        }
    }
    flushRow();
}

void readSheet(XmlReader& xml, const std::vector<std::string>& strings, std::uint16_t sheet, Writer& out)
{
    std::uint32_t row = 0;
    bool rowStarted = false; // has a cell with text
    std::string type; // of the cell: s (shared string), inlineStr, str, b, e, n
    std::string value;
    bool inValue = false;
    bool inInline = false;
    int inText = 0;
    int skip = 0;
    for (Token t = xml.next(); t != Token::Done && !out.full(); t = xml.next()) {
        if (t == Token::Start) {
            const std::string_view name = xml.name();
            if (skip > 0 || name == "rPh" || name == "f") {
                ++skip; // phonetic runs; formulas (the value is kept in <v>)
            } else if (name == "row") {
                const std::string r = xml.attribute("r");
                row = r.empty() ? row + 1 : parseNumber(r);
                rowStarted = false;
            } else if (name == "c") {
                type = xml.attribute("t");
                const std::string r = xml.attribute("r");
                if (!r.empty())
                    row = std::max(row, rowOfCellReference(r));
                value.clear();
            } else if (name == "v") {
                inValue = true;
            } else if (name == "is") {
                inInline = true;
            } else if (name == "t") {
                ++inText;
            }
        } else if (t == Token::End) {
            const std::string_view name = xml.name();
            if (skip > 0) {
                --skip;
            } else if (name == "v") {
                inValue = false;
            } else if (name == "is") {
                inInline = false;
            } else if (name == "t") {
                inText = std::max(0, inText - 1);
            } else if (name == "c") {
                std::string_view text;
                if (type == "s") {
                    const std::uint32_t i = parseNumber(value);
                    if (i < strings.size())
                        text = strings[i];
                } else if (type != "b" && type != "e") {
                    text = value; // inline string, formula string, number, ISO date
                }
                while (!text.empty() && (text.front() == ' ' || text.front() == '\n'))
                    text.remove_prefix(1);
                if (!text.empty()) {
                    if (!rowStarted) {
                        out.place(PlaceKind::Row, row, sheet);
                        rowStarted = true;
                    } else {
                        out.tab();
                    }
                    putCell(out, text);
                }
            } else if (name == "row") {
                out.newline();
            }
        } else if (skip == 0 && (inValue || (inInline && inText > 0))) {
            value.append(xml.text());
        }
    }
    out.newline();
}

Status readWorkbook(Zip& zip, const std::string& main, Writer& out)
{
    const std::vector<Relationship> rels = readRelationships(zip, main);
    struct Sheet {
        std::string name;
        std::string part;
    };
    std::vector<Sheet> sheets;
    if (!readPart(zip, main, [&](XmlReader& xml) {
            for (Token t = xml.next(); t != Token::Done; t = xml.next()) {
                if (t == Token::Start && xml.name() == "sheet") {
                    const Relationship* r = byId(rels, xml.prefixedAttribute("id"));
                    if (r && isKind(r->type, "worksheet")) // not chart or dialog sheets
                        sheets.push_back({xml.attribute("name"), r->target});
                }
            }
        }))
        return Status::Broken;
    std::vector<std::string> strings;
    for (const Relationship& r : rels) {
        if (isKind(r.type, "sharedStrings")) {
            strings = readSharedStrings(zip, r.target, kMaxSharedStringBytes);
            break;
        }
    }
    for (const Sheet& s : sheets) {
        if (out.full())
            break;
        const std::uint16_t sheet = out.addSheet(s.name);
        readPart(zip, s.part, [&](XmlReader& xml) { readSheet(xml, strings, sheet, out); });
    }
    return Status::Ok;
}

} // namespace

Status extractOoxml(Zip& zip, Writer& out, doctext::DocText& doc)
{
    std::string main;
    for (const Relationship& r : readRelationships(zip, "")) {
        if (isKind(r.type, "officeDocument")) {
            main = r.target;
            break;
        }
    }
    if (main.empty())
        return Status::Unsupported;
    if (main.ends_with(".bin"))
        return Status::Unsupported; // xlsb: binary sheets
    const auto index = zip.find(main);
    if (!index)
        return Status::Broken;
    const std::string root = rootElementOf(zip, *index);
    if (root == "document")
        return readWord(zip, main, out, doc);
    if (root == "workbook")
        return readWorkbook(zip, main, out);
    if (root == "presentation")
        return readPresentation(zip, main, out);
    return Status::Unsupported;
}

Status extractOoxmlTable(Zip& zip, const Options& options, tableproto::Workbook& out)
{
    out = {};
    std::string main;
    for (const Relationship& r : readRelationships(zip, "")) {
        if (isKind(r.type, "officeDocument")) {
            main = r.target;
            break;
        }
    }
    if (main.empty() || main.ends_with(".bin"))
        return Status::Unsupported;
    const auto index = zip.find(main);
    if (!index)
        return Status::Broken;
    if (rootElementOf(zip, *index) != "workbook")
        return Status::Unsupported;

    const std::vector<Relationship> rels = readRelationships(zip, main);
    struct SheetRef {
        std::string name;
        std::string part;
    };
    std::vector<SheetRef> sheetRefs;
    bool date1904 = false;
    if (!readPart(zip, main, [&](XmlReader& xml) {
            for (Token t = xml.next(); t != Token::Done; t = xml.next()) {
                if (t != Token::Start)
                    continue;
                const std::string_view name = xml.name();
                if (name == "workbookPr") {
                    const std::string d1904 = xml.attribute("date1904");
                    date1904 = (d1904 == "1" || d1904 == "true" || d1904 == "TRUE");
                } else if (name == "sheet") {
                    const Relationship* r = byId(rels, xml.prefixedAttribute("id"));
                    if (r && isKind(r->type, "worksheet") && sheetRefs.size() < tableproto::kMaxSheets)
                        sheetRefs.push_back({xml.attribute("name"), r->target});
                }
            }
        }))
        return Status::Broken;

    std::vector<std::string> strings;
    std::vector<ExcelDateKind> styleDateKinds;
    for (const Relationship& r : rels) {
        if (strings.empty() && isKind(r.type, "sharedStrings"))
            strings = readSharedStrings(zip, r.target, kMaxSharedStringBytes);
        else if (styleDateKinds.empty() && isKind(r.type, "styles"))
            styleDateKinds = readStyleDateKinds(zip, r.target);
    }

    TableBudget budget;
    budget.maxText = std::min<std::size_t>(options.maxText, tableproto::kMaxTextBytes);
    for (const SheetRef& ref : sheetRefs) {
        if (budget.truncated)
            break;
        if (budget.textBytes + ref.name.size() > budget.maxText) {
            budget.truncated = true;
            break;
        }
        tableproto::Sheet sheet;
        sheet.name = ref.name;
        budget.textBytes += sheet.name.size();
        readPart(zip, ref.part, [&](XmlReader& xml) {
            readTableSheet(xml, strings, styleDateKinds, date1904, sheet, budget);
        });
        out.sheets.push_back(std::move(sheet));
    }
    out.truncated = budget.truncated;
    for (const auto& s : out.sheets) {
        if (!s.rows.empty())
            return Status::Ok;
    }
    return Status::NoText;
}

Status extractOoxmlStruct(Zip& zip, structproto::Document& out)
{
    out = {};
    std::string main;
    for (const Relationship& r : readRelationships(zip, "")) {
        if (isKind(r.type, "officeDocument")) {
            main = r.target;
            break;
        }
    }
    if (main.empty() || main.ends_with(".bin"))
        return Status::Unsupported;
    const auto index = zip.find(main);
    if (!index)
        return Status::Broken;
    const std::string root = rootElementOf(zip, *index);
    if (root == "presentation")
        return readPresentationStruct(zip, main, out);
    if (root != "document")
        return Status::Unsupported; // a workbook: its table face instead

    const std::vector<Relationship> rels = readRelationships(zip, main, true);
    std::string stylesPart;
    for (const Relationship& r : rels) {
        if (!r.external && isKind(r.type, "styles")) {
            stylesPart = r.target;
            break;
        }
    }
    if (stylesPart.empty()) { // no relationship for it: where Word keeps it, if it is there
        const std::size_t slash = main.rfind('/');
        const std::string beside = (slash == std::string::npos ? std::string() : main.substr(0, slash + 1)) + "styles.xml";
        if (zip.find(beside))
            stylesPart = beside;
    }
    const WordStyles styles = stylesPart.empty() ? WordStyles() : readWordStyles(zip, stylesPart);

    structproto::Builder made;
    StructImages images(made);
    WordStruct body(made, styles, false, zip, rels, images);
    if (!readPart(zip, main, [&](XmlReader& xml) { body.read(xml); }))
        return Status::Broken;
    body.finishBody();

    // Then what is outside the body, labelled: notes, comments, headers
    // and footers, as the text reader sets them after it.
    const struct {
        const char* kind;
        const char* label; // in Chinese, as the preview's own words are
    } parts[] = {
        {"footnotes", "\xE8\x84\x9A\xE6\xB3\xA8\xEF\xBC\x9A"}, // footnotes:
        {"endnotes", "\xE5\xB0\xBE\xE6\xB3\xA8\xEF\xBC\x9A"}, // endnotes:
        {"comments", "\xE6\x89\xB9\xE6\xB3\xA8\xEF\xBC\x9A"}, // comments:
        {"header", "\xE9\xA1\xB5\xE7\x9C\x89\xEF\xBC\x9A"}, // header:
        {"footer", "\xE9\xA1\xB5\xE8\x84\x9A\xEF\xBC\x9A"}, // footer:
    };
    for (const auto& part : parts) {
        for (const Relationship& r : rels) {
            if (r.external || !isKind(r.type, part.kind) || made.full())
                continue;
            structproto::Builder notes;
            const std::vector<Relationship> partRels = readRelationships(zip, r.target, true);
            WordStruct reader(notes, styles, true, zip, partRels, images);
            readPart(zip, r.target, [&](XmlReader& xml) { reader.read(xml); });
            if (notes.blocks() == 0)
                continue;
            made.add(structproto::Kind::Note, 0, part.label);
            for (const structproto::Block& block : notes.document().blocks) {
                if (!made.add(block.kind, block.level, block.text, block.imageIndex, block.imageReason))
                    break;
            }
            if (notes.document().truncated)
                made.document().truncated = true;
        }
    }
    out = made.take();
    return out.blocks.empty() ? Status::NoText : Status::Ok;
}

} // namespace ws::extract
