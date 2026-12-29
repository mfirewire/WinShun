// PowerPoint 97–2003 (.ppt, and WPS's .dps saved in it), by [MS-PPT]: the
// "PowerPoint Document" stream is a tree of records. The text of each
// slide's placeholders (title, body) is in the slide list (SlideListWithText,
// slide by slide); that of other text boxes and of the notes is in the
// slides' and notes' own records, read after it with no slide number.

#include "Cfb.h"
#include "ExcelDate.h"
#include "Formats.h"

#include <algorithm>
#include <cstring>

namespace ws::extract {

namespace {

using doctext::PlaceKind;

constexpr std::size_t kMaxStream = 512u << 20;
constexpr int kMaxDepth = 32;

enum : std::uint16_t {
    kSlide = 0x03EE,
    kNotes = 0x03F0,
    kSlidePersist = 0x03F3,
    kMainMaster = 0x03F8,
    kTextChars = 0x0FA0, // UTF-16
    kTextBytes = 0x0FA8, // the low bytes of UTF-16 (Latin-1)
    kSlideList = 0x0FF0,
    kHandout = 0x0FC9,
};

class Reader {
public:
    explicit Reader(Writer& out)
        : m_out(out)
    {
    }

    enum class Where { Other, SlideList, Shapes };

    void walk(std::string_view data, int depth, Where where)
    {
        std::size_t pos = 0;
        while (pos + 8 <= data.size() && !m_out.full()) {
            std::uint16_t verInstance, type;
            std::uint32_t length;
            std::memcpy(&verInstance, data.data() + pos, 2);
            std::memcpy(&type, data.data() + pos + 2, 2);
            std::memcpy(&length, data.data() + pos + 4, 4);
            const std::size_t room = data.size() - pos - 8;
            const std::string_view body = data.substr(pos + 8, std::min<std::size_t>(length, room));
            pos += 8 + body.size();
            if ((verInstance & 0x0F) == 0x0F) { // a container
                if (depth >= kMaxDepth || type == kMainMaster || type == kHandout)
                    continue;
                Where inner = where;
                if (type == kSlideList) {
                    if ((verInstance >> 4) != 0)
                        continue; // the masters' or the notes' list
                    inner = Where::SlideList;
                } else if (type == kSlide || type == kNotes) {
                    inner = Where::Shapes;
                    if (!m_shapes) {
                        m_shapes = true;
                        m_out.place(PlaceKind::None, 0);
                    }
                }
                walk(body, depth + 1, inner);
                m_out.newline();
                continue;
            }
            if (where == Where::SlideList && type == kSlidePersist) {
                m_out.place(PlaceKind::Slide, ++m_slide);
            } else if (where != Where::Other && type == kTextChars) {
                for (std::size_t k = 0; k + 1 < body.size(); k += 2) {
                    char16_t c;
                    std::memcpy(&c, body.data() + k, 2);
                    put(c);
                }
                m_out.newline();
            } else if (where != Where::Other && type == kTextBytes) {
                for (const char b : body)
                    put(static_cast<unsigned char>(b));
                m_out.newline();
            }
        }
    }

private:
    void put(char16_t c)
    {
        if (c == 0x0D)
            m_out.newline(); // paragraph end
        else if (c == 0x0B)
            m_out.space(); // line break
        else
            m_out.put(std::u16string_view(&c, 1));
    }

    Writer& m_out;
    std::uint32_t m_slide = 0;
    bool m_shapes = false;
};

} // namespace

Status extractPpt(Cfb& cfb, Writer& out)
{
    std::string stream;
    if (!cfb.read(u"PowerPoint Document", stream, kMaxStream))
        return Status::Broken;
    Reader reader(out);
    reader.walk(stream, 0, Reader::Where::Other);
    out.newline();
    return Status::Ok;
}



// ---- PowerPoint structure ------------------------------------------------------
//
// A presentation's slides as cards, from the slide list's placeholder
// text (title, body) with the notes list's notes after their slide when
// the two lists line up, else after the last slide. Text in other
// shapes (text boxes, tables, SmartArt of its day) is not in the list
// and is not shown here; a presentation with no placeholder text at all
// answers NoText and its text face shows the shapes' words instead.

namespace {

constexpr std::uint16_t kTextHeader = 0x0F9F; // TextHeaderAtom: the placeholder kind of the text after it
constexpr std::uint16_t kBlipCollection = 0xF001; // OfficeArtBlipCollection: its children are the pictures
constexpr std::size_t kMaxCollectedBytes = 16u << 20; // placeholder text held before the block caps
constexpr std::size_t kMaxSlides = 100'000;

class StructReader {
public:
    void walk(std::string_view data, int depth)
    {
        std::size_t pos = 0;
        while (pos + 8 <= data.size() && !full()) {
            std::uint16_t verInstance, type;
            std::uint32_t length;
            std::memcpy(&verInstance, data.data() + pos, 2);
            std::memcpy(&type, data.data() + pos + 2, 2);
            std::memcpy(&length, data.data() + pos + 4, 4);
            const std::size_t room = data.size() - pos - 8;
            const std::string_view body = data.substr(pos + 8, std::min<std::size_t>(length, room));
            pos += 8 + body.size();
            if ((verInstance & 0x0F) != 0x0F)
                continue; // an atom outside a slide list: not placeholder text
            if (type == kBlipCollection) {
                std::size_t at = 0;
                while (at + 8 <= body.size() && m_pictures < 64) {
                    std::uint32_t length = 0;
                    std::memcpy(&length, body.data() + at + 4, 4);
                    ++m_pictures;
                    at += 8 + std::min<std::size_t>(length, body.size() - at - 8);
                }
            } else if (type == kSlideList) {
                const std::uint16_t instance = verInstance >> 4;
                if (instance == 0)
                    readList(body, m_slides, false);
                else if (instance == 2)
                    readList(body, m_notes, true);
                // Instance 1 is the masters': their placeholders are not slides.
            } else if (depth < kMaxDepth && type != kMainMaster && type != kHandout && type != kSlide
                && type != kNotes) {
                walk(body, depth + 1);
            }
        }
    }

    Status finish(structproto::Document& out)
    {
        structproto::Builder made;
        made.document().truncated = m_truncated;
        const bool aligned = m_notes.size() == m_slides.size();
        const auto emitNotes = [&](const std::vector<structproto::Block>& notes) {
            bool first = true;
            for (const structproto::Block& block : notes) {
                // "Notes: ", with the fullwidth colon, on the first of them.
                made.add(structproto::Kind::Note, 0,
                    first ? "\xE5\xA4\x87\xE6\xB3\xA8\xEF\xBC\x9A" + block.text : block.text);
                first = false;
            }
        };
        for (std::size_t i = 0; i < m_slides.size() && !made.full(); ++i) {
            // "Slide N", in Chinese.
            made.add(structproto::Kind::Slide, 0, "\xE5\xB9\xBB\xE7\x81\xAF\xE7\x89\x87 " + std::to_string(i + 1));
            for (const structproto::Block& block : m_slides[i])
                made.add(block.kind, block.level, block.text);
            if (aligned)
                emitNotes(m_notes[i]);
        }
        if (!aligned) {
            for (const auto& notes : m_notes)
                emitNotes(notes);
        }
        for (int i = 0; i < m_pictures; ++i)
            made.add(structproto::Kind::Image, 0, "", -1, structproto::ImageReason::Legacy);
        out = made.take();
        // Placeholder pictures alone do not keep the structure face: with
        // no placeholder text the text face shows the shapes' words.
        const bool anyText = std::any_of(out.blocks.begin(), out.blocks.end(), [](const structproto::Block& b) {
            return b.kind != structproto::Kind::Slide && b.kind != structproto::Kind::Image;
        });
        return anyText ? Status::Ok : Status::NoText;
    }

private:
    bool full() const { return m_bytes >= kMaxCollectedBytes || m_blocks >= structproto::kMaxBlocks; }

    void readList(std::string_view data, std::vector<std::vector<structproto::Block>>& groups, bool notes)
    {
        std::uint32_t textType = 4; // other
        std::size_t pos = 0;
        while (pos + 8 <= data.size() && !full()) {
            std::uint16_t verInstance, type;
            std::uint32_t length;
            std::memcpy(&verInstance, data.data() + pos, 2);
            std::memcpy(&type, data.data() + pos + 2, 2);
            std::memcpy(&length, data.data() + pos + 4, 4);
            const std::size_t room = data.size() - pos - 8;
            const std::string_view body = data.substr(pos + 8, std::min<std::size_t>(length, room));
            pos += 8 + body.size();
            if (type == kSlidePersist) {
                if (groups.size() >= kMaxSlides) {
                    m_truncated = true;
                    return;
                }
                groups.emplace_back();
                textType = 4;
            } else if (type == kTextHeader && body.size() >= 4) {
                std::memcpy(&textType, body.data(), 4);
            } else if ((type == kTextChars || type == kTextBytes) && !groups.empty()) {
                std::u16string text;
                if (type == kTextChars) {
                    for (std::size_t k = 0; k + 1 < body.size(); k += 2) {
                        char16_t c;
                        std::memcpy(&c, body.data() + k, 2);
                        text.push_back(c);
                    }
                } else {
                    for (const char b : body)
                        text.push_back(static_cast<unsigned char>(b));
                }
                addParas(groups.back(), text, textType, notes);
            }
        }
    }

    void addParas(std::vector<structproto::Block>& group, const std::u16string& text, std::uint32_t textType,
        bool notes)
    {
        std::size_t at = 0;
        while (at <= text.size()) {
            std::size_t end = text.find(u'\r', at);
            if (end == std::u16string::npos)
                end = text.size();
            std::u16string para = text.substr(at, end - at);
            for (char16_t& c : para) {
                if (c == 0x0B)
                    c = u' '; // a line break within the paragraph
            }
            std::size_t first = 0;
            std::size_t last = para.size();
            while (first < last && (para[first] == u' ' || para[first] == u'\t'))
                ++first;
            while (last > first && (para[last - 1] == u' ' || para[last - 1] == u'\t'))
                --last;
            if (first < last) {
                structproto::Block block;
                if (notes || textType == 2) {
                    block.kind = structproto::Kind::Note;
                } else if (textType == 0 || textType == 6) { // title, centre title
                    block.kind = structproto::Kind::Heading;
                    block.level = 1;
                } else if (textType == 1 || textType == 5 || textType == 7 || textType == 8) { // body kinds
                    block.kind = structproto::Kind::ListItem;
                    block.level = 1; // the list does not say the nesting
                } else {
                    block.kind = structproto::Kind::Para;
                }
                block.text = utf16ToUtf8(std::u16string_view(para).substr(first, last - first));
                // Count and bytes both, and stop: tiny paragraphs
                // ("a\r" repeated) gather millions of blocks inside
                // the byte cap alone.
                if (m_blocks >= structproto::kMaxBlocks
                    || m_bytes + block.text.size() > kMaxCollectedBytes) {
                    m_truncated = true;
                    return;
                }
                ++m_blocks;
                m_bytes += block.text.size();
                group.push_back(std::move(block));
            }
            if (end == text.size())
                break;
            at = end + 1;
        }
    }

    std::vector<std::vector<structproto::Block>> m_slides;
    std::vector<std::vector<structproto::Block>> m_notes;
    std::size_t m_bytes = 0;
    std::size_t m_blocks = 0;
    bool m_truncated = false;
    int m_pictures = 0; // blips in the drawing group, placeholders after the slides
};

} // namespace

Status extractPptStruct(Cfb& cfb, structproto::Document& out)
{
    out = {};
    std::string stream;
    if (!cfb.read(u"PowerPoint Document", stream, kMaxStream))
        return Status::Broken;
    StructReader reader;
    reader.walk(stream, 0);
    return reader.finish(out);
}

} // namespace ws::extract
