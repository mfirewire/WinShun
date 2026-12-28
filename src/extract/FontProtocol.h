#pragma once

// What WinShunExtract.exe answers to a request for a font's specimen
// (Protocol.h, kFontMagic: the preview of a .ttf/.otf/.ttc/.woff; the
// request's maxText is the face to draw). The metadata of that face (a
// collection says how many faces it holds in all, and names the first
// kMaxFaceNames of them, so the preview can offer the others) and a
// specimen picture drawn in the sandbox: the app never loads the font. The
// reader is sandboxed, so parse() checks every count and length before
// allocating or copying. Strings are UTF-8; the picture is BGRA, opaque,
// top row first. Qt-free; both the app and the extractor include it.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ws::fontproto {

inline constexpr std::uint32_t kMagic = 0x31465457; // "WTF1"
inline constexpr std::uint32_t kMaxFaces = 1024;
inline constexpr std::uint32_t kMaxFaceNames = 64; // faces named for switching
inline constexpr std::uint32_t kMaxWidth = 1600;
inline constexpr std::uint32_t kMaxHeight = 1000;
inline constexpr std::size_t kMaxNameBytes = 4u << 10; // each of family/subfamily/full name/version
inline constexpr std::uint64_t kMaxPayload
    = std::uint64_t {kMaxWidth} * kMaxHeight * 4 + (64u << 10) + std::uint64_t {kMaxFaceNames} * (kMaxNameBytes + 4);

struct Specimen {
    std::string family;
    std::string subfamily;
    std::string fullName;
    std::string version;
    std::uint32_t faces = 1; // in the file
    std::uint32_t faceIndex = 0; // the face the specimen draws
    std::vector<std::string> faceNames; // of the first kMaxFaceNames faces
    std::uint32_t glyphs = 0;
    std::uint32_t weight = 0; // OS/2 usWeightClass (100..900); 0: not said
    bool italic = false;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::string bgra; // width * height * 4
};

struct Header {
    std::uint32_t magic = kMagic;
    std::uint32_t faces = 1;
    std::uint32_t glyphs = 0;
    std::uint32_t weight = 0;
    std::uint32_t flags = 0; // kItalic
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t faceIndex = 0;
};

inline constexpr std::uint32_t kItalic = 1;

static_assert(sizeof(Header) == 32);

inline std::string serialize(const Specimen& specimen)
{
    std::string out;
    const auto appendPod = [&](const auto& value) {
        out.append(reinterpret_cast<const char*>(&value), sizeof value);
    };
    const auto appendText = [&](std::string_view text) {
        text = text.substr(0, std::min(text.size(), kMaxNameBytes));
        appendPod(static_cast<std::uint32_t>(text.size()));
        out.append(text);
    };
    Header header;
    header.faces = std::clamp(specimen.faces, 1u, kMaxFaces);
    header.glyphs = specimen.glyphs;
    header.weight = specimen.weight;
    header.flags = specimen.italic ? kItalic : 0;
    header.width = specimen.width;
    header.height = specimen.height;
    header.faceIndex = specimen.faceIndex;
    appendPod(header);
    appendText(specimen.family);
    appendText(specimen.subfamily);
    appendText(specimen.fullName);
    appendText(specimen.version);
    const std::size_t names = std::min<std::size_t>(specimen.faceNames.size(), kMaxFaceNames);
    appendPod(static_cast<std::uint32_t>(names));
    for (std::size_t i = 0; i < names; ++i)
        appendText(specimen.faceNames[i]);
    out.append(specimen.bgra);
    return out;
}

inline std::optional<Specimen> parse(std::string_view payload)
{
    std::size_t at = 0;
    const auto takePod = [&](auto& value) {
        if (payload.size() - at < sizeof value)
            return false;
        std::memcpy(&value, payload.data() + at, sizeof value);
        at += sizeof value;
        return true;
    };
    const auto takeText = [&](std::string& out) {
        std::uint32_t bytes = 0;
        if (!takePod(bytes) || bytes > kMaxNameBytes || payload.size() - at < bytes)
            return false;
        out.assign(payload.data() + at, bytes);
        at += bytes;
        return true;
    };
    Header header;
    if (payload.size() > kMaxPayload || !takePod(header) || header.magic != kMagic || header.faces == 0
        || header.faces > kMaxFaces || header.faceIndex >= header.faces || header.width == 0 || header.height == 0
        || header.width > kMaxWidth || header.height > kMaxHeight || header.weight > 1000)
        return std::nullopt;
    Specimen specimen;
    specimen.faces = header.faces;
    specimen.faceIndex = header.faceIndex;
    specimen.glyphs = header.glyphs;
    specimen.weight = header.weight;
    specimen.italic = (header.flags & kItalic) != 0;
    specimen.width = header.width;
    specimen.height = header.height;
    if (!takeText(specimen.family) || !takeText(specimen.subfamily) || !takeText(specimen.fullName)
        || !takeText(specimen.version))
        return std::nullopt;
    std::uint32_t names = 0;
    if (!takePod(names) || names > kMaxFaceNames)
        return std::nullopt;
    specimen.faceNames.resize(names);
    for (std::string& name : specimen.faceNames) {
        if (!takeText(name))
            return std::nullopt;
    }
    const std::size_t pixels = std::size_t {header.width} * header.height * 4;
    if (payload.size() - at != pixels)
        return std::nullopt;
    specimen.bgra.assign(payload.data() + at, pixels);
    return specimen;
}

} // namespace ws::fontproto
