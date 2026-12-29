#pragma once

#include "Protocol.h"
#include "Source.h"

#include <cstdint>
#include <string>
#include <string_view>

namespace ws::extract {

using extractproto::Status;

// An .svg drawn as a picture for the preview, in WinShunExtract.exe and
// nowhere else: the XML is anyone's, so it is parsed in the sandboxed
// process (DocExtractor::renderSvg), stripped of every reference outside
// itself and verified before QtSvg sees it (SvgText.h). The app never
// parses an .svg file; SvgIcon's icons are the user's own pasted code,
// a different trust level, and stay as they are.
//
// Qt comes into the extractor for this alone (the wssvg library, linked
// only into WinShunExtract.exe and its test): QGuiApplication is made
// lazily on the first .svg, on the offscreen platform plugin beside the
// program -- never a window, and no fallback to the windows platform,
// whose window and clipboard reach the sandbox's job forbids anyway.
// The process is ended after each drawing (DocExtractor's endAfter), so
// the application object is made once and never taken down.
struct SvgPicture {
    extractproto::SvgHeader header; // always filled, drawn or not
    std::string bgra; // header.width * header.height * 4, premultiplied, top row first (Ok only)
};

// `largest`: pixels on the longer side at most (the raster is already
// capped at 4096 by SvgText; a smaller ask scales it down in proportion).
// `pluginDir`: where platforms/qoffscreen.dll is looked for; empty: beside
// this program. The test names a folder without it to see the failure
// reported (NoRenderer) instead of the abort a missing platform plugin
// would otherwise be.
Status renderSvg(Source& source, std::uint32_t largest, SvgPicture& out, std::string_view pluginDir = {});

} // namespace ws::extract
