#pragma once

#include "FontProtocol.h"
#include "Protocol.h"
#include "Source.h"

#include <cstdint>

namespace ws::extract {

using extractproto::Status;

// A font (.ttf/.otf/.ttc) as its first face's specimen and metadata, drawn
// by DirectWrite from the file's bytes in memory: for the preview. A
// collection's specimen is its first face, and how many faces it holds is
// said (fontproto::Specimen::faces). WOFF/WOFF2 come back Unsupported (no
// decompression here), as does anything that is not a font. Untrusted parser
// on untrusted input: the app calls it only in WinShunExtract.exe
// (DocExtractor::fontFile), never loading the font itself.
inline constexpr std::uint64_t kFontBytes = 32ull << 20; // a larger font is not read
Status renderFont(Source& source, fontproto::Specimen& out);

} // namespace ws::extract
