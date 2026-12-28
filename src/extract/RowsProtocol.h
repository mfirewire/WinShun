#pragma once

// What WinShunExtract.exe answers to a request for a text file's rows
// (Protocol.h, kRowsMagic: the tree preview of a .json/.jsonc/.yaml/.yml
// file and the timeline preview of a subtitle .srt/.vtt/.ass/.lrc): a
// list of rows, each a level, a child count, a key (a tree row's key, or
// a subtitle's time) and a value preview (UTF-8). The untrusted text is
// parsed in the sandbox only; the app receives rows. parse() checks
// every count, level and length before allocating or copying, the text
// is checked to be UTF-8 inside the per-face caps, and a tree's levels
// and child counts must agree with each other. Qt-free; both the app and
// the extractor include it.

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ws::rowsproto {

inline constexpr std::uint32_t kMagic = 0x31525757; // "WWR1"
inline constexpr std::uint64_t kMaxPayload = std::uint64_t {8} << 20;
inline constexpr std::size_t kInputBytes = 1u << 20; // the head of the file read, as the text face
// The tree face (.json/.jsonc/.yaml/.yml).
inline constexpr std::uint32_t kMaxTreeRows = 50'000; // nodes
inline constexpr std::uint8_t kMaxDepth = 64; // levels, the root is level 0
inline constexpr std::size_t kMaxTreeLineChars = 512; // key and value preview together
inline constexpr std::size_t kMaxPreviewChars = 200; // one key, one value preview
// The subtitle face (.srt/.vtt/.ass/.lrc).
inline constexpr std::uint32_t kMaxSubtitleRows = 20'000; // entries
inline constexpr std::size_t kMaxTimeChars = 64; // a row's time label
inline constexpr std::size_t kMaxSubtitleChars = 1'000; // one entry's text

inline constexpr std::uint32_t kTruncated = 1; // a cap cut the rows short
inline constexpr std::uint32_t kInputCut = 2; // the file is longer than the head read
inline constexpr std::uint32_t kLowConfidence = 4; // a YAML shape not read as a tree: no rows, the text face, said

// Which text file the rows are of (the request's argument). The kind is
// the name's, as the preview chose the face by it; the bytes are read as
// that kind or not at all.
enum class Kind : std::uint8_t { Json, Jsonc, Yaml, Srt, Vtt, Ass, Lrc };

inline bool isTree(Kind kind) { return kind == Kind::Json || kind == Kind::Jsonc || kind == Kind::Yaml; }
inline bool isSubtitle(Kind kind) { return !isTree(kind); }

// A tree row's value: a scalar preview, or a container whose children
// follow it. A subtitle row is always Scalar (its text).
enum class Value : std::uint8_t { Scalar, Object, Array };

struct Row {
    std::uint8_t level = 0; // tree nesting, 0 at the root; a subtitle's: 0
    Value value = Value::Scalar;
    std::uint32_t children = 0; // direct children (the rows under it at level + 1)
    std::string key; // UTF-8: a tree row's key ("" at a JSON root, "[3]" in an array), a subtitle's time
    std::string text; // UTF-8: a scalar's preview, or a subtitle's words; a container's: empty
};

struct Rows {
    Kind kind = Kind::Json;
    std::vector<Row> rows;
    bool truncated = false; // a cap cut the rows short: the preview says so
    bool inputCut = false; // the file goes on past the head read: said too
    bool lowConfidence = false; // YAML not read as a tree: rows is empty, the text face is shown and says why
};

struct Header {
    std::uint32_t magic = kMagic;
    std::uint32_t rows = 0;
    std::uint32_t flags = 0; // kTruncated | kInputCut | kLowConfidence
    std::uint8_t kind = 0; // Kind
    std::uint8_t reserved[3] = {};
};

struct RowHeader {
    std::uint8_t level = 0;
    std::uint8_t value = 0; // Value
    std::uint16_t reserved = 0;
    std::uint32_t children = 0;
    std::uint32_t keyBytes = 0;
    std::uint32_t textBytes = 0;
};

static_assert(sizeof(Header) == 16);
static_assert(sizeof(RowHeader) == 16);

namespace detail {

// The length in bytes of the UTF-8 character at `at`, 0 if there is none
// (a stray continuation, an overlong form, a surrogate, past U+10FFFF, or
// cut off at the end). As StructProtocol.h's.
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

// The characters in `text`, or SIZE_MAX when it is not UTF-8.
inline std::size_t utf8Chars(std::string_view text)
{
    std::size_t chars = 0;
    for (std::size_t at = 0; at < text.size();) {
        const std::size_t length = utf8CharBytes(text, at);
        if (length == 0)
            return static_cast<std::size_t>(-1);
        at += length;
        ++chars;
    }
    return chars;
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

inline std::uint32_t maxRows(Kind kind) { return isTree(kind) ? kMaxTreeRows : kMaxSubtitleRows; }

} // namespace detail

inline std::string serialize(const Rows& rows)
{
    std::string out;
    const auto appendPod = [&](const auto& value) {
        out.append(reinterpret_cast<const char*>(&value), sizeof value);
    };
    // Inside the caps whatever the caller built: what is left off is said.
    bool truncated = rows.truncated;
    const bool tree = isTree(rows.kind);
    struct Kept {
        const Row* row;
        std::string_view key;
        std::string_view text;
    };
    std::vector<Kept> kept;
    std::size_t payloadBytes = sizeof(Header);
    for (const Row& row : rows.rows) {
        if (kept.size() >= detail::maxRows(rows.kind)) {
            truncated = true;
            break;
        }
        bool cut = false;
        std::string_view key = detail::firstChars(row.key, tree ? kMaxPreviewChars : kMaxTimeChars, cut);
        std::string_view text = detail::firstChars(row.text, tree ? kMaxPreviewChars : kMaxSubtitleChars, cut);
        if (tree && detail::utf8Chars(key) + detail::utf8Chars(text) > kMaxTreeLineChars) {
            bool ignored = false;
            text = detail::firstChars(text, kMaxTreeLineChars - detail::utf8Chars(key), ignored);
            cut = true;
        }
        if (cut)
            truncated = true;
        const std::size_t bytes = sizeof(RowHeader) + key.size() + text.size();
        if (bytes > kMaxPayload - payloadBytes) {
            truncated = true; // the rest would not fit: left off, and said
            break;
        }
        payloadBytes += bytes;
        kept.push_back({&row, key, text});
    }
    Header header;
    header.rows = static_cast<std::uint32_t>(kept.size());
    header.flags = (truncated ? kTruncated : 0) | (rows.inputCut ? kInputCut : 0)
        | (rows.lowConfidence ? kLowConfidence : 0);
    header.kind = static_cast<std::uint8_t>(rows.kind);
    appendPod(header);
    for (const Kept& entry : kept) {
        RowHeader made;
        made.level = entry.row->level;
        made.value = static_cast<std::uint8_t>(entry.row->value);
        made.children = entry.row->children;
        made.keyBytes = static_cast<std::uint32_t>(entry.key.size());
        made.textBytes = static_cast<std::uint32_t>(entry.text.size());
        appendPod(made);
        out.append(entry.key);
        out.append(entry.text);
    }
    return out;
}

inline std::optional<Rows> parse(std::string_view payload)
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
    if (payload.size() > kMaxPayload || !takePod(header) || header.magic != kMagic
        || header.kind > static_cast<std::uint8_t>(Kind::Lrc)
        || (header.flags & ~(kTruncated | kInputCut | kLowConfidence)) != 0
        || header.reserved[0] != 0 || header.reserved[1] != 0 || header.reserved[2] != 0)
        return std::nullopt;
    Rows rows;
    rows.kind = static_cast<Kind>(header.kind);
    const bool tree = isTree(rows.kind);
    if (header.rows > detail::maxRows(rows.kind))
        return std::nullopt;
    rows.truncated = (header.flags & kTruncated) != 0;
    rows.inputCut = (header.flags & kInputCut) != 0;
    rows.lowConfidence = (header.flags & kLowConfidence) != 0;
    if (rows.lowConfidence && (header.rows != 0 || !tree))
        return std::nullopt; // only a YAML tree declines so, with no rows
    rows.rows.reserve(header.rows);
    for (std::uint32_t i = 0; i < header.rows; ++i) {
        RowHeader made;
        if (!takePod(made) || made.reserved != 0 || made.value > static_cast<std::uint8_t>(Value::Array))
            return std::nullopt;
        if (tree) {
            if (made.level >= kMaxDepth)
                return std::nullopt;
            if (i == 0 && made.level != 0)
                return std::nullopt;
            if (i > 0 && made.level > rows.rows.back().level + 1)
                return std::nullopt; // a level is entered one step at a time
        } else if (made.level != 0 || made.children != 0 || made.value != static_cast<std::uint8_t>(Value::Scalar)) {
            return std::nullopt;
        }
        if (made.children > detail::maxRows(rows.kind))
            return std::nullopt;
        if (made.keyBytes > payload.size() - at || made.textBytes > payload.size() - at - made.keyBytes)
            return std::nullopt;
        const std::string_view key = payload.substr(at, made.keyBytes);
        const std::string_view text = payload.substr(at + made.keyBytes, made.textBytes);
        // Valid UTF-8 inside the caps, checked before the copy.
        const std::size_t keyChars = detail::utf8Chars(key);
        const std::size_t textChars = detail::utf8Chars(text);
        if (keyChars == static_cast<std::size_t>(-1) || textChars == static_cast<std::size_t>(-1))
            return std::nullopt;
        if (tree) {
            if (keyChars > kMaxPreviewChars || textChars > kMaxPreviewChars
                || keyChars + textChars > kMaxTreeLineChars)
                return std::nullopt;
            if (made.value != static_cast<std::uint8_t>(Value::Scalar) && !text.empty())
                return std::nullopt; // a container's preview is its child count, said by the view
        } else if (keyChars > kMaxTimeChars || textChars > kMaxSubtitleChars) {
            return std::nullopt;
        }
        at += made.keyBytes + made.textBytes;
        Row row;
        row.level = made.level;
        row.value = static_cast<Value>(made.value);
        row.children = made.children;
        row.key.assign(key);
        row.text.assign(text);
        rows.rows.push_back(std::move(row));
    }
    if (at != payload.size())
        return std::nullopt;
    if (tree) {
        // The child counts must be the tree the levels describe: each
        // row's direct children are the rows at its level + 1 before the
        // next row at its level or above. Recounted by scanning each
        // subtree: a row is scanned once per ancestor, and the depth is
        // capped, so this stays within rows * kMaxDepth.
        for (std::size_t i = 0; i < rows.rows.size(); ++i) {
            std::uint32_t children = 0;
            for (std::size_t j = i + 1; j < rows.rows.size() && rows.rows[j].level > rows.rows[i].level; ++j) {
                if (rows.rows[j].level == rows.rows[i].level + 1)
                    ++children;
            }
            if (children != rows.rows[i].children)
                return std::nullopt;
            if (rows.rows[i].value == Value::Scalar && children != 0)
                return std::nullopt; // a scalar has no children; a container may be empty
        }
    }
    return rows;
}

} // namespace ws::rowsproto
