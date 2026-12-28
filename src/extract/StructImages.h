#pragma once

// The pictures of a structured document (StructProtocol.h), decoded in
// the sandbox: a parser hands over a picture's bytes as they lie in the
// file (a docx media part, an epub manifest entry, an RTF \pict, a .msg
// attachment) and gets back the index of its BGRA pixels in the
// document, or why there is none and a placeholder shows instead. Only
// png/jpeg/gif/bmp are decoded (by WIC, the container checked against
// the bytes' own magic so no other codec is ever reached); webp, tiff,
// emf, wmf and svg are placeholders, said as such. One picture failing
// is a placeholder, never the whole preview. The app never sees the
// encoded bytes.

#include "StructProtocol.h"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

namespace ws::extract {

// A picture in the document, or why there is none.
struct StructImageRef {
    std::int32_t index = -1; // into Document::images; -1: a placeholder
    structproto::ImageReason reason = structproto::ImageReason::None;
};

// One picture's encoded bytes past this are not read for decoding: the
// placeholder says 超上限. (The file itself is at most 64 MiB.)
inline constexpr std::size_t kMaxEncodedImageBytes = 32u << 20;

// Whether a name/media type names a picture kind this preview knows:
// a whitelist kind it decodes, or a known kind it shows as a placeholder
// (webp/tiff/emf/wmf/svg and friends). `hint` is a file name, an
// extension or a media type ("image/png", "media/a.JPG", "svg").
bool structImageHintDecoded(std::string_view hint);
bool structImageHintPlaceholder(std::string_view hint);

class StructImages {
public:
    explicit StructImages(structproto::Builder& out);
    ~StructImages();
    StructImages(const StructImages&) = delete;
    StructImages& operator=(const StructImages&) = delete;

    // The picture in `bytes`, decoded and kept inside the protocol caps
    // (scaled to kMaxImageSide/kMaxImagePixels, at most kMaxImages and
    // kMaxTotalImagePixels in all; past a cap: Omitted). `hint` as above,
    // for a kind the bytes do not name themselves.
    StructImageRef add(std::string_view bytes, std::string_view hint);
    // As add(), remembered under `key` (a part path, a manifest entry):
    // the same picture referenced again is decoded and counted once.
    StructImageRef addKeyed(std::string_view key, std::string_view bytes, std::string_view hint);
    // What addKeyed(key) answered before, if anything: a parser asks
    // before reading the part again.
    std::optional<StructImageRef> cached(std::string_view key) const;

    static StructImageRef placeholder(structproto::ImageReason reason) { return {-1, reason}; }

private:
    structproto::Builder& m_out;
    std::unordered_map<std::string, StructImageRef> m_byKey;
    bool m_comInit = false; // this collector CoInitializeEx'd the thread
};

} // namespace ws::extract
