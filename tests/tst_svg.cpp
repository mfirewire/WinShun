// An .svg drawn as a picture (src/extract/Svg.h, SvgText.h): rasterised
// by QtSvg in the sandboxed extractor after every reference outside the
// file is stripped and verified away, premultiplied so transparency
// survives, with its source a click away in the preview. The sandbox
// cases run the real WinShunExtract.exe through DocExtractor (restricted
// token and all), twenty drawings in a row, each in a process of its own.

#include "tst_svg.h"

#include "DocExtractor.h"
#include "Svg.h"
#include "SvgText.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QtTest>

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>

using namespace ws;
using extractproto::SvgLogicalKind;
using extractproto::SvgReason;
using extractproto::Status;

namespace {

extract::SvgPicture draw(const std::string& svg)
{
    extract::MemorySource source(svg);
    extract::SvgPicture out;
    extract::renderSvg(source, 4096, out);
    return out;
}

Status drawStatus(const std::string& svg, extract::SvgPicture& out)
{
    extract::MemorySource source(svg);
    return extract::renderSvg(source, 4096, out);
}

// Premultiplied BGRA at (x, y): blue, green, red, alpha.
std::array<int, 4> pixel(const extract::SvgPicture& picture, int x, int y)
{
    const std::size_t at = (static_cast<std::size_t>(y) * picture.header.width + x) * 4;
    return {static_cast<unsigned char>(picture.bgra[at]), static_cast<unsigned char>(picture.bgra[at + 1]),
        static_cast<unsigned char>(picture.bgra[at + 2]), static_cast<unsigned char>(picture.bgra[at + 3])};
}

bool anyPixel(const extract::SvgPicture& picture, const std::function<bool(int, int, int, int)>& wanted)
{
    for (std::size_t at = 0; at + 3 < picture.bgra.size(); at += 4) {
        if (wanted(static_cast<unsigned char>(picture.bgra[at + 2]), static_cast<unsigned char>(picture.bgra[at + 1]),
                static_cast<unsigned char>(picture.bgra[at]), static_cast<unsigned char>(picture.bgra[at + 3])))
            return true;
    }
    return false;
}

bool hasMagenta(const extract::SvgPicture& picture)
{
    return anyPixel(picture, [](int r, int g, int b, int a) { return r > 200 && g < 80 && b > 200 && a > 200; });
}

bool hasGreen(const extract::SvgPicture& picture)
{
    return anyPixel(picture, [](int r, int g, int b, int a) { return r < 80 && g > 100 && b < 80 && a > 200; });
}

// A 1x1 magenta PNG, generated and checked (every chunk's CRC, the
// zlib stream decoding to filter 0 and RGBA 255,0,255,255): the
// fixture before it had a bad IDAT CRC and never drew.
const char* kMagentaPng = "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR4nGP4z/D/PwAG/gL+DHWJ3gAAAABJRU5ErkJggg==";

} // namespace

// The test class is declared in tst_svg.h, the only file moc reads
// for this target: its lexer does not read raw strings (pitfalls),
// and the drawings below are full of them, quotes, comment openers
// and all. No literal of any kind sits in the header, so nothing
// here can hide the class from moc again, whatever shape a future
// drawing takes. The slot bodies are the class's, out of line.

void SvgTest::rendersPictureAndAlpha()
{
    extract::SvgPicture out;
    const Status status = drawStatus(
        R"SVG(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 200 100">)SVG"
        "<rect width=\"100\" height=\"100\" fill=\"#ff0000\"/>"
        "<rect x=\"100\" width=\"100\" height=\"100\" fill=\"#ff0000\" fill-opacity=\"0.5\"/></svg>",
        out);
    QCOMPARE(status, Status::Ok);
    QCOMPARE(out.header.reason, SvgReason::None);
    QCOMPARE(out.header.width, 1024u); // a small drawing is drawn large enough to zoom
    QCOMPARE(out.header.height, 512u);
    QCOMPARE(out.header.logicalKind, SvgLogicalKind::ViewBox);
    QCOMPARE(out.header.logicalWidth, 200.0f);
    QCOMPARE(out.header.logicalHeight, 100.0f);
    const auto solid = pixel(out, 10, 10);
    QCOMPARE(solid[3], 255); // alpha
    QCOMPARE(solid[2], 255); // red
    QCOMPARE(solid[1], 0);
    QCOMPARE(solid[0], 0);
    const auto half = pixel(out, 1000, 10);
    QVERIFY(half[3] > 110 && half[3] < 145); // half transparent...
    QVERIFY(half[2] > 110 && half[2] < 145); // ...and premultiplied to match
    QVERIFY(half[1] < 20 && half[0] < 20);

    // Transparency itself: a circle's corner has no alpha at all, so
    // the checkerboard under an .svg shows through it.
    const extract::SvgPicture round = draw(
        "<svg viewBox=\"0 0 100 100\"><circle cx=\"50\" cy=\"50\" r=\"40\" fill=\"#0000ff\"/></svg>");
    QCOMPARE(round.header.reason, SvgReason::None);
    QCOMPARE(pixel(round, 2, 2)[3], 0);
    QCOMPARE(pixel(round, 512, 512)[3], 255);
}

void SvgTest::logicalSizesAndRaster()
{
    const auto prepared = [](const char* svg) { return svgtext::prepare(svg); };
    auto p = prepared(R"SVG(<svg viewBox="0 0 200 100"></svg>)SVG");
    QCOMPARE(p.logicalKind, SvgLogicalKind::ViewBox);
    QCOMPARE(p.rasterWidth, 1024u);
    QCOMPARE(p.rasterHeight, 512u);
    p = prepared(R"SVG(<svg width="96" height="48"></svg>)SVG");
    QCOMPARE(p.logicalKind, SvgLogicalKind::WidthHeight);
    QCOMPARE(p.logicalWidth, 96.0f);
    QCOMPARE(p.rasterHeight, 512u);
    p = prepared(R"SVG(<svg width="100%" height="100%" viewBox="0 0 10 20"></svg>)SVG");
    QCOMPARE(p.logicalKind, SvgLogicalKind::ViewBox); // a percentage is no size of its own
    QCOMPARE(p.rasterWidth, 512u);
    QCOMPARE(p.rasterHeight, 1024u);
    p = prepared(R"SVG(<svg width="100%" height="100%"></svg>)SVG");
    QCOMPARE(p.logicalKind, SvgLogicalKind::Percent);
    QVERIFY(p.flags & extractproto::kSvgNoIntrinsicSize);
    QCOMPARE(p.rasterWidth, 1024u);
    QCOMPARE(p.rasterHeight, 1024u);
    p = prepared(R"SVG(<svg width="300"></svg>)SVG");
    QCOMPARE(p.logicalWidth, 300.0f);
    QCOMPARE(p.logicalHeight, 300.0f); // one side stated: square
    p = prepared(R"SVG(<svg width="2in" height="72pt"></svg>)SVG");
    QCOMPARE(p.logicalWidth, 192.0f); // CSS pixels at 96 to the inch
    QCOMPARE(p.logicalHeight, 96.0f);
    p = prepared(R"SVG(<svg width="25.4mm" height="2.54cm"></svg>)SVG");
    QVERIFY(std::abs(p.logicalWidth - 96.0f) < 0.1f);
    QVERIFY(std::abs(p.logicalHeight - 96.0f) < 0.1f);
    p = prepared(R"SVG(<svg viewBox="0 0 0 0" width="50" height="25"></svg>)SVG");
    QCOMPARE(p.logicalKind, SvgLogicalKind::WidthHeight); // an empty viewBox is no viewBox
    QCOMPARE(p.logicalWidth, 50.0f);
    p = prepared(R"SVG(<svg width="0" height="-5"></svg>)SVG");
    QCOMPARE(p.logicalKind, SvgLogicalKind::None);
    QVERIFY(p.flags & extractproto::kSvgNoIntrinsicSize);
    p = prepared(R"SVG(<svg viewBox="-50 -50 100 100"></svg>)SVG");
    QCOMPARE(p.logicalKind, SvgLogicalKind::ViewBox); // a negative origin is the drawing's own
    p = prepared(R"SVG(<svg viewBox="0 0 1 100000"></svg>)SVG");
    QCOMPARE(p.rasterHeight, 4096u);
    QCOMPARE(p.rasterWidth, 1u);
    QVERIFY(p.flags & extractproto::kSvgExtremeAspect);
    p = prepared(R"SVG(<svg width="200" height="100" viewBox="0 0 100 100"></svg>)SVG");
    QCOMPARE(p.logicalWidth, 100.0f); // the viewBox is the size stated...
    QCOMPARE(p.rasterWidth, 1024u); // ...the viewport's ratio the rectangle's
    QCOMPARE(p.rasterHeight, 512u);
    p = prepared(R"SVG(<svg viewBox="0 0 8000 4000"></svg>)SVG");
    QCOMPARE(p.rasterWidth, 4096u); // and never past the picture cap
    QCOMPARE(p.rasterHeight, 2048u);
}

void SvgTest::externalReferencesStripped()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    // The sentinel: a magenta picture on disk that no drawing here may
    // reach, however it names it.
    QImage sentinel(8, 8, QImage::Format_RGB32);
    sentinel.fill(qRgb(255, 0, 255));
    const QString sentinelPath = dir.filePath(QStringLiteral("sentinel.png"));
    QVERIFY(sentinel.save(sentinelPath));
    const std::string fileUrl = "file:///" + sentinelPath.toStdString();
    std::string slashed = fileUrl;
    std::ranges::replace(slashed, '\\', '/');

    const std::string svg = R"SVG(<?xml-stylesheet type="text/css" href="evil.css"?>)SVG"
        R"SVG(<svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink" )SVG"
        R"SVG(viewBox="0 0 100 100" xml:base="http://example.invalid/">)SVG"
        R"SVG(<style>@import "evil.css"; @font-face { font-family: x; src: url(evil.woff); })SVG"
        ".a { fill: url('http://example.invalid/x'); }</style>"
        "<rect width=\"100\" height=\"100\" fill=\"#00aa00\"/>"
        "<image href=\"" + slashed + R"SVG(" width="100" height="100"/>)SVG"
        R"SVG(<image xlink:href="sentinel.png" width="100" height="100"/>)SVG"
        "<use href=\"other.svg#shape\"/><feImage href=\"sentinel.png\"/>"
        R"SVG(<foreignObject width="100" height="100"><img src="sentinel.png"/></foreignObject>)SVG"
        R"SVG(<rect width="50" height="50" fill="url(http://example.invalid/y)"/>)SVG"
        "<a href=\"https://example.invalid/\"><rect width=\"10\" height=\"10\" fill=\"#00aa00\"/></a>"
        R"SVG(<rect width="10" height="10"><animate attributeName="href" values="a;sentinel.png"/></rect>)SVG"
        R"SVG(</svg>)SVG";
    extract::SvgPicture out;
    QCOMPARE(drawStatus(svg, out), Status::Ok); // the drawing still shows...
    QVERIFY(out.header.flags & extractproto::kSvgExternalStripped); // ...what was taken out is said...
    QVERIFY(hasGreen(out));
    QVERIFY(!hasMagenta(out)); // ...and the sentinel was never read

    // A nested SVG in a data: address is a reference like any other:
    // QtSvg would decode it again, its own references unexamined.
    const std::string inner = "<svg xmlns='http://www.w3.org/2000/svg'><image href='" + slashed + "'/></svg>";
    const std::string nested = "<svg viewBox=\"0 0 100 100\"><rect width=\"100\" height=\"100\" fill=\"#00aa00\"/>"
        "<image href=\"data:image/svg+xml;base64," + QByteArray(inner.data(), static_cast<qsizetype>(inner.size())).toBase64().toStdString()
        + R"SVG(" width="100" height="100"/></svg>)SVG";
    QCOMPARE(drawStatus(nested, out), Status::Ok);
    QVERIFY(!hasMagenta(out));

    // A fragment on an <image> is a file name to QtSvg, not a
    // reference within the drawing: "#sentinel.png" in the working
    // directory may not be read, by image or by feImage alike.
    QVERIFY(sentinel.save(dir.filePath(QStringLiteral("#sentinel.png"))));
    struct CurrentDir {
        QString was = QDir::currentPath();
        ~CurrentDir() { QDir::setCurrent(was); }
    } restore;
    QVERIFY(QDir::setCurrent(dir.path()));
    const std::string fragment = R"SVG(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">)SVG"
        R"SVG(<defs><filter id="f" x="0" y="0" width="100" height="100" filterUnits="userSpaceOnUse">)SVG"
        R"SVG(<feMerge><feMergeNode in="SourceGraphic"/>)SVG"
        R"SVG(<feImage href="#sentinel.png" width="100" height="100"/></feMerge></filter></defs>)SVG"
        R"SVG(<rect width="100" height="100" fill="#00aa00" filter="url(#f)"/>)SVG"
        R"SVG(<image href="#sentinel.png" width="100" height="100"/></svg>)SVG";
    QCOMPARE(drawStatus(fragment, out), Status::Ok);
    QVERIFY(hasGreen(out));
    QVERIFY(!hasMagenta(out));
    QVERIFY(svgtext::prepare(fragment).text.find("#sentinel.png") == std::string::npos);

    // Which fragment references stay, by element and by shape, read
    // off the prepared text: the whitelisted elements keep theirs,
    // everything else -- and every misshapen fragment -- is stripped.
    const auto kept = [](const std::string& body) {
        const svgtext::Prepared prepared = svgtext::prepare(
            "<svg viewBox=\"0 0 10 10\"><defs><rect id=\"shape\" width=\"1\" height=\"1\"/></defs>" + body + "</svg>");
        return prepared.reason == SvgReason::None
            && prepared.text.find("href=\"#") != std::string::npos;
    };
    for (const char* element : {"use", "a", "mpath", "textPath", "linearGradient", "radialGradient", "pattern"})
        QVERIFY2(kept(std::string("<") + element + " href=\"#shape\"/>"), element);
    QVERIFY(kept(R"SVG(<svg:use href="#shape"/>)SVG"));
    QVERIFY(kept(R"SVG(<use title="a>b" href="#shape"/>)SVG"));
    QVERIFY(kept(R"SVG(<use title="a'b" href="#shape"/>)SVG"));
    QVERIFY(kept(R"SVG(<use href="#a.b:c-d_e"/>)SVG"));
    QVERIFY(kept("<use href=\"#\xe5\xbd\xa2\"/>")); // a non-ASCII id
    for (const char* body : {R"SVG(<image href="#shape"/>)SVG", R"SVG(<feImage href="#shape"/>)SVG",
             R"SVG(<foo href="#shape"/>)SVG", R"SVG(<useX href="#shape"/>)SVG",
             R"SVG(<svg:image href="#shape"/>)SVG", R"SVG(<!-- <use --> <image href="#shape"/>)SVG",
             R"SVG(<!-- > <use title=" --> " <image href="#shape"/>)SVG",
             R"SVG(<![CDATA[ > <use title="]]>" <image href="#shape"/>)SVG",
             R"SVG(<?pi > <use title=" ?> " <image href="#shape"/>)SVG",
             R"SVG(href="data:image/gif,GIF8%61%61%01%00%01%00<!--" <use title=" --> " <image href="#shape"/>)SVG",
             R"SVG(href="data:image/gif,GIF8%61%61%01%00%01%00<![CDATA[" <use title=" ]]> " <image href="#shape"/>)SVG",
             R"SVG(href="data:image/gif,GIF8%61%61%01%00%01%00<?pi x" <use title=" ?> " <image href="#shape"/>)SVG",
             R"SVG(<image title="a>b" href="#shape"/>)SVG", R"SVG(<use href=" #shape"/>)SVG",
             R"SVG(<use href="#a/b"/>)SVG", R"SVG(<use href="#"/>)SVG", R"SVG(<use href="#a b"/>)SVG",
             R"SVG(<use href="#shape "/>)SVG", R"SVG(<use href="#a%20b"/>)SVG"})
        QVERIFY2(!kept(body), body);
}

void SvgTest::obfuscatedReferencesRefused()
{
    extract::SvgPicture out;
    // Each status is taken first and compared after, so a failure
    // names the drawing that failed, not the comparison.
    Status status;
    // Spelled to slip past a plain scan: the normalised verification
    // reads them plainly and the drawing is not made at all.
    status = drawStatus(R"SVG(<svg viewBox="0 0 10 10"><style>.a{fill:\75rl(http://example.invalid/x)}</style></svg>)SVG", out);
    QCOMPARE(status, Status::Unsupported);
    QCOMPARE(out.header.reason, SvgReason::ExternalRefused);
    status = drawStatus("<svg viewBox=\"0 0 10 10\"><style>.a{fill:u/**/rl(http://example.invalid/x)}</style></svg>", out);
    QCOMPARE(status, Status::Unsupported);
    QCOMPARE(out.header.reason, SvgReason::ExternalRefused);
    // Entities are not expanded or stripped: not drawn, and said so.
    status = drawStatus(R"SVG(<!DOCTYPE svg [<!ENTITY x "y">]><svg viewBox="0 0 10 10"></svg>)SVG", out);
    QCOMPARE(status, Status::Unsupported);
    QCOMPARE(out.header.reason, SvgReason::EntityRefused);
    status = drawStatus(R"SVG(<!DOCTYPE svg [<!ENTITY % p "x"> %p;]><svg viewBox="0 0 10 10"></svg>)SVG", out);
    QCOMPARE(status, Status::Unsupported);
    QCOMPARE(out.header.reason, SvgReason::EntityRefused);
    // A plain DOCTYPE naming an external DTD is removed and drawn.
    status = drawStatus(
                 R"SVG(<!DOCTYPE svg PUBLIC "-//W3C//DTD SVG 1.1//EN" "http://www.w3.org/Graphics/SVG/1.1/DTD/svg11.dtd">)SVG"
                 "<svg viewBox=\"0 0 10 10\"><rect width=\"10\" height=\"10\" fill=\"#00aa00\"/></svg>",
                 out);
    QCOMPARE(status, Status::Ok);
    QVERIFY(out.header.flags & extractproto::kSvgExternalStripped);
    // A character reference spelling http: stripped like the plain
    // thing, the rest of the drawing shown.
    status = drawStatus(
                 "<svg viewBox=\"0 0 10 10\"><rect width=\"10\" height=\"10\" fill=\"#00aa00\"/>"
                 "<image href=\"&#104;ttp://example.invalid/x.png\" width=\"10\" height=\"10\"/></svg>",
                 out);
    QCOMPARE(status, Status::Ok);
    QVERIFY(hasGreen(out));
    // Shouting, leading blanks and a tab spelled as a reference: the same.
    QCOMPARE(drawStatus(
                 "<svg viewBox=\"0 0 10 10\"><rect width=\"10\" height=\"10\" fill=\"#00aa00\"/>"
                 "<image HREF=\"  HTTP://example.invalid/x.png\" width=\"10\" height=\"10\"/>"
                 "<image href=\"&#x9;http://example.invalid/y.png\" width=\"10\" height=\"10\"/>"
                 "<style>@IMPORT \"evil.css\";</style></svg>",
                 out),
        Status::Ok);
    QVERIFY(hasGreen(out));
    // A commented-out reference is stripped like a live one (comments
    // are not parsed around), and the drawing is made.
    status = drawStatus(
                 R"SVG(<svg viewBox="0 0 10 10"><!-- href="http://example.invalid/x" -->)SVG"
                 "<rect width=\"10\" height=\"10\" fill=\"#00aa00\"/></svg>",
                 out);
    QCOMPARE(status, Status::Ok);
    // An unquoted href is taken out whatever it names.
    status = drawStatus(
                 "<svg viewBox=\"0 0 10 10\"><rect width=\"10\" height=\"10\" fill=\"#00aa00\"/>"
                 R"SVG(<image href=sentinel.png width="10" height="10"/></svg>)SVG",
                 out);
    QCOMPARE(status, Status::Ok);
    // A @font-face is removed whole, a data: font with it: no font
    // but the system's is ever loaded for a drawing.
    status = drawStatus(
                 R"SVG(<svg viewBox="0 0 10 10"><style>@font-face{font-family:x;src:url(data:font/woff;base64,AAAA)}</style>)SVG"
                 "<rect width=\"10\" height=\"10\" fill=\"#00aa00\"/></svg>",
                 out);
    QCOMPARE(status, Status::Ok);
    // UTF-16 with a BOM is read -- and its references stripped like
    // any other's, which feeding the renderer the file's own bytes
    // would have let through unseen.
    const QString plain = QStringLiteral(
        "<svg viewBox=\"0 0 10 10\"><rect width=\"10\" height=\"10\" fill=\"#00aa00\"/>"
        "<image href=\"file:///sentinel.png\" width=\"10\" height=\"10\"/></svg>");
    std::string utf16 = "\xFF\xFE";
    for (const QChar c : plain) {
        utf16 += static_cast<char>(c.unicode() & 0xFF);
        utf16 += static_cast<char>(c.unicode() >> 8);
    }
    QCOMPARE(drawStatus(utf16, out), Status::Ok);
    QVERIFY(hasGreen(out));
    QVERIFY(!hasMagenta(out));
}

void SvgTest::embeddedPicturesCapped()
{
    extract::SvgPicture out;
    Status status; // taken first, as above
    // A data: picture under the caps is drawn.
    status = drawStatus(std::string(R"SVG(<svg viewBox="0 0 10 10"><image width="10" height="10" href="data:image/png;base64,)SVG")
                             + kMagentaPng + R"SVG("/></svg>)SVG",
                 out);
    QCOMPARE(status, Status::Ok);
    QVERIFY(hasMagenta(out));
    // One whose header claims 20000 x 20000 is taken out before any
    // decoding, and the rest of the drawing is shown.
    status = drawStatus(
                 "<svg viewBox=\"0 0 10 10\"><rect width=\"10\" height=\"10\" fill=\"#00aa00\"/>"
                 R"SVG(<image width="10" height="10" href="data:image/png,)SVG"
                 R"SVG(%89PNG%0D%0A%1A%0A%00%00%00%0DIHDR%00%00%4E%20%00%00%4E%20%08%06%00%00%00"/></svg>)SVG",
                 out);
    QCOMPARE(status, Status::Ok);
    QVERIFY(out.header.flags & extractproto::kSvgEmbeddedImageDropped);
    QVERIFY(hasGreen(out));
    // JPEG and GIF headers are read the same way.
    QByteArray jpeg("\xFF\xD8\xFF\xC0\x00\x11\x08\x4E\x20\x4E\x20\x03", 13);
    status = drawStatus(std::string("<svg viewBox=\"0 0 10 10\"><rect width=\"10\" height=\"10\" fill=\"#00aa00\"/>"
                                    R"SVG(<image width="10" height="10" href="data:image/jpeg;base64,)SVG")
                             + jpeg.toBase64().toStdString() + R"SVG("/></svg>)SVG",
                 out);
    QCOMPARE(status, Status::Ok);
    QVERIFY(out.header.flags & extractproto::kSvgEmbeddedImageDropped);
    QByteArray gif("GIF89a\x20\x4E\x20\x4E", 10);
    status = drawStatus(std::string("<svg viewBox=\"0 0 10 10\"><rect width=\"10\" height=\"10\" fill=\"#00aa00\"/>"
                                    R"SVG(<image width="10" height="10" href="data:image/gif;base64,)SVG")
                             + gif.toBase64().toStdString() + R"SVG("/></svg>)SVG",
                 out);
    QCOMPARE(status, Status::Ok);
    QVERIFY(out.header.flags & extractproto::kSvgEmbeddedImageDropped);
    // More pictures than the count cap: the rest are taken out.
    std::string many = "<svg viewBox=\"0 0 10 10\"><rect width=\"10\" height=\"10\" fill=\"#00aa00\"/>";
    for (int i = 0; i < 65; ++i)
        many += std::string(R"SVG(<image width="1" height="1" href="data:image/png;base64,)SVG") + kMagentaPng + R"SVG("/>)SVG";
    many += "</svg>";
    QCOMPARE(drawStatus(many, out), Status::Ok);
    QVERIFY(out.header.flags & extractproto::kSvgEmbeddedImageDropped);
    // And more pixels in all than the total cap, by their headers.
    std::string heavy = "<svg viewBox=\"0 0 10 10\"><rect width=\"10\" height=\"10\" fill=\"#00aa00\"/>";
    for (int i = 0; i < 3; ++i)
        heavy += R"SVG(<image width="10" height="10" href="data:image/png,)SVG"
            R"SVG(%89PNG%0D%0A%1A%0A%00%00%00%0DIHDR%00%00%10%00%00%00%10%00%08%06%00%00%00"/>)SVG";
    heavy += "</svg>";
    QCOMPARE(drawStatus(heavy, out), Status::Ok);
    QVERIFY(out.header.flags & extractproto::kSvgEmbeddedImageDropped);
}

void SvgTest::emptyBrokenAndStillFrame()
{
    extract::SvgPicture out;
    Status status; // taken first, as above
    status = drawStatus("<svg viewBox=\"0 0 10 10\"><rect width=\"10\" height=\"10\" fill=\"#ff0000\" opacity=\"0\"/></svg>", out);
    QCOMPARE(status, Status::NoText);
    QCOMPARE(out.header.reason, SvgReason::Empty);
    QVERIFY(out.bgra.empty());
    status = drawStatus(R"SVG(<html><body>not a drawing</body></html>)SVG", out);
    QCOMPARE(status, Status::Broken);
    QCOMPARE(out.header.reason, SvgReason::NotSvg);
    status = drawStatus(R"SVG(<svg viewBox="0 0 10 10"><rect)SVG", out);
    QCOMPARE(status, Status::Broken);
    // A script is inert in QtSvg and does not refuse the drawing.
    status = drawStatus(
                 R"SVG(<svg viewBox="0 0 10 10"><script>alert(1)</script>)SVG"
                 "<rect width=\"10\" height=\"10\" fill=\"#00aa00\"/></svg>",
                 out);
    QCOMPARE(status, Status::Ok);
    QVERIFY(hasGreen(out));
    // An animation is a still frame: its first colour, and the flag
    // says it animates (the summary does not).
    status = drawStatus(
                 "<svg viewBox=\"0 0 10 10\"><rect width=\"10\" height=\"10\" fill=\"#ff0000\">"
                 "<animate attributeName=\"fill\" values=\"#ff0000;#0000ff\" dur=\"1s\" repeatCount=\"indefinite\"/>"
                 R"SVG(</rect></svg>)SVG",
                 out);
    QCOMPARE(status, Status::Ok);
    QVERIFY(out.header.flags & extractproto::kSvgAnimated);
    const auto centre = pixel(out, 512, 512);
    QVERIFY(centre[2] > 200 && centre[0] < 80); // red, not the blue it would become
    // An encoding that is not read, however it is declared.
    status = drawStatus(R"SVG(<?xml version="1.0" encoding="GBK"?><svg viewBox="0 0 10 10"></svg>)SVG", out);
    QCOMPARE(status, Status::Unsupported);
    QCOMPARE(out.header.reason, SvgReason::UnsupportedEncoding);
    // Over the cap: not drawn, its source shown instead.
    QCOMPARE(drawStatus(std::string(extractproto::kSvgMaxBytes + 1, 'x'), out), Status::Unsupported);
    QCOMPARE(out.header.reason, SvgReason::TooLarge);
    // Text in the system's fonts, Chinese with it.
    const std::string text = QStringLiteral(
                                 "<svg viewBox=\"0 0 200 60\"><rect width=\"200\" height=\"60\" fill=\"#ffffff\"/>"
                                 "<text x=\"10\" y=\"40\" font-size=\"32\" fill=\"#000000\">中文 SVG</text></svg>")
                                 .toStdString();
    QCOMPARE(drawStatus(text, out), Status::Ok);
    QVERIFY(anyPixel(out, [](int r, int g, int b, int a) { return a > 200 && r < 100 && g < 100 && b < 100; }));
}

void SvgTest::preserveAspectRatioForms()
{
    extract::SvgPicture out;
    const auto form = [&out](const char* ratio) {
        const std::string svg = std::string(R"SVG(<svg width="200" height="100" viewBox="0 0 100 100" preserveAspectRatio=")SVG")
            + ratio + "\"><rect width=\"100\" height=\"25\" fill=\"#00aa00\"/>"
            "<rect y=\"25\" width=\"100\" height=\"75\" fill=\"#ff0000\"/></svg>";
        return drawStatus(svg, out);
    };
    // meet: the square drawing centred in the wide rectangle, its
    // sides transparent.
    QCOMPARE(form("xMidYMid meet"), Status::Ok);
    QCOMPARE(out.header.width, 1024u);
    QCOMPARE(out.header.height, 512u);
    QCOMPARE(pixel(out, 4, 256)[3], 0);
    QVERIFY(pixel(out, 512, 256)[2] > 200);
    // none: stretched to the rectangle, green band and all.
    QCOMPARE(form("none"), Status::Ok);
    QVERIFY(pixel(out, 4, 4)[1] > 100);
    // slice: scaled to cover, the green band cropped away.
    QCOMPARE(form("xMidYMid slice"), Status::Ok);
    QVERIFY(pixel(out, 4, 4)[2] > 200);
    QVERIFY(pixel(out, 4, 4)[1] < 80);

    // Alignment, not just meet/slice: xMin sticks the meet rectangle
    // to the left, xMax to the right, align alone means meet.
    QCOMPARE(form("xMinYMin meet"), Status::Ok);
    QVERIFY(pixel(out, 4, 256)[2] > 200);
    QCOMPARE(pixel(out, 1000, 256)[3], 0);
    QCOMPARE(form("xMinYMin"), Status::Ok);
    QVERIFY(pixel(out, 4, 256)[2] > 200);
    QCOMPARE(pixel(out, 1000, 256)[3], 0);
    QCOMPARE(form("xMaxYMax meet"), Status::Ok);
    QCOMPARE(pixel(out, 4, 256)[3], 0);
    QVERIFY(pixel(out, 1000, 256)[2] > 200);
    // Slice alignment on three bands, so YMax is told from centred.
    const auto bands = [&out](const char* ratio) {
        const std::string svg = std::string(R"SVG(<svg width="200" height="100" viewBox="0 0 100 100" preserveAspectRatio=")SVG")
            + ratio + "\"><rect width=\"100\" height=\"25\" fill=\"#00aa00\"/>"
            "<rect y=\"25\" width=\"100\" height=\"50\" fill=\"#ff0000\"/>"
            "<rect y=\"75\" width=\"100\" height=\"25\" fill=\"#0000ff\"/></svg>";
        return drawStatus(svg, out);
    };
    QCOMPARE(bands("xMidYMin slice"), Status::Ok);
    QVERIFY(pixel(out, 4, 4)[1] > 100); // green band kept at the top
    QCOMPARE(bands("xMidYMax slice"), Status::Ok);
    QVERIFY(pixel(out, 4, 4)[2] > 200); // red at the top...
    QVERIFY(pixel(out, 4, 508)[0] > 200); // ...blue at the bottom
    // Illegal values are the default, centred meet.
    for (const char* ratio : {"none slice", "none meet", "garbage slice", "slice", "xmidymid meet"}) {
        QCOMPARE(form(ratio), Status::Ok);
        QCOMPARE(pixel(out, 4, 256)[3], 0);
        QVERIFY(pixel(out, 512, 256)[2] > 200);
    }
    // The tall rectangle: meet alignment on Y, slice on X.
    const auto tall = [&out](const char* ratio) {
        const std::string svg = std::string(R"SVG(<svg width="100" height="200" viewBox="0 0 100 100" preserveAspectRatio=")SVG")
            + ratio + "\"><rect width=\"25\" height=\"100\" fill=\"#00aa00\"/>"
            "<rect x=\"25\" width=\"50\" height=\"100\" fill=\"#ff0000\"/>"
            "<rect x=\"75\" width=\"25\" height=\"100\" fill=\"#0000ff\"/></svg>";
        return drawStatus(svg, out);
    };
    QCOMPARE(tall("xMidYMin meet"), Status::Ok);
    QCOMPARE(out.header.width, 512u);
    QCOMPARE(out.header.height, 1024u);
    QVERIFY(pixel(out, 256, 4)[2] > 200);
    QCOMPARE(pixel(out, 256, 1000)[3], 0);
    QCOMPARE(tall("xMidYMax meet"), Status::Ok);
    QCOMPARE(pixel(out, 256, 4)[3], 0);
    QVERIFY(pixel(out, 256, 1000)[2] > 200);
    QCOMPARE(tall("xMinYMid slice"), Status::Ok);
    QVERIFY(pixel(out, 4, 512)[1] > 100);
    QVERIFY(pixel(out, 508, 512)[2] > 200);
    QCOMPARE(tall("xMaxYMid slice"), Status::Ok);
    QVERIFY(pixel(out, 4, 512)[2] > 200);
    QVERIFY(pixel(out, 508, 512)[0] > 200);
    // What lies outside the viewBox still shows in the letterbox.
    QCOMPARE(drawStatus(R"SVG(<svg width="200" height="100" viewBox="0 0 100 100">)SVG"
                            R"SVG(<rect x="-50" width="50" height="100" fill="#00aa00"/>)SVG"
                            R"SVG(<rect width="100" height="100" fill="#ff0000"/></svg>)SVG",
                 out),
        Status::Ok);
    QVERIFY(pixel(out, 4, 256)[1] > 100);
    // No viewBox, an extreme ratio: the meet rectangle is placed by
    // its alignment all the same.
    QCOMPARE(drawStatus(R"SVG(<svg width="10000" height="10" preserveAspectRatio="xMaxYMid meet">)SVG"
                            R"SVG(<rect width="10000" height="10" fill="#00aa00"/></svg>)SVG",
                 out),
        Status::Ok);
    QCOMPARE(out.header.width, 4096u);
    QCOMPARE(pixel(out, 4, 2)[3], 0);
    QVERIFY(pixel(out, 4092, 2)[1] > 100);
    // A viewBox too extreme to widen is left as written, its aspect
    // and alignment handed to the drawing side.
    const svgtext::Prepared extreme = svgtext::prepare(
        R"SVG(<svg width="200" height="100" viewBox="0 0 1e308 1e308" preserveAspectRatio="xMinYMin meet"></svg>)SVG");
    QCOMPARE(extreme.reason, SvgReason::None);
    QCOMPARE(extreme.aspect, svgtext::Aspect::Meet);
    QCOMPARE(extreme.alignX, 0.0);
    QCOMPARE(extreme.alignY, 0.0);
    QVERIFY(extreme.text.find("0 0 1e308 1e308") != std::string::npos);
}

void SvgTest::missingOffscreenPlugin()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    // No platforms/qoffscreen.dll there: reported, not the abort a
    // QGuiApplication without a platform plugin would be.
    const std::string svg = "<svg viewBox=\"0 0 10 10\"><rect width=\"10\" height=\"10\" fill=\"#00aa00\"/></svg>";
    extract::MemorySource source(svg);
    extract::SvgPicture out;
    QCOMPARE(extract::renderSvg(source, 4096, out, dir.path().toStdString()), Status::Unsupported);
    QCOMPARE(out.header.reason, SvgReason::NoRenderer);
    // And the drawing itself is fine when the plugin is where it belongs.
    QCOMPARE(drawStatus(svg, out), Status::Ok);
}

void SvgTest::sandboxDrawsRepeatedly()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("drawing.svg"));
    {
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(QStringLiteral(
                       "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 200 100\">"
                       "<defs><linearGradient id=\"g\"><stop offset=\"0\" stop-color=\"#ff0000\"/>"
                       "<stop offset=\"1\" stop-color=\"#0000ff\"/></linearGradient></defs>"
                       "<rect width=\"200\" height=\"70\" fill=\"url(#g)\"/>"
                       "<text x=\"10\" y=\"92\" font-size=\"20\" fill=\"#000000\">中文</text></svg>")
                       .toUtf8());
    }
    // The real extractor, restricted token and all, twenty drawings
    // in a row: a process each (endAfter), none hanging, each answer
    // within its time. The times are the spike's to read: what a cold
    // start with Qt in it costs, printed for whoever judges the gate.
    // Where the extractor and its offscreen plugin are, said before
    // the first drawing: a sandbox failure is then told apart in
    // the log -- not started (the start warnings, retry), stopped
    // answering (the converse warning's exit code), or answered and
    // refused (the reason printed below) -- instead of one Failed.
    const QString program = QString::fromStdWString(DocExtractor::programPath());
    const QString plugin = QFileInfo(program).absolutePath() + QStringLiteral("/platforms/qoffscreen.dll");
    qInfo("svg sandbox: extractor %s (%s), qoffscreen %s (%s)", qPrintable(program),
        QFile::exists(program) ? "there" : "missing", qPrintable(plugin), QFile::exists(plugin) ? "there" : "missing");
    DocExtractor extractor(1, DocExtractor::Priority::Normal);
    QElapsedTimer total;
    total.start();
    qint64 slowest = 0;
    for (int i = 0; i < 20; ++i) {
        QElapsedTimer one;
        one.start();
        const DocExtractor::SvgRendered drawn = extractor.renderSvg(QDir::toNativeSeparators(path).toStdWString(), [] { return false; });
        slowest = std::max(slowest, one.elapsed());
        if (drawn.status != Status::Ok)
            qInfo("svg sandbox drawing %d: status %d, reason %d, retry %d, large %d, header %ux%u, %llu bytes", i,
                static_cast<int>(drawn.status), static_cast<int>(drawn.header.reason), drawn.retry ? 1 : 0,
                drawn.large ? 1 : 0, drawn.header.width, drawn.header.height,
                static_cast<unsigned long long>(drawn.bgra.size()));
        QCOMPARE(drawn.status, Status::Ok);
        QCOMPARE(drawn.header.logicalWidth, 200.0f);
        QVERIFY(!drawn.bgra.empty());
        const extract::SvgPicture picture {drawn.header, drawn.bgra};
        QCOMPARE(pixel(picture, 2, 500)[3], 0); // below the gradient, beside the text: transparent
        QVERIFY(anyPixel(picture, [](int r, int g, int b, int a) { return a > 200 && r > 150 && b < 100; }));
    }
    qInfo("svg sandbox spike: 20 drawings in %lld ms, slowest %lld ms",
        static_cast<long long>(total.elapsed()), static_cast<long long>(slowest));
    QVERIFY(total.elapsed() < 60'000);

    // Over the cap, the app does not send it at all.
    const QString largePath = dir.filePath(QStringLiteral("large.svg"));
    {
        QFile file(largePath);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(QByteArray(static_cast<qsizetype>(extractproto::kSvgMaxBytes) + 1, 'x'));
    }
    const DocExtractor::SvgRendered large = extractor.renderSvg(QDir::toNativeSeparators(largePath).toStdWString(), [] { return false; });
    QVERIFY(large.large);
    QCOMPARE(large.header.reason, SvgReason::TooLarge);
}

void SvgTest::constructedInputsStayLinear()
{
    // A short needle repeated with its closing piece nowhere in
    // the file: every stripping/verification scan is one pass (or
    // bounded to where its answer is of use), so each of these is
    // judged in well under the sandbox's time, not scanned to the
    // end from every repetition. The sizes are the ones that took
    // seconds to a minute when a scan restarted per repetition;
    // the bound is far above the linear time and far below that.
    const auto repeated = [](const char* piece, int times) {
        std::string out;
        out.reserve(std::string(piece).size() * static_cast<std::size_t>(times));
        for (int i = 0; i < times; ++i)
            out += piece;
        return out;
    };
    // Void, the prepared handed out by pointer where it is wanted:
    // QCOMPARE/QVERIFY return from the function they sit in, so a
    // lambda that also returned the Prepared would deduce void
    // from them against Prepared from its own return.
    const auto judged = [](const char* name, const std::string& svg, SvgReason reason,
                           svgtext::Prepared* kept = nullptr) {
        QElapsedTimer timer;
        timer.start();
        const svgtext::Prepared prepared = svgtext::prepare(svg);
        if (kept)
            *kept = prepared;
        QCOMPARE(prepared.reason, reason);
        QVERIFY2(timer.elapsed() < 5000, name);
    };
    const std::string root = R"SVG(<svg viewBox="0 0 10 10">)SVG";
    judged("animate, no '>'", repeated("<animate ", 50000), SvgReason::NotSvg);
    svgtext::Prepared smil;
    judged("animate href, no close tag",
        repeated(R"SVG(<animate attributeName="href">)SVG", 20000), SvgReason::NotSvg, &smil);
    QVERIFY(smil.flags & extractproto::kSvgExternalStripped);
    judged("DOCTYPE repeated", repeated("<!DOCTYPE svg>", 300000) + root + "</svg>", SvgReason::None);
    judged("xml-stylesheet, no close", root + "</svg>" + repeated("<?xml-stylesheet", 30000), SvgReason::None);
    judged("@font-face, no block", root + "<style>" + repeated("@font-face", 50000) + "</style></svg>",
        SvgReason::ExternalRefused);
    judged("@font-face, block never closes", root + "<style>" + repeated("@font-face{", 50000), SvgReason::None);
    judged("@import, no ';'", root + "<style>" + repeated("@import ", 50000) + "</style></svg>", SvgReason::None);
    judged("url(, no ')'", root + "<style>.a{fill:" + repeated("url(", 100000) + "</style></svg>",
        SvgReason::ExternalRefused);
    judged("url(\", no closing quote", root + "<style>.a{fill:" + repeated("url(\"", 100000) + "</style></svg>",
        SvgReason::ExternalRefused);
    judged("url(\", close only at the end",
        root + "<style>.a{fill:" + repeated("url(\"", 100000) + "\"</style></svg>", SvgReason::ExternalRefused);
    judged("url(\"#, close only at the end",
        root + "<style>.a{fill:" + repeated("url(\"#", 100000) + "\"}</style></svg>", SvgReason::None);
    // Unquoted, the nested url(# all share the one ')' and the
    // blanks before it: judging each by a value trimmed at both
    // ends rescans those blanks per nesting (quadratic); the
    // first non-blank character is all the judgement needs.
    judged("url(#, blanks before the shared ')'",
        root + "<style>.a{fill:" + repeated("url(#", 100000) + std::string(500000, ' ') + ")}</style></svg>",
        SvgReason::None);
    // The element a fragment sits on is tracked in the same forward
    // pass, not found by scanning back to its tag from every hit.
    judged("use, repeated href", root + "<use " + repeated(R"SVG(href="#a" )SVG", 50000) + "/></svg>",
        SvgReason::None);
    judged("no tag, repeated href", root + repeated(R"SVG(href="#a" )SVG", 50000) + "</svg>", SvgReason::None);
    judged("data:, no comma", root + "<!--" + repeated("data:", 100000) + "--></svg>", SvgReason::None);
    judged("&, no ';'", root + "<!--" + repeated("&", 500000) + "--></svg>", SvgReason::None);

    // The one-pass scans keep their meaning on ordinary shapes: a
    // SMIL href nested in a kept element's content is still taken
    // out, a DOCTYPE spelled across a removed one is refused
    // rather than drawn, and a trailing escape in a quote at the
    // end of the file is read, not stepped past.
    const svgtext::Prepared nested = svgtext::prepare(
        root + R"SVG(<rect width="10" height="10"><animate attributeName="fill">)SVG"
        R"SVG(<animate attributeName="href" values="x"/></animate></rect></svg>)SVG");
    QCOMPARE(nested.reason, SvgReason::None);
    const bool hrefStripped = nested.text.find(R"SVG(attributeName="href")SVG") == std::string::npos;
    QVERIFY(hrefStripped);
    QCOMPARE(svgtext::prepare("<!doc<!DOCTYPE svg>type svg>" + root + "</svg>").reason,
        SvgReason::ExternalRefused);
    QCOMPARE(svgtext::prepare(root + "<style>@font-face{font-family:\"x\\").reason, SvgReason::None);
    QCOMPARE(svgtext::prepare(root + "<style>@import \"x\\").reason, SvgReason::None);
    // A fragment url is judged by its first non-blank character
    // without skipping the rest of it: an external url nested in
    // one is still refused, and blanks around a fragment are
    // still a fragment.
    QCOMPARE(svgtext::prepare(root + "<style>.a{fill:url(# url(file:///x))}</style></svg>").reason,
        SvgReason::ExternalRefused);
    QCOMPARE(svgtext::prepare(root + "<style>.a{fill:url(  #x  )}</style></svg>").reason, SvgReason::None);
    QCOMPARE(svgtext::prepare(root + "<style>.a{fill:url(\"  #x  \")}</style></svg>").reason, SvgReason::None);
}

void SvgTest::qmlFacesWired()
{
    // The faces' wiring in the QML, as written: the button offers the
    // other face by name in both directions (svg, then html, then svg
    // again -- the label follows the file, not the last one), and the
    // checkerboard is the .svg picture's alone. The drawing of it is
    // the device acceptance's to see.
    const auto read = [](const QString& name) {
        QFile file(QStringLiteral(WINSHUN_TEST_QML) + u'/' + name);
        return file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.readAll()) : QString();
    };
    const QString button = read(QStringLiteral("SpreadsheetButton.qml"));
    QVERIFY(button.contains(QStringLiteral("preview.svg")));
    QVERIFY(button.contains(QStringLiteral("图片预览")));
    QVERIFY(button.contains(QStringLiteral("源码预览")));
    QVERIFY(button.contains(QStringLiteral("ph:image")));
    QVERIFY(button.contains(QStringLiteral("preview.toggleSource()")));
    const QString body = read(QStringLiteral("PreviewBody.qml"));
    QVERIFY(body.contains(QStringLiteral("previewSvgChecker")));
    QVERIFY(body.contains(QStringLiteral("body.preview.svg")));
    // The checkerboard's squares are a fixed 10 logical pixels on
    // screen: the canvas is in content coordinates, which the
    // picture's scale does not stretch, so the cell must not be
    // divided by it (that shrank the squares as zoom grew and
    // repainted millions of them a frame while panning).
    QVERIFY(body.contains(QRegularExpression(QStringLiteral("readonly property real cell: 10\\s*\\r?\\n"))));
}

QTEST_MAIN(SvgTest)
