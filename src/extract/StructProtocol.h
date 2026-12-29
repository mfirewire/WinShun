#pragma once

// What WinShunExtract.exe answers to a request for a document's structure
// (Protocol.h, kStructMagic: the structured preview of an .epub, a Word
// document or presentation in either Office form, RTF, and an Outlook
// mail): a list of blocks, each a kind, a level, its text
// (UTF-8) and, for a picture block, which picture it is; the pictures
// follow the blocks as BGRA pixels decoded in the sandbox (the app never
// decodes a document's picture bytes itself), or imageIndex is -1 and
// imageReason says why the preview shows a placeholder instead. The
// reader is sandboxed, so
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
inline constexpr std::uint32_t kMaxImageSide = 2048; // pixels on a picture's longer side
inline constexpr std::uint64_t kMaxImagePixels = 4'000'000; // one picture
inline constexpr std::uint64_t kMaxTotalImagePixels = 11'000'000; // 44 MB of BGRA, inside kMaxPayload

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

// Why an Image block has no picture (imageIndex -1): the placeholder the
// preview shows says which. None with no picture is the plain "[图片]".
enum class ImageReason : std::uint8_t {
    None,
    Omitted, // a cap (count, pixels, payload, encoded size): 图片已省略：超上限
    Unsupported, // a format not decoded here (webp/tiff/emf/wmf/svg, a macro part)
    Failed, // the picture's bytes would not decode, or its part is missing
    External, // it lives outside the file (a linked picture): never fetched
    Legacy, // a Word/PowerPoint 97-2003 picture: shown as a placeholder only
};

struct Block {
    Kind kind = Kind::Para;
    std::uint8_t level = 0; // Heading 1..6; ListItem/Quote 1..kMaxLevel; else 0
    std::int32_t imageIndex = -1; // Image only; -1: no picture to show
    std::string text; // UTF-8; an Image block's alt words, or empty
    ImageReason imageReason = ImageReason::None; // Image with no picture only
};

// One decoded picture: BGRA, top row first, width * height * 4 bytes.
// Premultiplied alpha, as WIC's 32bppPBGRA (what the preview's QImage
// Format_ARGB32_Premultiplied holds).
struct Image {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::string bgra;
};

struct Document {
    std::vector<Block> blocks;
    std::vector<Image> images; // the pictures the Image blocks name
    bool truncated = false; // a cap cut it: the preview says so
};

struct Header {
    std::uint32_t magic = kMagic;
    std::uint32_t blocks = 0;
    std::uint32_t flags = 0; // kTruncated
    std::uint32_t images = 0; // picture headers and pixels after the blocks
};

struct BlockHeader {
    std::uint8_t kind = 0;
    std::uint8_t level = 0;
    std::uint8_t imageReason = 0; // ImageReason, Image blocks with no picture only
    std::uint8_t reserved = 0;
    std::int32_t imageIndex = -1;
    std::uint32_t textBytes = 0;
};

struct ImageHeader {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
};

static_assert(sizeof(Header) == 16);
static_assert(sizeof(BlockHeader) == 12);
static_assert(sizeof(ImageHeader) == 8);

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

namespace detail {

// A picture inside the caps, its pixels exactly width * height * 4.
inline bool imageFits(std::uint32_t width, std::uint32_t height, std::size_t bgraBytes)
{
    return width >= 1 && height >= 1 && width <= kMaxImageSide && height <= kMaxImageSide
        && std::uint64_t {width} * height <= kMaxImagePixels
        && bgraBytes == std::size_t {width} * height * 4;
}

} // namespace detail

// Builds a Document inside the caps, for the parsers in the sandbox: a
// block past a cap is left off (and the document marked truncated), a
// block's text past kMaxBlockChars characters is cut (and marked). False
// from add(): a cap is full, nothing more will fit.
class Builder {
public:
    bool add(Kind kind, std::uint8_t level, std::string_view text, std::int32_t imageIndex = -1,
        ImageReason imageReason = ImageReason::None)
    {
        if (m_document.blocks.size() >= kMaxBlocks
            || (m_textBytes >= kMaxTextBytes && kind != Kind::Image)) {
            // Past the text cap a picture's placeholder still goes in
            // (its alt words cut to nothing): 图片先截, the place is said.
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
        // An index into the document's pictures -- or, for a part read
        // into its own Builder first (a chapter, a notes part), into the
        // final document's, whose collector decoded it. serialize() is
        // the gate: an index with no picture there is an Omitted
        // placeholder, never a dangling reference in the payload.
        block.imageIndex = kind == Kind::Image && imageIndex >= 0 && imageIndex < kMaxImages ? imageIndex : -1;
        block.imageReason = kind == Kind::Image && block.imageIndex < 0 ? imageReason : ImageReason::None;
        block.text.assign(text);
        m_textBytes += block.text.size();
        m_document.blocks.push_back(std::move(block));
        return !cut || m_textBytes < kMaxTextBytes;
    }
    // A decoded picture, kept inside the caps (at most kMaxImages, each
    // inside kMaxImageSide/kMaxImagePixels, kMaxTotalImagePixels in all):
    // its index for an Image block, or -1 when a cap leaves it out (the
    // document is marked truncated; the block says 图片已省略：超上限).
    std::int32_t addImage(Image&& image)
    {
        const std::uint64_t pixels = std::uint64_t {image.width} * image.height;
        if (m_document.images.size() >= static_cast<std::size_t>(kMaxImages)
            || !detail::imageFits(image.width, image.height, image.bgra.size())
            || pixels > kMaxTotalImagePixels - m_imagePixels) {
            m_document.truncated = true;
            return -1;
        }
        m_imagePixels += pixels;
        m_document.images.push_back(std::move(image));
        return static_cast<std::int32_t>(m_document.images.size()) - 1;
    }
    std::size_t images() const { return m_document.images.size(); }
    std::uint64_t imagePixels() const { return m_imagePixels; }
    bool full() const { return m_document.blocks.size() >= kMaxBlocks || m_textBytes >= kMaxTextBytes; }
    std::size_t blocks() const { return m_document.blocks.size(); }
    // For collectors that gather blocks before emitting them: what is
    // already in, to cap the pending pile by the same totals.
    std::size_t textBytes() const { return m_textBytes; }
    Document& document() { return m_document; }
    Document take() { return std::move(m_document); }

private:
    Document m_document;
    std::size_t m_textBytes = 0;
    std::uint64_t m_imagePixels = 0;
};

inline std::string serialize(const Document& document)
{
    std::string out;
    const auto appendPod = [&](const auto& value) {
        out.append(reinterpret_cast<const char*>(&value), sizeof value);
    };
    // Inside the caps whatever the caller built: what is left off is said.
    // The text is kept first and the pictures are what gives way: text at
    // its 16 MiB cap and pixels at their 44 MB cap cannot both fit the
    // 48 MiB payload, so a picture that no longer fits is left out (its
    // blocks become 图片已省略：超上限 placeholders) before any text is
    // cut for the payload's sake. Pictures keep their order; one that
    // does not fit does not stop a smaller one after it.
    bool truncated = document.truncated;
    std::size_t textBytes = 0;
    std::size_t blockBytes = sizeof(Header); // the header and the blocks
    std::vector<const Block*> kept;
    std::vector<std::string_view> texts;
    for (const Block& block : document.blocks) {
        if (kept.size() >= kMaxBlocks) {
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
        if (cut)
            truncated = true;
        if (text.empty() && !block.text.empty() && textBytes >= kMaxTextBytes && block.kind != Kind::Image)
            continue; // past the text cap: dropped, not shown empty (a picture's placeholder stays)
        textBytes += text.size();
        blockBytes += sizeof(BlockHeader) + text.size();
        kept.push_back(&block);
        texts.push_back(text);
    }
    const std::uint32_t blocks = static_cast<std::uint32_t>(kept.size());
    // Which pictures go, and where each lands in the payload (-1: left out).
    std::vector<std::int32_t> imageAt(document.images.size(), -1);
    std::uint32_t images = 0;
    std::uint64_t imagePixels = 0;
    std::size_t payloadBytes = blockBytes;
    for (std::size_t i = 0; i < document.images.size(); ++i) {
        const Image& image = document.images[i];
        const std::uint64_t pixels = std::uint64_t {image.width} * image.height;
        const std::size_t bytes = sizeof(ImageHeader) + image.bgra.size();
        if (images >= static_cast<std::uint32_t>(kMaxImages)
            || !detail::imageFits(image.width, image.height, image.bgra.size())
            || pixels > kMaxTotalImagePixels - imagePixels || bytes > kMaxPayload - payloadBytes) {
            truncated = true; // a picture left out is a cap cutting, and said
            continue;
        }
        imageAt[i] = static_cast<std::int32_t>(images++);
        imagePixels += pixels;
        payloadBytes += bytes;
    }
    Header header;
    header.blocks = blocks;
    header.flags = truncated ? kTruncated : 0;
    header.images = images;
    appendPod(header);
    for (std::uint32_t i = 0; i < blocks; ++i) {
        const Block& block = *kept[i];
        const std::string_view text = texts[i];
        BlockHeader made;
        made.kind = static_cast<std::uint8_t>(block.kind);
        made.level = detail::levelClamped(block.kind, block.level);
        made.imageIndex = -1;
        made.imageReason = 0;
        if (block.kind == Kind::Image) {
            if (block.imageIndex >= 0 && block.imageIndex < static_cast<std::int32_t>(imageAt.size())
                && imageAt[static_cast<std::size_t>(block.imageIndex)] >= 0) {
                made.imageIndex = imageAt[static_cast<std::size_t>(block.imageIndex)];
            } else {
                // No picture in the payload: why not. A picture that was
                // there but gave way to the caps is Omitted, whatever the
                // block said; a placeholder keeps its own reason.
                made.imageReason = static_cast<std::uint8_t>(block.imageIndex >= 0 ? ImageReason::Omitted
                        : block.imageReason <= ImageReason::Legacy                    ? block.imageReason
                                                                                      : ImageReason::None);
            }
        }
        made.textBytes = static_cast<std::uint32_t>(text.size());
        appendPod(made);
        out.append(text);
    }
    for (std::size_t i = 0; i < document.images.size(); ++i) {
        if (imageAt[i] < 0)
            continue;
        const Image& image = document.images[i];
        appendPod(ImageHeader {image.width, image.height});
        out.append(image.bgra);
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
        || (header.flags & ~kTruncated) != 0 || header.images > static_cast<std::uint32_t>(kMaxImages))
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
        if (made.imageReason > static_cast<std::uint8_t>(ImageReason::Legacy))
            return std::nullopt;
        if (kind == Kind::Image) {
            // A picture it names must be in the payload; a placeholder
            // (imageIndex -1) may say why, a shown picture may not.
            if (made.imageIndex < -1 || made.imageIndex >= static_cast<std::int32_t>(header.images)
                || (made.imageIndex >= 0 && made.imageReason != 0))
                return std::nullopt;
        } else if (made.imageIndex != -1 || made.imageReason != 0) {
            return std::nullopt;
        }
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
        block.imageReason = static_cast<ImageReason>(made.imageReason);
        block.text.assign(text);
        document.blocks.push_back(std::move(block));
    }
    // The pictures: every dimension and the pixel total checked against
    // the caps and the bytes left before any of it is copied.
    document.images.reserve(header.images);
    std::uint64_t imagePixels = 0;
    for (std::uint32_t i = 0; i < header.images; ++i) {
        ImageHeader made;
        if (!takePod(made) || made.width < 1 || made.height < 1 || made.width > kMaxImageSide
            || made.height > kMaxImageSide)
            return std::nullopt;
        const std::uint64_t pixels = std::uint64_t {made.width} * made.height;
        if (pixels > kMaxImagePixels || pixels > kMaxTotalImagePixels - imagePixels
            || payload.size() - at < pixels * 4)
            return std::nullopt;
        imagePixels += pixels;
        Image image;
        image.width = made.width;
        image.height = made.height;
        image.bgra.assign(payload.data() + at, static_cast<std::size_t>(pixels) * 4);
        at += static_cast<std::size_t>(pixels) * 4;
        document.images.push_back(std::move(image));
    }
    if (at != payload.size())
        return std::nullopt;
    return document;
}

} // namespace ws::structproto
