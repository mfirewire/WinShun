#include "Svg.h"

#include "SvgText.h"

#include <windows.h>

#include <QByteArray>
#include <QCoreApplication>
#include <QGuiApplication>
#include <QImage>
#include <QPainter>
#include <QRectF>
#include <QString>
#include <QSvgRenderer>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace ws::extract {
namespace {

using extractproto::SvgReason;

// This program's folder, where the package keeps platforms/qoffscreen.dll.
QString programDir()
{
    wchar_t path[MAX_PATH];
    const DWORD n = ::GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (n == 0 || n >= MAX_PATH)
        return {};
    QString dir = QString::fromWCharArray(path, static_cast<qsizetype>(n));
    const qsizetype slash = dir.lastIndexOf(u'\\');
    return slash > 0 ? dir.left(slash) : dir;
}

bool fileThere(const QString& path)
{
    return ::GetFileAttributesW(reinterpret_cast<const wchar_t*>(path.utf16())) != INVALID_FILE_ATTRIBUTES;
}

// QGuiApplication on the offscreen platform, made once. False, and the
// caller reports NoRenderer, when the plugin is not where it should be:
// constructing the application without it is a qFatal abort, which no
// answer could be sent after, so the file is looked for first. The
// environment the extractor inherits may name another platform, another
// plugin folder, or other QtSvg options (QT_SVG_DEFAULT_OPTIONS could
// turn animations back on); none of it is let through.
bool ensureGuiApplication(const QString& dir)
{
    if (dir.isEmpty())
        return false;
    const QString platforms = dir + QStringLiteral("\\platforms\\");
    if (!fileThere(platforms + QStringLiteral("qoffscreen.dll"))
        && !fileThere(platforms + QStringLiteral("qoffscreend.dll")))
        return false;
    if (QCoreApplication::instance())
        return true; // the test's own, already offscreen; the extractor makes its below
    qputenv("QT_QPA_PLATFORM", "offscreen");
    qunsetenv("QT_PLUGIN_PATH");
    qunsetenv("QT_QPA_PLATFORM_PLUGIN_PATH");
    qunsetenv("QT_SVG_DEFAULT_OPTIONS");
    // The offscreen platform draws text with FreeType over a font folder
    // it is told of, not DirectWrite: the system's, found by the API and
    // not by an environment variable a caller could have set.
    wchar_t windows[MAX_PATH];
    if (const UINT n = ::GetWindowsDirectoryW(windows, MAX_PATH); n > 0 && n < MAX_PATH)
        qputenv("QT_QPA_FONTDIR", (QString::fromWCharArray(windows, static_cast<qsizetype>(n))
                                       + QStringLiteral("\\Fonts"))
                                      .toUtf8());
    QCoreApplication::setLibraryPaths({dir});
    static char name[] = "WinShunExtract";
    static char* argv[] = {name, nullptr};
    static int argc = 1;
    static auto* const application = new QGuiApplication(argc, argv); // never deleted: the process ends after the drawing
    (void)application;
    return true;
}

Status statusFor(SvgReason reason)
{
    switch (reason) {
    case SvgReason::Empty:
        return Status::NoText;
    case SvgReason::NotSvg:
    case SvgReason::Broken:
        return Status::Broken;
    default:
        return Status::Unsupported;
    }
}

} // namespace

Status renderSvg(Source& source, std::uint32_t largest, SvgPicture& out, std::string_view pluginDir)
{
    out = {};
    if (source.size() > extractproto::kSvgMaxBytes) {
        out.header.reason = SvgReason::TooLarge;
        return Status::Unsupported;
    }
    std::string bytes(static_cast<std::size_t>(source.size()), '\0');
    if (!bytes.empty() && !source.readExact(0, bytes.data(), bytes.size())) {
        out.header.reason = SvgReason::Broken;
        return Status::Broken;
    }
    const svgtext::Prepared prepared = svgtext::prepare(bytes);
    out.header.flags = prepared.flags;
    out.header.logicalWidth = prepared.logicalWidth;
    out.header.logicalHeight = prepared.logicalHeight;
    out.header.logicalKind = prepared.logicalKind;
    out.header.reason = prepared.reason;
    if (prepared.reason != SvgReason::None)
        return statusFor(prepared.reason);

    const QString dir = pluginDir.empty() ? programDir()
                                          : QString::fromUtf8(pluginDir.data(), static_cast<qsizetype>(pluginDir.size()));
    if (!ensureGuiApplication(dir)) {
        out.header.reason = SvgReason::NoRenderer;
        return Status::Unsupported;
    }

    std::uint32_t width = prepared.rasterWidth;
    std::uint32_t height = prepared.rasterHeight;
    if (largest > 0 && std::max(width, height) > largest) {
        const double scale = static_cast<double>(largest) / std::max(width, height);
        width = std::max(1u, static_cast<std::uint32_t>(std::round(width * scale)));
        height = std::max(1u, static_cast<std::uint32_t>(std::round(height * scale)));
    }

    QSvgRenderer renderer;
    // Not AssumeTrustedSource: QtSvg's own limits for what it does not
    // know stay on, behind the stripping and the sandbox's caps. Said
    // outright, not left to a default the environment can move.
    renderer.setOptions(QtSvg::DisableAnimations);
    if (!renderer.load(QByteArray(prepared.text.data(), static_cast<qsizetype>(prepared.text.size())))
        || !renderer.isValid()) {
        out.header.reason = SvgReason::NotSvg;
        return Status::Broken;
    }
    // None stretches the viewBox over the whole picture: the file's
    // own none, or a meet/slice already settled into a widened
    // viewBox of the raster's ratio (SvgText). Meet/slice still
    // standing here had no usable viewBox to widen, or one too
    // extreme to write: Qt cannot be asked for either with its
    // alignment (KeepAspectRatio centres, KeepAspectRatioByExpanding
    // is silently ignored), so the rectangle is worked out here --
    // the viewBox scaled by the smaller (meet) or larger (slice)
    // ratio, placed by the alignment, slice clipped to the picture --
    // and the renderer stretches the viewBox onto a rectangle of
    // its own ratio, which distorts nothing.
    const bool slice = prepared.aspect == svgtext::Aspect::Slice;
    renderer.setAspectRatioMode(Qt::IgnoreAspectRatio);
    QRectF bounds(0, 0, width, height);
    if (prepared.aspect != svgtext::Aspect::None) {
        const QRectF viewBox = renderer.viewBoxF();
        if (viewBox.width() > 0 && viewBox.height() > 0) {
            const double scale = slice ? std::max(width / viewBox.width(), height / viewBox.height())
                                       : std::min(width / viewBox.width(), height / viewBox.height());
            const double rectWidth = viewBox.width() * scale;
            const double rectHeight = viewBox.height() * scale;
            bounds = QRectF(prepared.alignX * (width - rectWidth), prepared.alignY * (height - rectHeight),
                rectWidth, rectHeight);
        } else if (!slice) {
            renderer.setAspectRatioMode(Qt::KeepAspectRatio);
        }
    }

    QImage image(static_cast<int>(width), static_cast<int>(height), QImage::Format_ARGB32_Premultiplied);
    if (image.isNull()) {
        out.header.reason = SvgReason::Broken;
        return Status::Broken;
    }
    image.fill(Qt::transparent);
    {
        QPainter painter(&image);
        painter.setRenderHints(QPainter::Antialiasing | QPainter::SmoothPixmapTransform);
        if (slice)
            painter.setClipRect(QRectF(0, 0, width, height));
        renderer.render(&painter, bounds);
    }
    // Nothing to see: a premultiplied transparent pixel is all zero, so a
    // word at a time settles it, and an empty drawing sends no pixels.
    bool anything = false;
    for (int y = 0; y < image.height() && !anything; ++y) {
        const auto* line = reinterpret_cast<const std::uint32_t*>(image.constScanLine(y));
        for (int x = 0; x < image.width(); ++x) {
            if (line[x] != 0) {
                anything = true;
                break;
            }
        }
    }
    if (!anything) {
        out.header.reason = SvgReason::Empty;
        return Status::NoText;
    }
    out.header.width = width;
    out.header.height = height;
    out.header.reason = SvgReason::None;
    out.bgra.resize(static_cast<std::size_t>(width) * height * 4);
    for (int y = 0; y < image.height(); ++y)
        std::memcpy(out.bgra.data() + static_cast<std::size_t>(y) * width * 4, image.constScanLine(y),
            static_cast<std::size_t>(width) * 4);
    return Status::Ok;
}

} // namespace ws::extract
