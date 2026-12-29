#pragma once

#include "Protocol.h"

#include <cstdint>
#include <string>
#include <string_view>

// An .svg made safe and sized for drawing (Svg.cpp, in WinShunExtract.exe):
// the text half of it, with no Qt in it, so it can be checked on its own.
//
// Nothing outside the file may be read when it is drawn: QtSvg reads a
// local file named by <image href>, and a nested data:image/svg+xml would
// be decoded again with its own references unexamined. So every reference
// that is not within the drawing ("#id") or a data: PNG/JPEG/GIF picture
// under the caps below is stripped out -- href/src attributes on any
// element, url(...) in attributes and style, @import, @font-face whole,
// xml:base, an xml-stylesheet instruction, a SMIL element that would set
// href -- and what is left is then verified by a second, independent scan
// of a normalised copy (XML character references and CSS escapes decoded,
// CSS comments removed): stripping is for showing the drawing anyway,
// verification is the boundary, and anything it cannot clear is not drawn
// at all (fail closed, ExternalRefused). An entity definition or a DOCTYPE
// with an internal subset is likewise not drawn (EntityRefused); a plain
// DOCTYPE is removed. Comments are not exempt from any of this: a
// commented-out reference is stripped or refused like a live one, which
// is the price of not parsing around comments.
//
// Only UTF-8 (with or without a BOM) and UTF-16 with a BOM are read, the
// XML declaration must agree, and the renderer is fed the stripped UTF-8
// text, never the file's own bytes: a UTF-16 file would otherwise be
// invisible to the scans and still parsed by QtSvg.
namespace ws::svgtext {

// A data: picture is decoded by QtSvg after these caps are checked from
// its header alone (PNG IHDR, JPEG SOF, GIF screen descriptor): one
// picture at most 4096 x 4096, all of them together at most this many
// pixels (about 128 MiB decoded), and at most this many pictures. One
// over a cap, or whose header cannot be read, is taken out and the rest
// of the drawing is still shown.
inline constexpr std::uint64_t kEmbeddedPixels = 33'554'432;
inline constexpr int kEmbeddedPictures = 64;
inline constexpr std::uint32_t kEmbeddedSide = 4096;

// How the root's preserveAspectRatio meets the raster rectangle, as
// the drawing side is to do it: Meet/Slice ask for a bounds rectangle
// placed by the alignment below; None stretches the (possibly
// widened, see prepare) viewBox over the whole raster.
enum class Aspect { Meet, Slice, None };

struct Prepared {
    extractproto::SvgReason reason = extractproto::SvgReason::Broken; // None: text is ready to draw
    std::uint32_t flags = 0; // extractproto::kSvg…
    std::string text; // UTF-8, stripped, root width/height set to the raster (and a viewBox if it had none)
    float logicalWidth = 0; // the size the file states (clamped), for the summary
    float logicalHeight = 0;
    extractproto::SvgLogicalKind logicalKind = extractproto::SvgLogicalKind::None;
    std::uint32_t rasterWidth = 0; // pixels to draw: the longer side 1024..4096, the short by the ratio
    std::uint32_t rasterHeight = 0;
    Aspect aspect = Aspect::Meet;
    double alignX = 0.5; // preserveAspectRatio alignment: 0, 0.5 or 1
    double alignY = 0.5;
};

// `bytes` is the whole file (at most extractproto::kSvgMaxBytes, checked
// here too). Never throws on what the file holds.
Prepared prepare(std::string_view bytes);

} // namespace ws::svgtext
