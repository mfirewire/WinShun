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

#include <QCryptographicHash>
#include <QDir>
#include <QFontDatabase>
#include <QProcess>
#include <QProcessEnvironment>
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
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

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

void SvgTest::fontFallbackRewrite()
{
    // Qt-free, against a made-up font list: what a declaration resolves
    // to is pinned row by row, whatever fonts the runner happens to
    // have. Segoe UI and the YaHei/SimSun .ttc families are absent on
    // purpose -- that is the shape the fallback exists for.
    const std::vector<std::string> families = {"Arial", "Tahoma", "Times New Roman", "Consolas",
        "SimHei", "FangSong", "My Custom Font", "Comic Sans MS", "Impact"};
    const svgtext::FontPicks picks = svgtext::fontPicks(families);
    QCOMPARE(picks.sans, std::string("Arial"));
    QCOMPARE(picks.serif, std::string("Times New Roman"));
    QCOMPARE(picks.mono, std::string("Consolas"));
    QCOMPARE(picks.cursive, std::string("Comic Sans MS"));
    QCOMPARE(picks.fantasy, std::string("Impact"));
    QCOMPARE(picks.cjkSans, std::string("SimHei")); // YaHei not enumerated: the .ttf that is
    QCOMPARE(picks.cjkSerif, std::string("FangSong"));

    // Picks with nothing to pick from: sans falls to the CJK sans
    // before the literal name, the other generics to the sans pick
    // (never an uninstalled literal, which would land on the first
    // enumerated family again), the CJK picks empty.
    const svgtext::FontPicks bare = svgtext::fontPicks({});
    QCOMPARE(bare.sans, std::string("Arial"));
    QCOMPARE(bare.serif, std::string("Arial"));
    QCOMPARE(bare.mono, std::string("Arial"));
    QVERIFY(bare.cjkSans.empty() && bare.cjkSerif.empty());
    QCOMPARE(svgtext::fontPicks({"SimHei"}).sans, std::string("SimHei"));
    QCOMPARE(svgtext::fontPicks({"ARIAL"}).sans, std::string("ARIAL")); // enumerated spelling

    // The substitution table, pair by pair.
    const auto subs = svgtext::fontSubstitutions(picks, families);
    const auto subFor = [&subs](const std::string& name) {
        for (const auto& [key, value] : subs)
            if (key == name)
                return value;
        return std::vector<std::string> {"<absent>"};
    };
    QCOMPARE(subFor("sans-serif"), (std::vector<std::string> {"Arial", "SimHei"}));
    QCOMPARE(subFor("serif"), (std::vector<std::string> {"Times New Roman", "FangSong"}));
    QCOMPARE(subFor("monospace"), (std::vector<std::string> {"Consolas", "SimHei"}));
    QCOMPARE(subFor("cursive"), (std::vector<std::string> {"Comic Sans MS", "FangSong"}));
    QCOMPARE(subFor("fantasy"), (std::vector<std::string> {"Impact"}));
    QCOMPARE(subFor("fangsong"), (std::vector<std::string> {"FangSong"}));
    QCOMPARE(subFor("Helvetica"), (std::vector<std::string> {"Arial", "SimHei"}));
    QCOMPARE(subFor("Times"), (std::vector<std::string> {"Times New Roman", "FangSong"}));
    QCOMPARE(subFor("Courier"), (std::vector<std::string> {"Consolas", "SimHei"}));
    QCOMPARE(subFor("Sans Serif"), (std::vector<std::string> {"Arial", "SimHei"}));
    QCOMPARE(subFor("MS Shell Dlg"), (std::vector<std::string> {"Tahoma"})); // Tahoma enumerated
    QCOMPARE(subFor("Georgia"), (std::vector<std::string> {"Times New Roman"})); // absent preference
    QCOMPARE(subFor("SimSun"), (std::vector<std::string> {"FangSong"}));
    QCOMPARE(subFor(QStringLiteral("微软雅黑").toStdString()), (std::vector<std::string> {"SimHei"}));
    QCOMPARE(subFor(QStringLiteral("宋体").toStdString()), (std::vector<std::string> {"FangSong"}));
    bool shellSans = false;
    for (const auto& [key, value] : svgtext::fontSubstitutions(bare, {})) {
        QVERIFY2(!value.empty(), key.c_str());
        if (key == "MS Shell Dlg")
            shellSans = value == std::vector<std::string> {"Arial"}; // no Tahoma: the sans pick
    }
    QVERIFY(shellSans);

    const auto rewritten = [&families, &picks](const std::string& svg) {
        return svgtext::applyFontFallback(svg, families, picks);
    };
    // The root carries a sentinel installed family: retained as-is,
    // it blocks the root injection, whose font-family="Arial" would
    // otherwise mask every Arial-target row below.
    const auto declares = [&rewritten](const std::string& body, const std::string& want) {
        return rewritten("<svg viewBox=\"0 0 10 10\" font-family=\"My Custom Font\">" + body + "</svg>")
                   .find(want)
            != std::string::npos;
    };
    // Two passes: an installed family later in the list beats an alias
    // earlier; an alias beats nothing.
    QVERIFY(declares(R"(<text font-family="Tahoma, Arial">x</text>)", R"(font-family="Tahoma")"));
    QVERIFY(declares(R"(<text font-family="NoSuchFamily123, Tahoma">x</text>)", R"(font-family="Tahoma")"));
    QVERIFY(declares(R"(<text font-family="Helvetica, Tahoma">x</text>)", R"(font-family="Tahoma")"));
    QVERIFY(declares(R"(<text font-family="Segoe UI, Tahoma">x</text>)", R"(font-family="Tahoma")"));
    QVERIFY(declares(R"(<text font-family="Helvetica, NoSuchFamily123">x</text>)", R"(font-family="Arial")"));
    QVERIFY(declares(R"(<text font-family="Helvetica, serif">x</text>)", R"(font-family="Times New Roman")"));
    QVERIFY(declares("<text font-family=\"" + QStringLiteral("微软雅黑").toStdString() + ", Tahoma\">x</text>",
        R"(font-family="Tahoma")"));
    QVERIFY(declares(R"(<text font-family="NoSuchFamily123">x</text>)", R"(font-family="Arial")"));
    QVERIFY(declares(R"(<text font-family="">x</text>)", R"(font-family="Arial")"));
    QVERIFY(declares(R"(<text font-family="sans-serif">x</text>)", R"(font-family="Arial")"));
    QVERIFY(declares(R"(<text font-family="SERIF">x</text>)", R"(font-family="Times New Roman")"));
    QVERIFY(declares(R"(<text font-family="monospace">x</text>)", R"(font-family="Consolas")"));
    QVERIFY(declares(R"(<text font-family="cursive">x</text>)", R"(font-family="Comic Sans MS")"));
    QVERIFY(declares(R"(<text font-family="fantasy">x</text>)", R"(font-family="Impact")"));
    QVERIFY(declares(R"(<text font-family="fangsong">x</text>)", R"(font-family="FangSong")"));
    QVERIFY(declares(R"(<text font-family="My Custom Font">x</text>)", R"(<text font-family="My Custom Font">)"));
    QVERIFY(declares(R"(<text font-family="tahoma">x</text>)", R"(font-family="Tahoma")"));
    QVERIFY(declares(R"(<text font-family="inherit">x</text>)", R"(font-family="inherit")"));
    QVERIFY(declares(R"(<text font-family="unset">x</text>)", R"(font-family="unset")"));
    QVERIFY(declares(R"(<text font-family="initial">x</text>)", R"(font-family="Arial")"));
    QVERIFY(declares(R"(<text font-family="revert-layer">x</text>)", R"(font-family="Arial")"));
    QVERIFY(declares(R"SVG(<text font-family="var(--x)">x</text>)SVG", R"SVG(font-family="var(--x)")SVG"));
    QVERIFY(declares(R"(<text font-family="inherit, Arial">x</text>)", R"(font-family="Arial")"));
    QVERIFY(declares(R"(<text font-family="'serif'">x</text>)", R"(font-family="Arial")")); // quoted: a family name, not the generic
    QVERIFY(declares(R"(<text style="font-family:'serif'">x</text>)", "font-family:Arial"));
    QVERIFY(declares(R"(<text font-family="&quot;serif&quot;">x</text>)", R"(font-family="Arial")")); // reference-spelled quotes: no match, sans
    QVERIFY(declares(R"(<text font-family="Arial /*c*/, Tahoma">x</text>)", R"(font-family="Tahoma")"));
    QVERIFY(declares(R"(<text font-family="Arial&#44; Tahoma">x</text>)", R"(font-family="Arial")"));
    QVERIFY(declares(R"(<text font-family=Tahoma/>)", R"(font-family="Tahoma"/>)"));
    // An unquoted style value gains quotes whole when a declaration in
    // it is rewritten: the resolved name's spaces must not split the
    // value into further attributes.
    QVERIFY(declares(R"(<text style=font-family:serif>x</text>)",
        R"(style="font-family:Times New Roman")"));
    QVERIFY(declares(R"(<text style=font-family:>x</text>)", R"(style="font-family:Arial")"));
    QVERIFY(declares(R"(<text style=font-family:'serif'>x</text>)", R"(style="font-family:Arial")"));
    QVERIFY(declares(R"(<text style=font-family:"serif">x</text>)", R"(style='font-family:Arial')"));
    QVERIFY(declares(R"(<text style="font-family: NoSuchFamily123, Tahoma !important">x</text>)",
        "font-family: Tahoma !important"));
    QVERIFY(declares(R"(<style>.a{font-family:serif}</style><text class="a">x</text>)",
        "font-family:Times New Roman"));
    QVERIFY(declares(R"(<style>@media all{.a{FONT-FAMILY : monospace}}</style><text class="a">x</text>)",
        "FONT-FAMILY : Consolas"));
    QVERIFY(declares(R"(<svg:style>.a{font-family:serif}</svg:style><text class="a">x</text>)",
        "font-family:Times New Roman"));
    QVERIFY(declares(R"(<style><![CDATA[.a{font-family:serif}]]></style><text class="a">x</text>)",
        "font-family:Times New Roman"));
    // The font shorthand: only the family part is rewritten.
    QVERIFY(declares(R"(<text style="font: italic bold 12px/1.5 NoSuchFamily123, Arial">x</text>)",
        "font: italic bold 12px/1.5 Arial"));
    QVERIFY(declares(R"(<text style="font: oblique 10deg 12px Tahoma">x</text>)",
        "font: oblique 10deg 12px Tahoma"));
    QVERIFY(declares(R"(<text style="font:12px / 1.5 NoSuchFamily123, Tahoma">x</text>)",
        "font:12px / 1.5 Tahoma"));
    QVERIFY(declares(R"(<text style="font:12PX NoSuchFamily123, Tahoma">x</text>)", "font:12PX Tahoma"));
    QVERIFY(declares(R"(<text style="font:LARGE NoSuchFamily123, Tahoma">x</text>)", "font:LARGE Tahoma"));
    QVERIFY(declares(R"(<text style="font:menu">x</text>)", "font:menu"));
    QVERIFY(declares(R"(<text style="font:calc(12px) Tahoma">x</text>)", "font:calc(12px) Tahoma"));
    QVERIFY(declares(R"(<text style="font:12px/calc(1.5) Tahoma">x</text>)", "font:12px/calc(1.5) Tahoma"));

    // Root injection, and never a second font-family attribute (that
    // would fail the whole load).
    QVERIFY(rewritten(R"(<svg viewBox="0 0 10 10"><text>x</text></svg>)")
                .find(R"(<svg viewBox="0 0 10 10" font-family="Arial">)")
        != std::string::npos);
    QVERIFY(rewritten(R"(<svg viewBox="0 0 10 10" FONT-FAMILY="serif"><text>x</text></svg>)")
                .find(R"(font-family="Arial")")
        == std::string::npos);
    QVERIFY(rewritten(R"(<svg viewBox="0 0 10 10" style="fill:red"><text>x</text></svg>)")
                .find(R"(font-family="Arial")")
        != std::string::npos);
    QVERIFY(rewritten(R"(<svg viewBox="0 0 10 10"/>)").find(R"(font-family="Arial"/>)") != std::string::npos);
    QVERIFY(rewritten(R"(<svg viewBox="0 0 10 10" font-family="inherit"><text>x</text></svg>)")
                .find(R"(font-family="Arial")")
        != std::string::npos); // root inherit has no parent
    QVERIFY(rewritten(R"(<svg viewBox="0 0 10 10" style="font-family:unset"><text>x</text></svg>)")
                .find("font-family:Arial")
        != std::string::npos);
    QCOMPARE(rewritten(R"(<svg viewBox="0 0 10 10")"), std::string(R"(<svg viewBox="0 0 10 10")"));

    // Nothing that is not a declaration is rewritten.
    const std::string kept = rewritten(
        R"(<svg viewBox="0 0 10 10"><title>font-family:serif</title><text data-note="font-family:serif">font-family:serif</text>)"
        R"(<!-- font-family:serif --><script>var s="font-family:serif";</script>)"
        R"(<style>.font-family:hover{fill:red}.a{content:"font-family:serif";--font-family:serif;my-font-family:serif}</style></svg>)");
    QVERIFY(kept.find(R"(<title>font-family:serif</title>)") != std::string::npos);
    QVERIFY(kept.find(R"(data-note="font-family:serif")") != std::string::npos);
    QVERIFY(kept.find(R"(>font-family:serif</text>)") != std::string::npos);
    QVERIFY(kept.find("<!-- font-family:serif -->") != std::string::npos);
    QVERIFY(kept.find(R"(<script>var s="font-family:serif";</script>)") != std::string::npos);
    QVERIFY(kept.find(R"(.font-family:hover{fill:red})") != std::string::npos);
    QVERIFY(kept.find(R"(content:"font-family:serif")") != std::string::npos);
    QVERIFY(kept.find("--font-family:serif") != std::string::npos);
    QVERIFY(kept.find("my-font-family:serif") != std::string::npos);
    QVERIFY(declares(R"(<style>.a{.font-family:hover{fill:red}}</style><text>x</text>)",
        ".a{.font-family:hover{fill:red}}"));
    QVERIFY(declares(R"(<text x:font-family="serif">x</text>)", R"(x:font-family="serif")"));

    // More of the plan's rows: quoted comma family, escaped and
    // character-reference spellings, name boundaries, style shapes.
    QVERIFY(declares(R"(<text font-family="'No, Such', Tahoma">x</text>)", R"(font-family="Tahoma")"));
    QVERIFY(declares(R"(<text font-family="Taho\6d a">x</text>)", R"(font-family="Tahoma")"));
    QVERIFY(declares(R"(<text font-family="Taho&#109;a">x</text>)", R"(font-family="Tahoma")"));
    QVERIFY(declares(R"(<text font-family="Arial /*c*/">x</text>)", R"(<text font-family="Arial">)"));
    QVERIFY(declares(R"(<text font-family="MS Shell Dlg">x</text>)", R"(font-family="Tahoma")"));
    QVERIFY(declares(R"(<style>.a{xfont-family:serif;#font-family:serif;font-family-x:serif}</style><text class="a">x</text>)",
        "xfont-family:serif;#font-family:serif;font-family-x:serif"));
    QVERIFY(declares(R"(<text style="xfont-family:serif">x</text>)", "xfont-family:serif"));
    QVERIFY(declares(R"(<style/><text font-family="serif">x</text>)", R"(font-family="Times New Roman")"));
    QVERIFY(declares(R"(<style>.a{content:"</style><text font-family="serif">x</text>)",
        R"(font-family="Times New Roman")"));
    QVERIFY(declares(R"(<![CDATA[font-family:serif]]><text font-family="serif">x</text>)",
        "<![CDATA[font-family:serif]]>"));
    QCOMPARE(bare.cursive, std::string("Arial"));
    QCOMPARE(bare.fantasy, std::string("Arial"));
    // An empty CJK pick is a miss, never an empty declaration.
    QVERIFY(svgtext::applyFontFallback(R"(<svg viewBox="0 0 10 10"><text font-family="fangsong">x</text></svg>)",
                {}, bare)
                .find(R"(font-family="Arial")")
        != std::string::npos);
    // Substitution order is pinned, not only membership.
    QCOMPARE(subs.front().first, std::string("sans-serif"));
    QVERIFY(subs.size() > 10 && subs[1].first == "ui-sans-serif");
    // Safety: a hostile enumerated family is skipped, a stripped
    // @font-face does not come back, and verified input stays verified
    // in shape (no external reference is introduced by the rewrite).
    const std::vector<std::string> hostile = {"Arial", "Evil\" href=\"http://example.invalid/"};
    const std::string safe = svgtext::applyFontFallback(
        R"(<svg viewBox="0 0 10 10"><text font-family="Evil&quot; href=&quot;http://example.invalid/">x</text></svg>)",
        hostile, svgtext::fontPicks(hostile));
    QVERIFY(safe.find(R"(<text font-family="Arial">)") != std::string::npos);
    const svgtext::Prepared prepared = svgtext::prepare(
        R"(<svg viewBox="0 0 10 10"><style>@font-face{font-family:x;src:url(evil.woff)}</style><text>x</text></svg>)");
    QCOMPARE(prepared.reason, SvgReason::None);
    const std::string after = rewritten(prepared.text);
    QVERIFY(after.find("@font-face") == std::string::npos);
    QVERIFY(after.find("evil.woff") == std::string::npos);
    QVERIFY(after.find("http") == std::string::npos);

    // Constructed inputs stay linear through the rewrite too.
    const auto repeated = [](const char* piece, int times) {
        std::string out;
        for (int i = 0; i < times; ++i)
            out += piece;
        return out;
    };
    for (const std::string& needle : {repeated(R"(<text font-family=")", 20000),
             repeated("<style", 20000), repeated("<style>{font-family:", 20000),
             repeated("<!--", 50000), repeated("<![CDATA[", 20000),
             std::string(R"(<svg><text font-family=")") + repeated("NoSuchFamily123,", 5000)
                 + R"("x</text></svg>)"}) {
        QElapsedTimer timer;
        timer.start();
        const std::string out = rewritten(needle);
        QVERIFY(timer.elapsed() < 5000);
        QVERIFY(out.size() <= needle.size() * 4 + 1024);
    }
}

void SvgTest::fontFallbackRenders()
{
    // The gate child: a fresh process whose first drawing has no text
    // (the font layer is skipped whole), then two text drawings that
    // must still get it built. Hashes only; the parent holds the
    // references, so nothing here pre-builds the cache in question.
    if (!qEnvironmentVariable("WS_SVG_GATE_CHILD").isEmpty()) {
        // Hashes to a file the parent reads: qInfo/pipe capture from
        // a re-exec'd QtTest child proved empty in the spike run.
        const QString outPath = qEnvironmentVariable("WS_SVG_GATE_OUT");
        if (!outPath.isEmpty())
            std::freopen(outPath.toUtf8().constData(), "w", stdout);
        const auto hashOf = [](const std::string& svg) {
            const extract::SvgPicture picture = draw(svg);
            return QString::fromLatin1(QCryptographicHash::hash(
                QByteArray(picture.bgra.data(), static_cast<qsizetype>(picture.bgra.size())),
                QCryptographicHash::Sha256).toHex());
        };
        std::printf("gate notext %s\n", qPrintable(hashOf(
            R"(<svg viewBox="0 0 800 100"><rect width="800" height="100" fill="#00aa00"/></svg>)")));
        std::printf("gate unspec %s\n", qPrintable(hashOf(
            R"(<svg viewBox="0 0 800 100"><text x="10" y="50" font-size="32">o n m w W x - Unique</text></svg>)")));
        std::printf("gate tahoma %s\n", qPrintable(hashOf(
            R"(<svg viewBox="0 0 800 100"><text x="10" y="50" font-size="32" font-family="NoSuchFamily123, Tahoma">o n m w W x - Unique</text></svg>)")));
        std::fflush(stdout);
        return;
    }
    // The pins' premise, hard: a changed runner font set is a signal,
    // not a flake to retry past.
    const QStringList families = QFontDatabase::families();
    for (const char* family : {"Arial", "Times New Roman", "Consolas", "Tahoma"})
        QVERIFY2(families.contains(QString::fromLatin1(family)), family);

    const auto form = [](const std::string& attrs, const std::string& before = "",
                          const std::string& body = "o n m w W x - Unique") {
        return draw("<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 800 100\">" + before
            + "<text x=\"10\" y=\"50\" font-size=\"32\" fill=\"#000000\" " + attrs + ">" + body
            + "</text></svg>");
    };
    const extract::SvgPicture arial = form(R"(font-family="Arial")");
    QCOMPARE(arial.header.reason, SvgReason::None);
    // Shapes that used to land on the first enumerated family, the
    // sample's unspecified text first. (Were that family Arial itself
    // this group could not tell; the non-Arial targets below and the
    // Qt-free pins carry that.)
    QCOMPARE(form("").bgra, arial.bgra);
    QCOMPARE(form(R"(font-family="sans-serif")").bgra, arial.bgra);
    QCOMPARE(form(R"(font-family="Arial, Helvetica, sans-serif")").bgra, arial.bgra);
    QCOMPARE(form(R"(font-family="NoSuchFamily123, Arial")").bgra, arial.bgra);
    QCOMPARE(form(R"(font-family="NoSuchFamily123")").bgra, arial.bgra);
    QCOMPARE(form(R"(font-family="Helvetica")").bgra, arial.bgra);
    QCOMPARE(form(R"(class="a")", R"(<style>.a{font-family:NoSuchFamily123, Arial}</style>)").bgra, arial.bgra);
    QCOMPARE(form(R"(style="font-family:NoSuchFamily123, Arial")").bgra, arial.bgra);
    const extract::SvgPicture tahoma = form(R"(font-family="Tahoma")");
    const extract::SvgPicture times = form(R"(font-family="Times New Roman")");
    const extract::SvgPicture consolas = form(R"(font-family="Consolas")");
    QCOMPARE(form(R"(font-family="NoSuchFamily123, Tahoma")").bgra, tahoma.bgra);
    QCOMPARE(form(R"(font-family="NoSuchFamily123, serif")").bgra, times.bgra);
    QCOMPARE(form(R"(font-family="serif")").bgra, times.bgra);
    QCOMPARE(form(R"(font-family="monospace")").bgra, consolas.bgra);
    QVERIFY(tahoma.bgra != arial.bgra); // an installed family is not flattened to Arial

    // The sample's shape: many texts, no font-family anywhere.
    const auto sampleShape = [](const std::string& rootAttrs) {
        std::string svg = "<svg viewBox=\"-50 -30 800 450\"" + rootAttrs + ">";
        for (int i = 0; i < 12; ++i)
            svg += "<text x=\"0\" y=\"" + std::to_string(i * 30)
                + "\" font-size=\"20\">o n m w W x - Unique</text>";
        return draw(svg + "</svg>");
    };
    QCOMPARE(sampleShape("").bgra, sampleShape(R"( font-family="Arial")").bgra);

    // In the real sandbox process: the production path (enumerate
    // under the restricted token, then rewrite) is pinned, not only
    // this process's. The unspecified/Arial pair alone would converge
    // even if enumeration failed in the sandbox (the literal Arial
    // fallback meets the explicit Arial), so a list resolving to
    // Tahoma -- a face enumeration must actually find -- is pinned
    // against the explicit Tahoma shape, and Tahoma against Arial.
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    DocExtractor extractor(1, DocExtractor::Priority::Normal);
    const auto sandboxed = [&dir, &extractor](const QString& name, const std::string& svg) {
        const QString path = dir.filePath(name);
        QFile file(path);
        if (!file.open(QIODevice::WriteOnly))
            return std::string();
        file.write(svg.data(), static_cast<qsizetype>(svg.size()));
        file.close();
        const DocExtractor::SvgRendered drawn
            = extractor.renderSvg(QDir::toNativeSeparators(path).toStdWString(), [] { return false; });
        return drawn.status == Status::Ok ? drawn.bgra : std::string();
    };
    const std::string sandboxUnspec = sandboxed(QStringLiteral("unspec.svg"),
        R"(<svg viewBox="0 0 800 100"><text x="10" y="50" font-size="32">o n m w W x - Unique</text></svg>)");
    QVERIFY(!sandboxUnspec.empty());
    const std::string sandboxArial = sandboxed(QStringLiteral("arial.svg"),
        R"(<svg viewBox="0 0 800 100"><text x="10" y="50" font-size="32" font-family="Arial">o n m w W x - Unique</text></svg>)");
    QCOMPARE(sandboxUnspec, sandboxArial);
    const std::string sandboxTahoma = sandboxed(QStringLiteral("tahoma.svg"),
        R"(<svg viewBox="0 0 800 100"><text x="10" y="50" font-size="32" font-family="Tahoma">o n m w W x - Unique</text></svg>)");
    QVERIFY(!sandboxTahoma.empty());
    QVERIFY(sandboxTahoma != sandboxArial);
    QCOMPARE(sandboxed(QStringLiteral("list.svg"),
                 R"(<svg viewBox="0 0 800 100"><text x="10" y="50" font-size="32" font-family="NoSuchFamily123, Tahoma">o n m w W x - Unique</text></svg>)"),
        sandboxTahoma);

    // The no-text gate, in a child process (above).
    QProcess child;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("WS_SVG_GATE_CHILD"), QStringLiteral("1"));
    const QString gatePath = dir.filePath(QStringLiteral("gate.txt"));
    env.insert(QStringLiteral("WS_SVG_GATE_OUT"), gatePath);
    child.setProcessEnvironment(env);
    child.setProcessChannelMode(QProcess::MergedChannels);
    child.start(QCoreApplication::applicationFilePath(), {QStringLiteral("fontFallbackRenders")});
    QVERIFY(child.waitForFinished(60000));
    QFile gateFile(gatePath);
    const QString gateOut = gateFile.open(QIODevice::ReadOnly)
        ? QString::fromUtf8(gateFile.readAll()) : QString();
    QCOMPARE(child.exitCode(), 0);
    const auto gateHash = [&gateOut](const char* name) {
        const QRegularExpressionMatch found = QRegularExpression(
            QStringLiteral("gate ") + QString::fromLatin1(name) + QStringLiteral(" ([0-9a-f]{64})"))
                                                 .match(gateOut);
        return found.hasMatch() ? found.captured(1) : QString();
    };
    const auto hashOf = [](const extract::SvgPicture& picture) {
        return QString::fromLatin1(QCryptographicHash::hash(
            QByteArray(picture.bgra.data(), static_cast<qsizetype>(picture.bgra.size())),
            QCryptographicHash::Sha256).toHex());
    };
    QCOMPARE(gateHash("notext"), hashOf(draw(R"(<svg viewBox="0 0 800 100"><rect width="800" height="100" fill="#00aa00"/></svg>)")));
    QCOMPARE(gateHash("unspec"), hashOf(form("")));
    QCOMPARE(gateHash("tahoma"), hashOf(tahoma));

    // Chinese: unspecified text reaches a real CJK face, told from
    // tofu by two different strings drawing differently (a .notdef
    // box is the same box for every character).
    std::vector<std::string> familyNames;
    for (const QString& family : families)
        familyNames.push_back(family.toStdString());
    const svgtext::FontPicks picks = svgtext::fontPicks(familyNames);
    if (picks.cjkSans.empty()) {
        QVERIFY(picks.cjkSans.empty());
        qWarning("fontFallbackRenders: no CJK family enumerated; the Chinese shape is not "
                 "discriminated on this runner. Families: %s",
            qPrintable(families.join(QStringLiteral("|"))));
    } else {
        const std::string zh = QStringLiteral("中文测试").toStdString();
        const std::string zhAlt = QStringLiteral("汉字测验").toStdString();
        const extract::SvgPicture pickForm = form("font-family=\"" + picks.cjkSans + "\"", "", zh);
        QVERIFY(pickForm.bgra != form("font-family=\"" + picks.cjkSans + "\"", "", zhAlt).bgra);
        const extract::SvgPicture unspecZh = form("", "", zh);
        QVERIFY(unspecZh.bgra != form("", "", zhAlt).bgra); // not tofu
        // No exact equality with pickForm: the engine's own fallback
        // may settle on another real CJK family, which is not a
        // failure; not-tofu above is the criterion.
    }
}

QTEST_MAIN(SvgTest)
