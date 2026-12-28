// A compiled HTML help file (.chm): an ITSF container whose directory
// (ITSP/PMGL chunks) names entries in two sections -- Uncompressed,
// whose entries lie in the file as they are, and MSCompressed, whose
// entries are stretches of one LZX stream decompressed whole. The
// structure is the help's HTML pages in reading order: the table of
// contents (.hhc sitemap) order and nesting when the help carries
// one that reads -- a listed page under a heading block naming it at
// its contents level, a page the contents does not list after them
// under a chapter block naming its path -- else the default page
// #SYSTEM names first, then directory order, every page under such
// a chapter block. Each page's blocks are as a web page's are; the
// title #SYSTEM carries heads it. A page's pictures resolve inside
// the container (relative to the page, never out of its root) and
// decode in place; an external picture is a placeholder, never
// fetched. No script or style is read, and the index and full-text
// entries are not read here.
// The LZX decoder is hand-written and read-only, as the sqlite and
// Mobipocket readers are: no library enters the sandbox for it.

#include "ExcelDate.h"
#include "Formats.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace ws::extract {

namespace {

using structproto::ImageReason;
using structproto::Kind;

constexpr std::size_t kMaxEntries = 100'000;
constexpr std::size_t kMaxNameBytes = 1024;
constexpr std::uint64_t kMaxDirectoryBytes = 32ull << 20;
constexpr std::uint64_t kMaxDecompressed = 128ull << 20; // SpanInfo past this: Unsupported
constexpr std::size_t kMaxPages = 5000;
constexpr std::uint64_t kMaxPageBytes = 4ull << 20;
constexpr std::uint64_t kMaxPageTotal = 32ull << 20; // page bytes fed to the markup reader
constexpr std::uint64_t kMaxSystemBytes = 1ull << 20;
constexpr std::uint64_t kMaxTocBytes = 16ull << 20; // the .hhc sitemap
constexpr std::size_t kMaxTocEntries = 20'000;
constexpr int kMaxTocDepth = 32;
constexpr std::size_t kFrameBytes = 32768; // one LZX output frame

std::uint16_t le16(std::string_view at)
{
    return static_cast<std::uint16_t>(static_cast<unsigned char>(at[0])
        | (static_cast<unsigned char>(at[1]) << 8));
}

std::uint32_t le32(std::string_view at)
{
    return static_cast<std::uint32_t>(static_cast<unsigned char>(at[0]))
        | (static_cast<std::uint32_t>(static_cast<unsigned char>(at[1])) << 8)
        | (static_cast<std::uint32_t>(static_cast<unsigned char>(at[2])) << 16)
        | (static_cast<std::uint32_t>(static_cast<unsigned char>(at[3])) << 24);
}

std::uint64_t le64(std::string_view at)
{
    return static_cast<std::uint64_t>(le32(at)) | (static_cast<std::uint64_t>(le32(at.substr(4))) << 32);
}

char lower(char c)
{
    return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
}

bool foldedEqual(std::string_view a, std::string_view b)
{
    if (a.size() != b.size())
        return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (lower(a[i]) != lower(b[i]))
            return false;
    }
    return true;
}

// A lookup key: ASCII-folded, one leading '/' dropped (entries are
// named with it or without; the ::DataSpace ones never carry it).
std::string keyOf(std::string_view name)
{
    if (!name.empty() && name.front() == '/')
        name.remove_prefix(1);
    std::string key(name);
    for (char& c : key)
        c = lower(c);
    return key;
}

bool validUtf8(std::string_view text)
{
    for (std::size_t at = 0; at < text.size();) {
        const std::size_t length = structproto::detail::utf8CharBytes(text, at);
        if (length == 0)
            return false;
        at += length;
    }
    return true;
}

// Bytes in a legacy code page as UTF-8; a page Windows does not know
// reads as nothing, and the caller falls back.
std::string codePageUtf8(std::string_view bytes, unsigned codePage)
{
    if (bytes.empty() || codePage == 0)
        return {};
    return utf16ToUtf8(decodeCodePage(bytes, codePage));
}

// The code page the help's own language names, ahead of the system's:
// a Chinese help on a machine whose ANSI page is not Chinese still
// names its entries and its title rightly. 0: no mapping, the
// system's page stands.
unsigned languageCodePage(std::uint32_t language)
{
    const std::uint32_t primary = language & 0x3FF;
    const std::uint32_t sub = (language >> 10) & 0x3F;
    switch (primary) {
    case 0x04: // Chinese: Taiwan/Hong Kong/Macau are Traditional
        return sub == 0x01 || sub == 0x03 || sub == 0x05 ? 950 : 936;
    case 0x11:
        return 932; // Japanese
    case 0x12:
        return 949; // Korean
    case 0x1E:
        return 874; // Thai
    case 0x0D:
        return 1255; // Hebrew
    case 0x01:
        return 1256; // Arabic
    case 0x08:
        return 1253; // Greek
    case 0x1F:
        return 1254; // Turkish
    case 0x2A:
        return 1258; // Vietnamese
    case 0x19: // Russian
    case 0x22: // Ukrainian
    case 0x23: // Belarusian
    case 0x02: // Bulgarian
    case 0x2F: // Macedonian
        return 1251;
    case 0x1A: // Croatian (sublanguage 1) is Central European, Serbian Cyrillic
        return sub == 0x01 ? 1250 : 1251;
    case 0x05: // Czech
    case 0x15: // Polish
    case 0x0E: // Hungarian
    case 0x1B: // Slovak
    case 0x24: // Slovenian
    case 0x18: // Romanian
        return 1250;
    default:
        return 0;
    }
}

struct Entry {
    std::string name; // as decoded, for the chapter block
    std::string key; // keyOf(name)
    std::uint64_t section = 0;
    std::uint64_t offset = 0; // in its section
    std::uint64_t length = 0;
};

// One encint: 7-bit groups, big-endian, the high bit continuing. At
// most nine bytes; a tenth, or a value that would shift past 64 bits,
// is broken. False also when the chunk ends inside it.
bool readEncint(std::string_view bytes, std::size_t& at, std::uint64_t& value)
{
    value = 0;
    for (int groups = 0; groups < 9; ++groups) {
        if (at >= bytes.size())
            return false;
        const unsigned char byte = static_cast<unsigned char>(bytes[at++]);
        if (value > (UINT64_MAX >> 7))
            return false;
        value = (value << 7) | (byte & 0x7F);
        if ((byte & 0x80) == 0)
            return true;
    }
    return false; // nine groups all continuing: past any length here
}

// The LZX bit stream: 16-bit little-endian words, bits taken from the
// top of each word. Reading past the stream's end fails the decode.
class Bits {
public:
    explicit Bits(std::string_view data)
        : m_data(data)
    {
    }

    bool read(int count, std::uint32_t& value)
    {
        value = 0;
        if (count == 0)
            return true;
        while (m_bits < count) {
            if (m_pos + 2 > m_data.size())
                return false;
            const std::uint32_t word = static_cast<unsigned char>(m_data[m_pos])
                | (static_cast<std::uint32_t>(static_cast<unsigned char>(m_data[m_pos + 1])) << 8);
            m_pos += 2;
            m_buffer = (m_buffer << 16) | word;
            m_bits += 16;
        }
        m_bits -= count;
        value = static_cast<std::uint32_t>((m_buffer >> m_bits) & ((std::uint64_t {1} << count) - 1));
        m_buffer &= m_bits == 0 ? 0 : ((std::uint64_t {1} << m_bits) - 1);
        return true;
    }

    // Put back bits just read (a Huffman code shorter than the
    // longest: the table answers on a whole window, the tail of the
    // window is the next field's).
    void unread(int count, std::uint32_t value)
    {
        m_buffer = (static_cast<std::uint64_t>(value) << m_bits) | m_buffer;
        m_bits += count;
    }

    // To the next 16-bit word boundary, dropping the rest of the word
    // being read (a frame's tail padding). Whole words not yet started
    // stay.
    bool alignWord()
    {
        std::uint32_t dropped = 0;
        return read(m_bits % 16, dropped);
    }

    // An uncompressed block starts on a word boundary with 1-16 zero
    // bits of padding: the rest of the current word, or a whole word
    // when the reader sits exactly on a boundary. Afterwards the raw
    // bytes are read bytewise; bytePos() says where.
    bool alignUncompressed()
    {
        if (m_bits == 0) {
            std::uint32_t word = 0;
            if (!read(16, word))
                return false;
        }
        const int rest = m_bits % 16;
        std::uint32_t dropped = 0;
        return read(rest == 0 ? 16 : rest, dropped);
    }

    // Where the next unread byte lies; only meaningful word-aligned.
    std::size_t bytePos() const { return m_pos - static_cast<std::size_t>(m_bits / 8); }

    // Resume bit reading at a byte position (after raw bytes).
    void seek(std::size_t pos)
    {
        m_pos = pos;
        m_buffer = 0;
        m_bits = 0;
    }

private:
    std::string_view m_data;
    std::size_t m_pos = 0; // next word to load
    std::uint64_t m_buffer = 0;
    int m_bits = 0; // bits held in m_buffer
};

// A canonical Huffman tree from code lengths (0: no code). LZX
// code lengths run 0-16 (the pretree's differences are modulo 17,
// and a real help's main tree carries length-16 codes); the pretree
// and aligned trees' own lengths are narrower fields and never
// reach the bound. An oversubscribed set of lengths is refused; an
// incomplete one (a single code, an empty length tree) decodes what
// it has and refuses the rest, as the format tolerates.
class Huffman {
public:
    bool build(const std::uint8_t* lengths, std::size_t count)
    {
        m_table.clear();
        m_max = 0;
        std::array<int, 17> perLength {};
        for (std::size_t i = 0; i < count; ++i) {
            if (lengths[i] > 16)
                return false;
            if (lengths[i] != 0) {
                ++perLength[lengths[i]];
                m_max = std::max(m_max, static_cast<int>(lengths[i]));
            }
        }
        int left = 1;
        for (int length = 1; length <= 16; ++length) {
            left <<= 1;
            left -= perLength[length];
            if (left < 0)
                return false; // oversubscribed
        }
        std::array<std::uint32_t, 17> next {};
        std::uint32_t code = 0;
        for (int length = 1; length <= 16; ++length) {
            code = (code + static_cast<std::uint32_t>(perLength[length - 1])) << 1;
            next[length] = code;
        }
        m_table.assign(std::size_t {1} << m_max, {-1, 0});
        for (std::size_t i = 0; i < count; ++i) {
            if (lengths[i] == 0)
                continue;
            const std::uint32_t first = next[lengths[i]]++ << (m_max - lengths[i]);
            const std::uint32_t span = std::uint32_t {1} << (m_max - lengths[i]);
            for (std::uint32_t at = first; at < first + span; ++at)
                m_table[at] = {static_cast<std::int32_t>(i), lengths[i]};
        }
        return true;
    }

    bool decode(Bits& bits, std::uint16_t& symbol) const
    {
        if (m_max == 0)
            return false;
        std::uint32_t code = 0;
        if (!bits.read(m_max, code))
            return false;
        const Entry found = m_table[code];
        if (found.symbol < 0)
            return false;
        const int tail = m_max - found.length;
        if (tail > 0)
            bits.unread(tail, code & ((std::uint32_t {1} << tail) - 1));
        symbol = static_cast<std::uint16_t>(found.symbol);
        return true;
    }

private:
    // By the next m_max bits whole: a code shorter than m_max fills
    // every continuation of itself, so one read answers, and the
    // bits past the code go back for the next field.
    struct Entry {
        std::int32_t symbol;
        std::uint8_t length;
    };
    std::vector<Entry> m_table;
    int m_max = 0;
};

// One tree's lengths, as differences from the previous block's: a
// pretree of 20 four-bit lengths codes symbols 0-16 (the new length
// is the old less the symbol, modulo 17), 17 (4-19 zeroes), 18
// (20-51 zeroes) and 19 (4-5 lengths sharing one difference, the old
// of the first of them).
bool readLengths(Bits& bits, std::uint8_t* lengths, std::size_t count)
{
    std::array<std::uint8_t, 20> pretreeLengths {};
    for (std::uint8_t& length : pretreeLengths) {
        std::uint32_t value = 0;
        if (!bits.read(4, value))
            return false;
        length = static_cast<std::uint8_t>(value);
    }
    Huffman pretree;
    if (!pretree.build(pretreeLengths.data(), pretreeLengths.size()))
        return false;
    std::size_t at = 0;
    while (at < count) {
        std::uint16_t symbol = 0;
        if (!pretree.decode(bits, symbol))
            return false;
        if (symbol <= 16) {
            lengths[at] = static_cast<std::uint8_t>((lengths[at] + 17 - symbol) % 17);
            ++at;
        } else if (symbol == 17 || symbol == 18) {
            std::uint32_t extra = 0;
            if (!bits.read(symbol == 17 ? 4 : 5, extra))
                return false;
            const std::size_t run = extra + (symbol == 17 ? 4 : 20);
            if (run > count - at)
                return false;
            std::memset(lengths + at, 0, run);
            at += run;
        } else if (symbol == 19) {
            std::uint32_t extra = 0;
            std::uint16_t delta = 0;
            if (!bits.read(1, extra) || !pretree.decode(bits, delta) || delta > 16)
                return false;
            const std::size_t run = extra + 4;
            if (run > count - at)
                return false;
            const std::uint8_t made = static_cast<std::uint8_t>((lengths[at] + 17 - delta) % 17);
            std::memset(lengths + at, made, run);
            at += run;
        } else {
            return false;
        }
    }
    return true;
}

int footerBits(int slot)
{
    return slot < 4 ? 0 : std::min(slot / 2 - 1, 17);
}

std::uint32_t positionBase(int slot)
{
    std::uint32_t base = 0;
    for (int i = 0; i < slot; ++i)
        base += std::uint32_t {1} << footerBits(i);
    return base;
}

int positionSlots(int windowBits)
{
    switch (windowBits) {
    case 15:
        return 30;
    case 16:
        return 32;
    case 17:
        return 34;
    case 18:
        return 36;
    case 19:
        return 38;
    case 20:
        return 42;
    default:
        return 50; // 21
    }
}

// The x86 E8 call translation, undone in one frame: a relative call
// address the compressor made absolute against the translation size
// is made relative again. Only below 1 GiB, and never in a frame's
// last ten bytes.
void undoE8(std::string& out, std::size_t frameStart, std::uint32_t translationSize)
{
    if (translationSize == 0 || frameStart >= (std::size_t {1} << 30))
        return;
    const std::size_t frameSize = out.size() - frameStart;
    if (frameSize <= 10)
        return;
    for (std::size_t i = 0; i < frameSize - 10;) {
        if (static_cast<unsigned char>(out[frameStart + i]) != 0xE8) {
            ++i;
            continue;
        }
        const std::int64_t at = static_cast<std::int64_t>(frameStart + i);
        const std::int32_t value = static_cast<std::int32_t>(le32(
            std::string_view(out).substr(frameStart + i + 1, 4)));
        if (value >= -at && value < static_cast<std::int64_t>(translationSize)) {
            const std::int32_t made = value >= 0
                ? static_cast<std::int32_t>(value - at)
                : static_cast<std::int32_t>(value + static_cast<std::int64_t>(translationSize));
            std::memcpy(&out[frameStart + i + 1], &made, 4);
        }
        i += 5;
    }
}

// The whole MSCompressed stream, decompressed to exactly `span`
// bytes: frames of 32,768 output bytes, the state (trees, the three
// recent offsets) reset every `resetFrames` frames with the Intel
// header read again there, blocks verbatim, aligned-offset or
// uncompressed. Any bound crossed -- the bit stream's end, a match
// past what has been output since the reset or past the window, a
// match over the frame's or block's end, an oversubscribed tree --
// fails the whole decode: a stream out of step makes every entry in
// it untrustworthy, so half a help is never shown. The one
// exception is the stream's own tail: a compressor may end the
// final block with a match running past SpanInfo as padding, and
// that match is copied only to SpanInfo (real helps end so);
// a match over a frame end short of SpanInfo still fails whole.
bool decompressLzx(std::string_view stream, std::uint64_t span, int windowBits,
    std::uint32_t resetFrames, std::string& out)
{
    out.clear();
    out.reserve(static_cast<std::size_t>(span));
    const int slots = positionSlots(windowBits);
    const std::size_t mainCount = 256 + static_cast<std::size_t>(slots) * 8;
    const std::uint32_t windowBytes = std::uint32_t {1} << windowBits;
    Bits bits(stream);
    std::vector<std::uint8_t> mainLengths(mainCount, 0);
    std::array<std::uint8_t, 249> lengthLengths {};
    Huffman mainTree;
    Huffman lengthTree;
    Huffman alignedTree;
    std::array<std::uint32_t, 3> recent {1, 1, 1};
    std::uint64_t blockRemaining = 0;
    int blockType = 0;
    std::size_t rawPos = 0; // an uncompressed block's next raw byte
    std::uint64_t rawBlockSize = 0; // ... and its whole size, for the pad byte
    bool intel = false;
    std::uint32_t translationSize = 0;
    std::size_t resetStart = 0;

    std::uint32_t frame = 0;
    while (out.size() < span) {
        const std::size_t frameStart = out.size();
        const std::size_t frameEnd = std::min<std::size_t>(
            frameStart + kFrameBytes, static_cast<std::size_t>(span));
        if (frame % resetFrames == 0) {
            // A reset: trees and recent offsets start over, and the
            // Intel header (one bit; a 32-bit translation size, high
            // half first, when set) is read before the next block.
            std::fill(mainLengths.begin(), mainLengths.end(), 0);
            lengthLengths.fill(0);
            recent = {1, 1, 1};
            blockRemaining = 0;
            resetStart = frameStart;
            std::uint32_t bit = 0;
            if (!bits.read(1, bit))
                return false;
            intel = bit != 0;
            translationSize = 0;
            if (intel) {
                std::uint32_t high = 0;
                std::uint32_t low = 0;
                if (!bits.read(16, high) || !bits.read(16, low))
                    return false;
                translationSize = (high << 16) | low;
            }
        }
        while (out.size() < frameEnd) {
            if (blockRemaining > 0 && blockType == 3) {
                // An uncompressed block carried over the frame's end:
                // its raw bytes simply continue.
                const std::size_t take = static_cast<std::size_t>(std::min<std::uint64_t>(
                    {blockRemaining, frameEnd - out.size(), span - out.size()}));
                if (stream.size() - rawPos < take)
                    return false;
                out.append(stream.substr(rawPos, take));
                rawPos += take;
                blockRemaining -= take;
                if (blockRemaining == 0) {
                    if (rawBlockSize % 2 == 1)
                        ++rawPos; // the odd block's pad byte
                    if (rawPos > stream.size())
                        return false;
                    bits.seek(rawPos);
                }
                continue;
            }
            if (blockRemaining == 0) {
                std::uint32_t type = 0;
                std::uint32_t high = 0;
                std::uint32_t low = 0;
                if (!bits.read(3, type) || !bits.read(16, high) || !bits.read(8, low))
                    return false;
                blockType = static_cast<int>(type);
                blockRemaining = (static_cast<std::uint64_t>(high) << 8) | low;
                if (blockType < 1 || blockType > 3 || blockRemaining == 0)
                    return false;
                if (blockType == 2) {
                    std::array<std::uint8_t, 8> alignedLengths {};
                    for (std::uint8_t& length : alignedLengths) {
                        std::uint32_t value = 0;
                        if (!bits.read(3, value))
                            return false;
                        length = static_cast<std::uint8_t>(value);
                    }
                    if (!alignedTree.build(alignedLengths.data(), alignedLengths.size()))
                        return false;
                }
                if (blockType == 1 || blockType == 2) {
                    if (!readLengths(bits, mainLengths.data(), 256)
                        || !readLengths(bits, mainLengths.data() + 256, mainCount - 256)
                        || !readLengths(bits, lengthLengths.data(), lengthLengths.size())
                        || !mainTree.build(mainLengths.data(), mainLengths.size())
                        || !lengthTree.build(lengthLengths.data(), lengthLengths.size()))
                        return false;
                } else {
                    // Uncompressed: padding to a word boundary, the
                    // three recent offsets back as little-endian
                    // dwords, then the raw bytes (a pad byte after
                    // an odd-sized block, skipped when it ends).
                    if (!bits.alignUncompressed())
                        return false;
                    std::size_t at = bits.bytePos();
                    if (stream.size() - at < 12)
                        return false;
                    for (int i = 0; i < 3; ++i)
                        recent[i] = le32(stream.substr(at + 4 * i, 4));
                    at += 12;
                    rawPos = at;
                    rawBlockSize = blockRemaining;
                    continue; // the raw bytes are taken above
                }
            }
            std::uint16_t symbol = 0;
            if (!mainTree.decode(bits, symbol))
                return false;
            if (symbol < 256) {
                out.push_back(static_cast<char>(symbol));
                --blockRemaining;
                continue;
            }
            const int slot = (symbol - 256) / 8;
            const int lengthHead = (symbol - 256) % 8;
            std::uint32_t length = static_cast<std::uint32_t>(lengthHead) + 2;
            if (lengthHead == 7) {
                std::uint16_t extra = 0;
                if (!lengthTree.decode(bits, extra))
                    return false;
                length = 9 + extra;
            }
            std::uint32_t offset = 0;
            if (slot < 3) {
                offset = recent[slot];
                std::swap(recent[0], recent[slot]);
            } else {
                const int footer = footerBits(slot);
                std::uint32_t value = 0;
                if (blockType == 2 && footer >= 3) {
                    std::uint32_t high = 0;
                    std::uint16_t low = 0;
                    if (!bits.read(footer - 3, high) || !alignedTree.decode(bits, low))
                        return false;
                    value = (high << 3) | low;
                } else if (!bits.read(footer, value)) {
                    return false;
                }
                offset = positionBase(slot) + value - 2;
                recent = {offset, recent[0], recent[1]};
            }
            if (offset == 0 || offset > windowBytes || offset > out.size() - resetStart
                || length > blockRemaining)
                return false;
            // Past the frame's end is broken, unless this frame ends
            // at SpanInfo itself: the tail match above.
            if (length > frameEnd - out.size() && frameEnd != span)
                return false;
            const std::size_t take = std::min<std::size_t>(length, frameEnd - out.size());
            const std::size_t from = out.size() - offset;
            for (std::size_t i = 0; i < take; ++i)
                out.push_back(out[from + i]);
            blockRemaining -= length;
        }
        if (intel)
            undoE8(out, frameStart, translationSize);
        ++frame;
        if (out.size() < span && !bits.alignWord())
            return false;
    }
    return out.size() == span;
}

struct Container {
    std::string file;
    std::uint64_t contentOffset = 0;
    std::uint32_t language = 0;
    std::vector<Entry> entries; // directory order
    int plainSection = -1;
    int compressedSection = -1;
    int sectionCount = 0;
};

// Whether an entry lies in `section` (-1: no such section). The
// directory's section number is an encint and may be huge; compared
// whole, never narrowed to the int the section table counts in.
bool inSection(const Entry& entry, int section)
{
    return section >= 0 && entry.section == static_cast<std::uint64_t>(section);
}

// An entry's bytes in the plain section, checked inside the file.
// False: the entry is not there to read (wrong section, out of
// bounds) -- the caller says what that means for its kind.
bool plainBytes(const Container& container, const Entry& entry, std::string_view& bytes)
{
    if (!inSection(entry, container.plainSection))
        return false;
    const std::uint64_t at = container.contentOffset + entry.offset;
    if (at < container.contentOffset || entry.length > container.file.size()
        || at > container.file.size() - entry.length)
        return false;
    bytes = std::string_view(container.file).substr(
        static_cast<std::size_t>(at), static_cast<std::size_t>(entry.length));
    return true;
}

// The first entry of `key` in the section it is expected in; an entry
// of the same name in another section does not shadow it.
const Entry* findEntry(const Container& container, std::string_view key, int section)
{
    for (const Entry& entry : container.entries) {
        if (entry.key == key && inSection(entry, section))
            return &entry;
    }
    return nullptr;
}

// An entry's bytes in whichever section it lies: plain entries in
// the file, compressed entries a stretch of the decompressed stream
// (offset+length checked inside SpanInfo, as plain entries are
// checked inside the file). False: not there to read -- an unknown
// section, or out of bounds; what that means is the caller's.
bool entryBytes(const Container& container, const Entry& entry,
    const std::string& decompressed, std::uint64_t span, std::string_view& bytes)
{
    if (inSection(entry, container.plainSection))
        return plainBytes(container, entry, bytes);
    if (container.compressedSection < 0
        || !inSection(entry, container.compressedSection)
        || entry.offset > span || entry.length > span - entry.offset
        || entry.offset > decompressed.size()
        || entry.length > decompressed.size() - entry.offset)
        return false;
    bytes = std::string_view(decompressed).substr(
        static_cast<std::size_t>(entry.offset), static_cast<std::size_t>(entry.length));
    return true;
}

// An internal entry (/#SYSTEM, /$FIftiMain, ::DataSpace/...): never
// a page, never a picture.
bool internalName(std::string_view name)
{
    return name.starts_with("/#") || name.starts_with("/$")
        || name.starts_with("::");
}

int hexDigit(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

// A picture's src as a container path: resolved against the page's
// directory (a leading '/' against the root), '.' and '..' folded,
// query and fragment dropped, %XX decoded (an invalid % stands as
// it is). False when '..' would climb out of the root: an external
// picture, not a lookup outside the help.
bool resolvePicturePath(std::string_view pageName, std::string_view src, std::string& out)
{
    const std::size_t cut = src.find_first_of("#?");
    if (cut != std::string_view::npos)
        src = src.substr(0, cut);
    std::string decoded;
    decoded.reserve(src.size());
    for (std::size_t i = 0; i < src.size(); ++i) {
        if (src[i] == '%' && i + 2 < src.size() && hexDigit(src[i + 1]) >= 0
            && hexDigit(src[i + 2]) >= 0) {
            decoded.push_back(static_cast<char>(hexDigit(src[i + 1]) * 16 + hexDigit(src[i + 2])));
            i += 2;
        } else {
            decoded.push_back(src[i]);
        }
    }
    if (decoded.find('\0') != std::string::npos)
        return false;
    std::vector<std::string_view> parts;
    const auto fold = [&](std::string_view path) {
        std::size_t start = 0;
        while (start <= path.size()) {
            std::size_t end = path.find_first_of("/\\", start);
            if (end == std::string_view::npos)
                end = path.size();
            const std::string_view part = path.substr(start, end - start);
            if (part == "..") {
                if (parts.empty())
                    return false;
                parts.pop_back();
            } else if (!part.empty() && part != ".") {
                parts.push_back(part);
            }
            start = end + 1;
        }
        return true;
    };
    if (decoded.starts_with('/') || decoded.starts_with('\\')) {
        if (!fold(decoded))
            return false;
    } else {
        std::string_view dir = pageName;
        if (!dir.empty() && dir.front() == '/')
            dir.remove_prefix(1);
        const std::size_t slash = dir.find_last_of('/');
        if (slash != std::string_view::npos && !fold(dir.substr(0, slash)))
            return false;
        if (!fold(decoded))
            return false;
    }
    out.clear();
    for (const std::string_view part : parts) {
        if (!out.empty())
            out.push_back('/');
        out.append(part);
    }
    return true;
}

// One table-of-contents entry as the .hhc names it: a heading text,
// the page it points at (empty for a folder heading), and its
// nesting level (1 at the top list).
struct TocEntry {
    std::string name;
    std::string local;
    int level = 1;
};

void appendUtf8(std::string& out, std::uint32_t code)
{
    if (code < 0x80) {
        out.push_back(static_cast<char>(code));
    } else if (code < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (code >> 6)));
        out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
    } else if (code < 0x10000) {
        out.push_back(static_cast<char>(0xE0 | (code >> 12)));
        out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (code >> 18)));
        out.push_back(static_cast<char>(0x80 | ((code >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
    }
}

// An attribute value with its entities read: the five named ones,
// &nbsp; as a space, numeric ones by code point. An entity that is
// none of those stands as written.
std::string tocText(std::string_view value)
{
    std::string out;
    out.reserve(value.size());
    for (std::size_t i = 0; i < value.size();) {
        if (value[i] != '&') {
            out.push_back(value[i++]);
            continue;
        }
        const std::size_t semi = value.find(';', i + 1);
        if (semi == std::string_view::npos || semi - i > 10) {
            out.push_back(value[i++]);
            continue;
        }
        const std::string_view entity = value.substr(i + 1, semi - i - 1);
        std::string folded(entity);
        for (char& c : folded)
            c = lower(c);
        if (folded == "amp" || folded == "lt" || folded == "gt" || folded == "quot"
            || folded == "apos" || folded == "nbsp") {
            out.push_back(folded == "amp" ? '&'
                    : folded == "lt"     ? '<'
                    : folded == "gt"     ? '>'
                    : folded == "quot"   ? '"'
                    : folded == "apos"   ? '\''
                                         : ' ');
            i = semi + 1;
            continue;
        }
        if (entity.size() > 1 && entity.front() == '#') {
            std::uint32_t code = 0;
            bool digits = true;
            const bool hex = entity.size() > 2 && (entity[1] == 'x' || entity[1] == 'X');
            for (std::size_t at = hex ? 2 : 1; at < entity.size() && digits; ++at) {
                const int digit = hexDigit(entity[at]);
                digits = digit >= 0 && (hex || digit < 10);
                code = code * (hex ? 16u : 10u) + static_cast<std::uint32_t>(digit);
                digits = digits && code <= 0x10FFFF;
            }
            if (digits && code != 0 && !(code >= 0xD800 && code <= 0xDFFF)) {
                appendUtf8(out, code);
                i = semi + 1;
                continue;
            }
        }
        out.push_back(value[i++]);
    }
    // Trimmed, runs of blanks one space: a heading, not a layout.
    std::string made;
    bool blank = true;
    for (const char c : out) {
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            blank = true;
            continue;
        }
        if (blank && !made.empty())
            made.push_back(' ');
        blank = false;
        made.push_back(c);
    }
    return made;
}

// The .hhc sitemap: nested <UL> lists of <OBJECT type="text/sitemap">
// entries, each carrying Name and Local <param>s in either order.
// The list nesting is the level. False when the sitemap will not
// read as one (no entries, past the entry or depth caps): the caller
// falls back to the plain page order, never a failure. An entry
// whose name and local are both empty names nothing and is passed
// over; an unclosed object at the end is dropped, what read stands.
bool parseToc(std::string_view text, std::vector<TocEntry>& out)
{
    out.clear();
    int depth = 0;
    bool inObject = false;
    bool sitemap = false;
    int objectLevel = 1;
    std::string name;
    std::string local;
    std::size_t at = 0;
    while (at < text.size()) {
        const std::size_t open = text.find('<', at);
        if (open == std::string_view::npos)
            break;
        std::size_t pos = open + 1;
        const bool closing = pos < text.size() && text[pos] == '/';
        if (closing)
            ++pos;
        const std::size_t nameStart = pos;
        while (pos < text.size()
            && ((text[pos] >= 'a' && text[pos] <= 'z') || (text[pos] >= 'A' && text[pos] <= 'Z')
                || (text[pos] >= '0' && text[pos] <= '9')))
            ++pos;
        std::string tag(text.substr(nameStart, pos - nameStart));
        for (char& c : tag)
            c = lower(c);
        // Attributes to the tag's end, quotes honoured.
        std::vector<std::pair<std::string, std::string>> attributes;
        bool ended = false;
        while (pos < text.size()) {
            while (pos < text.size()
                && (text[pos] == ' ' || text[pos] == '\t' || text[pos] == '\r' || text[pos] == '\n'))
                ++pos;
            if (pos >= text.size())
                break;
            if (text[pos] == '>') {
                ++pos;
                ended = true;
                break;
            }
            if (text[pos] == '/') {
                ++pos;
                continue;
            }
            const std::size_t attrStart = pos;
            while (pos < text.size() && text[pos] != '=' && text[pos] != '>' && text[pos] != ' '
                && text[pos] != '\t' && text[pos] != '\r' && text[pos] != '\n' && text[pos] != '/')
                ++pos;
            std::string attr(text.substr(attrStart, pos - attrStart));
            for (char& c : attr)
                c = lower(c);
            while (pos < text.size() && (text[pos] == ' ' || text[pos] == '\t'))
                ++pos;
            std::string value;
            if (pos < text.size() && text[pos] == '=') {
                ++pos;
                while (pos < text.size() && (text[pos] == ' ' || text[pos] == '\t'))
                    ++pos;
                if (pos < text.size() && (text[pos] == '"' || text[pos] == '\'')) {
                    const char quote = text[pos++];
                    const std::size_t valueStart = pos;
                    while (pos < text.size() && text[pos] != quote)
                        ++pos;
                    value = std::string(text.substr(valueStart, pos - valueStart));
                    if (pos < text.size())
                        ++pos;
                } else {
                    const std::size_t valueStart = pos;
                    while (pos < text.size() && text[pos] != '>' && text[pos] != ' '
                        && text[pos] != '\t' && text[pos] != '\r' && text[pos] != '\n')
                        ++pos;
                    value = std::string(text.substr(valueStart, pos - valueStart));
                }
            }
            if (!attr.empty())
                attributes.emplace_back(std::move(attr), std::move(value));
        }
        if (!ended)
            break; // a tag the file ends inside: what read stands
        at = pos;
        const auto attribute = [&](std::string_view wanted) -> std::string {
            for (const auto& [attr, value] : attributes) {
                if (attr == wanted)
                    return value;
            }
            return {};
        };
        if (tag == "ul") {
            if (closing) {
                if (depth > 0)
                    --depth;
            } else if (++depth > kMaxTocDepth) {
                return false;
            }
        } else if (tag == "object" && !closing) {
            inObject = true;
            const std::string type = attribute("type");
            sitemap = type.empty() || foldedEqual(type, "text/sitemap");
            objectLevel = std::max(depth, 1);
            name.clear();
            local.clear();
        } else if (tag == "object" && closing) {
            if (inObject && sitemap && (!name.empty() || !local.empty())) {
                if (out.size() >= kMaxTocEntries)
                    return false;
                out.push_back({name, local, objectLevel});
            }
            inObject = false;
            sitemap = false;
        } else if (tag == "param" && inObject && sitemap) {
            const std::string param = attribute("name");
            const std::string value = attribute("value");
            if (value.size() > 4096)
                continue;
            if (foldedEqual(param, "Name"))
                name = tocText(value);
            else if (foldedEqual(param, "Local"))
                local = tocText(value);
        }
    }
    return !out.empty();
}

} // namespace

Status extractChmStruct(Source& source, unsigned codePage, structproto::Document& out)
{
    out = {};
    Container container;
    container.file.assign(static_cast<std::size_t>(source.size()), '\0');
    container.file.resize(source.read(0, container.file.data(), container.file.size()));
    const std::string_view file(container.file);
    if (file.size() < 96 || !file.starts_with("ITSF"))
        return Status::Unsupported;
    const std::uint32_t version = le32(file.substr(4, 4));
    if (version != 2 && version != 3)
        return Status::Unsupported;
    const std::uint32_t headerLength = le32(file.substr(8, 4));
    container.language = le32(file.substr(20, 4));
    const std::uint64_t section0Offset = le64(file.substr(56, 8));
    const std::uint64_t section0Length = le64(file.substr(64, 8));
    const std::uint64_t directoryOffset = le64(file.substr(72, 8));
    const std::uint64_t directoryLength = le64(file.substr(80, 8));
    container.contentOffset = le64(file.substr(88, 8));
    const auto inside = [&](std::uint64_t offset, std::uint64_t length) {
        return length <= file.size() && offset <= file.size() - length;
    };
    if (headerLength < 96 || headerLength > file.size() || !inside(section0Offset, section0Length)
        || !inside(directoryOffset, directoryLength) || container.contentOffset > file.size())
        return Status::Broken;

    // The directory: an ITSP header, then chunks -- PMGI index
    // chunks and PMGL leaf chunks naming the entries.
    if (directoryLength < 84)
        return Status::Broken;
    const std::string_view directory = file.substr(
        static_cast<std::size_t>(directoryOffset), static_cast<std::size_t>(directoryLength));
    if (!directory.starts_with("ITSP") || le32(directory.substr(4, 4)) != 1
        || le32(directory.substr(8, 4)) != 84)
        return Status::Broken;
    const std::uint32_t chunkSize = le32(directory.substr(16, 4));
    const std::uint32_t chunkCount = le32(directory.substr(44, 4));
    if (chunkSize < 1024 || chunkSize > 16384 || (chunkSize & (chunkSize - 1)) != 0
        || static_cast<std::uint64_t>(chunkCount) * chunkSize > kMaxDirectoryBytes
        || directoryLength < 84ull + static_cast<std::uint64_t>(chunkCount) * chunkSize
        || directoryLength > 84ull + static_cast<std::uint64_t>(chunkCount + 1) * chunkSize)
        return Status::Broken;

    const unsigned mapped = languageCodePage(container.language);
    unsigned effectivePage = codePage;
    if (mapped != 0 && !decodeCodePage("\x41", mapped).empty())
        effectivePage = mapped;

    // Every PMGL chunk is scanned in chunk order, not walked by the
    // header's first-PMGL index and the chunks' next links: that
    // chain is not the whole directory in every generator's shape
    // (a depth-2 help from one names chunk 1 first while chunk 0,
    // prev -1, still carries the NameList and more), and the index
    // chunks between the leaves are simply not leaves. The caps
    // above (directory bytes, entry count) bound the scan as they
    // bounded the chain.
    std::size_t skippedNames = 0;
    for (std::uint32_t chunk = 0; chunk < chunkCount; ++chunk) {
        const std::string_view at = directory.substr(84 + static_cast<std::size_t>(chunk) * chunkSize, chunkSize);
        if (!at.starts_with("PMGL"))
            continue;
        const std::uint32_t freeSpace = le32(at.substr(4, 4));
        if (freeSpace > chunkSize - 20)
            return Status::Broken;
        const std::string_view entries = at.substr(20, chunkSize - 20 - freeSpace);
        std::size_t pos = 0;
        while (pos < entries.size()) {
            std::uint64_t nameLength = 0;
            std::uint64_t section = 0;
            std::uint64_t offset = 0;
            std::uint64_t length = 0;
            if (!readEncint(entries, pos, nameLength) || nameLength > kMaxNameBytes
                || nameLength > entries.size() - pos)
                return Status::Broken;
            const std::string_view rawName = entries.substr(pos, static_cast<std::size_t>(nameLength));
            pos += static_cast<std::size_t>(nameLength);
            if (!readEncint(entries, pos, section) || !readEncint(entries, pos, offset)
                || !readEncint(entries, pos, length))
                return Status::Broken;
            if (container.entries.size() >= kMaxEntries)
                return Status::Broken;
            if (rawName.find('\0') != std::string_view::npos) {
                ++skippedNames; // a name that cannot be a name: skipped, counted
                continue;
            }
            Entry entry;
            entry.name = validUtf8(rawName) ? std::string(rawName) : codePageUtf8(rawName, effectivePage);
            if (entry.name.empty())
                entry.name = std::string(rawName);
            entry.key = keyOf(entry.name);
            entry.section = section;
            entry.offset = offset;
            entry.length = length;
            container.entries.push_back(std::move(entry));
        }
    }
    (void)skippedNames;

    // The section table: ::DataSpace/NameList, itself in section 0.
    const Entry* nameList = findEntry(container, "::dataspace/namelist", 0);
    std::string_view nameListBytes;
    if (nameList == nullptr)
        return Status::Broken;
    {
        // Its bytes are plain-section bytes by position, before the
        // sections have names: contentOffset + offset, checked.
        const std::uint64_t at = container.contentOffset + nameList->offset;
        if (at < container.contentOffset || nameList->length > file.size()
            || at > file.size() - nameList->length)
            return Status::Broken;
        nameListBytes = file.substr(static_cast<std::size_t>(at), static_cast<std::size_t>(nameList->length));
    }
    if (nameListBytes.size() < 4)
        return Status::Broken;
    const std::uint16_t sectionCount = le16(nameListBytes.substr(2, 2));
    if (sectionCount == 0 || sectionCount > 8)
        return Status::Broken;
    container.sectionCount = sectionCount;
    {
        std::size_t pos = 4;
        for (int i = 0; i < sectionCount; ++i) {
            if (nameListBytes.size() - pos < 2)
                return Status::Broken;
            const std::uint16_t chars = le16(nameListBytes.substr(pos, 2));
            pos += 2;
            if (nameListBytes.size() - pos < static_cast<std::size_t>(chars) * 2 + 2)
                return Status::Broken;
            std::u16string name;
            for (std::uint16_t c = 0; c < chars; ++c)
                name.push_back(le16(nameListBytes.substr(pos + 2 * c, 2)));
            pos += static_cast<std::size_t>(chars) * 2 + 2; // the name and its NUL
            const std::string utf8 = utf16ToUtf8(name);
            if (foldedEqual(utf8, "Uncompressed"))
                container.plainSection = i;
            else if (foldedEqual(utf8, "MSCompressed"))
                container.compressedSection = i;
        }
    }

    const bool hasCompressedEntries = container.compressedSection >= 0
        && std::any_of(container.entries.begin(), container.entries.end(), [&](const Entry& entry) {
               return inSection(entry, container.compressedSection);
           });

    // The compressed stream, decompressed whole and checked: its
    // pages, its #SYSTEM and its pictures are stretches of it, and
    // a stream that will not decompress makes the whole help
    // broken, not half of it shown.
    std::string decompressed;
    std::uint64_t span = 0;
    if (hasCompressedEntries) {
        const Entry* content = findEntry(
            container, "::dataspace/storage/mscompressed/content", container.plainSection);
        const Entry* control = findEntry(
            container, "::dataspace/storage/mscompressed/controldata", container.plainSection);
        const Entry* spanInfo = findEntry(
            container, "::dataspace/storage/mscompressed/spaninfo", container.plainSection);
        std::string_view controlBytes;
        std::string_view spanBytes;
        if (content == nullptr || control == nullptr || spanInfo == nullptr
            || !plainBytes(container, *control, controlBytes)
            || !plainBytes(container, *spanInfo, spanBytes)
            || controlBytes.size() < 28 || spanBytes.size() != 8)
            return Status::Broken;
        span = le64(spanBytes);
        if (span > kMaxDecompressed)
            return Status::Unsupported; // too large to read whole, said as such
        if (le32(controlBytes.substr(0, 4)) != 6 || controlBytes.substr(4, 4) != "LZXC")
            return Status::Broken;
        const std::uint32_t controlVersion = le32(controlBytes.substr(8, 4));
        if (controlVersion != 1 && controlVersion != 2)
            return Status::Unsupported;
        // Version 1 counts the reset interval and the window in
        // bytes, version 2 in 32,768-byte blocks. The cache size
        // names no decoder state and is not read.
        const std::uint64_t unit = controlVersion == 2 ? kFrameBytes : 1;
        const std::uint64_t resetBytes = static_cast<std::uint64_t>(le32(controlBytes.substr(12, 4))) * unit;
        const std::uint64_t windowBytes = static_cast<std::uint64_t>(le32(controlBytes.substr(16, 4))) * unit;
        if (resetBytes == 0 || resetBytes % kFrameBytes != 0
            || resetBytes / kFrameBytes > 1024)
            return Status::Broken;
        int windowBits = 0;
        for (int bits = 15; bits <= 21; ++bits) {
            if (windowBytes == (std::uint64_t {1} << bits))
                windowBits = bits;
        }
        if (windowBits == 0)
            return Status::Broken;
        // The stream's bytes, strictly inside the file as every
        // internal entry's are: a declared length past the file's
        // end is broken, not clamped to what is there.
        std::string_view stream;
        if (!plainBytes(container, *content, stream))
            return Status::Broken;
        // The ResetTable, when it is there to read, is checked and
        // otherwise ignored: the stream is decompressed whole, never
        // addressed by it.
        if (const Entry* reset = findEntry(container,
                "::dataspace/storage/mscompressed/transform/"
                "{7fc28940-9d31-11d0-9b27-00a0c91e9c7c}/instancedata/resettable",
                container.plainSection)) {
            std::string_view resetBytes;
            if (plainBytes(container, *reset, resetBytes) && resetBytes.size() >= 40
                && le32(resetBytes.substr(0, 4)) == 2 && le32(resetBytes.substr(8, 4)) == 8
                && le32(resetBytes.substr(12, 4)) == 40
                && le64(resetBytes.substr(16, 8)) == span
                && le32(resetBytes.substr(32, 4)) == kFrameBytes) {
                const std::uint32_t resetEntries = le32(resetBytes.substr(4, 4));
                std::uint64_t previous = 0;
                for (std::uint32_t i = 0; i < resetEntries; ++i) {
                    const std::size_t atEntry = 40 + static_cast<std::size_t>(i) * 8;
                    if (atEntry + 8 > resetBytes.size())
                        break;
                    const std::uint64_t entryAt = le64(resetBytes.substr(atEntry, 8));
                    if (entryAt < previous || entryAt > stream.size())
                        break; // a table that does not check out is ignored whole
                    previous = entryAt;
                }
            }
        }
        if (span == 0
            || !decompressLzx(stream, span, windowBits,
                static_cast<std::uint32_t>(resetBytes / kFrameBytes), decompressed))
            return Status::Broken;
    }

    // #SYSTEM, in either section: the title and the default page.
    // Missing or unreadable is no title and no default, never a
    // failure. The first entry of the name in a section it may lie
    // in is the one read; one in no such section does not shadow it.
    std::string title;
    std::string defaultPage;
    std::string tocFile;
    const Entry* system = nullptr;
    for (const Entry& entry : container.entries) {
        if (entry.key == "#system"
            && (inSection(entry, container.plainSection)
                || inSection(entry, container.compressedSection))) {
            system = &entry;
            break;
        }
    }
    if (system != nullptr) {
        std::string_view bytes;
        if (system->length <= kMaxSystemBytes
            && entryBytes(container, *system, decompressed, span, bytes)
            && bytes.size() >= 4) {
            std::size_t pos = 4;
            while (bytes.size() - pos >= 4) {
                const std::uint16_t code = le16(bytes.substr(pos, 2));
                const std::uint16_t length = le16(bytes.substr(pos + 2, 2));
                pos += 4;
                if (length > bytes.size() - pos)
                    break; // out of bounds: what was read stands
                const std::string_view value = bytes.substr(pos, length);
                pos += length;
                std::string_view trimmed = value;
                while (!trimmed.empty() && trimmed.back() == '\0')
                    trimmed.remove_suffix(1);
                if (code == 0)
                    tocFile = codePageUtf8(trimmed, effectivePage);
                else if (code == 2)
                    defaultPage = codePageUtf8(trimmed, effectivePage);
                else if (code == 3)
                    title = codePageUtf8(trimmed, effectivePage);
            }
        }
    }

    // The pages: .htm/.html entries that are not internal, directory
    // order, a repeated name's first entry only, the default page
    // first when #SYSTEM names one of them.
    std::vector<const Entry*> pages;
    std::unordered_set<std::string> seen;
    for (const Entry& entry : container.entries) {
        if (internalName(entry.name))
            continue;
        const std::string& key = entry.key;
        if (!key.ends_with(".htm") && !key.ends_with(".html"))
            continue;
        if (!seen.insert(key).second)
            continue;
        pages.push_back(&entry);
    }
    if (pages.empty())
        return Status::NoText;

    // Entries by key, a repeated name's first only, for a picture's
    // src and a contents entry's local to resolve to.
    std::unordered_map<std::string, const Entry*> byKey;
    for (const Entry& entry : container.entries)
        byKey.emplace(entry.key, &entry);
    std::unordered_map<std::string, const Entry*> pageByKey;
    for (const Entry* page : pages)
        pageByKey.emplace(page->key, page);

    // The table of contents: the .hhc #SYSTEM names when it is there
    // to read, else the first .hhc entry in directory order (the
    // only one, usually). Either section may hold it; missing,
    // unreadable or unparsable is the plain order below, never a
    // failure. A listed page shows under a heading block carrying
    // its contents name and level (the page's own <title> then not
    // repeated); a folder entry with no page is that heading alone;
    // a page the contents does not list follows in directory order
    // under its chapter path, its title a heading as before. A
    // contents entry pointing at no page in the help is skipped and
    // counted in a note; one pointing at a page already shown (an
    // anchor into it, usually) does not show it twice.
    struct Show {
        const Entry* page = nullptr; // null: a folder heading alone
        std::string heading;
        int level = 0; // a contents level; 0: a chapter path instead
    };
    std::vector<Show> order;
    std::size_t tocMissing = 0;
    {
        const Entry* toc = nullptr;
        if (!tocFile.empty()) {
            std::string resolved;
            if (resolvePicturePath("/", tocFile, resolved)) {
                const auto found = byKey.find(keyOf(resolved));
                if (found != byKey.end() && found->second->key.ends_with(".hhc")
                    && !internalName(found->second->name))
                    toc = found->second;
            }
        }
        if (toc == nullptr) {
            for (const Entry& entry : container.entries) {
                if (entry.key.ends_with(".hhc") && !internalName(entry.name)) {
                    toc = &entry;
                    break;
                }
            }
        }
        std::vector<TocEntry> entries;
        std::string_view tocBytes;
        if (toc != nullptr && toc->length <= kMaxTocBytes
            && entryBytes(container, *toc, decompressed, span, tocBytes)
            && parseToc(utf16ToUtf8(decodeText(tocBytes, effectivePage, true)), entries)) {
            std::unordered_set<std::string> listed;
            std::vector<Show> made;
            std::size_t missing = 0;
            for (const TocEntry& entry : entries) {
                const int level = std::clamp(entry.level, 1, 6);
                if (entry.local.empty()) {
                    if (!entry.name.empty())
                        made.push_back({nullptr, entry.name, level});
                    continue;
                }
                std::string resolved;
                const Entry* page = nullptr;
                if (resolvePicturePath(toc->name, entry.local, resolved)) {
                    const auto found = pageByKey.find(keyOf(resolved));
                    if (found != pageByKey.end())
                        page = found->second;
                }
                if (page == nullptr) {
                    ++missing;
                    continue;
                }
                if (!listed.insert(page->key).second)
                    continue;
                std::string heading = entry.name;
                if (heading.empty()) {
                    heading = page->name;
                    if (!heading.empty() && heading.front() == '/')
                        heading.erase(heading.begin());
                }
                made.push_back({page, heading, level});
            }
            if (!listed.empty()) {
                order = std::move(made);
                tocMissing = missing;
                for (const Entry* page : pages) {
                    if (!listed.contains(page->key))
                        order.push_back({page, {}, 0});
                }
            }
        }
    }
    if (order.empty()) {
        if (!defaultPage.empty()) {
            const std::string wanted = keyOf(defaultPage);
            const auto at = std::find_if(pages.begin(), pages.end(),
                [&](const Entry* page) { return page->key == wanted; });
            if (at != pages.end() && at != pages.begin())
                std::rotate(pages.begin(), at, at + 1);
        }
        for (const Entry* page : pages)
            order.push_back({page, {}, 0});
    }

    structproto::Builder made;
    StructImages images(made);
    if (!title.empty())
        made.add(Kind::Heading, 1, title);
    std::uint64_t pageTotal = 0;
    std::size_t shown = 0;
    std::size_t unreadable = 0;
    bool anyContent = false; // a page's blocks, or a note saying why none
    bool missingNoted = false;
    for (const Show& show : order) {
        if (show.page == nullptr) {
            made.add(Kind::Heading, static_cast<std::uint8_t>(show.level), show.heading);
            continue;
        }
        const Entry* page = show.page;
        if (shown >= kMaxPages) {
            made.document().truncated = true;
            break;
        }
        ++shown;
        if (show.level > 0) {
            made.add(Kind::Heading, static_cast<std::uint8_t>(show.level), show.heading);
        } else {
            if (tocMissing > 0 && !missingNoted) {
                missingNoted = true;
                made.add(Kind::Note, 0,
                    "\xEF\xBC\x88\xE7\x9B\xAE\xE5\xBD\x95\xE4\xB8\xAD\xE6\x9C\x89 "
                    + std::to_string(tocMissing)
                    + " \xE9\xA1\xB5\xE4\xB8\x8D\xE5\x9C\xA8\xE6\x96\x87\xE4\xBB\xB6"
                      "\xE4\xB8\xAD\xEF\xBC\x8C\xE5\xB7\xB2\xE8\xB7\xB3\xE8\xBF\x87"
                      "\xEF\xBC\x89"); // （目录中有 N 页不在文件中，已跳过）
            }
            std::string chapter = page->name;
            if (!chapter.empty() && chapter.front() == '/')
                chapter.erase(chapter.begin());
            made.add(Kind::Chapter, 0, chapter);
        }
        std::string_view bytes;
        if (!entryBytes(container, *page, decompressed, span, bytes)) {
            ++unreadable;
            anyContent = true;
            made.add(Kind::Note, 0,
                "\xEF\xBC\x88\xE8\xBF\x99\xE4\xB8\x80\xE9\xA1\xB5\xE6\xB2\xA1\xE8\x83\xBD"
                "\xE8\xAF\xBB\xE5\x87\xBA\xEF\xBC\x89"); // （这一页没能读出）
            continue;
        }
        if (bytes.size() > kMaxPageBytes || pageTotal + bytes.size() > kMaxPageTotal) {
            made.document().truncated = true;
            anyContent = true;
            made.add(Kind::Note, 0,
                "\xEF\xBC\x88\xE8\xBF\x99\xE4\xB8\x80\xE9\xA1\xB5\xE8\xB6\x85\xE8\xBF\x87"
                "\xE4\xB8\x8A\xE9\x99\x90\xEF\xBC\x8C\xE6\x9C\xAA\xE6\x98\xBE\xE7\xA4\xBA"
                "\xEF\xBC\x89"); // （这一页超过上限，未显示）
            continue;
        }
        pageTotal += bytes.size();
        // A picture in the page: its src resolved inside the
        // container and matched to an entry (never fetched, never
        // read from outside the help, an internal entry never a
        // picture); a data: picture in place; anything else a
        // placeholder in place.
        const StructImageFn picture = [&](std::string_view src, std::string_view) -> StructImageRef {
            while (!src.empty() && (src.front() == ' ' || src.front() == '\t'))
                src.remove_prefix(1);
            while (!src.empty() && (src.back() == ' ' || src.back() == '\t'))
                src.remove_suffix(1);
            if (src.empty())
                return StructImages::placeholder(ImageReason::None);
            std::string foldedSrc(src.substr(0, std::min<std::size_t>(src.size(), 5)));
            for (char& c : foldedSrc)
                c = lower(c);
            if (foldedSrc == "data:")
                return webImage(images, src);
            if (src.starts_with("//") || src.starts_with("\\\\"))
                return StructImages::placeholder(ImageReason::External);
            const std::size_t colon = src.find(':');
            const std::size_t slash = src.find_first_of("/\\?#");
            if (colon != std::string_view::npos && colon > 0
                && (slash == std::string_view::npos || colon < slash)
                && ((src[0] >= 'a' && src[0] <= 'z') || (src[0] >= 'A' && src[0] <= 'Z'))) {
                bool scheme = true;
                for (std::size_t i = 1; i < colon; ++i) {
                    const char c = src[i];
                    scheme = scheme && ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
                        || (c >= '0' && c <= '9') || c == '+' || c == '-' || c == '.');
                }
                if (scheme)
                    return StructImages::placeholder(ImageReason::External);
            }
            std::string resolved;
            if (!resolvePicturePath(page->name, src, resolved))
                return StructImages::placeholder(ImageReason::External); // out of the root
            const std::string key = keyOf(resolved);
            if (key.starts_with("#") || key.starts_with("$") || key.starts_with("::"))
                return StructImages::placeholder(ImageReason::Failed); // internal, never a picture
            const auto found = byKey.find(key);
            if (found == byKey.end())
                return StructImages::placeholder(ImageReason::Failed); // not in the help
            const Entry& entry = *found->second;
            if (internalName(entry.name))
                return StructImages::placeholder(ImageReason::Failed);
            if (const auto hit = images.cached(key))
                return *hit;
            std::string_view encoded;
            if (!entryBytes(container, entry, decompressed, span, encoded))
                return StructImages::placeholder(ImageReason::Failed);
            return images.addKeyed(key, encoded, entry.name);
        };
        const std::size_t before = made.blocks();
        // A contents-listed page's heading is its contents name; its
        // own <title> would say it again. An unlisted page's title
        // heads it as before.
        extractMarkupStruct(bytes, effectivePage, made, picture, show.level == 0);
        anyContent = anyContent || made.blocks() > before;
    }
    if (tocMissing > 0 && !missingNoted) {
        made.add(Kind::Note, 0,
            "\xEF\xBC\x88\xE7\x9B\xAE\xE5\xBD\x95\xE4\xB8\xAD\xE6\x9C\x89 "
            + std::to_string(tocMissing)
            + " \xE9\xA1\xB5\xE4\xB8\x8D\xE5\x9C\xA8\xE6\x96\x87\xE4\xBB\xB6"
              "\xE4\xB8\xAD\xEF\xBC\x8C\xE5\xB7\xB2\xE8\xB7\xB3\xE8\xBF\x87"
              "\xEF\xBC\x89"); // （目录中有 N 页不在文件中，已跳过）
    }
    if (unreadable == pages.size())
        return Status::Broken; // pages there are, and none of them readable
    if (!anyContent)
        return Status::NoText; // pages there are, and nothing in them to show
    out = made.take();
    return out.blocks.empty() ? Status::NoText : Status::Ok;
}
} // namespace ws::extract
