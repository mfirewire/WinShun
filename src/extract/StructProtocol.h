#pragma once

// What WinShunExtract.exe answers to a request for a document's structure
// (Protocol.h, kStructMagic: the structured preview of an .epub, a Word
// document or presentation in either Office form, RTF, and an Outlook
// mail): a list of blocks, each a kind, a level, its text
// (UTF-8) and, for a picture block, which picture it is (the pixels join
// the payload in the image batch; until then imageIndex is -1 or names a
// picture the preview shows as a placeholder). The reader is sandboxed, so
// parse() checks every count, level and length before allocating or
// copying, and the text is checked to be UTF-8 of at most kMaxBlockChars
// characters a block. Qt-free; both the app and the extractor include it.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ws::structproto {

inline constexpr std::uint32_t kMagic = 0x31545357; // "WST1"
inline constexpr std::uint32_t kMaxBlocks = 200'000;
inline constexpr std::size_t kMaxTextBytes = 16u << 20; // of all blocks' text, UTF-8
inline constexpr std::size_t kMaxBlockChars = 64u << 10; // characters, one block; more is cut, and said
inline constexpr std::uint64_t kMaxPayload = std::uint64_t {48} << 20; // text and, later, picture pixels
inline constexpr std::int32_t kMaxImages = 64; // imageIndex names one of at most this many

inline constexpr std::uint32_t kTruncated = 1; // a cap cut the document short

enum class Kind : std::uint8_t {
    Heading, // level 1..6
    Para,
    ListItem, // level: nesting, 1..
    TableRow, // cells joined by '\t'
    PageBreak, // text: its label ("第 N 页"), or empty
    Slide, // text: its label ("幻灯片 N"), or empty
    Chapter, // text: the chapter's name, or empty
    Quote, // level: nesting, 1..
    Image, // text: its alt words, or empty; imageIndex: which picture, -1: none (omitted)
    Note, // a footnote, a slide's notes, a header/footer set after the body
};

inline constexpr std::uint8_t kMaxLevel = 16; // list/quote nesting past this is flattened to it

struct Block {
    Kind kind = Kind::Para;
    std::uint8_t level = 0; // Heading 1..6; ListItem/Quote 1..kMaxLevel; else 0
    std::int32_t imageIndex = -1; // Image only; -1: no picture to show
    std::string text; // UTF-8
};

struct Document {
    std::vector<Block> blocks;
    bool truncated = false; // a cap cut it: the preview says so
};

struct Header {
    std::uint32_t magic = kMagic;
    std::uint32_t blocks = 0;
    std::uint32_t flags = 0; // kTruncated
    std::uint32_t reserved = 0;
};

struct BlockHeader {
    std::uint8_t kind = 0;
    std::uint8_t level = 0;
    std::uint16_t reserved = 0;
    std::int32_t imageIndex = -1;
    std::uint32_t textBytes = 0;
};

static_assert(sizeof(Header) == 16);
static_assert(sizeof(BlockHeader) == 12);

namespace detail {

// The length in bytes of the UTF-8 character at `at`, 0 if there is none
// (a stray continuation, an overlong form, a surrogate, past U+10FFFF, or
// cut off at the end).
inline std::size_t utf8CharBytes(std::string_view text, std::size_t at)
{
    const auto byte = [&](std::size_t i) { return static_cast<unsigned char>(text[i]); };
    const unsigned char lead = byte(at);
    if (lead < 0x80)
        return 1;
    const std::size_t length = lead >= 0xC2 && lead <= 0xDF ? 2
        : lead >= 0xE0 && lead <= 0xEF                     ? 3
        : lead >= 0xF0 && lead <= 0xF4                     ? 4
                                                           : 0;
    if (length == 0 || at + length > text.size())
        return 0;
    for (std::size_t i = 1; i < length; ++i) {
        if ((byte(at + i) & 0xC0) != 0x80)
            return 0;
    }
    const unsigned char second = byte(at + 1);
    if ((lead == 0xE0 && second < 0xA0) || (lead == 0xED && second > 0x9F) // overlong; a surrogate
        || (lead == 0xF0 && second < 0x90) || (lead == 0xF4 && second > 0x8F)) // overlong; past U+10FFFF
        return 0;
    return length;
}

// `text` cut to at most `most` characters, on a character boundary; a
// malformed byte ends it there. True in `cut` when anything was left off.
inline std::string_view firstChars(std::string_view text, std::size_t most, bool& cut)
{
    std::size_t at = 0;
    for (std::size_t chars = 0; at < text.size(); ++chars) {
        if (chars == most) {
            cut = true;
            return text.substr(0, at);
        }
        const std::size_t length = utf8CharBytes(text, at);
        if (length == 0) {
            cut = true;
            return text.substr(0, at);
        }
        at += length;
    }
    return text;
}

inline bool levelFits(Kind kind, std::uint8_t level)
{
    switch (kind) {
    case Kind::Heading:
        return level >= 1 && level <= 6;
    case Kind::ListItem:
    case Kind::Quote:
        return level >= 1 && level <= kMaxLevel;
    default:
        return level == 0;
    }
}

inline std::uint8_t levelClamped(Kind kind, std::uint8_t level)
{
    switch (kind) {
    case Kind::Heading:
        return std::clamp<std::uint8_t>(level, 1, 6);
    case Kind::ListItem:
    case Kind::Quote:
        return std::clamp<std::uint8_t>(level, 1, kMaxLevel);
    default:
        return 0;
    }
}

} // namespace detail

// Builds a Document inside the caps, for the parsers in the sandbox: a
// block past a cap is left off (and the document marked truncated), a
// block's text past kMaxBlockChars characters is cut (and marked). False
// from add(): a cap is full, nothing more will fit.
class Builder {
public:
    bool add(Kind kind, std::uint8_t level, std::string_view text, std::int32_t imageIndex = -1)
    {
        if (m_document.blocks.size() >= kMaxBlocks || m_textBytes >= kMaxTextBytes) {
            m_document.truncated = true;
            return false;
        }
        bool cut = false;
        text = detail::firstChars(text, kMaxBlockChars, cut);
        if (text.size() > kMaxTextBytes - m_textBytes) {
            // Cut to what is left of the text cap, on a character boundary.
            bool ignored = false;
            text = detail::firstChars(text.substr(0, kMaxTextBytes - m_textBytes), kMaxBlockChars, ignored);
            cut = true;
        }
        if (cut)
            m_document.truncated = true;
        Block block;
        block.kind = kind;
        block.level = detail::levelClamped(kind, level);
        block.imageIndex = kind == Kind::Image && imageIndex >= 0 && imageIndex < kMaxImages ? imageIndex : -1;
        block.text.assign(text);
        m_textBytes += block.text.size();
        m_document.blocks.push_back(std::move(block));
        return !cut || m_textBytes < kMaxTextBytes;
    }
    bool full() const { return m_document.blocks.size() >= kMaxBlocks || m_textBytes >= kMaxTextBytes; }
    std::size_t blocks() const { return m_document.blocks.size(); }
    Document& document() { return m_document; }
    Document take() { return std::move(m_document); }

private:
    Document m_document;
    std::size_t m_textBytes = 0;
};

inline std::string serialize(const Document& document)
{
    std::string out;
    const auto appendPod = [&](const auto& value) {
        out.append(reinterpret_cast<const char*>(&value), sizeof value);
    };
    // Inside the caps whatever the caller built: what is left off is said.
    bool truncated = document.truncated;
    std::size_t textBytes = 0;
    std::uint32_t blocks = 0;
    for (const Block& block : document.blocks) {
        if (blocks >= kMaxBlocks || textBytes >= kMaxTextBytes) {
            truncated = true;
            break;
        }
        bool cut = false;
        std::string_view text = detail::firstChars(block.text, kMaxBlockChars, cut);
        if (text.size() > kMaxTextBytes - textBytes) {
            bool ignored = false;
            text = detail::firstChars(text.substr(0, kMaxTextBytes - textBytes), kMaxBlockChars, ignored);
            cut = true;
        }
        truncated = truncated || cut;
        textBytes += text.size();
        ++blocks;
    }
    Header header;
    header.blocks = blocks;
    header.flags = truncated ? kTruncated : 0;
    appendPod(header);
    textBytes = 0;
    for (std::uint32_t i = 0; i < blocks; ++i) {
        const Block& block = document.blocks[i];
        bool cut = false;
        std::string_view text = detail::firstChars(block.text, kMaxBlockChars, cut);
        if (text.size() > kMaxTextBytes - textBytes) {
            bool ignored = false;
            text = detail::firstChars(text.substr(0, kMaxTextBytes - textBytes), kMaxBlockChars, ignored);
        }
        textBytes += text.size();
        BlockHeader made;
        made.kind = static_cast<std::uint8_t>(block.kind);
        made.level = detail::levelClamped(block.kind, block.level);
        made.imageIndex = block.kind == Kind::Image && block.imageIndex >= 0 && block.imageIndex < kMaxImages
            ? block.imageIndex
            : -1;
        made.textBytes = static_cast<std::uint32_t>(text.size());
        appendPod(made);
        out.append(text);
    }
    return out;
}

inline std::optional<Document> parse(std::string_view payload)
{
    std::size_t at = 0;
    const auto takePod = [&](auto& value) {
        if (payload.size() - at < sizeof value)
            return false;
        std::memcpy(&value, payload.data() + at, sizeof value);
        at += sizeof value;
        return true;
    };
    Header header;
    if (payload.size() > kMaxPayload || !takePod(header) || header.magic != kMagic || header.blocks > kMaxBlocks
        || (header.flags & ~kTruncated) != 0 || header.reserved != 0)
        return std::nullopt;
    Document document;
    document.truncated = (header.flags & kTruncated) != 0;
    document.blocks.reserve(header.blocks);
    std::size_t textBytes = 0;
    for (std::uint32_t i = 0; i < header.blocks; ++i) {
        BlockHeader made;
        if (!takePod(made) || made.reserved != 0 || made.kind > static_cast<std::uint8_t>(Kind::Note))
            return std::nullopt;
        const auto kind = static_cast<Kind>(made.kind);
        if (!detail::levelFits(kind, made.level))
            return std::nullopt;
        if (kind == Kind::Image ? (made.imageIndex < -1 || made.imageIndex >= kMaxImages) : made.imageIndex != -1)
            return std::nullopt;
        if (made.textBytes > kMaxTextBytes - textBytes || payload.size() - at < made.textBytes)
            return std::nullopt;
        const std::string_view text = payload.substr(at, made.textBytes);
        // Valid UTF-8, at most kMaxBlockChars characters: checked before
        // the copy, so a lying length allocates nothing.
        std::size_t chars = 0;
        for (std::size_t pos = 0; pos < text.size();) {
            const std::size_t length = detail::utf8CharBytes(text, pos);
            if (length == 0 || ++chars > kMaxBlockChars)
                return std::nullopt;
            pos += length;
        }
        textBytes += made.textBytes;
        at += made.textBytes;
        Block block;
        block.kind = kind;
        block.level = made.level;
        block.imageIndex = made.imageIndex;
        block.text.assign(text);
        document.blocks.push_back(std::move(block));
    }
    if (at != payload.size())
        return std::nullopt;
    return document;
}

} // namespace ws::structproto
