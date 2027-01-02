#pragma once

#include "Protocol.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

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

// Font fallback for drawing. QtSvg takes a comma-separated font-family
// list whole as one family name and maps no generic family, so a list, a
// generic name, a missing family, or no family at all all land on
// whatever family the font database enumerates first -- a narrow display
// face on a stock Windows Fonts directory, not a text face. The drawing
// side therefore enumerates the families it has, picks the faces below
// from them, and rewrites every font declaration in the prepared text to
// the single family it resolves to (plus a default family on the root,
// for text that names none). All of that deciding is here, Qt-free, so
// it can be checked against a made-up family list; the drawing side only
// enumerates, installs the substitutions, and sets its default font.
struct FontPicks {
    std::string sans; // never empty: a literal "Arial" when nothing is usable
    std::string serif; // the sans pick when no serif preference is present
    std::string mono; // likewise
    std::string cursive; // likewise
    std::string fantasy; // likewise
    std::string cjkSans; // empty when no CJK preference is present
    std::string cjkSerif; // likewise
};

// The picks for an enumerated family list (UTF-8 names, as the font
// database spells them): the first preference present for each kind, in
// the database's own spelling. Matching is ASCII case-insensitive and
// exact beyond ASCII.
FontPicks fontPicks(const std::vector<std::string>& families);

// The substitution pairs to install beside the rewrite, in a fixed
// order: generic families, common missing aliases, preference families
// that are absent (each to its kind's pick), and Chinese family names.
// Empty targets are filtered out and a pair left with none is omitted;
// the drawing side inserts every pair as given (a substitution only
// decides where a missing family lands, so a pair whose target is
// present is harmless).
std::vector<std::pair<std::string, std::vector<std::string>>> fontSubstitutions(
    const FontPicks& picks, const std::vector<std::string>& families);

// `text` with its font declarations resolved against `families` and
// `picks`: each font-family declaration (presentation attribute, style
// attribute, <style> content, and the family part of a font: shorthand)
// becomes the one family it resolves to, and the root gains a
// font-family of the sans pick when it has none. Input contract: `text`
// is prepare()'s output -- already stripped and verified -- and the
// fallback safety of the rewrite rests on that. The output is verified
// again with the same scan prepare() uses; should it not clear, the
// input is returned unchanged, so the rewrite can lose the font fix but
// never the boundary.
std::string applyFontFallback(std::string_view text, const std::vector<std::string>& families,
    const FontPicks& picks);

} // namespace ws::svgtext
