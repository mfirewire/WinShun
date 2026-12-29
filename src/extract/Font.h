#pragma once

#include "FontProtocol.h"
#include "Protocol.h"
#include "Source.h"

#include <cstdint>
#include <string>
#include <string_view>

namespace ws::extract {

using extractproto::Status;

// A font (.ttf/.otf/.ttc/.woff) as one face's specimen and metadata, drawn
// by DirectWrite from the file's bytes in memory: for the preview. The
// face drawn is `faceIndex` (0-based; past the file's faces is
// Unsupported); how many faces the file holds is said
// (fontproto::Specimen::faces) and the first ones are named, so the
// preview can offer the others. A WOFF is first rebuilt into its sfnt
// (woffToSfnt); WOFF2 comes back Unsupported (it would need Brotli), as
// does anything that is not a font. Untrusted parser on untrusted input:
// the app calls it only in WinShunExtract.exe (DocExtractor::fontFile),
// never loading the font itself.
inline constexpr std::uint64_t kFontBytes = 32ull << 20; // a larger font is not read
static_assert(kFontBytes == extractproto::kFontMemberBytes); // one cap for a font file and a font member
Status renderFont(Source& source, std::uint32_t faceIndex, fontproto::Specimen& out);

// A WOFF's tables inflated (miniz) and laid out as the sfnt they came
// from. Every count, offset and length is checked before anything is
// allocated or inflated: at most 256 tables, the rebuilt font at most
// kFontBytes, a table's compressed length never past its original.
// False: not a WOFF, or one that breaks those bounds.
bool woffToSfnt(std::string_view woff, std::string& sfnt);

} // namespace ws::extract
