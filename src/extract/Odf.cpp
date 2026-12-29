// OpenDocument text and presentations (odt/ott, odp/otp): the structure
// of content.xml -- headings by their outline level, paragraphs, list
// items, table rows and footnotes, or slides as cards with their notes
// -- and its pictures from the package, decoded in the sandbox. Styles
// are not read (a heading says its level itself), nor macros, nor an
// encrypted package's content. A spreadsheet (ods) is Unsupported here:
// its table face (below) reads the same content.xml as sheets of cells.
// Flat ODF (one XML file, no zip) never reaches this reader.

#include "Formats.h"
#include "Xml.h"
#include "Zip.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ws::extract {

namespace {

using Token = XmlReader::Token;
using structproto::Kind;

constexpr std::size_t kMaxContentBytes = 64u << 20; // of content.xml; more is not read
constexpr std::size_t kMaxManifestBytes = 16u << 20; // scanned for encryption only
constexpr int kMaxPages = 2000; // slides shown; more are cut, and said
constexpr int kMaxFrameDepth = 32; // a frame nested deeper is skipped whole
constexpr std::size_t kMaxCells = 16384; // of one table row
constexpr int kMaxRepeat = 10000; // repeated rows/cells materialised

unsigned parseUnsigned(std::string_view text, unsigned cap)
{
    unsigned value = 0;
    for (const char c : text) {
        if (c < '0' || c > '9')
            break;
        value = value * 10 + static_cast<unsigned>(c - '0');
        if (value >= cap)
            return cap;
    }
    return value;
}

int hexValue(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

std::string percentDecoded(std::string_view path)
{
    std::string out;
    out.reserve(path.size());
    for (std::size_t i = 0; i < path.size(); ++i) {
        if (path[i] == '%' && i + 2 < path.size() && hexValue(path[i + 1]) >= 0 && hexValue(path[i + 2]) >= 0) {
            out.push_back(static_cast<char>(hexValue(path[i + 1]) * 16 + hexValue(path[i + 2])));
            i += 2;
        } else {
            out.push_back(path[i]);
        }
    }
    return out;
}

// A block's words, their spaces already single, inside a cap.
struct TextBuf {
    std::string text;
    bool pendingSpace = false;
    bool* truncated = nullptr;

    void space()
    {
        if (!text.empty())
            pendingSpace = true;
    }
    void append(std::string_view words)
    {
        for (std::size_t i = 0; i < words.size(); ++i) {
            const auto c = static_cast<unsigned char>(words[i]);
            const bool nbsp = c == 0xC2 && i + 1 < words.size()
                && static_cast<unsigned char>(words[i + 1]) == 0xA0;
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || nbsp) {
                space();
                i += nbsp ? 1 : 0;
                continue;
            }
            if (c < 0x20 || c == 0x7F)
                continue;
            if (text.size() > 300'000) { // past a block's cap many times over
                if (truncated)
                    *truncated = true;
                return;
            }
            if (pendingSpace) {
                text.push_back(' ');
                pendingSpace = false;
            }
            text.push_back(words[i]);
        }
    }
    std::string take()
    {
        pendingSpace = false;
        return std::exchange(text, {});
    }
    bool empty() const { return text.empty(); }
};

class OdfStruct {
public:
    explicit OdfStruct(Zip& zip)
        : m_zip(zip)
        , m_images(m_made)
    {
    }

    bool unsupportedBody() const { return m_unsupported; }
    bool sawBody() const { return m_body; }

    void read(XmlReader& xml)
    {
        for (Token t = xml.next(); t != Token::Done && !m_made.full(); t = xml.next()) {
            if (t == Token::Text) {
                text(xml.text());
            } else if (t == Token::Start) {
                start(xml);
            } else if (t == Token::End) {
                end(xml.name());
            }
        }
        finishPara();
        flushPending();
        if (m_pages > kMaxPages)
            m_made.add(Kind::Note, 0,
                "\xE5\xB9\xBB\xE7\x81\xAF\xE7\x89\x87\xE8\xB6\x85\xE8\xBF\x87\xE4\xB8\x8A\xE9\x99\x90\xEF\xBC\x8C"
                "\xE4\xBB\x85\xE6\x98\xBE\xE7\xA4\xBA\xE5\x89\x8D 2,000 \xE9\xA1\xB5"); // 幻灯片超过上限，仅显示前 2,000 页
    }

    structproto::Builder& made() { return m_made; }

private:
    enum class Dest { Block, Cell, Capture, SlideNote };

    struct Para {
        bool active = false;
        bool implicit = false; // words directly in a list item, no text:p
        Kind kind = Kind::Para;
        std::uint8_t level = 0;
        Dest dest = Dest::Block;
        std::size_t depth = 0; // the stack's size at its element
        TextBuf buf;
    };
    struct Capture {
        std::string kind; // note, annotation, alt, binary
        std::string label;
        std::size_t depth = 0;
        TextBuf buf;
        std::string raw; // binary: base64 as written
    };
    struct Table {
        std::vector<std::string> cells;
        std::size_t rowBytes = 0; // of cells, tab included; capped before materialising
        TextBuf cell;
        bool inRow = false;
        bool inCell = false;
        unsigned cellRepeat = 1;
        unsigned rowRepeat = 1;
    };

    bool inStack(std::string_view name) const
    {
        return std::find(m_stack.begin(), m_stack.end(), name) != m_stack.end();
    }
    int stackCount(std::string_view name) const
    {
        return static_cast<int>(std::count(m_stack.begin(), m_stack.end(), name));
    }

    void start(XmlReader& xml)
    {
        const std::string name(xml.name());
        m_stack.push_back(name);
        if (m_skip > 0) {
            ++m_skip;
            return;
        }
        if (!m_body) {
            if (name == "body") {
                m_body = true;
                m_bodyDepth = m_stack.size();
            } else if (name == "automatic-styles" || name == "styles" || name == "font-face-decls"
                || name == "scripts" || name == "settings" || name == "meta") {
                m_skip = 1;
            }
            return;
        }
        if (m_stack.size() == m_bodyDepth + 1 && !m_bodyKindSeen) {
            m_bodyKindSeen = true;
            if (name == "text" || name == "presentation")
                m_presentation = name == "presentation";
            else {
                m_unsupported = true; // a spreadsheet, a drawing, a chart
                return;
            }
        }
        if (name == "tracked-changes" || name == "scripts" || name == "note-citation"
            || name == "ruby-text" || name == "animations" || name == "form"
            || name == "table-source" || name == "automatic-styles" || name == "styles"
            || name == "font-face-decls") {
            m_skip = 1; // deleted words, macros, furniture: not read
            return;
        }
        if (name == "frame") {
            if (stackCount("frame") > kMaxFrameDepth) {
                m_skip = 1;
                m_made.document().truncated = true;
                return;
            }
            m_frameAlts.push_back(xml.attribute("name"));
            return;
        }
        if (name == "page" && m_presentation) {
            ++m_pages;
            if (m_pages > kMaxPages) {
                m_made.document().truncated = true;
                m_skip = 1;
                return;
            }
            finishPara();
            flushPending();
            const std::string label = xml.attribute("name");
            m_made.add(Kind::Slide, 0,
                label.empty() ? "\xE5\xB9\xBB\xE7\x81\xAF\xE7\x89\x87 " + std::to_string(m_pages) : label);
            m_firstNote = true;
            return;
        }
        if (name == "notes" && m_presentation) {
            m_inNotes = true;
            m_notesDepth = m_stack.size();
            return;
        }
        if (name == "note" || name == "annotation") {
            Capture capture;
            capture.kind = name;
            capture.label = name == "note" ? "\xE8\x84\x9A\xE6\xB3\xA8\xEF\xBC\x9A" // 脚注：
                                           : "\xE6\x89\xB9\xE6\xB3\xA8\xEF\xBC\x9A"; // 批注：
            capture.depth = m_stack.size();
            capture.buf.truncated = &m_made.document().truncated;
            m_captures.push_back(std::move(capture));
            return;
        }
        if ((name == "title" || name == "desc") && inStack("frame") && m_captures.empty()) {
            Capture capture;
            capture.kind = "alt";
            capture.depth = m_stack.size();
            capture.buf.truncated = &m_made.document().truncated;
            m_captures.push_back(std::move(capture));
            return;
        }
        if (name == "binary-data" && inStack("image")) {
            Capture capture;
            capture.kind = "binary";
            capture.depth = m_stack.size();
            m_captures.push_back(std::move(capture));
            return;
        }
        if (name == "image") {
            image(xml);
            return;
        }
        if (name == "object" || name == "object-ole" || name == "plugin") {
            finishPara();
            flushPending();
            m_made.add(Kind::Para, 0,
                "[\xE5\x86\x85\xE5\xB5\x8C\xE5\xAF\xB9\xE8\xB1\xA1\xE6\x9C\xAA\xE6\x98\xBE\xE7\xA4\xBA]"); // [内嵌对象未显示]
            m_skip = 1; // an OLE object is not parsed
            return;
        }
        if (name == "table" && !m_presentation) {
            Table table;
            table.cell.truncated = &m_made.document().truncated;
            m_tables.push_back(std::move(table));
            return;
        }
        if (!m_tables.empty() && name == "table-row") {
            Table& table = m_tables.back();
            table.inRow = true;
            table.cells.clear();
            m_pendingRowBytes -= table.rowBytes;
            table.rowBytes = 0;
            table.rowRepeat = std::max(1u, parseUnsigned(xml.attribute("number-rows-repeated"), kMaxRepeat));
            return;
        }
        if (!m_tables.empty() && (name == "table-cell" || name == "covered-table-cell")) {
            Table& table = m_tables.back();
            table.inCell = true;
            table.cell.take();
            table.cellRepeat = std::max(1u, parseUnsigned(xml.attribute("number-columns-repeated"), kMaxRepeat));
            return;
        }
        if (name == "s" || name == "tab" || name == "line-break") {
            if (m_para.active)
                m_para.buf.space();
            else if (!m_captures.empty() && m_captures.back().kind != "binary")
                m_captures.back().buf.space();
            return;
        }
        if (name == "p" || name == "h") {
            if (m_para.active && !m_captures.empty() && m_para.dest != Dest::Capture)
                m_paraStack.push_back(std::move(m_para)); // a footnote's paragraph, inside its own
            else
                finishPara();
            m_para = {};
            m_para.active = true;
            m_para.depth = m_stack.size();
            m_para.buf.truncated = &m_made.document().truncated;
            if (!m_captures.empty() && m_captures.back().kind != "binary") {
                m_para.dest = Dest::Capture;
            } else if (!m_tables.empty() && m_tables.back().inCell) {
                m_para.dest = Dest::Cell;
            } else if (m_inNotes) {
                m_para.dest = Dest::SlideNote;
                m_para.kind = Kind::Note;
            } else if (name == "h") {
                m_para.kind = Kind::Heading;
                m_para.level = static_cast<std::uint8_t>(
                    std::clamp(parseUnsigned(xml.attribute("outline-level"), 6), 1u, 6u));
            } else if (const int lists = stackCount("list"); lists > 0 && !m_presentation) {
                m_para.kind = Kind::ListItem;
                m_para.level = static_cast<std::uint8_t>(std::min(lists, 16));
            }
            return;
        }
    }

    void end(std::string_view nameView)
    {
        const std::string name(nameView);
        if (m_skip > 0) {
            --m_skip;
            popTo(name);
            return;
        }
        if (!m_captures.empty() && m_stack.size() == m_captures.back().depth
            && ((m_captures.back().kind == "note" && name == "note")
                || (m_captures.back().kind == "annotation" && name == "annotation")
                || (m_captures.back().kind == "alt" && (name == "title" || name == "desc"))
                || (m_captures.back().kind == "binary" && name == "binary-data"))) {
            if (m_para.active && m_para.dest == Dest::Capture)
                finishPara(); // the capture's own paragraph, not the one it sits in
            Capture capture = std::move(m_captures.back());
            m_captures.pop_back();
            if (capture.kind == "binary") {
                const std::string bytes = capture.raw.size() > (kMaxEncodedImageBytes / 3) * 4 + 8
                    ? std::string()
                    : decodeBase64(capture.raw);
                const StructImageRef ref = bytes.empty()
                    ? StructImages::placeholder(structproto::ImageReason::Omitted)
                    : m_images.add(bytes, {});
                m_made.add(Kind::Image, 0, m_frameAlts.empty() ? std::string() : m_frameAlts.back(),
                    ref.index, ref.reason);
                m_lastImage = m_made.blocks() - 1;
            } else if (capture.kind == "alt") {
                const std::string alt = capture.buf.take();
                if (!alt.empty() && m_lastImage < m_made.blocks()
                    && m_made.document().blocks[m_lastImage].kind == Kind::Image
                    && m_made.document().blocks[m_lastImage].text.empty())
                    m_made.document().blocks[m_lastImage].text = alt;
            } else {
                const std::string words = capture.buf.take();
                if (!words.empty())
                    m_pending.push_back(capture.label + words);
                if (!m_para.active)
                    flushPending();
            }
            popTo(name);
            return;
        }
        if ((name == "p" || name == "h") && m_para.active && !m_para.implicit
            && m_stack.size() == m_para.depth) {
            finishPara();
            flushPending();
        } else if (m_para.active && m_para.implicit && m_stack.size() == m_para.depth) {
            finishPara();
            flushPending();
        }
        if (!m_tables.empty() && (name == "table-cell" || name == "covered-table-cell")
            && m_tables.back().inCell) {
            Table& table = m_tables.back();
            finishPara();
            const std::string words = table.cell.take();
            for (unsigned i = 0; i < table.cellRepeat; ++i) {
                if (table.cells.size() >= kMaxCells
                    || table.rowBytes + words.size() + 1 > structproto::kMaxTextBytes
                    || m_pendingRowBytes + words.size() + 1 > structproto::kMaxTextBytes) {
                    m_made.document().truncated = true;
                    break;
                }
                table.rowBytes += words.size() + 1;
                m_pendingRowBytes += words.size() + 1;
                table.cells.push_back(words);
            }
            table.inCell = false;
        } else if (!m_tables.empty() && name == "table-row" && m_tables.back().inRow) {
            Table& table = m_tables.back();
            finishPara();
            std::string row;
            row.reserve(table.rowBytes);
            bool any = false;
            for (const std::string& cell : table.cells) {
                if (!row.empty() || &cell != &table.cells.front())
                    row.push_back('\t');
                row += cell;
                any = any || !cell.empty();
            }
            if (any || table.cells.size() > 1) {
                for (unsigned i = 0; i < table.rowRepeat && !m_made.full(); ++i)
                    m_made.add(Kind::TableRow, 0, row);
                if (table.rowRepeat > 1 && m_made.full())
                    m_made.document().truncated = true;
            }
            table.cells.clear();
            m_pendingRowBytes -= table.rowBytes;
            table.rowBytes = 0;
            table.inRow = false;
        } else if (!m_tables.empty() && name == "table") {
            finishPara();
            m_pendingRowBytes -= m_tables.back().rowBytes;
            m_tables.pop_back();
        }
        if (name == "notes" && m_inNotes && m_stack.size() == m_notesDepth)
            m_inNotes = false;
        if (name == "frame" && !m_frameAlts.empty())
            m_frameAlts.pop_back();
        popTo(name);
    }

    void popTo(const std::string& name)
    {
        for (std::size_t at = m_stack.size(); at-- > 0;) {
            if (m_stack[at] == name) {
                m_stack.resize(at);
                return;
            }
        }
    }

    void text(std::string_view words)
    {
        if (m_skip > 0 || !m_body)
            return;
        if (!m_captures.empty() && m_captures.back().kind == "binary") {
            std::string& raw = m_captures.back().raw;
            constexpr std::size_t cap = (kMaxEncodedImageBytes / 3) * 4 + 9;
            if (raw.size() < cap)
                raw.append(words.substr(0, cap - raw.size()));
            return;
        }
        if (m_para.active) {
            m_para.buf.append(words);
            return;
        }
        if (!m_captures.empty()) {
            m_captures.back().buf.append(words);
            return;
        }
        if (!m_tables.empty() && m_tables.back().inCell) {
            m_tables.back().cell.append(words);
            return;
        }
        // Words directly in a list item or a text box, with no text:p.
        if (inStack("list-item") || inStack("text-box")) {
            TextBuf probe;
            probe.append(words);
            if (probe.empty())
                return;
            m_para = {};
            m_para.active = true;
            m_para.implicit = true;
            m_para.depth = m_stack.size();
            m_para.buf.truncated = &m_made.document().truncated;
            if (const int lists = stackCount("list"); lists > 0 && !m_presentation) {
                m_para.kind = Kind::ListItem;
                m_para.level = static_cast<std::uint8_t>(std::min(lists, 16));
            }
            m_para.buf.append(words);
        }
    }

    void image(XmlReader& xml)
    {
        if (!m_captures.empty())
            return; // a picture inside a footnote: not shown
        finishPara();
        flushPending();
        const std::string href = xml.attribute("href");
        const std::string alt = m_frameAlts.empty() ? std::string() : m_frameAlts.back();
        if (href.empty())
            return; // its office:binary-data, if any, is the picture
        StructImageRef ref;
        const std::string path = percentDecoded(href);
        const bool external = path.find("://") != std::string::npos || path.starts_with("data:")
            || path.starts_with("file:") || path.starts_with('/') || path.starts_with("../")
            || path.find("/../") != std::string::npos;
        if (external) {
            ref = StructImages::placeholder(structproto::ImageReason::External);
        } else if (const auto entry = m_zip.find(resolvePartPath({}, path))) {
            if (const auto hit = m_images.cached(resolvePartPath({}, path))) {
                ref = *hit;
            } else {
                std::string bytes;
                ref = m_zip.readAll(*entry, bytes, kMaxEncodedImageBytes + 1)
                    ? m_images.addKeyed(resolvePartPath({}, path), bytes, path)
                    : StructImages::placeholder(structproto::ImageReason::Failed);
            }
        } else {
            ref = StructImages::placeholder(structproto::ImageReason::Failed);
        }
        m_made.add(Kind::Image, 0, alt, ref.index, ref.reason);
        m_lastImage = m_made.blocks() - 1;
    }

    void finishPara()
    {
        if (!m_para.active)
            return;
        m_para.active = false;
        const bool captured = m_para.dest == Dest::Capture;
        std::string words = m_para.buf.take();
        if (words.empty())
            return;
        switch (m_para.dest) {
        case Dest::Capture:
            if (!m_captures.empty() && m_captures.back().kind != "binary") {
                m_captures.back().buf.space();
                m_captures.back().buf.append(words);
            }
            break;
        case Dest::Cell:
            if (!m_tables.empty()) {
                m_tables.back().cell.space();
                m_tables.back().cell.append(words);
            }
            break;
        case Dest::SlideNote:
            if (m_firstNote) {
                words = "\xE5\xA4\x87\xE6\xB3\xA8\xEF\xBC\x9A" + words; // 备注：
                m_firstNote = false;
            }
            m_made.add(Kind::Note, 0, words);
            break;
        case Dest::Block:
            m_made.add(m_para.kind, m_para.level, words);
            break;
        }
        if (captured && !m_paraStack.empty()) {
            m_para = std::move(m_paraStack.back());
            m_paraStack.pop_back();
        }
    }

    void flushPending()
    {
        for (const std::string& note : m_pending)
            m_made.add(Kind::Note, 0, note);
        m_pending.clear();
    }

    Zip& m_zip;
    structproto::Builder m_made;
    StructImages m_images;
    std::vector<std::string> m_stack;
    std::vector<Capture> m_captures;
    std::vector<Table> m_tables;
    std::size_t m_pendingRowBytes = 0; // rowBytes summed over the tables in flight
    std::vector<std::string> m_pending; // footnotes/annotations, after their paragraph
    Para m_para;
    std::vector<Para> m_paraStack; // paragraphs a footnote/annotation sits in
    std::vector<std::string> m_frameAlts;
    std::size_t m_lastImage = std::string::npos;
    int m_skip = 0;
    int m_pages = 0;
    bool m_body = false;
    bool m_bodyKindSeen = false;
    std::size_t m_bodyDepth = 0;
    bool m_presentation = false;
    bool m_unsupported = false;
    bool m_inNotes = false;
    std::size_t m_notesDepth = 0;
    bool m_firstNote = true;
};


// A spreadsheet's sheets of cells (ods/ots). A cell shows its formatted
// text (text:p, as LibreOffice wrote it); with none, its typed value
// attribute raw -- no number-format engine, a formula only its cached
// result. Repeated empty rows and columns advance the row/column number
// without materialising (a million-row empty tail is not in the model);
// empty rows between content keep their numbers as placeholder rows, so
// row numbers match the sheet. The table protocol's caps bound what is
// materialised, and past them the workbook is truncated, and said.
class OdfTable {
public:
    void read(XmlReader& xml)
    {
        for (Token t = xml.next(); t != Token::Done && !m_stop; t = xml.next()) {
            if (t == Token::Text) {
                text(xml.text());
            } else if (t == Token::Start) {
                start(xml);
            } else if (t == Token::End) {
                end(xml.name());
            }
        }
        finishSheet();
    }

    bool unsupportedBody() const { return m_unsupported; }
    bool sawBody() const { return m_body; }
    tableproto::Workbook take()
    {
        m_book.truncated = m_book.truncated || m_textTruncated;
        return std::move(m_book);
    }

private:
    static constexpr unsigned kMaxRepeatCount = 100'000'000; // declared, not materialised

    void start(XmlReader& xml)
    {
        const std::string name(xml.name());
        m_stack.push_back(name);
        if (m_skip > 0) {
            ++m_skip;
            return;
        }
        if (!m_body) {
            if (name == "body") {
                m_body = true;
                m_bodyDepth = m_stack.size();
            } else if (name == "automatic-styles" || name == "styles" || name == "font-face-decls"
                || name == "scripts" || name == "settings" || name == "meta") {
                m_skip = 1;
            }
            return;
        }
        if (m_stack.size() == m_bodyDepth + 1 && !m_bodyKindSeen) {
            m_bodyKindSeen = true;
            if (name == "spreadsheet")
                m_spreadsheetDepth = m_stack.size();
            else
                m_unsupported = true; // a text, a presentation, a drawing
            return;
        }
        if (m_spreadsheetDepth == 0)
            return;
        if (name == "scripts" || name == "annotation" || name == "frame" || name == "object"
            || name == "object-ole" || name == "note" || name == "tracked-changes") {
            m_skip = 1; // macros, comments, furniture: not read
            return;
        }
        if (name == "table" && m_stack.size() == m_spreadsheetDepth + 1) {
            finishSheet();
            if (m_book.sheets.size() >= tableproto::kMaxSheets) {
                m_book.truncated = true;
                m_skip = 1;
                return;
            }
            m_sheet = {};
            std::string sheetName = xml.attribute("name");
            if (sheetName.size() > 1024) {
                sheetName.resize(1024);
                m_book.truncated = true;
            }
            m_sheet.name = sheetName.empty()
                ? "Table " + std::to_string(m_book.sheets.size() + 1)
                : std::move(sheetName);
            m_textBytes += m_sheet.name.size();
            m_inSheet = true;
            m_nextRow = 1;
            m_pendingEmpty = 0;
            m_pendingStart = 1;
            return;
        }
        if (!m_inSheet)
            return;
        if (name == "table" && m_inCell) {
            ++m_nestedTables; // a sub-table: its words are the cell's
            return;
        }
        if (name == "table-row" && !m_inCell && m_nestedTables == 0) {
            m_inRow = true;
            m_rowRepeat = std::max(1u, parseUnsigned(xml.attribute("number-rows-repeated"), kMaxRepeatCount));
            m_col = 0;
            m_rowCells.clear();
            m_rowTextBytes = 0;
            return;
        }
        if ((name == "table-cell" || name == "covered-table-cell") && m_inRow && !m_inCell
            && m_nestedTables == 0) {
            m_inCell = true;
            m_covered = name == "covered-table-cell";
            m_cellRepeat = std::max(1u,
                parseUnsigned(xml.attribute("number-columns-repeated"), kMaxRepeatCount));
            m_cellBuf = {};
            m_cellBuf.truncated = &m_textTruncated;
            m_fallback.clear();
            if (!m_covered) {
                const std::string type = xml.attribute("value-type");
                if (type == "date")
                    m_fallback = xml.attribute("date-value");
                else if (type == "time")
                    m_fallback = xml.attribute("time-value");
                else if (type == "boolean")
                    m_fallback = xml.attribute("boolean-value");
                else if (type == "string")
                    m_fallback = xml.attribute("string-value");
                else if (!type.empty())
                    m_fallback = xml.attribute("value"); // float, percentage, currency
            }
            return;
        }
        if (m_inCell && (name == "s" || name == "tab" || name == "line-break"))
            m_cellBuf.space();
    }

    void end(std::string_view nameView)
    {
        const std::string name(nameView);
        if (m_skip > 0) {
            --m_skip;
            popTo(name);
            return;
        }
        if (name == "table" && m_inCell && m_nestedTables > 0) {
            --m_nestedTables;
        } else if ((name == "table-cell" || name == "covered-table-cell") && m_inCell
            && m_nestedTables == 0) {
            finishCell();
        } else if (name == "table-row" && m_inRow && !m_inCell && m_nestedTables == 0) {
            finishRow();
        } else if (name == "table" && m_inSheet && m_stack.size() == m_spreadsheetDepth + 1) {
            finishSheet();
        }
        popTo(name);
    }

    void popTo(const std::string& name)
    {
        for (std::size_t at = m_stack.size(); at-- > 0;) {
            if (m_stack[at] == name) {
                m_stack.resize(at);
                return;
            }
        }
    }

    void text(std::string_view words)
    {
        if (m_skip > 0 || !m_inCell || m_covered)
            return;
        m_cellBuf.append(words);
    }

    void finishCell()
    {
        m_inCell = false;
        std::string words = m_covered ? std::string() : m_cellBuf.take();
        if (words.empty() && !m_covered) {
            TextBuf probe;
            probe.append(m_fallback);
            words = probe.take();
        }
        if (words.empty()) {
            m_col += m_cellRepeat; // empty columns keep their places, unmaterialised
            return;
        }
        for (unsigned i = 0; i < m_cellRepeat; ++i) {
            const std::uint64_t col = m_col + i;
            if (col > tableproto::kMaxCol) {
                m_book.truncated = true;
                break;
            }
            if (m_rowCells.size() >= tableproto::kMaxCells
                || m_rowTextBytes + words.size() > tableproto::kMaxTextBytes) {
                m_book.truncated = true;
                break;
            }
            m_rowCells.push_back({static_cast<std::uint16_t>(col), words});
            m_rowTextBytes += words.size();
        }
        m_col += m_cellRepeat;
    }

    bool addRow(std::uint64_t number, std::vector<tableproto::Cell> cells, std::size_t textBytes)
    {
        if (number > 0xFFFF'FFFFull || m_rowsUsed + 1 > tableproto::kMaxRows
            || m_cellsUsed + cells.size() > tableproto::kMaxCells
            || m_textBytes + textBytes > tableproto::kMaxTextBytes) {
            m_book.truncated = true;
            m_stop = true;
            return false;
        }
        if (!cells.empty()) {
            const auto lastCol = static_cast<std::uint16_t>(cells.back().col + 1);
            if (lastCol > m_sheet.maxCol)
                m_sheet.maxCol = lastCol;
        }
        ++m_rowsUsed;
        m_cellsUsed += static_cast<std::uint32_t>(cells.size());
        m_textBytes += textBytes;
        m_sheet.rows.push_back({static_cast<std::uint32_t>(number), std::move(cells)});
        return true;
    }

    void finishRow()
    {
        m_inRow = false;
        if (m_rowCells.empty()) {
            if (m_pendingEmpty == 0)
                m_pendingStart = m_nextRow;
            m_pendingEmpty += m_rowRepeat; // trailing ones are cut at the sheet's end
            m_nextRow += m_rowRepeat;
            return;
        }
        // Empty rows before content keep their numbers, as placeholders.
        for (std::uint64_t i = 0; i < m_pendingEmpty && !m_stop; ++i)
            addRow(m_pendingStart + i, {}, 0);
        m_pendingEmpty = 0;
        for (unsigned i = 0; i < m_rowRepeat && !m_stop; ++i)
            addRow(m_nextRow + i, m_rowCells, m_rowTextBytes);
        m_nextRow += m_rowRepeat;
        m_rowCells.clear();
    }

    void finishSheet()
    {
        if (!m_inSheet)
            return;
        m_inSheet = false;
        m_pendingEmpty = 0; // a trailing empty tail is not counted
        m_book.sheets.push_back(std::move(m_sheet));
        m_sheet = {};
    }

    tableproto::Workbook m_book;
    tableproto::Sheet m_sheet;
    std::vector<std::string> m_stack;
    std::vector<tableproto::Cell> m_rowCells;
    TextBuf m_cellBuf;
    std::string m_fallback;
    std::size_t m_bodyDepth = 0;
    std::size_t m_spreadsheetDepth = 0;
    std::size_t m_rowTextBytes = 0;
    std::size_t m_textBytes = 0;
    std::uint64_t m_nextRow = 1;
    std::uint64_t m_pendingEmpty = 0;
    std::uint64_t m_pendingStart = 1;
    std::uint64_t m_col = 0;
    std::uint32_t m_rowsUsed = 0;
    std::uint32_t m_cellsUsed = 0;
    unsigned m_rowRepeat = 1;
    unsigned m_cellRepeat = 1;
    int m_skip = 0;
    int m_nestedTables = 0;
    bool m_body = false;
    bool m_bodyKindSeen = false;
    bool m_unsupported = false;
    bool m_inSheet = false;
    bool m_inRow = false;
    bool m_inCell = false;
    bool m_covered = false;
    bool m_textTruncated = false;
    bool m_stop = false;
};

} // namespace

bool isOdfPackage(Zip& zip)
{
    if (const auto entry = zip.find("mimetype")) {
        std::string type;
        if (zip.readAll(*entry, type, 128)) {
            const std::size_t first = type.find_first_not_of(" \t\r\n");
            if (first != std::string::npos
                && std::string_view(type).substr(first).starts_with("application/vnd.oasis.opendocument."))
                return true;
        }
    }
    return zip.find("content.xml").has_value() && zip.find("META-INF/manifest.xml").has_value();
}

namespace {

// The package's content.xml, whole: an encrypted package says so in its
// manifest and is not decrypted; content past the cap is Unsupported
// (its facts, and said), never parsed truncated.
Status readOdfContent(Zip& zip, std::string& bytes)
{
    if (const auto manifest = zip.find("META-INF/manifest.xml")) {
        if (const auto entry = zip.open(*manifest)) {
            std::size_t read = 0;
            XmlReader xml([&](char* buffer, std::size_t capacity) {
                if (read >= kMaxManifestBytes)
                    return std::size_t {0};
                const std::size_t got = entry->read(buffer, std::min(capacity, kMaxManifestBytes - read));
                read += got;
                return got;
            });
            for (Token t = xml.next(); t != Token::Done; t = xml.next()) {
                if (t == Token::Start && xml.name() == "encryption-data")
                    return Status::Encrypted;
            }
        }
    }
    const auto content = zip.find("content.xml");
    if (!content)
        return Status::Broken;
    if (zip.encrypted(*content))
        return Status::Encrypted;
    if (!zip.readAll(*content, bytes, kMaxContentBytes + 1))
        return Status::Broken;
    if (bytes.size() > kMaxContentBytes)
        return Status::Unsupported; // too large to preview: its facts, and said
    return Status::Ok;
}

XmlReader contentReader(const std::string& bytes, std::size_t& at)
{
    return XmlReader([&](char* buffer, std::size_t capacity) {
        const std::size_t n = std::min(capacity, bytes.size() - at);
        std::memcpy(buffer, bytes.data() + at, n);
        at += n;
        return n;
    });
}

} // namespace

Status extractOdfStruct(Zip& zip, structproto::Document& out)
{
    out = {};
    std::string bytes;
    if (const Status status = readOdfContent(zip, bytes); status != Status::Ok)
        return status;
    std::size_t at = 0;
    XmlReader xml = contentReader(bytes, at);
    OdfStruct reader(zip);
    reader.read(xml);
    if (reader.unsupportedBody())
        return Status::Unsupported;
    if (!reader.sawBody())
        return Status::Broken;
    out = reader.made().take();
    return out.blocks.empty() ? Status::NoText : Status::Ok;
}

Status extractOdfTable(Zip& zip, tableproto::Workbook& out)
{
    out = {};
    std::string bytes;
    if (const Status status = readOdfContent(zip, bytes); status != Status::Ok)
        return status;
    std::size_t at = 0;
    XmlReader xml = contentReader(bytes, at);
    OdfTable reader;
    reader.read(xml);
    if (reader.unsupportedBody())
        return Status::Unsupported;
    if (!reader.sawBody())
        return Status::Broken;
    out = reader.take();
    return out.sheets.empty() ? Status::NoText : Status::Ok;
}

} // namespace ws::extract
