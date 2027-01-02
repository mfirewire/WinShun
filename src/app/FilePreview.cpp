#include "FilePreview.h"

#include "ArchiveTree.h"
#include "DiagnosticLog.h"
#include "DocExtractor.h"
#include "Documents.h"
#include "SyntaxSpans.h"
#include "MarkdownPreview.h"
#include "SystemTheme.h"
#include "UiSize.h"

#include "FileIconProvider.h"
#include "PictureFile.h"
#include "Query.h"
#include "FileText.h"
#include "platform/ComWorker.h"
#include "platform/ExternalPreview.h"
#include "platform/FileTypeName.h"
#include "platform/Integrity.h"
#include "platform/PreviewHost.h"
#include "platform/Shell.h"
#include "platform/WindowEffects.h"
#include "VideoView.h"

#include <QClipboard>
#include <QCoreApplication>
#include <QDateTime>
#include <QFileInfo>
#include <QGuiApplication>
#include <QLocale>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickTextDocument>
#include <QQuickWindow>
#include <QScreen>
#include <QStyleHints>
#include <QTransform>
#include <QtMath>

#include <windows.h>
#include <propkey.h>
#include <propvarutil.h>
#include <shobjidl.h>
#include <shellapi.h>
#include <shlwapi.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <deque>
#include <mutex>
#include <utility>

using Microsoft::WRL::ComPtr;
using namespace Qt::StringLiterals;

namespace ws {

namespace {

constexpr std::size_t kTextBytes = 1u << 20; // the start of a text file shown: 1 MB
constexpr qsizetype kPieceChars = 2000; // a longer line goes in pieces (one row of the list each)
constexpr int kLargestPicture = 4096; // pixels on the longer side; larger ones are scaled down as decoded
constexpr int kThumbnailPx = 512;
constexpr int kFolderItemsCounted = 10000;
// How long a followed row (the pointer on it, the arrow keys on it) stays
// before a preview handler starts on its file: with the launcher's own 200 ms
// for the pointer (Main.qml), Windows' hover time. The window shows the
// file's thumbnail meanwhile (apply).
constexpr std::chrono::milliseconds kFollowedHandlerWait {200};
// Reading a file (GitHub #307). Still Loading after kSlow: the window says
// so; after kStalled: it says the file's place may not be answering, and the
// log tells where the reading stands. A thread kept by one file for kKept is
// left to it, and the next file is read on another, kLanes at the most.
constexpr std::chrono::milliseconds kSlow {250};
constexpr std::chrono::milliseconds kStalled {5000};
constexpr std::chrono::milliseconds kKept {2000};
constexpr std::size_t kLanes = 4;

qint64 steadyMs()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

std::mutex g_readProbeMutex;
std::function<void(const QString&)> g_readProbe; // FilePreview::setReadProbe

constexpr std::size_t kMaxRecordedFailures = 16;
std::mutex g_failuresMutex;
std::deque<QJsonObject> g_recentFailures;
qint64 g_failureCount = 0;

void recordPreviewFailure(const PreviewHost::Failure& failure, const PreviewHost::HandlerInfo& info, bool elevated,
    std::optional<bool> tableFallback)
{
    QJsonObject event = PreviewHost::failureJson(failure, info, elevated);
    if (tableFallback)
        event[u"table_fallback"_s] = *tableFallback;
    diagnostics::record(u"preview-handler-failed"_s, event);
    event[u"at"_s] = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
    std::lock_guard lock(g_failuresMutex);
    ++g_failureCount;
    if (g_recentFailures.size() >= kMaxRecordedFailures)
        g_recentFailures.pop_front();
    g_recentFailures.push_back(std::move(event));
}

// Kinds Windows Imaging Component reads, with the codecs it comes with or a
// common add-on (HEIF, WebP, AVIF, RAW image extensions from the Store).
bool isPicture(const QString& suffix)
{
    static const QStringList kTypes {u"jpg"_s, u"jpeg"_s, u"jpe"_s, u"jfif"_s, u"png"_s, u"gif"_s, u"bmp"_s, u"dib"_s,
        u"tif"_s, u"tiff"_s, u"ico"_s, u"webp"_s, u"heic"_s, u"heif"_s, u"avif"_s, u"jxl"_s, u"jxr"_s, u"wdp"_s, u"hdp"_s,
        u"dds"_s, u"dng"_s, u"cr2"_s, u"cr3"_s, u"nef"_s, u"arw"_s, u"orf"_s, u"rw2"_s, u"raf"_s};
    return kTypes.contains(suffix);
}

// Drawings and layered pictures no codec of Windows reads (GitHub #297):
// drawn in the document reader's process (DocExtractor::renderFile), an
// Illustrator file by its PDF part, a Photoshop one by its flattened picture.
bool isDrawn(const QString& suffix)
{
    return suffix == u"ai" || suffix == u"psd" || suffix == u"psb";
}

// What is inside an archive is listed (GitHub #739) in the document reader's
// process (DocExtractor::listArchive), by the kinds libarchive reads there; a
// file of any of these that is not one (a text called .zip) is told by its bytes.
bool isArchive(const QString& suffix)
{
    static const QStringList kTypes {u"zip"_s, u"7z"_s, u"rar"_s, u"tar"_s, u"tgz"_s, u"gz"_s, u"xz"_s, u"txz"_s, u"lzma"_s,
        u"cab"_s, u"iso"_s, u"lzh"_s, u"lha"_s, u"cpio"_s,
        // zip files by another name
        u"jar"_s, u"war"_s, u"apk"_s, u"aab"_s, u"xpi"_s, u"vsix"_s, u"nupkg"_s, u"whl"_s};
    return kTypes.contains(suffix);
}

bool isPresentationSuffix(const QString& suffix)
{
    static const QStringList kTypes {u"ppt"_s, u"pptx"_s, u"pptm"_s, u"pps"_s, u"ppsx"_s, u"ppsm"_s, u"pot"_s,
        u"potx"_s, u"potm"_s, u"dps"_s, u"dpt"_s, u"odp"_s, u"otp"_s};
    return kTypes.contains(suffix);
}

// A compressed single file is not an archive (a .gz of a log): when it holds
// no tar, there is nothing to list and nothing to say about it.
bool isSingleFileKind(const QString& suffix)
{
    return suffix == u"gz" || suffix == u"xz" || suffix == u"lzma";
}

constexpr std::chrono::milliseconds kArchiveTime {3000}; // an archive is read for its list this long at the most
constexpr std::size_t kArchiveRows = 5000; // rows of its tree that are made; the totals count all
constexpr std::size_t kArchiveOpenRows = 200; // rows shown at first: folders open as deep as that lets
constexpr int kArchiveHead = 56; // what is said above the rows (PreviewBody.qml), about, for the window's height
constexpr qint64 kArchiveMemberPixels = 250'000'000; // a member picture past this is refused from its header, undecoded

// The document reader for the preview (one process at a time, started
// when first asked): drawings (isDrawn) and documents' text. As m_lanes:
// never deleted.
DocExtractor& previewReader()
{
    static auto* const reader = new DocExtractor(1, DocExtractor::Priority::Normal);
    return *reader;
}

constexpr std::int64_t kDocumentBytes = 64ll << 20; // a larger document is not read for its text
constexpr std::int64_t kFontBytes = 32ll << 20; // a larger font is not sent to the reader for its specimen
static_assert(kDocumentBytes == static_cast<std::int64_t>(extractproto::kMaxMemberBytes));
static_assert(kFontBytes == static_cast<std::int64_t>(extractproto::kFontMemberBytes));
constexpr qsizetype kMailChars = 512 << 10; // a mail's body shown: 512K characters
constexpr qsizetype kStructDisplayChars = 512 << 10; // a structured document shown: 512K characters
constexpr std::size_t kStructDisplayBlocks = 20'000; // ... and 20,000 blocks, whichever comes first
// The words searched for are looked for this long before a PDF is shown, so
// that it opens at them; found later, it goes there (PdfPageRenderer).
constexpr std::chrono::milliseconds kFindFirst {120};
constexpr int kPagesWidth = 900; // the window for a PDF's pages beside the launcher (logical)
constexpr int kPagesWidthAlone = 1040; // ... 空格预览's
constexpr int kPdfThumbsRailWidth = 120; // left thumbnail sidebar width in PdfPreview.qml (logical)
constexpr int kPdfThumbsMinWidth = 560; // minimum view width to show the thumbnail sidebar (logical)

// The line over a page's text (documentLines).
QString pageHeading(int page)
{
    return u"—— "_s + QCoreApplication::translate("ws::FilePreview", "第 %1 页").arg(page) + u" ——"_s;
}

// A document's text as the preview shows it, when nothing on this PC shows
// the document itself (no Office, only WPS): its lines, a heading where a
// page, a slide or a sheet begins, and the number beside each line (a
// sheet's own row, else the count of the text's lines; 0 for a heading).
struct DocumentLines {
    QString text;
    QVector<int> numbers;
};

DocumentLines documentLines(const doctext::DocText& doc, qsizetype maxChars)
{
    using doctext::PlaceKind;
    DocumentLines out;
    const auto heading = [&](const QString& title) {
        out.text += u"—— "_s + title + u" ——\n"_s;
        out.numbers.append(0);
    };
    std::string_view rest = doc.text;
    std::size_t next = 0; // the next place
    const doctext::Place* at = nullptr; // the place of this line
    std::uint32_t line = 1;
    int count = 0; // lines of text so far
    while (!rest.empty() && out.text.size() < maxChars) {
        const std::size_t end = rest.find('\n');
        const std::string_view text = rest.substr(0, end);
        rest.remove_prefix(end == std::string_view::npos ? rest.size() : end + 1);
        for (; next < doc.places.size() && doc.places[next].line <= line; ++next) {
            const doctext::Place& p = doc.places[next];
            const bool same = at && at->kind == p.kind
                && (p.kind == PlaceKind::Row ? at->sheet == p.sheet : at->number == p.number);
            if (!same && p.kind == PlaceKind::Page) {
                out.text += pageHeading(static_cast<int>(p.number)) + u'\n';
                out.numbers.append(0);
            } else if (!same && p.kind == PlaceKind::Slide)
                heading(QCoreApplication::translate("ws::FilePreview", "第 %1 张幻灯片").arg(p.number));
            else if (!same && p.kind == PlaceKind::Row)
                heading(p.sheet < doc.sheets.size() ? QString::fromStdString(doc.sheets[p.sheet])
                                                    : QCoreApplication::translate("ws::FilePreview", "工作表"));
            at = &p;
        }
        ++count;
        out.text += QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size()));
        out.text += u'\n';
        out.numbers.append(at && at->kind == PlaceKind::Row ? static_cast<int>(at->number + (line - at->line)) : count);
        ++line;
    }
    return out;
}

// A structured document (StructProtocol.h) on the Markdown face: each
// block a Rich block of escaped text (the document's own words, never its
// markup), a chapter/page/slide a rule and its label, headings the
// outline. Shown: kStructDisplayChars characters and kStructDisplayBlocks
// blocks at the most, cut short said in a last block. `plain` is the same
// words a line a block, for the search marks and copying.
struct StructPreview {
    markdownpreview::Document document;
    QString plain;
    QVector<QImage> images; // by the document's image index; null: not shown
};

QString escapeStructText(const QString& text)
{
    QString out;
    out.reserve(text.size());
    for (qsizetype i = 0; i < text.size(); ++i) {
        const QChar c = text[i];
        if (c == u'&')
            out += u"&amp;"_s;
        else if (c == u'<')
            out += u"&lt;"_s;
        else if (c == u'>')
            out += u"&gt;"_s;
        else if (c == u'\\' || c == u'`' || c == u'*' || c == u'_' || c == u'[' || c == u']' || c == u'~'
            || (i == 0 && (c == u'#' || c == u'-' || c == u'+' || c == u'=' || c == u'|'))) {
            out += u'\\';
            out += c;
        } else {
            out += c;
        }
    }
    return out;
}

QStringList chunkStructText(QString text, qsizetype most)
{
    QStringList chunks;
    while (text.size() > most) {
        qsizetype cut = text.lastIndexOf(u' ', most);
        if (cut < most / 2) {
            cut = most;
            if (cut > 0 && text[cut - 1].isHighSurrogate())
                --cut;
            chunks.append(text.left(cut));
            text = text.sliced(cut);
        } else {
            chunks.append(text.left(cut));
            text = text.sliced(cut + 1);
        }
    }
    if (!text.isEmpty() || chunks.isEmpty())
        chunks.append(text);
    return chunks;
}

StructPreview structPreview(structproto::Document&& source, const QString& imageScheme, quint64 generation,
    bool member = false)
{
    using structproto::Kind;
    StructPreview made;
    made.images.resize(static_cast<qsizetype>(source.images.size()));
    qsizetype chars = 0;
    bool overflow = source.truncated;
    const auto add = [&](markdownpreview::Block block) {
        if (made.document.blocks.size() >= kStructDisplayBlocks
            || chars + block.plain.size() > kStructDisplayChars) {
            overflow = true;
            return false;
        }
        chars += block.plain.size();
        made.document.blocks.push_back(std::move(block));
        return true;
    };
    const auto rich = [&](const QString& markdown, const QString& plain, qreal topGap, qreal bottomGap) {
        markdownpreview::Block block;
        block.kind = markdownpreview::BlockKind::Rich;
        block.text = markdown;
        block.plain = plain;
        block.topGap = topGap;
        block.bottomGap = bottomGap;
        return add(std::move(block));
    };
    for (const structproto::Block& block : source.blocks) {
        if (made.document.blocks.size() >= kStructDisplayBlocks || chars >= kStructDisplayChars) {
            overflow = true;
            break;
        }
        QString text = QString::fromUtf8(block.text);
        text.replace(u"\r\n"_s, u" "_s).replace(u'\r', u' ').replace(u'\n', u' ');
        if (block.kind != Kind::TableRow)
            text.replace(u'\t', u' ');
        text = text.trimmed();
        switch (block.kind) {
        case Kind::Chapter:
        case Kind::PageBreak:
        case Kind::Slide: {
            const QString label = !text.isEmpty() ? text
                : block.kind == Kind::Chapter    ? QCoreApplication::translate("ws::FilePreview", "章节")
                : block.kind == Kind::PageBreak  ? QCoreApplication::translate("ws::FilePreview", "分页")
                                                  : QCoreApplication::translate("ws::FilePreview", "幻灯片");
            markdownpreview::Block rule;
            rule.kind = markdownpreview::BlockKind::Rule;
            rule.topGap = 8;
            rule.bottomGap = 2;
            if (!add(std::move(rule)))
                break;
            const int at = static_cast<int>(made.document.blocks.size());
            const QStringList chunks = chunkStructText(label, 1200);
            for (qsizetype i = 0; i < chunks.size(); ++i) {
                if (!rich(i == 0 ? u"**"_s + escapeStructText(chunks[i]) + u"**"_s : escapeStructText(chunks[i]),
                        chunks[i], 0, i + 1 == chunks.size() ? 8 : 0))
                    break;
            }
            if (block.kind == Kind::Chapter && at < static_cast<int>(made.document.blocks.size()))
                made.document.headings.push_back({1, chunks.first(), at});
            break;
        }
        case Kind::Heading: {
            const int level = std::clamp<int>(block.level, 1, 6);
            const int at = static_cast<int>(made.document.blocks.size());
            const QStringList chunks = chunkStructText(text, 1200);
            for (qsizetype i = 0; i < chunks.size(); ++i) {
                const QString markdown = i == 0
                    ? QString(level, u'#') + u' ' + escapeStructText(chunks[i])
                    : escapeStructText(chunks[i]);
                if (!rich(markdown, chunks[i], i == 0 ? 14 : 0, 8))
                    break;
            }
            if (at < static_cast<int>(made.document.blocks.size()) && !chunks.first().isEmpty())
                made.document.headings.push_back({level, chunks.first(), at});
            break;
        }
        case Kind::ListItem: {
            const QString indent(std::clamp<int>(block.level - 1, 0, 15) * 2, u' ');
            const QStringList chunks = chunkStructText(text, 800);
            for (qsizetype i = 0; i < chunks.size(); ++i) {
                if (!rich(indent + (i == 0 ? u"- "_s : u"  "_s) + escapeStructText(chunks[i]), chunks[i], 0, 3))
                    break;
            }
            break;
        }
        case Kind::Quote:
        case Kind::Note: {
            const QStringList chunks = chunkStructText(text, 800);
            for (qsizetype i = 0; i < chunks.size(); ++i) {
                if (!rich(u"> "_s + escapeStructText(chunks[i]), chunks[i], 0, i + 1 == chunks.size() ? 8 : 0))
                    break;
            }
            break;
        }
        case Kind::TableRow: {
            QString shown = text;
            shown.replace(u'\t', u" | "_s);
            const QStringList chunks = chunkStructText(shown, 1200);
            for (const QString& chunk : chunks) {
                if (!rich(escapeStructText(chunk), chunk, 0, 3))
                    break;
            }
            break;
        }
        case Kind::Image: {
            const bool shown = block.imageIndex >= 0
                && block.imageIndex < static_cast<std::int32_t>(source.images.size());
            if (shown) {
                // The picture in place, on the Markdown face's image
                // block: its pixels (decoded in the sandbox) under this
                // preview's image scheme, released with the preview.
                structproto::Image& picture = source.images[static_cast<std::size_t>(block.imageIndex)];
                if (made.images[block.imageIndex].isNull()) {
                    auto* pixels = new std::string(std::move(picture.bgra));
                    made.images[block.imageIndex] = QImage(
                        reinterpret_cast<const uchar*>(pixels->data()), static_cast<int>(picture.width),
                        static_cast<int>(picture.height), static_cast<qsizetype>(picture.width) * 4,
                        QImage::Format_ARGB32_Premultiplied,
                        [](void* bytes) { delete static_cast<std::string*>(bytes); }, pixels);
                }
                markdownpreview::Block image;
                image.kind = markdownpreview::BlockKind::Image;
                image.text = text;
                image.plain = text.isEmpty() ? QCoreApplication::translate("ws::FilePreview", "[图片]") : text;
                image.image = made.images[block.imageIndex];
                image.imageSize = image.image.size();
                image.imageUrl = QUrl(u"image://%1/%2-s%3"_s.arg(imageScheme).arg(generation).arg(block.imageIndex));
                image.topGap = 0;
                image.bottomGap = 8;
                add(std::move(image));
                break;
            }
            // A placeholder, saying why there is no picture.
            using structproto::ImageReason;
            const char* plainLabel = "[图片]";
            const char* altLabel = "[图片：%1]";
            switch (block.imageReason) {
            case ImageReason::Omitted:
                plainLabel = "[图片已省略：超上限]";
                altLabel = "[图片已省略：超上限：%1]";
                break;
            case ImageReason::Unsupported:
                plainLabel = "[图片：格式不支持，未显示]";
                altLabel = "[图片：格式不支持，未显示：%1]";
                break;
            case ImageReason::Failed:
                plainLabel = "[图片：读取失败，未显示]";
                altLabel = "[图片：读取失败，未显示：%1]";
                break;
            case ImageReason::External:
                plainLabel = "[图片：外部图片，未加载]";
                altLabel = "[图片：外部图片，未加载：%1]";
                break;
            case ImageReason::Legacy:
                plainLabel = "[图片：旧版文档图片，未显示]";
                altLabel = "[图片：旧版文档图片，未显示：%1]";
                break;
            case ImageReason::None:
                break;
            }
            const QString label = text.isEmpty()
                ? QCoreApplication::translate("ws::FilePreview", plainLabel)
                : QCoreApplication::translate("ws::FilePreview", altLabel).arg(text);
            rich(escapeStructText(label), label, 0, 8);
            break;
        }
        case Kind::Para: {
            const QStringList chunks = chunkStructText(text, 1200);
            for (qsizetype i = 0; i < chunks.size(); ++i) {
                if (!rich(escapeStructText(chunks[i]), chunks[i], 0, i + 1 == chunks.size() ? 8 : 0))
                    break;
            }
            break;
        }
        }
    }
    if (overflow) {
        const QString note = member
            ? QCoreApplication::translate("ws::FilePreview", "（已截断，解压后打开看全文）")
            : QCoreApplication::translate("ws::FilePreview", "（已截断，切换原样预览看全文）");
        while (!made.document.blocks.empty()
            && (made.document.blocks.size() >= kStructDisplayBlocks || chars + note.size() > kStructDisplayChars)) {
            chars -= made.document.blocks.back().plain.size();
            made.document.blocks.pop_back();
        }
        rich(escapeStructText(note), note, 8, 8);
    }
    std::erase_if(made.document.headings, [&](const markdownpreview::Heading& heading) {
        return heading.blockIndex >= static_cast<int>(made.document.blocks.size());
    });
    if (!made.document.blocks.empty())
        made.document.blocks.front().topGap = 0;
    QStringList lines;
    for (const markdownpreview::Block& block : made.document.blocks) {
        if (!block.plain.isEmpty())
            lines.append(block.plain);
    }
    made.plain = lines.join(u'\n');
    made.document.cleaned = made.plain;
    return made;
}

// Videos Media Foundation opens with what Windows has (MP4, MOV, MKV, AVI,
// WMV, MPEG transport streams; WebM with the VP9 extension): played in the
// preview (VideoView). One whose codec this PC lacks says so there.
bool isVideo(const QString& suffix)
{
    static const QStringList kTypes {u"mp4"_s, u"m4v"_s, u"mov"_s, u"mkv"_s, u"webm"_s, u"avi"_s, u"wmv"_s, u"asf"_s,
        u"3gp"_s, u"3g2"_s, u"ts"_s, u"mts"_s, u"m2ts"_s};
    return kTypes.contains(suffix);
}

// Sound files played in the preview on the video's engine (VideoView,
// audioOnly), the handler's face a click away. One whose codec this PC lacks
// (a .flac or .opus without its extension, say) falls back to its facts.
bool isAudio(const QString& suffix)
{
    static const QStringList kTypes {u"mp3"_s, u"wav"_s, u"flac"_s, u"m4a"_s, u"aac"_s, u"ogg"_s, u"opus"_s, u"wma"_s};
    return kTypes.contains(suffix);
}

// Fonts shown as a specimen drawn in the document reader's process (never
// loaded here), the handler's face a click away. A WOFF is rebuilt into
// its sfnt there; WOFF2 is not decompressed: its facts, and the button.
bool isFont(const QString& suffix)
{
    return suffix == u"ttf" || suffix == u"otf" || suffix == u"ttc" || suffix == u"woff" || suffix == u"woff2";
}

// A video's frame size and length (100 ns units) as the shell's property
// system knows them (its own handlers read the file's header); none: 0.
struct VideoProps {
    QSize size;
    qint64 duration = 0;
};
VideoProps videoProps(const std::wstring& path)
{
    VideoProps props;
    Microsoft::WRL::ComPtr<IShellItem2> item;
    if (FAILED(::SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&item))))
        return props;
    ULONG width = 0;
    ULONG height = 0;
    if (SUCCEEDED(item->GetUInt32(PKEY_Video_FrameWidth, &width)) && SUCCEEDED(item->GetUInt32(PKEY_Video_FrameHeight, &height)))
        props.size = QSize(static_cast<int>(width), static_cast<int>(height));
    ULONGLONG duration = 0;
    if (SUCCEEDED(item->GetUInt64(PKEY_Media_Duration, &duration)))
        props.duration = static_cast<qint64>(duration);
    return props;
}

QString durationText(qint64 hundredNs)
{
    const qint64 seconds = (hundredNs + 5'000'000) / 10'000'000;
    return seconds >= 3600 ? u"%1:%2:%3"_s.arg(seconds / 3600).arg(seconds / 60 % 60, 2, 10, QChar(u'0')).arg(seconds % 60, 2, 10, QChar(u'0'))
                           : u"%1:%2"_s.arg(seconds / 60).arg(seconds % 60, 2, 10, QChar(u'0'));
}

// Text whatever handler a program may have put on it (an editor's, a web
// view's): read here at once. The content search's kinds join these.
bool isText(const QString& suffix, const QStringList& more)
{
    static const QStringList kTypes {u"txt"_s, u"text"_s, u"md"_s, u"markdown"_s, u"log"_s, u"ini"_s, u"cfg"_s,
        u"conf"_s, u"config"_s, u"json"_s, u"jsonc"_s, u"json5"_s, u"xml"_s, u"yaml"_s, u"yml"_s, u"toml"_s, u"csv"_s,
        u"tsv"_s, u"c"_s, u"h"_s, u"cc"_s, u"cpp"_s, u"cxx"_s, u"hpp"_s, u"hh"_s, u"hxx"_s, u"inl"_s, u"cs"_s, u"java"_s,
        u"kt"_s, u"kts"_s, u"py"_s, u"pyw"_s, u"js"_s, u"mjs"_s, u"cjs"_s, u"ts"_s, u"tsx"_s, u"jsx"_s, u"go"_s,
        u"rs"_s, u"rb"_s, u"php"_s, u"lua"_s, u"pl"_s, u"swift"_s, u"dart"_s, u"sh"_s, u"bash"_s, u"zsh"_s, u"ps1"_s,
        u"psm1"_s, u"psd1"_s, u"bat"_s, u"cmd"_s, u"sql"_s, u"html"_s, u"htm"_s, u"css"_s, u"scss"_s, u"less"_s,
        u"vue"_s, u"svelte"_s, u"qml"_s, u"cmake"_s, u"gradle"_s, u"properties"_s, u"reg"_s, u"srt"_s, u"ass"_s,
        u"vtt"_s, u"lrc"_s, u"tex"_s, u"bib"_s, u"rst"_s, u"adoc"_s, u"diff"_s, u"patch"_s, u"gitignore"_s,
        u"gitattributes"_s, u"editorconfig"_s, u"env"_s, u"nfo"_s, u"inf"_s, u"manifest"_s, u"sln"_s, u"vcxproj"_s,
        u"csproj"_s, u"props"_s, u"targets"_s, u"svg"_s};
    return kTypes.contains(suffix) || more.contains(suffix);
}

// A text file with a second built-in face: a tree (.json/.jsonc/.yaml/
// .yml) or a subtitle's timeline (.srt/.vtt/.ass/.lrc), parsed in the
// document reader's process (DocExtractor::rowsFile).
std::optional<rowsproto::Kind> rowsKindFor(const QString& suffix)
{
    if (suffix == u"json")
        return rowsproto::Kind::Json;
    if (suffix == u"jsonc")
        return rowsproto::Kind::Jsonc;
    if (suffix == u"yaml" || suffix == u"yml")
        return rowsproto::Kind::Yaml;
    if (suffix == u"srt")
        return rowsproto::Kind::Srt;
    if (suffix == u"vtt")
        return rowsproto::Kind::Vtt;
    if (suffix == u"ass")
        return rowsproto::Kind::Ass;
    if (suffix == u"lrc")
        return rowsproto::Kind::Lrc;
    return std::nullopt;
}

// Which built-in faces a suffix has, a file's and an archive member's
// alike (a member is never cloudOnly, and has no handler: what is done
// with these is the caller's). Only the booleans: the Loaded a face
// leaves behind is set where the face is chosen.
struct FaceFlags {
    bool delimited = false;
    bool sqlite = false;
    bool spreadsheet = false;
    bool document = false; // a text document: its text (or structure) by default
    bool font = false;
    bool audio = false;
    bool mail = false;
    bool outlook = false;
    bool webPage = false;
    bool savedPage = false;
    bool openDocument = false;
    bool ebook = false;
    bool ebookPdf = false;
    bool helpBook = false;
    bool svgFile = false;
    std::optional<rowsproto::Kind> rowsKind;
    bool subtitle = false;
    bool switchable = false; // a built-in face by default, the handler's one click away
    bool builtinKind = false; // a kind already built in, never switchable for a handler's sake
};

FaceFlags faceFlags(const QString& suffix, const QStringList& textTypes, bool cloudOnly, bool isDir)
{
    FaceFlags flags;
    flags.delimited = !cloudOnly && (suffix == u"csv" || suffix == u"tsv");
    // A SQLite database takes the table face (its tables as sheets); the
    // suffix alone decides here, the reader checks the bytes. It stays
    // out of the content index: isSpreadsheetSuffix is not widened for it.
    flags.sqlite = !cloudOnly && (suffix == u"db" || suffix == u"sqlite" || suffix == u"sqlite3" || suffix == u"db3");
    flags.spreadsheet = !cloudOnly && (contenttable::isSpreadsheetSuffix(suffix) || flags.delimited || flags.sqlite);
    flags.document = !cloudOnly && isTextDocumentExtension(suffix.toStdString());
    flags.font = !cloudOnly && isFont(suffix);
    flags.audio = !cloudOnly && isAudio(suffix);
    flags.mail = !cloudOnly && suffix == u"eml";
    flags.outlook = !cloudOnly && suffix == u"msg";
    flags.webPage = !cloudOnly && (suffix == u"html" || suffix == u"htm");
    // An .svg: drawn as a picture by default, its source a click away,
    // never a handler's. A cloud file is not read at all.
    flags.svgFile = !cloudOnly && suffix == u"svg";
    flags.savedPage = !cloudOnly && (suffix == u"mhtml" || suffix == u"mht");
    flags.openDocument = !cloudOnly && (suffix == u"odt" || suffix == u"ott" || suffix == u"odp" || suffix == u"otp");
    // A Mobipocket e-book: its structure by default, a reader's laid-out
    // face on 原样预览. Not in the content index.
    flags.ebook = !cloudOnly && (suffix == u"mobi" || suffix == u"azw" || suffix == u"azw3");
    // A print-replica book: the PDF inside it, drawn as a PDF's pages
    // are -- never a handler's, and no text face.
    flags.ebookPdf = !cloudOnly && suffix == u"azw4";
    // A compiled HTML help file: its pages' structure by default, the
    // help viewer's laid-out face on 原样预览. Not in the content index.
    flags.helpBook = !cloudOnly && suffix == u"chm";
    flags.rowsKind = cloudOnly ? std::nullopt : rowsKindFor(suffix);
    flags.subtitle = flags.rowsKind && rowsproto::isSubtitle(*flags.rowsKind);
    // Shown built-in by default, the handler's face on 原样预览: a
    // document's text, a font's specimen, a sound file playing, a mail's
    // body, an Outlook mail's facts. An OpenDocument text/presentation
    // is switchable like a Word document's, and so are a Mobipocket
    // e-book and a help file; a web page and a saved page are built in
    // only, never a handler's.
    flags.switchable = flags.document || flags.font || flags.audio || flags.mail || flags.outlook
        || flags.openDocument || flags.ebook || flags.helpBook;
    flags.builtinKind = isDir || cloudOnly || flags.spreadsheet || flags.document || suffix == u"pdf"
        || isVideo(suffix) || isPicture(suffix) || isDrawn(suffix) || isArchive(suffix) || isText(suffix, textTypes)
        || flags.font || flags.audio || flags.mail || flags.outlook || flags.webPage || flags.savedPage
        || flags.openDocument || flags.ebook || flags.ebookPdf || flags.helpBook || isHexBinarySuffix(suffix);
    return flags;
}

QString timeText(const FILETIME& time)
{
    ULARGE_INTEGER t;
    t.LowPart = time.dwLowDateTime;
    t.HighPart = time.dwHighDateTime;
    if (t.QuadPart == 0)
        return {};
    const qint64 ms = static_cast<qint64>((t.QuadPart - 116444736000000000ULL) / 10000);
    return QDateTime::fromMSecsSinceEpoch(ms).toLocalTime().toString(u"yyyy-MM-dd HH:mm"_s);
}

// The file's Zone.Identifier stream says it came from the internet (or an
// untrusted site): ZoneId 3 or 4.
bool fromTheInternet(const std::wstring& path)
{
    const HANDLE file = ::CreateFileW((path + L":Zone.Identifier").c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return false;
    char buffer[1024] {};
    DWORD read = 0;
    const BOOL ok = ::ReadFile(file, buffer, sizeof buffer - 1, &read, nullptr);
    ::CloseHandle(file);
    if (!ok)
        return false;
    const std::string_view text(buffer, read);
    const std::size_t at = text.find("ZoneId=");
    if (at == std::string_view::npos || at + 7 >= text.size())
        return false;
    const char zone = text[at + 7];
    return zone == '3' || zone == '4';
}

// Text as rows: a line a row, long ones in pieces (never splitting a
// surrogate pair), each row's colours by the kind of file it is and where
// the words searched for are in it (GitHub #291). A file's text and an
// archive member's alike.
struct TextRows {
    QStringList lines;
    QVector<int> numbers;
    QVector<QList<int>> spans;
    QVector<QList<int>> marks;
    QVector<int> roles;
    QVariantList codeSymbols;
    int firstMark = -1;
    int lineCount = 0;
    int rows = 0; // lines as shown, long ones wrapped (about)
};

int splitText(const QString& text, syntax::Language language, const QStringList& words, const QString& fileName,
    TextRows& out)
{
    const QStringList lines = text.split(u'\n');
    int count = static_cast<int>(lines.size());
    if (count > 1 && lines.last().isEmpty())
        --count; // the end of the last line, not a line
    out.lineCount = count;
    QVector<int> rowOfLine(count, -1);
    syntax::State state;
    for (int i = 0; i < count; ++i) {
        const QString& line = lines[i];
        qsizetype at = 0;
        do {
            qsizetype n = std::min(kPieceChars, line.size() - at);
            if (at + n < line.size() && line[at + n - 1].isHighSurrogate())
                --n;
            const QStringView piece = QStringView(line).mid(at, n);
            QList<int> spans;
            for (const syntax::Span& span : syntax::highlight(language, piece, state))
                spans << span.start << span.length << static_cast<int>(span.kind);
            QList<int> marks;
            for (const syntax::Found& found : syntax::findWords(piece, words))
                marks << found.start << found.length;
            if (!marks.isEmpty() && out.firstMark < 0)
                out.firstMark = static_cast<int>(out.lines.size());
            out.spans.append(std::move(spans));
            out.marks.append(std::move(marks));
            out.roles.append(static_cast<int>(syntax::lineRoleFor(fileName, line)));
            if (at == 0)
                rowOfLine[i] = static_cast<int>(out.lines.size());
            out.lines.append(line.mid(at, n));
            out.numbers.append(at == 0 ? i + 1 : 0);
            out.rows += std::max<int>(1, static_cast<int>((n + 99) / 100));
            at += n;
        } while (at < line.size());
    }
    for (const syntax::Symbol& symbol : syntax::symbolsFor(fileName, lines.mid(0, count))) {
        if (symbol.line < 0 || symbol.line >= count || rowOfLine[symbol.line] < 0)
            continue;
        out.codeSymbols.append(QVariantMap {
            {u"title"_s, symbol.title},
            {u"indent"_s, std::clamp(symbol.level, 0, 4)},
            {u"row"_s, rowOfLine[symbol.line]},
        });
    }
    return count;
}

// A member's modified time as the summary and its facts say it; empty: the
// archive did not say.
QString memberTimeText(std::int64_t modified)
{
    return modified > 0 ? QDateTime::fromSecsSinceEpoch(modified).toLocalTime().toString(u"yyyy-MM-dd HH:mm"_s)
                        : QString();
}

// A program or a script Windows would run: never taken out of an archive
// for a preview, and nothing of it shown but its facts. (A text script --
// .bat, .ps1 -- is a text kind and shows as text, as a file's does.)
bool isProgram(const QString& suffix)
{
    static const QStringList kTypes {u"exe"_s, u"dll"_s, u"com"_s, u"scr"_s, u"msi"_s, u"msp"_s, u"lnk"_s, u"hta"_s,
        u"vbs"_s, u"vbe"_s, u"jse"_s, u"wsf"_s, u"wsh"_s, u"cpl"_s, u"ocx"_s, u"sys"_s, u"drv"_s};
    return kTypes.contains(suffix);
}

// What a folder holds directly: its folders and its files, counted up to a
// limit (a folder of a million files would take long).
std::pair<int, int> countFolder(const QString& path, bool* more, const std::function<bool()>& stale)
{
    int folders = 0;
    int files = 0;
    *more = false;
    const std::wstring pattern = (QString(path).replace(u'/', u'\\') + (path.endsWith(u'\\') ? u"*"_s : u"\\*"_s)).toStdWString();
    WIN32_FIND_DATAW data;
    const HANDLE find = ::FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &data, FindExSearchNameMatch, nullptr,
        FIND_FIRST_EX_LARGE_FETCH);
    if (find == INVALID_HANDLE_VALUE)
        return {0, 0};
    do {
        const std::wstring_view name(data.cFileName);
        if (name == L"." || name == L"..")
            continue;
        if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
            ++folders;
        else
            ++files;
        if (folders + files >= kFolderItemsCounted) {
            *more = true;
            break;
        }
    } while (!stale() && ::FindNextFileW(find, &data));
    ::FindClose(find);
    return {folders, files};
}

} // namespace

// What the worker found out about a file.
// Only the two binary preview sides share snapshots (GitHub #901): a Hex
// face and the Facts card it toggles with keep each other, so going back
// to a side of the same, unchanged file shows what was kept instead of
// reading it again. No PDF reader, archive or document model is retained
// while looking at the other side, and the face switches a side carries
// (switchable above all: a .dat's 原样预览 button) ride along, or a
// restored card would lose them.
struct FilePreview::HexSide {
    WIN32_FILE_ATTRIBUTE_DATA attributes {}; // as the reader found them: the cache stamp
    Kind kind = Message;
    bool spreadsheet = false;
    bool delimited = false;
    bool hasHandler = false;
    bool fromInternet = false;
    bool document = false; // Word/slides/RTF/EPUB: text by default
    bool switchable = false; // a built-in face by default, the handler's on 原样预览
    bool handlerMode = false; // ... its handler's face asked for and shown
    bool html = false; // a web page: structure and source, both built in
    bool svg = false; // an .svg: picture and source, both built in
    bool sourceMode = false; // ... and its source is the face shown
    bool rowsFile = false; // a tree/timeline file: rows and text, both built in
    bool rowsMode = false; // ... and its rows are the face shown
    bool subtitle = false; // ... a subtitle's timeline, not a tree
    bool structDocument = false; // markdownDoc is a document's structure (an EPUB's or a Word document's)
    bool ebookPdf = false; // a print-replica book (.azw4): pages, no text face
    bool hexAvailable = false;
    bool hexMode = false;
    QByteArray hexBytes;
    qint64 hexTotalBytes = 0;
    QImage image; // Picture; Facts: the thumbnail or icon
    QSize imageSize; // Picture: as decoded
    QString summary;
    QStringList facts;
    QString message;
    Plain plain = Formatted;
    QString plainNote; // why it is plain, when plainer words than the kind's (a PDF's)
    QString source; // what was read: the cache key
};

struct FilePreview::Loaded : HexSide {
    bool tableMode = false;
    QStringList fontFaces; // a font's faces by name
    int fontFaceIndex = 0; // ... the face its specimen draws
    QList<PreviewRows::Row> previewRows; // Rows: the tree/timeline rows
    int previewOpenDepth = 2; // ... containers above this level open
    std::shared_ptr<const tableproto::Workbook> workbook;
    QStringList lines;
    QVector<int> numbers;
    QVector<QList<int>> spans; // by row: start, length, kind …
    QVector<QList<int>> marks; // by row: start, length …
    QVector<int> roles; // by row: syntax::LineRole
    QVariantList codeSymbols; // title, indent, row per symbol
    int firstMark = -1;
    int lineCount = 0;
    int rows = 0; // Text: lines as shown, long ones wrapped (about)
    markdownpreview::Document markdownDoc; // virtualized Markdown blocks prepared off the GUI thread
    QVector<QImage> structImages; // a structured document's pictures, by image index
    QUrl markdownBase;
    QUuid handler; // Handler: the preview handler's CLSID
    QList<ArchiveRows::Row> archive; // Archive: the tree
    int archiveOpen = 0; // ... its folders open above this depth
    QString archiveSummary;
    QString archiveNote;
    QList<ArchiveMemberInfo> archiveMembers; // Archive: its file rows, for a click (empty: a folder's tree)
    int archiveMember = -1; // a member's face: which member it is (-1: a file's own)
    // A member to open once its list lands (Explorer's entry): its place
    // in archiveMembers, -1: none.
    int archiveOpenMember = -1;
    // An archive member's own list, to be put over the outer list as a
    // frame of its own (archiveMember: the member it is, in the outer
    // list); archiveDepth: the level this face belongs to (0: no archive,
    // a folder's tree among them; 1: the outer archive and its members;
    // 2: the inner archive and its members).
    bool archivePush = false;
    int archiveDepth = 0;
    PdfPageRenderer::Document pdf; // Pages: opened, its first page (the one it opens at) in `image`
    int page = 0; // ... that page
    double down = 0; // ... how far down it the words searched for are
    bool pagesAsText = false; // a PDF's text (togglePages)
    int startRow = -1;
    QString tableWhy; // delimited table failure, in words (explicit ask only)
};


struct FilePreview::ArchiveListFace {
    bool okFace = false; // listed: loaded is its tree (or its empty message)
    Loaded loaded;
    QString why; // not listed: why, for the caller's facts; may be empty
};

// The tree of a listed archive, the outer one's or an inner one's: the
// same rows, holds and notes either way. Not listed, only why -- the
// facts around it are the caller's (a file's, with its type and place,
// or a member's, with where in the archive it is), and the words differ
// by level: the outer archive's why is a line among its facts, an inner
// one's is why there is no face for that member.
FilePreview::ArchiveListFace FilePreview::buildArchiveLoaded(const DocExtractor::Listed& listed, bool inner,
    bool singleFileKind)
{
    ArchiveListFace face;
    const auto tr = [](const char* text, int n = -1) {
        return QCoreApplication::translate("ws::FilePreview", text, nullptr, n);
    };
    if (listed.status != extractproto::Status::Ok) {
        if (inner) {
            // Not tried first, whatever else it says: the way back is the
            // outer list, and clicking it again there -- not the inner
            // list a member's own retry returns to.
            if (listed.retry)
                face.why = tr("没能打开这个压缩包，返回外层清单再点一次");
            else if (listed.large || listed.status == extractproto::Status::TooLarge)
                face.why = tr("这个压缩包超过 64 MB，解压后可以预览");
            else if (listed.status == extractproto::Status::Encrypted)
                face.why = tr("这个压缩包的文件名加密了，解压后可以看");
            else if ((listed.status == extractproto::Status::Unsupported
                         || listed.status == extractproto::Status::Broken)
                && singleFileKind)
                face.why.clear(); // a compressed single file is not an archive: nothing to say
            else if (listed.status == extractproto::Status::Unsupported)
                face.why = tr("这种压缩包格式暂不支持包内预览，解压后可以预览");
            else if (listed.status == extractproto::Status::Broken)
                face.why = tr("没能读出这个文件：压缩包可能改动过或已损坏");
            else
                face.why = tr("没能读出这个压缩包，解压后可以再试");
        } else {
            switch (listed.status) {
            case extractproto::Status::Encrypted:
                face.why = tr("文件名也加了密码，要输入密码才看得到");
                break;
            case extractproto::Status::Unsupported:
            case extractproto::Status::Broken:
                if (!singleFileKind)
                    face.why = tr("读不出来：文件已损坏，或是不支持的格式");
                break;
            default:
                if (!listed.retry)
                    face.why = tr("没能读出来");
                break;
            }
        }
        return face;
    }
    face.okFace = true;
    Loaded& loaded = face.loaded;
    const archivetree::Tree tree = archivetree::build(listed.list.members, kArchiveRows);
    if (tree.files + tree.folders == 0 && listed.list.cut == archiveproto::Cut::None) {
        loaded.kind = Message;
        loaded.message = tr("压缩包里没有文件");
        return face;
    }
    loaded.kind = Archive;
    loaded.archive.reserve(static_cast<qsizetype>(tree.rows.size()));
    for (const archivetree::Row& row : tree.rows) {
        ArchiveRows::Row made;
        made.name = QString::fromUtf8(row.name.data(), static_cast<qsizetype>(row.name.size()));
        made.depth = static_cast<int>(row.depth);
        made.folder = row.folder;
        made.locked = row.locked;
        made.end = static_cast<int>(row.end);
        if (row.more > 0) {
            made.more = true;
            made.name = tr("还有 %n 项没有显示", static_cast<int>(row.more));
            loaded.archive.append(std::move(made));
            continue;
        }
        if (!row.folder || row.size > 0)
            made.size = sizeText(row.size);
        if (row.folder)
            made.items = tr("%n 项", static_cast<int>(row.items));
        if (!row.folder && row.member < listed.list.members.size()) {
            // A file row a click opens: its whole path and place in the
            // list, kept for the reader. Rows past the tree's cap have
            // no row and no member.
            const archiveproto::Member& member = listed.list.members[row.member];
            ArchiveMemberInfo info;
            info.path = QString::fromUtf8(member.path.data(), static_cast<qsizetype>(member.path.size()));
            info.name = made.name;
            info.index = row.member;
            info.size = member.size;
            info.modified = member.modified;
            info.locked = member.locked;
            // A path past the reader's limit: the member is kept for
            // stepping onto (its facts say why), but its row opens
            // nothing and does not look as if it does -- no hand, no
            // hover, as a locked row.
            if (member.path.size() <= extractproto::kMaxMemberPath)
                made.member = static_cast<int>(loaded.archiveMembers.size());
            loaded.archiveMembers.append(std::move(info));
        }
        loaded.archive.append(std::move(made));
    }
    loaded.archiveOpen = static_cast<int>(archivetree::openDepth(tree, kArchiveOpenRows));
    const int files = static_cast<int>(tree.files);
    const int folders = static_cast<int>(tree.folders);
    QString holds = folders == 0 ? tr("%n 个文件", files)
        : files == 0 ? tr("%n 个文件夹", folders)
                     : tr("%1，%2").arg(tr("%n 个文件夹", folders)).arg(tr("%n 个文件", files));
    if (tree.bytes > 0)
        holds += u"  ·  "_s + tr("解压后 %1").arg(sizeText(tree.bytes));
    loaded.archiveSummary = holds;
    QStringList notes;
    switch (listed.list.cut) {
    case archiveproto::Cut::Time: notes << tr("压缩包很大，一时读不完，下面只是已经读到的部分"); break;
    case archiveproto::Cut::Count: notes << tr("里面的文件太多，下面只是读到的部分"); break;
    case archiveproto::Cut::Damaged: notes << tr("压缩包不完整或已损坏，下面只是读到的部分"); break;
    case archiveproto::Cut::None: break;
    }
    if (tree.hidden > 0)
        notes << tr("还有 %n 项没有显示", static_cast<int>(tree.hidden));
    if (tree.anyLocked)
        notes << tr("文件内容加了密码，解压时要输入");
    loaded.archiveNote = notes.join(u"  ·  "_s);
    return face;
}

static QString tableReadError(const DocExtractor::TableResult& result, bool member = false)
{
    using extractproto::Status;
    qWarning("WinShun: spreadsheet preview could not read cells (status %d, large %d, retry %d)",
        int(result.status), int(result.large), int(result.retry));
    if (result.large)
        return member ? FilePreview::tr("文件超过 64 MB，请解压后用 Excel 或 WPS 打开复制")
                      : FilePreview::tr("文件超过 64 MB，请用 Excel 或 WPS 打开后复制");
    if (result.retry)
        return FilePreview::tr("后台读取程序未能启动，请稍后重试");
    if (result.status == Status::Encrypted)
        return member ? FilePreview::tr("表格已加密，请解压后用 Excel 或 WPS 打开并输入密码")
                      : FilePreview::tr("表格已加密，请用 Excel 或 WPS 打开并输入密码");
    if (result.status == Status::NoText || result.status == Status::Ok)
        return FilePreview::tr("没有可复制的单元格");
    if (result.status == Status::Failed)
        return FilePreview::tr("读取单元格时出错，文件可能被占用。请稍后重试，仍有问题请从设置导出 WinShun-diagnostics.zip");
    if (member && result.status == Status::Broken)
        return FilePreview::tr("没能读出这个文件：压缩包可能改动过或已损坏");
    return member ? FilePreview::tr("表格格式不支持或文件已损坏，请解压后用 Excel 或 WPS 打开后另存为 .xlsx")
                  : FilePreview::tr("表格格式不支持或文件已损坏，请用 Excel 或 WPS 打开后另存为 .xlsx");
}

// An .svg picture's summary: the size the file states (not the pixels it
// was drawn at, which are ours), and what was left out of the drawing.
static QString svgSummary(const extractproto::SvgHeader& header)
{
    const auto number = [](float v) {
        QString text = QString::number(static_cast<double>(v), 'f', 2);
        while (text.contains(u'.') && (text.endsWith(u'0') || text.endsWith(u'.')))
            text.chop(1);
        return text;
    };
    QStringList parts {FilePreview::tr("内置预览 · SVG")};
    if (header.logicalKind == extractproto::SvgLogicalKind::ViewBox)
        parts << FilePreview::tr("viewBox %1 × %2").arg(number(header.logicalWidth), number(header.logicalHeight));
    else if (header.logicalKind == extractproto::SvgLogicalKind::WidthHeight)
        parts << u"%1 × %2"_s.arg(number(header.logicalWidth), number(header.logicalHeight));
    else
        parts << FilePreview::tr("无尺寸");
    if (header.flags & extractproto::kSvgExternalStripped)
        parts << FilePreview::tr("外部引用未加载");
    if (header.flags & extractproto::kSvgEmbeddedImageDropped)
        parts << FilePreview::tr("内嵌图片过大未加载");
    if (header.flags & extractproto::kSvgExtremeAspect)
        parts << FilePreview::tr("比例极端");
    return parts.join(u" · "_s);
}

// Why an .svg's picture could not be made, over its source.
static QString svgWhy(const DocExtractor::SvgRendered& drawn)
{
    using extractproto::SvgReason;
    if (drawn.large || drawn.header.reason == SvgReason::TooLarge)
        return FilePreview::tr("文件超过 8 MB，未按图片预览");
    if (drawn.retry)
        return FilePreview::tr("绘制图片的后台程序没能启动，稍后再试；一直这样，请重启 Win顺");
    switch (drawn.header.reason) {
    case SvgReason::ExternalRefused:
        return FilePreview::tr("含外部引用，未能安全剥离，未渲染");
    case SvgReason::EntityRefused:
        return FilePreview::tr("含实体定义，未渲染");
    case SvgReason::Empty:
        return FilePreview::tr("没有可显示的图形");
    case SvgReason::UnsupportedEncoding:
        return FilePreview::tr("编码不支持（只支持 UTF-8/UTF-16），未渲染");
    case SvgReason::NotSvg:
        return FilePreview::tr("不是可读的 SVG 内容");
    case SvgReason::NoRenderer:
        return FilePreview::tr("内置绘制组件缺失，未能绘制");
    default:
        return FilePreview::tr("没能绘制这个 SVG，文件可能已损坏");
    }
}

// Why a SQLite database's tables could not be shown, among its facts (and
// as the table face's message when the user asks for it anyway).
static QString sqliteTableError(const DocExtractor::TableResult& result, bool member = false)
{
    using extractproto::Status;
    qWarning("WinShun: sqlite preview could not read tables (status %d, large %d, retry %d)",
        int(result.status), int(result.large), int(result.retry));
    if (result.large)
        return FilePreview::tr("文件超过 64 MB，无法预览");
    if (result.retry)
        return FilePreview::tr("后台读取程序未能启动，请稍后重试");
    if (result.status == Status::Wal)
        return FilePreview::tr("WAL 模式数据库，未 checkpoint 数据不在主文件内，预览已跳过");
    if (result.status == Status::NoText || result.status == Status::Ok)
        return FilePreview::tr("空数据库：没有可预览的表（视图不显示行）");
    if (member && result.status == Status::Encrypted)
        return FilePreview::tr("这个文件加了密码，解压时要输入密码才能看");
    if (member && result.status == Status::Unsupported)
        return FilePreview::tr("不是 SQLite 数据库文件");
    if (result.status == Status::Unsupported || result.status == Status::Encrypted)
        return FilePreview::tr("不是未加密的 SQLite 数据库（可能已加密或不是数据库文件）");
    if (result.status == Status::Failed)
        return FilePreview::tr("读取出错，请稍后重试");
    if (member && result.status == Status::Broken)
        return FilePreview::tr("没能读出这个文件：压缩包可能改动过或已损坏");
    return FilePreview::tr("数据库损坏或格式不支持，无法预览");
}


// The faces a file and an archive member share, assembled in one place
// (the member faces of loadMember and the file faces of load): each takes
// the Loaded being built (a template, for Loaded is FilePreview's own),
// the reader's result and a split for its text lines, sets the face on
// success and answers whether it showed; `notes` are the summary's words
// for the face in their final order (the caller places them: a file's
// after its type, a member's after its size and time), `why` why not.
// `member` only chooses words: a member has no handler and nothing to
// open, so a why that points at either points at unpacking it instead.
template <typename LoadedT>
bool applyDelimitedHead(LoadedT& loaded, const filetext::Head& head, bool tsv, bool member,
    const std::function<bool()>& stale, QStringList& notes, QString& why)
{
    auto wb = contenttable::parseDelimited(head.text, tsv, head.cut, stale);
    if (!wb) {
        why = FilePreview::tr("没能按表格读出来");
        return false;
    }
    if (wb->sheets.empty()) {
        why = FilePreview::tr("没有可显示的行");
        return false;
    }
    if (wb->sheets.front().maxCol < 2) {
        why = FilePreview::tr("只识别出一列，未按表格显示");
        return false;
    }
    loaded.tableMode = true;
    loaded.kind = FilePreview::Table;
    loaded.workbook = wb;
    if (member) {
        notes.append(QCoreApplication::translate("ws::FilePreview", "内置预览 · 表格"));
        if (head.cut)
            notes.append(QCoreApplication::translate("ws::FilePreview", "仅显示前 1 MB"));
        else if (wb->truncated)
            notes.append(QCoreApplication::translate("ws::FilePreview", "仅显示部分单元格"));
    } else if (wb->truncated) {
        notes.append(FilePreview::tr("仅显示部分单元格"));
    }
    return true;
}

template <typename LoadedT>
bool applyTableResult(LoadedT& loaded, DocExtractor::TableResult&& result, bool sqlite, bool member, QStringList& notes,
    QString& why)
{
    if (result.status != extractproto::Status::Ok || result.workbook.sheets.empty()) {
        why = sqlite ? sqliteTableError(result, member) : tableReadError(result, member);
        return false;
    }
    loaded.tableMode = true;
    loaded.kind = FilePreview::Table;
    if (result.workbook.truncated)
        notes.append(FilePreview::tr("仅显示部分单元格"));
    loaded.workbook = std::make_shared<const tableproto::Workbook>(std::move(result.workbook));
    return true;
}

template <typename LoadedT>
bool applyRenderResult(LoadedT& loaded, DocExtractor::Rendered&& drawn, const QString& suffix, bool member,
    QStringList& notes, QString& why)
{
    if (drawn.status != extractproto::Status::Ok) {
        why = drawn.large
            ? QCoreApplication::translate("ws::FilePreview",
                  "这个文件超过 64 MB，包内预览暂时读不了这么大的文件，解压后可以预览")
            : drawn.retry
            ? QCoreApplication::translate("ws::FilePreview", "绘制的后台程序没能启动，稍后再试；一直这样，请重启 Win顺")
            : member && drawn.status == extractproto::Status::Encrypted
            ? QCoreApplication::translate("ws::FilePreview", "这个文件加了密码，解压时要输入密码才能看")
            : QCoreApplication::translate("ws::FilePreview", "没能绘制这个文件，文件可能已损坏");
        return false;
    }
    // The picture keeps the bytes it came in (64 MB at the most: no second copy).
    auto* pixels = new std::string(std::move(drawn.bgra));
    QImage image(reinterpret_cast<const uchar*>(pixels->data()), static_cast<int>(drawn.size.width),
        static_cast<int>(drawn.size.height), static_cast<qsizetype>(drawn.size.width) * 4, QImage::Format_RGB32,
        [](void* bytes) { delete static_cast<std::string*>(bytes); }, pixels);
    loaded.kind = FilePreview::Picture;
    loaded.imageSize = image.size();
    if (suffix != u"ai") // a picture's pixels; a drawing has no size in them
        notes.append(u"%1 × %2"_s.arg(drawn.size.fullWidth).arg(drawn.size.fullHeight));
    loaded.image = std::move(image);
    return true;
}

template <typename LoadedT>
bool applyFontResult(LoadedT& loaded, DocExtractor::FontResult&& read, const QString& suffix, bool member,
    QStringList& notes, QString& why)
{
    if (read.status != extractproto::Status::Ok) {
        why = read.large ? QCoreApplication::translate("ws::FilePreview", "超过 32 MB，没有绘制字体样张")
            : read.status == extractproto::Status::Unsupported
            ? (suffix == u"woff2" ? QCoreApplication::translate("ws::FilePreview", "WOFF2 字体暂不支持内置样张")
                                  : QCoreApplication::translate("ws::FilePreview", "这个字体格式暂不支持内置样张"))
            : read.retry
            ? QCoreApplication::translate("ws::FilePreview",
                  "读取字体的后台程序没能启动，稍后再试；一直这样，请重启 Win顺")
            : member && read.status == extractproto::Status::Encrypted
            ? QCoreApplication::translate("ws::FilePreview", "这个文件加了密码，解压时要输入密码才能看")
            : QCoreApplication::translate("ws::FilePreview", "没能绘制字体样张，文件可能已损坏");
        return false;
    }
    auto* pixels = new std::string(std::move(read.specimen.bgra));
    QImage image(reinterpret_cast<const uchar*>(pixels->data()), static_cast<int>(read.specimen.width),
        static_cast<int>(read.specimen.height), static_cast<qsizetype>(read.specimen.width) * 4, QImage::Format_RGB32,
        [](void* bytes) { delete static_cast<std::string*>(bytes); }, pixels);
    loaded.kind = FilePreview::Picture;
    loaded.imageSize = image.size();
    loaded.image = std::move(image);
    loaded.fontFaceIndex = static_cast<int>(read.specimen.faceIndex);
    for (const std::string& name : read.specimen.faceNames)
        loaded.fontFaces.append(QString::fromUtf8(name));
    notes.append(QCoreApplication::translate("ws::FilePreview", "内置预览 · 字体样张"));
    if (read.specimen.faces > 1)
        notes.append(QCoreApplication::translate("ws::FilePreview", "共 %1 个字体，显示第 %2 个")
                .arg(read.specimen.faces)
                .arg(read.specimen.faceIndex + 1));
    return true;
}

template <typename LoadedT, typename SplitFn>
bool applyMailResult(LoadedT& loaded, DocExtractor::MailResult&& read, bool member, const SplitFn& split,
    QStringList& notes, QString& why)
{
    if (read.status != extractproto::Status::Ok) {
        why = read.large ? QCoreApplication::translate("ws::FilePreview", "超过 64 MB，没有读取这封邮件")
            : read.retry
            ? QCoreApplication::translate("ws::FilePreview",
                  "读取邮件的后台程序没能启动，稍后再试；一直这样，请重启 Win顺")
            : member && read.status == extractproto::Status::Encrypted
            ? QCoreApplication::translate("ws::FilePreview", "这个文件加了密码，解压时要输入密码才能看")
            : QCoreApplication::translate("ws::FilePreview", "没能读出这封邮件，文件可能已损坏");
        return false;
    }
    const auto tr = [](const char* text, int n = -1) {
        return QCoreApplication::translate("ws::FilePreview", text, nullptr, n);
    };
    QStringList head;
    const auto field = [&](const char* label, const std::string& value) {
        if (!value.empty())
            head.append(tr(label).arg(QString::fromUtf8(value)));
    };
    field("发件人：%1", read.mail.from);
    field("收件人：%1", read.mail.to);
    field("抄送：%1", read.mail.cc);
    field("主题：%1", read.mail.subject);
    field("日期：%1", read.mail.date);
    QString text = head.join(u'\n');
    QString body = QString::fromUtf8(read.mail.body);
    const bool cut = read.mail.truncated || body.size() > kMailChars;
    if (body.size() > kMailChars) {
        body.truncate(kMailChars);
        if (!body.isEmpty() && body.back().isHighSurrogate())
            body.chop(1);
    }
    if (!body.isEmpty())
        text += (text.isEmpty() ? QString() : u"\n\n"_s) + body;
    if (!read.mail.attachments.empty()) {
        text += (text.isEmpty() ? QString() : u"\n\n"_s) + u"—— "_s
            + tr("附件（%n 个，只列出不打开）", static_cast<int>(read.mail.attachments.size())) + u" ——"_s;
        int place = 0;
        for (const mailproto::Attachment& attachment : read.mail.attachments) {
            ++place;
            const QString name = attachment.name.empty() ? tr("附件 %1").arg(place)
                                                          : QString::fromUtf8(attachment.name);
            text += u'\n' + name + u"（"_s + sizeText(attachment.size)
                + (attachment.type.empty() ? QString() : u" · "_s + QString::fromUtf8(attachment.type)) + u"）"_s;
        }
    }
    if (cut)
        text += (text.isEmpty() ? QString() : u"\n\n"_s) + tr("（邮件太长或嵌套太深，只显示一部分）");
    loaded.kind = FilePreview::Text;
    split(text, loaded);
    notes.append(tr("内置预览 · 邮件"));
    return true;
}

// A structure that showed: its blocks on the Markdown face. False: nothing
// to show (no blocks, or none with words), and the caller falls as its
// kind falls (structFailureWhy, its source, or its text).
template <typename LoadedT, typename SplitFn>
bool applyStructResult(LoadedT& loaded, DocExtractor::StructResult&& read, const QString& suffix,
    const FaceFlags& flags, const QString& imageScheme, quint64 generation, bool member, const SplitFn& split,
    QStringList& notes)
{
    if (read.status != extractproto::Status::Ok || read.document.blocks.empty())
        return false;
    StructPreview shown = structPreview(std::move(read.document), imageScheme, generation, member);
    if (shown.document.blocks.empty() || shown.plain.trimmed().isEmpty())
        return false;
    loaded.kind = FilePreview::Text;
    loaded.structDocument = true;
    loaded.markdownDoc = std::move(shown.document);
    loaded.structImages = std::move(shown.images);
    loaded.markdownBase = QUrl(); // nothing of the document's is loaded from disk
    split(shown.plain, loaded);
    notes.append(suffix == u"epub" || flags.ebook
            ? QCoreApplication::translate("ws::FilePreview", "内置预览 · 电子书结构")
        : flags.helpBook ? QCoreApplication::translate("ws::FilePreview", "内置预览 · 帮助文档结构")
        : flags.webPage || flags.savedPage
            ? QCoreApplication::translate("ws::FilePreview", "内置预览 · 网页结构")
        : suffix == u"msg" ? QCoreApplication::translate("ws::FilePreview", "内置预览 · 邮件")
        : isPresentationSuffix(suffix)
            ? QCoreApplication::translate("ws::FilePreview", "内置预览 · 幻灯片结构")
            : QCoreApplication::translate("ws::FilePreview", "内置预览 · 文档结构"));
    return true;
}

// Why a structure did not show, for the kinds whose fall is their facts
// (or, a web page, its source under this why). Empty for the kinds that
// fall to their document text instead. A member's Encrypted may be the
// archive's password or the file's own, which the answer does not tell
// apart: the words for it are true of either.
static QString structFailureWhy(const DocExtractor::StructResult& read, const QString& suffix, const FaceFlags& flags,
    bool member)
{
    using extractproto::Status;
    const auto tr = [](const char* text) { return QCoreApplication::translate("ws::FilePreview", text); };
    const QString shut = tr("这个文件或压缩包加了密码，解压时或打开时要输入密码才能看");
    if (suffix == u"msg") {
        return read.large ? tr("超过 64 MB，没有读取这封邮件")
            : read.retry  ? tr("读取邮件的后台程序没能启动，稍后再试；一直这样，请重启 Win顺")
            : member && read.status == Status::Encrypted ? shut
                                                          : tr("没能读出这封邮件的正文，文件可能已损坏");
    }
    if (flags.savedPage) {
        return read.large ? tr("超过 64 MB，没有读取这个网页文件")
            : read.retry  ? tr("读取网页的后台程序没能启动，稍后再试；一直这样，请重启 Win顺")
            : member && read.status == Status::Encrypted ? shut
                                                          : tr("没能读出这个网页文件，可能已损坏");
    }
    if (flags.ebook) {
        // A DRM book is never decrypted, an unsupported compression or
        // form says no more than that, and its container is never text.
        return read.large ? tr("超过 64 MB，没有读取这本电子书")
            : read.retry  ? tr("读取电子书的后台程序没能启动，稍后再试；一直这样，请重启 Win顺")
            : read.status == Status::Encrypted
            ? (member ? tr("此电子书受 DRM 保护或加了密码，无法预览内容，解压后可以打开查看")
                      : tr("此电子书受 DRM 保护，无法预览内容，请打开查看"))
            : read.status == Status::Unsupported ? tr("此电子书的格式暂不支持预览")
            : read.status == Status::NoText || read.status == Status::Ok
            ? tr("这本电子书里没有可显示的文字")
            : tr("没能读出这本电子书，文件可能已损坏");
    }
    if (flags.helpBook) {
        // An unsupported form or a decompressed stream past its cap says
        // no more than that. No encrypted form of its own: a member's
        // archive may still be shut.
        return read.large ? tr("超过 64 MB，没有读取这个帮助文件")
            : read.retry  ? tr("读取帮助文件的后台程序没能启动，稍后再试；一直这样，请重启 Win顺")
            : member && read.status == Status::Encrypted ? shut
            : read.status == Status::Unsupported        ? tr("这个帮助文件的格式暂不支持预览")
            : read.status == Status::NoText || read.status == Status::Ok
            ? tr("这个帮助文件里没有可显示的文字")
            : tr("没能读出这个帮助文件，文件可能已损坏");
    }
    if (flags.openDocument) {
        return read.large ? tr("超过 64 MB，没有读取这个文档")
            : read.retry  ? tr("读取文档的后台程序没能启动，稍后再试；一直这样，请重启 Win顺")
            : read.status == Status::Encrypted
            ? (member ? tr("文档已加密，解压后打开并输入密码查看") : tr("文档已加密，请打开并输入密码查看"))
            : read.status == Status::Unsupported ? tr("内容过大或不是支持的文档格式，无法预览")
                                                  : tr("没能读出这个文档，可能已损坏");
    }
    if (flags.webPage) {
        return read.large ? tr("超过 64 MB，没有读取这个网页")
            : read.retry  ? tr("读取网页的后台程序没能启动，稍后再试；一直这样，请重启 Win顺")
            : read.status == Status::NoText || read.status == Status::Ok
            ? tr("没有可显示的静态正文（脚本生成的内容不会执行）")
            : read.status == Status::Unsupported || read.status == Status::Encrypted
            ? tr("这个文件不是可读的网页内容")
            : tr("没能读出这个网页，可能已损坏");
    }
    return {};
}

// Its rows shown, or not: `rowsNote` then says why the text face is the
// one (the caller reads the head for it). `bytes` is the file's or the
// member's declared size, for the JSON past the head.
template <typename LoadedT>
bool applyRowsResult(LoadedT& loaded, const DocExtractor::RowsResult& read, rowsproto::Kind kind, qint64 bytes,
    QStringList& notes, QString& rowsNote)
{
    if (read.status == extractproto::Status::Ok && read.rows.lowConfidence) {
        rowsNote = QCoreApplication::translate("ws::FilePreview",
            "YAML 结构复杂（锚点、多文档或流式集合等），以文本显示");
        return false;
    }
    if (read.status != extractproto::Status::Ok || read.rows.rows.empty()) {
        if (bytes > static_cast<qint64>(kTextBytes)
            && (kind == rowsproto::Kind::Json || kind == rowsproto::Kind::Jsonc))
            rowsNote = QCoreApplication::translate("ws::FilePreview", "文件超过 1 MB，以文本显示");
        return false;
    }
    loaded.kind = FilePreview::Rows;
    loaded.rowsMode = true;
    loaded.previewOpenDepth = loaded.subtitle ? 1 : 2;
    loaded.previewRows.reserve(static_cast<qsizetype>(read.rows.rows.size()));
    int shown = 0; // rows at first, for the window's height
    for (const rowsproto::Row& row : read.rows.rows) {
        PreviewRows::Row made;
        made.key = QString::fromUtf8(row.key);
        made.text = QString::fromUtf8(row.text);
        made.level = row.level;
        made.children = static_cast<int>(row.children);
        made.container = static_cast<int>(row.value);
        loaded.previewRows.append(std::move(made));
        if (row.level <= loaded.previewOpenDepth)
            ++shown;
    }
    // Each container's end: the first row after it at its level or above
    // (the rows are in tree order, their levels and child counts already
    // checked there).
    for (qsizetype i = 0; i < loaded.previewRows.size(); ++i) {
        qsizetype end = i + 1;
        while (end < loaded.previewRows.size() && loaded.previewRows[end].level > loaded.previewRows[i].level)
            ++end;
        loaded.previewRows[i].end = static_cast<int>(end);
    }
    loaded.rows = shown;
    notes.append(loaded.subtitle ? QCoreApplication::translate("ws::FilePreview", "内置预览 · 字幕时间轴")
                                  : QCoreApplication::translate("ws::FilePreview", "内置预览 · 树形"));
    if (read.rows.inputCut)
        notes.append(QCoreApplication::translate("ws::FilePreview", "仅显示前 1 MB"));
    if (read.rows.truncated)
        notes.append(QCoreApplication::translate("ws::FilePreview", "内容过长，只显示一部分"));
    return true;
}

// A document's text alone shown. `documentWording` says the summary's
// words (a document shown by its text by default, or one nothing else
// here shows); the member face says it without carrying the flag.
template <typename LoadedT, typename SplitFn>
bool applyDocTextResult(LoadedT& loaded, const DocExtractor::Result& read, bool documentWording, bool presentation,
    bool member, const SplitFn& split, const std::function<bool()>& stale, QStringList& notes, QString& why)
{
    using extractproto::Status;
    const auto tr = [](const char* text) { return QCoreApplication::translate("ws::FilePreview", text); };
    if (read.status == Status::Ok) {
        const DocumentLines lines = documentLines(read.text, static_cast<qsizetype>(kTextBytes / 2));
        if (!lines.text.trimmed().isEmpty() && !stale()) {
            loaded.kind = FilePreview::Text;
            loaded.handlerMode = false; // text shown, not its handler's face: retry stays reachable
            split(lines.text, loaded);
            for (int& number : loaded.numbers) {
                if (number > 0)
                    number = lines.numbers.value(number - 1);
            }
            notes.append(documentWording ? tr("内置预览 · 只显示文字") : tr("只显示文字"));
            return true;
        }
    }
    why = read.large
        ? (member ? tr("超过 64 MB，没有读取里面的文字，解压后可以打开查看")
                  : tr("超过 64 MB，没有读取里面的文字，请直接打开查看"))
        : read.retry ? tr("读取文档的后台程序没能启动，稍后再试；一直这样，请重启 Win顺")
        : read.status == Status::Encrypted
        ? (member ? tr("文档已加密，解压后打开并输入密码查看") : tr("文档已加密，请打开并输入密码查看"))
        : read.status == Status::NoText || read.status == Status::Ok
        ? (presentation
                  ? (member ? tr("没有可提取的文字（可能主要是图片），暂不支持内置幻灯片排版预览，解压后可以打开查看")
                            : tr("没有可提取的文字（可能主要是图片），暂不支持内置幻灯片排版预览，请直接打开查看"))
                  : (member ? tr("没有可提取的文字，解压后可以打开查看") : tr("没有可提取的文字，请直接打开查看")))
        : (member ? tr("没能读出里面的文字（格式不支持、文件已损坏），解压后可以打开查看")
                  : tr("没能读出里面的文字（格式不支持、文件被占用或已损坏），请直接打开查看"));
    return false;
}

// A text head shown as its lines (Markdown laid out when it is one, its
// pictures against `markdownBase`: a file's folder, a member's nowhere).
// False: not text, or empty, for the caller to say as its face says.
template <typename LoadedT, typename SplitFn>
bool applyTextHead(LoadedT& loaded, const filetext::Head& head, syntax::Language language, const QUrl& markdownBase,
    const SplitFn& split, QString& encoding, int& count)
{
    if (head.status != filetext::Status::Ok || head.text.isEmpty())
        return false;
    loaded.kind = FilePreview::Text;
    count = split(head.text, loaded);
    if (language == syntax::Language::Markdown && head.text.size() <= markdownpreview::kMostChars) {
        loaded.markdownBase = markdownBase;
        loaded.markdownDoc = markdownpreview::prepare(head.text, loaded.markdownBase);
    }
    switch (head.encoding) {
    case filetext::HeadEncoding::Utf8: encoding = u"UTF-8"_s; break;
    case filetext::HeadEncoding::Utf8Bom: encoding = u"UTF-8 BOM"_s; break;
    case filetext::HeadEncoding::Utf16LE: encoding = u"UTF-16 LE"_s; break;
    case filetext::HeadEncoding::Utf16BE: encoding = u"UTF-16 BE"_s; break;
    case filetext::HeadEncoding::Ansi:
        encoding = head.codePage == 936 ? u"GBK"_s
            : head.codePage == 950      ? u"Big5"_s
                                        : u"ANSI %1"_s.arg(head.codePage);
        break;
    }
    return true;
}

// Why a binary file's bytes could not be read for its hex dump (#895).
static QString hexReadError(unsigned long error)
{
    if (error == ERROR_SHARING_VIOLATION || error == ERROR_LOCK_VIOLATION)
        return FilePreview::tr("文件正被其他程序占用，暂时读不到字节内容。请关闭占用程序后重试");
    if (error == ERROR_ACCESS_DENIED)
        return FilePreview::tr("没有读取这个文件的权限");
    return FilePreview::tr("读取二进制内容失败（错误 %1）。请稍后再试；若仍失败，请到「设置 › 常规 › 诊断日志」导出 WinShun-diagnostics.zip 发给开发者")
        .arg(error);
}

// Opens a PDF for its pages and draws the one it opens at: `at`, or the first
// with a word searched for. A file's, or an archive member's (`member`):
// the face is the same, and so is what a failure falls to, save that a
// member's why points at unpacking it, not at opening it, and a member
// past its cap, encrypted, or not tried at all is its facts at once --
// its text would be past the cap, behind the password, or no readier
// than its pages were. On success the Loaded carries the pages face
// whole (kind, ebookPdf, pagesAsText); on failure none of those is set,
// and the caller makes the face PagesAttempt says.
FilePreview::PagesAttempt FilePreview::openPages(Loaded& loaded, const std::wstring& path, const QStringList& words,
    int at, qreal width, qreal dpr, bool widthIsWindow, bool showThumbs, bool ebookPdf,
    const DocExtractor::MemberRef* member, const std::function<bool()>& stale)
{
    std::vector<std::u16string> marked;
    for (const QString& word : words)
        marked.push_back(word.toStdU16String());
    DocExtractor::Opened opened = member ? previewReader().openPagesMemberFile(path, *member, marked, stale)
                                         : previewReader().openPages(path, marked, stale);
    if (!opened.reader) {
        using extractproto::Status;
        const auto tr = [](const char* text) { return QCoreApplication::translate("ws::FilePreview", text); };
        if (stale())
            return {PagesAttempt::Next::Stale, {}}; // nobody sees it
        // Encrypted, Broken and past the cap are its own doing, not logged.
        if (opened.status != Status::Encrypted && opened.status != Status::Broken && !opened.large) {
            qWarning("WinShun: a PDF could not be opened for its pages (status %d%s)", static_cast<int>(opened.status),
                opened.retry ? ", the document reader did not start" : "");
            diagnostics::record(u"pdf-pages-failed"_s, {{u"status"_s, static_cast<int>(opened.status)}, {u"retry"_s, opened.retry}});
        }
        // Past the member cap: its facts, and no text either, for the
        // text is past the same cap. Said as the other member faces say it.
        if (opened.large)
            return {PagesAttempt::Next::Facts,
                tr("这个文件超过 64 MB，包内预览暂时读不了这么大的文件，解压后可以预览")};
        // A print-replica book's failures are the book's, said as an
        // e-book's are: its DRM is not a password to type, and no PDF
        // found in it is not a PDF too large. It has no text face to
        // fall to, in an archive or out of one.
        if (ebookPdf) {
            if (member)
                return {PagesAttempt::Next::Facts,
                    opened.retry ? tr("读压缩包的后台程序没能启动，返回清单再点一次试试")
                        : opened.status == Status::Encrypted
                        ? tr("此电子书受 DRM 保护或加了密码，无法预览内容，解压后可以打开查看")
                        : opened.status == Status::Unsupported
                        ? tr("没能在这本电子书里找到可预览的 PDF，解压后可以打开查看")
                        : tr("没能读出这本电子书，压缩包可能改动过，或文件已损坏，解压后可以打开查看")};
            return {PagesAttempt::Next::Facts,
                opened.retry ? tr("读取电子书的后台程序没能启动，稍后再试；一直这样，请重启 Win顺")
                    : opened.status == Status::Encrypted
                    ? tr("此电子书受 DRM 保护，无法预览内容，请打开查看")
                    : opened.status == Status::Unsupported
                    ? tr("没能在这本电子书里找到可预览的 PDF，请打开查看")
                    : tr("没能读出这本电子书，文件可能已损坏")};
        }
        if (member) {
            // Not tried, or behind a password: its facts. The rest fall
            // to its text, with why said over it. Unsupported here is
            // pdfium not loading alone -- a member is never over 4 GB --
            // and Broken cannot tell the archive changed from the PDF
            // damaged, so it says both.
            if (opened.retry)
                return {PagesAttempt::Next::Facts, tr("读压缩包的后台程序没能启动，返回清单再点一次试试")};
            if (opened.status == Status::Encrypted)
                return {PagesAttempt::Next::Facts, tr("加了密码，解压后要用 PDF 阅读器打开并输入密码才能看")};
            return {PagesAttempt::Next::TextFallback,
                opened.status == Status::Unsupported
                    ? tr("内置的 PDF 读取组件没能加载，预览不了，解压后要用 PDF 阅读器打开")
                    : opened.status == Status::Failed
                    ? tr("没能读出来：压缩包可能正被别的程序占用，或者内容太复杂")
                    : tr("压缩包可能改动过，或这个 PDF 已损坏，解压后可以再试")};
        }
        return {PagesAttempt::Next::TextFallback,
            opened.retry ? tr("读取 PDF 的后台程序没能启动，稍后再试；一直这样，请重启 Win顺")
                : opened.status == Status::Encrypted
                ? tr("加了密码，要用 PDF 阅读器打开并输入密码才能看")
                : opened.status == Status::Unsupported // over 4 GB, or pdfium.dll would not load: not damage
                ? tr("这份 PDF 太大（超过 4 GB），或者内置的 PDF 读取组件没能加载，预览不了，要用 PDF 阅读器打开")
                : opened.status == Status::Failed
                ? tr("没能读出来：文件可能正被别的程序占用，或者内容太复杂")
                : tr("读不出来：文件已损坏，或者不是真正的 PDF")};
    }
    const std::vector<extractproto::PageSize>& sizes = opened.reader->sizes();
    loaded.page = std::clamp(at, 0, static_cast<int>(sizes.size()) - 1);
    if (!marked.empty() && at == 0) {
        if (const auto match = opened.reader->find(0, kFindFirst, stale)) {
            if (match->found && match->page < sizes.size()) {
                loaded.page = static_cast<int>(match->page);
                loaded.down = match->y;
            } else if (match->page < sizes.size()) {
                loaded.pdf.findFrom = match->page;
            }
        }
    }
    const qreal pageViewWidth = widthIsWindow && showThumbs && sizes.size() > 1 && width >= kPdfThumbsMinWidth
        ? width - kPdfThumbsRailWidth
        : width;
    const QSize size = PdfPageModel::pictureSize(PdfPageModel::pageSize(sizes[static_cast<std::size_t>(loaded.page)], pageViewWidth, dpr));
    PdfPageRenderer::Part first;
    first.page = static_cast<std::uint32_t>(loaded.page);
    first.width = first.partWidth = static_cast<std::uint32_t>(size.width());
    first.height = first.partHeight = static_cast<std::uint32_t>(size.height());
    loaded.image = PdfPageRenderer::picture(opened.reader->draw(first, stale), first);
    loaded.pdf.reader = std::move(opened.reader);
    if (member) {
        // Asked again of the archive as it then is: changed or gone, the
        // reopen fails or its page count differs, and the renderer lets
        // the pages go, as it does a file changed under it.
        const DocExtractor::MemberRef ref = *member;
        loaded.pdf.reopen = [path, ref, marked](const std::function<bool()>& cancelled) {
            return previewReader().openPagesMemberFile(path, ref, marked, cancelled);
        };
    } else {
        loaded.pdf.reopen = [path, marked](const std::function<bool()>& cancelled) {
            return previewReader().openPages(path, marked, cancelled);
        };
    }
    loaded.kind = Pages;
    loaded.ebookPdf = ebookPdf;
    loaded.pagesAsText = false;
    return {PagesAttempt::Next::Done, {}};
}

// A file is read on its thread, one after another. `since` and `step` say
// what the thread is at, for the GUI thread to see without waiting for it.
struct FilePreview::Lane {
    ComWorker worker;
    std::atomic<qint64> since {0}; // steadyMs() when the file it is at began; 0: at none
    std::atomic<const char*> step {""}; // what of that file is being asked for

    bool kept() const
    {
        const qint64 began = since.load();
        return began != 0 && steadyMs() - began >= kKept.count();
    }
};

// The pictures QML shows ("image://preview/<n>"): only the latest one is
// kept, and the one before it while QML is told of the new one (apply): the
// picture on the screen may be asked for once more as its Image's other
// properties change, before its source does.
class FilePreview::Images : public QQuickImageProvider {
public:
    Images()
        : QQuickImageProvider(QQuickImageProvider::Image)
    {
    }
    QImage requestImage(const QString& id, QSize* size, const QSize&) override
    {
        QMutexLocker lock(&m_mutex);
        QImage image = id == m_id ? m_image : id == m_beforeId ? m_before : QImage();
        if (image.isNull())
            image = structImage(m_structPrefix, m_struct, id);
        if (image.isNull())
            image = structImage(m_beforeStructPrefix, m_beforeStruct, id);
        if (size)
            *size = image.size();
        return image;
    }
    void set(const QString& id, QImage image)
    {
        QMutexLocker lock(&m_mutex);
        m_beforeId = std::exchange(m_id, id);
        m_before = std::exchange(m_image, std::move(image));
    }
    // A structured document's pictures ("<generation>-s<index>"): kept
    // while its preview is shown, the set before it while QML is told of
    // the new one, both released on close (clearStruct/dropBefore).
    void setStruct(const QString& prefix, QVector<QImage> images)
    {
        QMutexLocker lock(&m_mutex);
        m_beforeStructPrefix = std::exchange(m_structPrefix, prefix);
        m_beforeStruct = std::exchange(m_struct, std::move(images));
    }
    void clearStruct()
    {
        QMutexLocker lock(&m_mutex);
        m_structPrefix.clear();
        m_struct.clear();
        m_beforeStructPrefix.clear();
        m_beforeStruct.clear();
    }
    void dropBefore()
    {
        QMutexLocker lock(&m_mutex);
        m_beforeId.clear();
        m_before = {};
        m_beforeStructPrefix.clear();
        m_beforeStruct.clear();
    }

private:
    static QImage structImage(const QString& prefix, const QVector<QImage>& images, const QString& id)
    {
        if (prefix.isEmpty() || !id.startsWith(prefix))
            return {};
        bool ok = false;
        const int index = id.sliced(prefix.size()).toInt(&ok);
        return ok && index >= 0 && index < images.size() ? images[index] : QImage();
    }

    QMutex m_mutex;
    QString m_id;
    QImage m_image;
    QString m_beforeId;
    QImage m_before;
    QString m_structPrefix; // "<generation>-s"
    QVector<QImage> m_struct;
    QString m_beforeStructPrefix;
    QVector<QImage> m_beforeStruct;
};

FilePreview::FilePreview(QObject* parent)
    : FilePreview(u"preview"_s, false, parent)
{
}

FilePreview::FilePreview(QString imageScheme, bool embedded, QObject* parent)
    : QObject(parent)
    , m_imageScheme(std::move(imageScheme))
    , m_embedded(embedded)
    , m_builtInOnly(embedded)
    , m_host(std::make_unique<PreviewHost>())
    , m_images(std::make_shared<Images>())
    , m_pageRenderer(std::make_shared<PdfPageRenderer>([self = QPointer(this)](quint64 serial, int page, double down) {
        // By way of the GUI thread, where this may be gone by then.
        QMetaObject::invokeMethod(qApp, [self, serial, page, down] {
            if (self)
                self->m_pages.found(serial, page, down);
        }, Qt::QueuedConnection);
    }))
    , m_pages(m_pageRenderer)
{
    s_instances.push_back(this);
    connect(m_host.get(), &PreviewHost::failed, this, &FilePreview::handlerFailed);
    connect(&m_hex, &HexRows::layoutChanged, this, [this] {
        if (m_kind == Hex)
            setSelection(0, 0, 0, 0);
    });
    m_slowTimer.setSingleShot(true);
    connect(&m_slowTimer, &QTimer::timeout, this, [this] {
        if (m_slow) {
            // Seconds, and nothing: said in the window, and where the reading
            // stands in the log (the kind of file, never its name).
            setWaiting(true, true);
            qWarning("WinShun: the preview has waited %lld s for a .%s file; the reading thread is at: %s",
                static_cast<long long>(std::chrono::duration_cast<std::chrono::seconds>(kStalled).count()),
                qUtf8Printable(QFileInfo(m_item.path).suffix().toLower()), m_lane ? m_lane->step.load() : "");
            return;
        }
        setWaiting(true);
        if (m_kind != Loading)
            showReading(); // the file before it has stayed long enough (load)
        m_slowTimer.start(kStalled - kSlow);
        // Taking a while: the window now, saying so, rather than nothing at all.
        if (m_open && !m_external && m_kind == Loading && !m_embedded && (!m_window || !m_window->isVisible()))
            showWindow({});
    });
    // Seer 2.8 has the window Win顺 talks to, takes the file and shows
    // nothing: ours then, and that Seer is not asked again. Told to hide
    // all the same: one that was only slow must not stay on the screen.
    m_externalCheck.setSingleShot(true);
    m_externalCheck.setInterval(1500);
    connect(&m_externalCheck, &QTimer::timeout, this, [this] {
        if (!m_open || m_external != extpreview::Engine::Seer || extpreview::answered(*m_external))
            return;
        qWarning("WinShun: Seer (no version told) showed nothing; previewing with Win顺's own while it runs");
        extpreview::close(*m_external);
        extpreview::passOver(*m_external);
        m_external.reset();
        showReading(); // the old kind and lines are not a face on the screen
        load(m_item);
    });
}

FilePreview::~FilePreview()
{
    std::erase(s_instances, this);
    // m_lanes are left running: a thumbnail or a picture codec may still be
    // busy in one at exit, and nothing should wait for that.
}

void FilePreview::setReadProbe(std::function<void(const QString& path)> probe)
{
    std::lock_guard lock(g_readProbeMutex);
    g_readProbe = std::move(probe);
}

// The thread the next file is read on: the one in use, unless a file has
// kept it for kKept (its place does not answer: a share gone, a disk asleep,
// a shell extension waiting). Every file after that one would wait behind it
// for good (GitHub #307); the thread is left to it, and one that is free, or
// a new one, takes over. With kLanes of them kept, the next waits its turn.
FilePreview::Lane* FilePreview::laneForNext()
{
    if (m_lane && !m_lane->kept())
        return m_lane;
    const auto free = std::ranges::find_if(m_lanes, [](const Lane* lane) { return lane->since.load() == 0; });
    if (free != m_lanes.end())
        return m_lane = *free;
    if (m_lanes.size() < kLanes) {
        if (m_lane)
            qWarning("WinShun: a file has kept the preview's reading thread at: %s; the next one is read on another", m_lane->step.load());
        m_lanes.push_back(new Lane); // made when first wanted: a page that never shows a preview has no thread for it
        return m_lane = m_lanes.back();
    }
    return m_lane;
}

void FilePreview::addImageProviders(QQmlEngine* engine)
{
    // The engine takes ownership of what it is given: a forwarder, so that
    // the pictures stay ours.
    class Forward : public QQuickImageProvider {
    public:
        explicit Forward(std::shared_ptr<Images> images)
            : QQuickImageProvider(QQuickImageProvider::Image)
            , m_images(std::move(images))
        {
        }
        QImage requestImage(const QString& id, QSize* size, const QSize& requested) override
        {
            return m_images->requestImage(id, size, requested);
        }

    private:
        std::shared_ptr<Images> m_images;
    };
    const QString pages = m_imageScheme + u"-pages"_s;
    engine->removeImageProvider(m_imageScheme); // another preview's, before this one was made
    engine->removeImageProvider(pages);
    engine->addImageProvider(m_imageScheme, new Forward(m_images));
    engine->addImageProvider(pages, PdfPageRenderer::imageProvider(m_pageRenderer));
}

void FilePreview::setLauncherWindow(QWindow* launcher)
{
    m_launcher = launcher;
    // It grows into the search panel and back, gets rows as one types, is
    // dragged: the preview goes along (once a frame at most).
    m_relayout.setSingleShot(true);
    m_relayout.setInterval(0);
    connect(&m_relayout, &QTimer::timeout, this, [this] {
        if (m_kind != Loading)
            placeAgain();
    });
    for (auto signal : {&QWindow::xChanged, &QWindow::yChanged, &QWindow::widthChanged, &QWindow::heightChanged})
        connect(launcher, signal, &m_relayout, qOverload<>(&QTimer::start));
}

void FilePreview::setDark(bool dark)
{
    m_dark = dark;
}

void FilePreview::setTextExtensions(QStringList extensions)
{
    for (QString& e : extensions)
        e = e.toLower();
    m_textExtensions = std::move(extensions);
}

QString FilePreview::iconUrl() const
{
    if (archiveMember() >= 0) // a member has no file to take an icon from: its type's
        return FileIconProvider::typeIconUrl(QFileInfo(archiveMemberName()).suffix());
    return m_shown.path.isEmpty() || m_shown.inPlace() ? QString() : FileIconProvider::iconUrl(m_shown.path, m_shown.isDir);
}

bool FilePreview::showsElsewhere() const
{
    return !m_builtInOnly && extpreview::running().has_value();
}

bool FilePreview::isShowing(const QString& path) const
{
    return m_open && m_item.path.compare(path, Qt::CaseInsensitive) == 0;
}

void FilePreview::show(const Item& item)
{
    // QuickLook and Seer show files only -- and a member entry is never
    // theirs: handed the archive, they would preview the archive itself,
    // not the member that was chosen in it.
    if (!m_builtInOnly && !item.inPlace() && item.archiveMember.isEmpty()) {
        if (const std::optional<extpreview::Engine> engine = extpreview::running()) {
            if (m_open && !m_external)
                close(); // ours, opened while none ran
            const bool known = extpreview::knownToShow(*engine); // first: busy with the file, Seer may not answer
            if (extpreview::show(*engine, item.path)) {
                m_open = true;
                m_external = engine;
                m_externalSince.start();
                m_item = item;
                // Their window, not ours: no pick, no Ctrl+A gate, no
                // 复制全部 stands on the face that was here before.
                setSelection(0, 0, 0, 0);
                m_textInteracted = false;
                m_pointerFaces.clear();
                emit selectableChanged();
                if (!known)
                    m_externalCheck.start();
                return;
            }
        }
    }
    if (m_external)
        close();
    m_open = true;
    load(item);
}

void FilePreview::setSelection(int fromRow, int fromPos, int toRow, int toPos)
{
    const bool had = hasSelection();
    const bool hadAll = allSelected();
    m_picked.clear();
    m_allPicked = false; // a row pick is the whole of it only as the rows say (allSelected)
    m_selFromRow = fromRow;
    m_selFromPos = fromPos;
    m_selToRow = toRow;
    m_selToPos = toPos;
    if (hasSelection() != had || allSelected() != hadAll)
        emit selectionChanged();
}

void FilePreview::setPickedText(const QString& text)
{
    const bool had = hasSelection();
    const bool hadAll = allSelected();
    if (!m_selectingAll)
        m_allPicked = false; // an ordinary pick, not selectAll's
    m_picked = text;
    m_picked.replace(QChar::ParagraphSeparator, u'\n').replace(QChar::LineSeparator, u'\n').remove(QChar::ObjectReplacementCharacter);
    if (hasSelection() != had || allSelected() != hadAll)
        emit selectionChanged();
}

void FilePreview::setPointerInText(TextFace face, bool hovered)
{
    if (hovered)
        m_pointerFaces.insert(face);
    else
        m_pointerFaces.remove(face);
}

// The face shown has text to take whole, and some is there: allText()
// non-empty, said cheaply. The lines: a row with words, or more than one
// row (their joining newline is text too); one empty row is nothing. The
// laid-out blocks: a block with plain words (a rule, a picture with no alt
// is nothing). The dump: a byte. The table: a data row of the sheet shown
// and a column to put it in (a sheet of empty cells still copies as its
// tabs and newlines; no columns, formatTsv is empty and there is nothing
// to take). The rows and the archive list: a row shown. The facts: a
// pair. A handler's or a PDF's pages, a picture, a message: no -- and
// the facts under a handler still opening are its kind, not Facts.
bool FilePreview::hasSelectableText() const
{
    if (!m_open || m_external)
        return false;
    if (markdownRendered()) {
        for (const markdownpreview::Block& block : m_markdownDoc.blocks) {
            if (!block.plain.isEmpty())
                return true;
        }
        return false;
    }
    if (m_kind == Text) {
        const QStringList rows = m_lines.stringList();
        if (rows.size() > 1)
            return true;
        return rows.size() == 1 && !rows.first().isEmpty();
    }
    if (m_kind == Hex)
        return m_hex.byteCount() > 0;
    if (m_kind == Table)
        return m_table && m_table->hasDataRows() && m_table->columnCount() > 0;
    if (m_kind == Rows)
        return m_previewRows.rowCount() > 0;
    if (m_kind == Archive)
        return m_archive.rowCount() > 0;
    if (m_kind == Facts)
        return !m_facts.isEmpty();
    return false;
}

bool FilePreview::allSelected() const
{
    if (!hasSelectableText())
        return false;
    if (markdownRendered() || m_kind == Table || m_kind == Rows || m_kind == Archive || m_kind == Facts)
        return m_allPicked; // a picked face: selectAll's mark, an ordinary pick clears it
    // The lines and the dump: the pick runs from the first row's start to
    // the last row's end, whichever way it was dragged.
    const bool forward = m_selFromRow < m_selToRow || (m_selFromRow == m_selToRow && m_selFromPos <= m_selToPos);
    const int firstRow = forward ? m_selFromRow : m_selToRow;
    const int firstPos = forward ? m_selFromPos : m_selToPos;
    const int lastRow = forward ? m_selToRow : m_selFromRow;
    const int lastPos = forward ? m_selToPos : m_selFromPos;
    if (firstRow != 0 || firstPos != 0)
        return false;
    if (m_kind == Hex) {
        const int rows = m_hex.rowCount();
        return rows > 0 && lastRow == rows - 1 && lastPos == m_hex.rowText(rows - 1).size();
    }
    const QStringList rows = m_lines.stringList();
    return !rows.isEmpty() && lastRow == rows.size() - 1 && lastPos == rows.last().size();
}

QString FilePreview::allText() const
{
    if (!hasSelectableText())
        return {};
    if (markdownRendered()) {
        // As a drag across every block joins them (setMarkdownSelection):
        // each block's plain words, the empty ones left out. A picture's
        // alt, a structured document's [图片] and the truncation note are
        // plain words of their blocks, and go with the rest, as shown.
        QStringList parts;
        parts.reserve(static_cast<qsizetype>(m_markdownDoc.blocks.size()));
        for (const markdownpreview::Block& block : m_markdownDoc.blocks) {
            if (!block.plain.isEmpty())
                parts.append(block.plain);
        }
        return parts.join(u'\n');
    }
    if (m_kind == Hex)
        return m_hex.allText();
    if (m_kind == Table)
        return m_table->formatTsv(false); // the sheet shown, its header row in its place, as a row copy is
    if (m_kind == Rows)
        return m_previewRows.allVisibleText(); // the rows shown, folded-away ones not in it
    if (m_kind == Archive)
        return m_archive.allVisibleText(); // the list shown, the same
    if (m_kind == Facts) {
        // Label and value a line, as the two columns show them; an odd
        // tail (none is made) stands alone rather than dropping.
        QStringList lines;
        lines.reserve((m_facts.size() + 1) / 2);
        for (qsizetype i = 0; i < m_facts.size(); i += 2)
            lines.append(i + 1 < m_facts.size() ? m_facts[i] + u'\t' + m_facts[i + 1] : m_facts[i]);
        return lines.join(u'\n');
    }
    const QStringList rows = m_lines.stringList();
    return rows.isEmpty() ? QString() : textRange(0, 0, static_cast<int>(rows.size()) - 1, static_cast<int>(rows.last().size()));
}

bool FilePreview::selectAll()
{
    if (!hasSelectableText())
        return false;
    if (markdownRendered() || m_kind == Table || m_kind == Rows || m_kind == Archive || m_kind == Facts) {
        const bool hadAll = allSelected();
        m_selectingAll = true;
        setPickedText(allText());
        m_selectingAll = false;
        m_allPicked = true;
        if (!hadAll)
            emit selectionChanged(); // setPickedText spoke before m_allPicked stood
    } else if (m_kind == Hex) {
        const int rows = m_hex.rowCount();
        setSelection(0, 0, rows - 1, static_cast<int>(m_hex.rowText(rows - 1).size()));
    } else {
        const QStringList rows = m_lines.stringList();
        setSelection(0, 0, static_cast<int>(rows.size()) - 1, static_cast<int>(rows.last().size()));
    }
    emit selectAllRequested(); // PreviewBody draws it; with none there, the pick still stands
    return true;
}

bool FilePreview::copyAllText() const
{
    const QString text = allText();
    if (text.isEmpty())
        return false;
    QGuiApplication::clipboard()->setText(text);
    return true;
}

bool FilePreview::copySelection() const
{
    const QString text = selectedText();
    if (text.isEmpty())
        return false;
    QGuiApplication::clipboard()->setText(text);
    return true;
}

void FilePreview::setMarkdownSelection(int fromBlock, int fromPos, int toBlock, int toPos,
    const QString& firstText, const QString& lastText)
{
    const int count = static_cast<int>(m_markdownDoc.blocks.size());
    if (count == 0 || (fromBlock == toBlock && fromPos == toPos)) {
        setPickedText({});
        return;
    }
    const bool forward = fromBlock < toBlock || (fromBlock == toBlock && fromPos <= toPos);
    const int first = std::clamp(forward ? fromBlock : toBlock, 0, count - 1);
    const int last = std::clamp(forward ? toBlock : fromBlock, 0, count - 1);
    const int startPos = std::max(0, forward ? fromPos : toPos);
    const int endPos = std::max(0, forward ? toPos : fromPos);
    if (first == last) {
        if (!firstText.isEmpty()) {
            setPickedText(firstText);
            return;
        }
        const QString& plain = m_markdownDoc.blocks[static_cast<std::size_t>(first)].plain;
        const int a = std::clamp(startPos, 0, static_cast<int>(plain.size()));
        const int b = std::clamp(endPos, a, static_cast<int>(plain.size()));
        setPickedText(plain.mid(a, b - a));
        return;
    }
    QStringList parts;
    parts.reserve(last - first + 1);
    for (int i = first; i <= last; ++i) {
        const QString& plain = m_markdownDoc.blocks[static_cast<std::size_t>(i)].plain;
        QString piece;
        if (i == first)
            piece = !firstText.isNull() ? firstText : plain.mid(std::clamp(startPos, 0, static_cast<int>(plain.size())));
        else if (i == last)
            piece = !lastText.isNull() ? lastText : plain.left(std::clamp(endPos, 0, static_cast<int>(plain.size())));
        else
            piece = plain;
        if (!piece.isEmpty())
            parts.append(piece);
    }
    setPickedText(parts.join(u'\n'));
}

int FilePreview::markdownBlockKind(int index) const
{
    return index >= 0 && index < static_cast<int>(m_markdownDoc.blocks.size())
        ? static_cast<int>(m_markdownDoc.blocks[static_cast<std::size_t>(index)].kind)
        : 0;
}

QString FilePreview::markdownBlockText(int index) const
{
    return index >= 0 && index < static_cast<int>(m_markdownDoc.blocks.size())
        ? m_markdownDoc.blocks[static_cast<std::size_t>(index)].text
        : QString();
}

QList<int> FilePreview::markdownBlockSpans(int index) const
{
    return index >= 0 && index < static_cast<int>(m_markdownDoc.blocks.size())
        ? m_markdownDoc.blocks[static_cast<std::size_t>(index)].codeSpans
        : QList<int>();
}

QUrl FilePreview::markdownBlockImageUrl(int index) const
{
    return index >= 0 && index < static_cast<int>(m_markdownDoc.blocks.size())
        ? m_markdownDoc.blocks[static_cast<std::size_t>(index)].imageUrl
        : QUrl();
}

QSize FilePreview::markdownBlockImageSize(int index) const
{
    return index >= 0 && index < static_cast<int>(m_markdownDoc.blocks.size())
        ? m_markdownDoc.blocks[static_cast<std::size_t>(index)].imageSize
        : QSize();
}

qreal FilePreview::markdownBlockTopGap(int index) const
{
    return index >= 0 && index < static_cast<int>(m_markdownDoc.blocks.size())
        ? m_markdownDoc.blocks[static_cast<std::size_t>(index)].topGap
        : 0.0;
}

qreal FilePreview::markdownBlockBottomGap(int index) const
{
    return index >= 0 && index < static_cast<int>(m_markdownDoc.blocks.size())
        ? m_markdownDoc.blocks[static_cast<std::size_t>(index)].bottomGap
        : 0.0;
}

void FilePreview::toggleMarkdownSource()
{
    if (m_structDocument)
        return; // a structured document has no source face (its button is hidden)
    s_markdownSource = !s_markdownSource;
    if (s_keepMarkdownSource)
        s_keepMarkdownSource(s_markdownSource);
    const QList<QPointer<FilePreview>> live(s_instances.cbegin(), s_instances.cend());
    for (const QPointer<FilePreview>& inst : live) {
        if (inst && (inst == this || inst->markdown())) {
            inst->setSelection(0, 0, 0, 0);
            emit inst->contentChanged();
            emit inst->selectableChanged(); // the source's lines, or the blocks, take whole now
        }
    }
}

void FilePreview::setMarkdownSource(bool source, std::function<void(bool)> keep)
{
    const bool changed = s_markdownSource != source;
    s_markdownSource = source;
    s_keepMarkdownSource = std::move(keep);
    if (changed) {
        const QList<QPointer<FilePreview>> live(s_instances.cbegin(), s_instances.cend());
        for (const QPointer<FilePreview>& inst : live) {
            if (inst && inst->markdown()) {
                inst->setSelection(0, 0, 0, 0);
                emit inst->contentChanged();
                emit inst->selectableChanged();
            }
        }
    }
}

QVariantList FilePreview::markdownHeadings() const
{
    if (!markdownRendered() || m_markdownDoc.headings.empty())
        return {};
    int minLevel = 6;
    for (const markdownpreview::Heading& h : m_markdownDoc.headings)
        minLevel = std::min(minLevel, h.level);
    QVariantList list;
    list.reserve(static_cast<qsizetype>(m_markdownDoc.headings.size()));
    for (const markdownpreview::Heading& h : m_markdownDoc.headings) {
        list.append(QVariantMap {
            {u"level"_s, h.level},
            {u"indent"_s, std::clamp(h.level - minLevel, 0, 4)},
            {u"title"_s, h.title},
            {u"block"_s, h.blockIndex},
        });
    }
    return list;
}

void FilePreview::toggleMarkdownOutline()
{
    s_markdownOutline = !s_markdownOutline;
    if (s_keepMarkdownOutline)
        s_keepMarkdownOutline(s_markdownOutline);
    const QList<QPointer<FilePreview>> live(s_instances.cbegin(), s_instances.cend());
    for (const QPointer<FilePreview>& inst : live) {
        if (inst)
            emit inst->markdownOutlineChanged();
    }
}

void FilePreview::setMarkdownOutline(bool on, std::function<void(bool)> keep)
{
    const bool changed = s_markdownOutline != on;
    s_markdownOutline = on;
    s_keepMarkdownOutline = std::move(keep);
    if (changed) {
        const QList<QPointer<FilePreview>> live(s_instances.cbegin(), s_instances.cend());
        for (const QPointer<FilePreview>& inst : live) {
            if (inst)
                emit inst->markdownOutlineChanged();
        }
    }
}

void FilePreview::togglePdfThumbnails()
{
    s_pdfThumbnails = !s_pdfThumbnails;
    if (s_keepPdfThumbnails)
        s_keepPdfThumbnails(s_pdfThumbnails);
    const QList<QPointer<FilePreview>> live(s_instances.cbegin(), s_instances.cend());
    for (const QPointer<FilePreview>& inst : live) {
        if (inst)
            emit inst->pdfThumbnailsChanged();
    }
}

void FilePreview::setPdfThumbnails(bool on, std::function<void(bool)> keep)
{
    const bool changed = s_pdfThumbnails != on;
    s_pdfThumbnails = on;
    s_keepPdfThumbnails = std::move(keep);
    if (changed) {
        const QList<QPointer<FilePreview>> live(s_instances.cbegin(), s_instances.cend());
        for (const QPointer<FilePreview>& inst : live) {
            if (inst)
                emit inst->pdfThumbnailsChanged();
        }
    }
}

bool FilePreview::styleMarkdownBlock(QQuickTextDocument* document, qreal width, const QColor& link, const QColor& code,
    const QColor& rule, const QColor& page, qreal line) const
{
    if (document && document->textDocument() && width > 0)
        return markdownpreview::styleBlock(*document->textDocument(), m_markdownBase, width, m_markdownDoc.imageSizes,
            link, code, rule, page, line);
    return false;
}

void FilePreview::resizeMarkdownBlockImages(QQuickTextDocument* document, qreal width) const
{
    if (document && document->textDocument() && width > 0)
        markdownpreview::resizeBlockImages(*document->textDocument(), m_markdownBase, width, m_markdownDoc.imageSizes);
}

void FilePreview::styleMarkdown(QQuickTextDocument* document, qreal width, const QColor& link, const QColor& code,
    const QColor& rule, const QColor& page, qreal line) const
{
    if (document && document->textDocument() && width > 0)
        markdownpreview::style(*document->textDocument(), m_markdownBase, width, link, code, rule, page, line);
}

void FilePreview::openLink(const QString& link) const
{
    const QString scheme = QUrl(link).scheme().toLower();
    if (scheme == u"http" || scheme == u"https" || scheme == u"mailto")
        shell::openUrl(link);
}

QString FilePreview::selectedText() const
{
    if (!m_picked.isEmpty())
        return m_picked;
    if (m_selFromRow == m_selToRow && m_selFromPos == m_selToPos)
        return {};
    const bool forward = m_selFromRow < m_selToRow || (m_selFromRow == m_selToRow && m_selFromPos <= m_selToPos);
    const int firstRow = forward ? m_selFromRow : m_selToRow;
    const int firstPos = forward ? m_selFromPos : m_selToPos;
    const int lastRow = forward ? m_selToRow : m_selFromRow;
    const int lastPos = forward ? m_selToPos : m_selFromPos;
    if (m_kind == Hex) // the dump's rows, picked as a text file's are (#895)
        return m_hex.textRange(firstRow, firstPos, lastRow, lastPos);
    return textRange(firstRow, firstPos, lastRow, lastPos);
}

// The lines from one row position to a later one, as in the file: pieces
// of one long line joined again (a piece after the first has no number).
QString FilePreview::textRange(int firstRow, int firstPos, int lastRow, int lastPos) const
{
    const QStringList rows = m_lines.stringList();
    QString text;
    for (int row = std::max(firstRow, 0); row <= lastRow && row < rows.size(); ++row) {
        if (row > firstRow && lineNumberAt(row) > 0)
            text += u'\n';
        const int from = row == firstRow ? firstPos : 0;
        const int to = row == lastRow ? lastPos : static_cast<int>(rows[row].size());
        text += rows[row].mid(from, to - from);
    }
    return text;
}

void FilePreview::follow(const std::optional<Item>& item)
{
    if (!m_open)
        return;
    if (m_external) {
        // Into an archive in Explorer while theirs is up: the member is
        // ours alone (show() never hands it over), so it comes back here.
        if (item && !item->archiveMember.isEmpty()) {
            show(*item);
            return;
        }
        // As QuickLook does on Explorer's selection: the next file, while it is up.
        if (item && !item->inPlace() && m_item.path.compare(item->path, Qt::CaseInsensitive) != 0
            && extpreview::switchTo(*m_external, item->path))
            m_item = *item;
        return;
    }
    if (!item) {
        ++m_generation;
        m_host->hide();
        m_item = {};
        m_shown = {};
        m_noHandlerFor.clear();
        m_reading = false;
        m_kind = Message;
        m_markdownDoc = {};
        m_structDocument = false;
        m_html = false;
        m_svg = false;
        m_sourceMode = false;
        m_ebookPdf = false;
        m_images->clearStruct();
        clearTable();
        m_hexAvailable = false;
        m_hexMode = false;
        m_hex.clear();
        m_hexFacts.reset();
        m_hexView.reset();
        setSelection(0, 0, 0, 0);
        closePages();
        m_plain = Formatted;
        m_plainNote.clear();
        clearArchiveStack();
        emit archiveMemberChanged();
        m_message = tr("这一行没有可预览的文件");
        m_summary.clear();
        m_textInteracted = false;
        m_pointerFaces.clear(); // a message is not a text face
        m_slowTimer.stop();
        setWaiting(false);
        emit contentChanged();
        emit selectableChanged();
        return;
    }
    if (!m_item.same(*item))
        load(*item, LoadMode::Follow);
}

void FilePreview::postponeHandler()
{
    // The pointer went on to another row before the one followed started its
    // handler: it did not stay; the row it rests on next is followed instead.
    if (!m_handlerNotBefore.hasExpired())
        m_handlerNotBefore = QDeadlineTimer(kFollowedHandlerWait);
}

void FilePreview::close()
{
    if (!m_open)
        return;
    m_open = false;
    m_side = PreviewSide::None;
    m_draggedTo.reset(); // the next one opens in the middle again
    m_placed = {};
    ++m_generation;
    m_slowTimer.stop();
    m_externalCheck.stop();
    if (m_external) {
        extpreview::close(*m_external);
        m_external.reset();
    }
    if (m_host)
        m_host->hide();
    if (m_window)
        m_window->hide();
    m_item = {};
    m_shown = {};
    m_noHandlerFor.clear();
    m_reading = false;
    m_kind = Loading;
    clearTable();
    m_hexAvailable = false;
    m_hexMode = false;
    m_hex.clear();
    m_hexFacts.reset();
    m_hexView.reset();
    closePages();
    m_pagesTextFor.clear();
    m_plain = Formatted;
    m_plainNote.clear();
    m_summary.clear();
    m_facts.clear();
    m_message.clear();
    m_lines.setStringList({});
    clearArchiveStack();
    emit archiveMemberChanged();
    m_lineNumbers.clear();
    m_spans.clear();
    m_marks.clear();
    m_roles.clear();
    m_codeSymbols.clear();
    m_firstMarkRow = -1;
    m_markdownDoc = {};
    m_structDocument = false;
    setSelection(0, 0, 0, 0);
    m_textInteracted = false;
    m_pointerFaces.clear();
    m_images->set({}, {});
    m_images->clearStruct(); // a structured document's pixels go with its preview
    m_imageUrl.clear();
    setWaiting(false);
    emit contentChanged();
    emit selectableChanged();
    m_images->dropBefore();
}

void FilePreview::closePages()
{
    m_pagesAsText = false;
    m_startRow = -1;
    m_pages.close();
    m_pageRenderer->close(); // and lets go of the file
}

void FilePreview::clearTable()
{
    m_spreadsheet = false;
    m_delimited = false;
    m_hasHandler = false;
    m_fromInternet = false;
    m_tableMode = false;
    m_switchable = false;
    m_handlerMode = false;
    m_html = false;
    m_svg = false;
    m_sourceMode = false;
    m_rowsFile = false;
    m_rowsMode = false;
    m_subtitle = false;
    m_ebookPdf = false;
    m_fontFaces.clear();
    m_fontFaceIndex = 0;
    m_fontFaceFor.clear();
    m_previewRows.clear();
    m_workbook.reset();
    if (m_table)
        m_table.release()->deleteLater(); // the Loader drops its view on contentChanged
}

void FilePreview::toggleTable()
{
    if (!m_open || m_external || m_reading || !m_spreadsheet)
        return;
    if (archiveFaceMember() >= 0) { // a csv/tsv member's table and text, in the archive
        loadMember(archiveFaceMember(), m_tableMode ? LoadMode::LeaveTable : LoadMode::Table);
        return;
    }
    if (m_tableMode && m_fromInternet && !m_delimited) {
        // 解除锁定并原样预览: the mark goes only on this explicit click,
        // then the handler draws it (showFormatted's two steps).
        const std::wstring mark = QString(m_item.path).replace(u'/', u'\\').toStdWString() + L":Zone.Identifier";
        if (!::DeleteFileW(mark.c_str())) {
            m_plain = StaysLocked;
            m_plainNote.clear();
            emit contentChanged();
            return;
        }
        m_fromInternet = false;
        load(m_item, LoadMode::LeaveTable);
    } else {
        if (m_tableMode && m_plain == HandlerFailed) {
            m_noHandlerFor.clear();
            PreviewHost::tryAgain(m_item.path);
        }
        load(m_item, m_tableMode ? LoadMode::LeaveTable : LoadMode::Table);
    }
    m_keepPlace = true;
}

void FilePreview::toggleHandler()
{
    if (!m_open || m_external || m_reading || !m_switchable || archiveMember() >= 0 || !m_item.archiveMember.isEmpty())
        return; // a member has no handler face: it is not a file
    if (m_handlerMode) {
        m_audioFailedFor.clear(); // a sound file is tried again on its own face
        load(m_item); // back to its built-in face; the host is hidden by load()
    } else if (m_fromInternet) {
        // 解除锁定并原样预览: as toggleTable, the mark goes only on this
        // explicit click, then the handler draws it.
        const std::wstring mark = QString(m_item.path).replace(u'/', u'\\').toStdWString() + L":Zone.Identifier";
        if (!::DeleteFileW(mark.c_str())) {
            m_plain = StaysLocked;
            m_plainNote.clear();
            emit contentChanged();
            return;
        }
        m_fromInternet = false;
        load(m_item, LoadMode::Handler);
    } else {
        if (m_plain == HandlerFailed) { // 重试原样预览
            m_noHandlerFor.clear();
            PreviewHost::tryAgain(m_item.path);
        }
        load(m_item, LoadMode::Handler);
    }
    m_keepPlace = true;
}

void FilePreview::toggleSource()
{
    if (!m_open || m_external || m_reading || (!m_html && !m_svg))
        return;
    // Both faces are built in: the structure (or the picture) by default,
    // the source on 源码预览, and back (retrying the other face when it
    // could not be made and the source is what showed). An .svg's picture
    // is asked for by name, so words searched for -- which put its source
    // first by default -- do not put it straight back there. A member's
    // faces reload the member, not the archive file.
    const LoadMode mode = !m_sourceMode ? LoadMode::Source : m_svg ? LoadMode::SvgPicture : LoadMode::Default;
    if (archiveFaceMember() >= 0)
        loadMember(archiveFaceMember(), mode);
    else
        load(m_item, mode);
    m_keepPlace = true;
}

void FilePreview::toggleRows()
{
    if (!m_open || m_external || m_reading || !m_rowsFile)
        return;
    // Both faces are built in: the rows by default, the text on 文本预览,
    // and back (retrying the rows when they could not be read and the
    // text is what showed).
    if (archiveFaceMember() >= 0)
        loadMember(archiveFaceMember(), m_rowsMode ? LoadMode::Source : LoadMode::Rows);
    else
        load(m_item, m_rowsMode ? LoadMode::Source : LoadMode::Rows);
    m_keepPlace = true;
}

void FilePreview::audioFailed()
{
    if (!m_open || m_external || m_reading || m_kind != Audio || archiveMember() >= 0)
        return;
    m_audioFailedFor = m_item.path;
    load(m_item); // its facts, with the way to its handler still there
    m_keepPlace = true;
}

void FilePreview::toggleHex()
{
    if (!m_open || m_external || m_reading || !m_hexAvailable)
        return;
    // A member's dump and its facts, in the archive: the member is read
    // again each way (no kept sides, as its other switches have none).
    if (archiveFaceMember() >= 0)
        loadMember(archiveFaceMember(), m_hexMode ? LoadMode::LeaveHex : LoadMode::Hex);
    else
        load(m_item, m_hexMode ? LoadMode::LeaveHex : LoadMode::Hex);
    m_keepPlace = true;
}

QStringList FilePreview::sheetNames() const
{
    QStringList names;
    if (m_workbook) {
        for (const auto& sheet : m_workbook->sheets)
            names.append(QString::fromUtf8(sheet.name));
    }
    return names;
}

void FilePreview::showSheet(int sheet)
{
    if (m_workbook && sheet >= 0 && sheet < std::ssize(m_workbook->sheets)) {
        m_table->previewSheet(m_workbook, sheet, m_delimited);
        emit selectableChanged(); // another sheet's rows are the ones shown
    }
}

void FilePreview::togglePreviewRow(int row)
{
    m_previewRows.toggle(row);
    setSelection(0, 0, 0, 0); // folded or opened: a pick no longer matches the rows shown
    emit selectableChanged(); // the rows shown are another set now
}

void FilePreview::toggleArchiveFolder(int row)
{
    m_archive.toggle(row);
    setSelection(0, 0, 0, 0);
    emit selectableChanged();
}

void FilePreview::showFontFace(int face)
{
    if (!m_open || m_external || m_reading || face < 0 || face >= m_fontFaces.size()
        || face == m_fontFaceIndex)
        return;
    // Another face of the same collection, drawn in the reader's process
    // again; the pick is for this file only, not remembered past it. A
    // member's face is asked for by number and comes back in its Loaded:
    // the file's pick is not the member's.
    if (archiveFaceMember() >= 0) {
        loadMember(archiveFaceMember(), LoadMode::Default, face);
    } else {
        m_fontFaceFor = m_item.path;
        m_fontFaceIndex = face;
        load(m_item);
    }
    m_keepPlace = true;
}

void FilePreview::copyTableRow(int row, bool withHeader) const
{
    if (m_table && row >= 0) {
        if (const auto text = m_table->formatTsv(withHeader, row); !text.isEmpty())
            QGuiApplication::clipboard()->setText(text);
    }
}

void FilePreview::copyTableColumn(int column) const
{
    if (m_table) {
        if (const auto text = m_table->formatColumnValues(column); !text.isEmpty())
            QGuiApplication::clipboard()->setText(text);
    }
}

void FilePreview::togglePages()
{
    if (!m_open || m_external || m_reading || !paged() || m_ebookPdf)
        return; // a print-replica book has no text face to toggle to
    if (archiveFaceMember() >= 0) { // a PDF member's pages and text, in the archive
        if (m_kind == Pages) {
            m_memberPagesFor = m_archivePath;
            m_memberPagesIndex = archiveFaceMember();
            m_memberPagesAt = std::max(0, m_pages.currentPage() - 1);
            loadMember(archiveFaceMember(), LoadMode::PagesText);
        } else {
            // Its text, its facts or its message, each with the pages a
            // click away: asking for them again is the retry.
            loadMember(archiveFaceMember(), LoadMode::LeavePagesText);
        }
        return;
    }
    if (m_kind == Pages) {
        m_pagesTextFor = m_item.path;
        m_pagesAt = m_pages.currentPage() - 1;
    } else {
        m_pagesTextFor.clear(); // m_pagesAt: where they were left
    }
    load(m_item);
    m_keepPlace = true;
}

void FilePreview::closeByUser()
{
    close();
    emit closedByUser();
}

void FilePreview::forgetClosedExternal()
{
    if (!m_open || !m_external || m_externalSince.elapsed() < 1500 || extpreview::visible(*m_external))
        return;
    m_open = false;
    m_external.reset();
    m_item = {};
    m_textInteracted = false;
    m_pointerFaces.clear();
    emit selectableChanged(); // m_open went false with no word said before
}

bool FilePreview::foregroundIsOurs() const
{
    const HWND front = ::GetForegroundWindow();
    return m_open && !m_external && front
        && ((m_window && front == reinterpret_cast<HWND>(m_window->winId())) || m_host->owns(front));
}

bool FilePreview::ownsForeground() const
{
    return owns(::GetForegroundWindow());
}

bool FilePreview::owns(HWND window) const
{
    if (!m_open || !window)
        return false;
    if (m_external)
        return extpreview::owns(*m_external, window);
    return (m_window && window == reinterpret_cast<HWND>(m_window->winId())) || (m_host && m_host->owns(window));
}

void FilePreview::setEnlarged(bool on)
{
    if (m_enlarged == on)
        return;
    m_enlarged = on;
    m_side = PreviewSide::None; // back at its own size, its side is chosen afresh
    emit enlargedChanged();
    placeAgain();
}

void FilePreview::setUserSize(QSize size)
{
    if (size.isEmpty())
        size = {};
    if (m_userSize == size)
        return;
    m_userSize = size;
    // Dragged out of the enlarged window: that size is the window's now.
    if (!size.isEmpty() && std::exchange(m_enlarged, false))
        emit enlargedChanged();
    placeAgain(); // beside the launcher again, on the side it was (an edge dragged leaves it anywhere)
}

void FilePreview::placeAgain()
{
    if (m_open && !m_external && !m_embedded && m_window && m_window->isVisible())
        showWindow(m_kind == Picture || m_kind == Video ? m_imageSize : QSize());
}

void FilePreview::openFile() // the file in the header, which is the one drawn
{
    // A copy: who opens it closes the preview first (QuickLook), which empties
    // m_shown. By reference, the path was gone before it was used, and 打开 in
    // 空格预览 closed the window and opened nothing.
    if (archiveMember() >= 0)
        return; // a member is not opened: unpacking it is the archive's own doing
    if (const QString path = m_shown.path; !path.isEmpty())
        emit openRequested(path);
}

void FilePreview::setWaiting(bool slow, bool stalled)
{
    if (m_slow == slow && m_stalled == stalled)
        return;
    m_slow = slow;
    m_stalled = stalled;
    emit slowChanged();
}

void FilePreview::clearArchiveStack()
{
    m_archiveFrames.clear();
    m_archiveLive = false;
    m_archivePath.clear();
    m_archive.clear();
    m_memberPagesFor.clear();
    m_memberPagesIndex = -1;
    m_memberPagesAt = 0;
}

void FilePreview::detachArchive()
{
    // The member bar goes now, not when the new face lands: while it
    // loads, the old archive's bar must not stay up with its arrows still
    // stepping the old members over the file now shown. The old list and
    // what it holds stay on the screen meanwhile (the old face does, as
    // ever), until apply puts the new face's frames -- or none -- there.
    m_archiveLive = false;
    m_archivePath.clear();
    m_memberPagesFor.clear();
    m_memberPagesIndex = -1;
    m_memberPagesAt = 0;
}

void FilePreview::noteArchiveScroll(qreal y)
{
    if (!m_archiveLive || m_kind != Archive || m_archiveFrames.isEmpty())
        return;
    ArchiveFrame& top = m_archiveFrames.last();
    if (top.folder || top.member >= 0)
        return; // a folder's tree keeps no place; a member's face is not the list
    top.contentY = y;
}

void FilePreview::openArchiveMember(int member)
{
    if (!m_open || m_external || !m_archiveLive || m_archiveFrames.isEmpty())
        return;
    const ArchiveFrame& top = m_archiveFrames.last();
    // Only the list shown opens a row: a member's face, and a folder's
    // tree (no members, no archive path), open nothing.
    if (top.folder || top.member >= 0 || member < 0 || member >= top.members.size() || m_archivePath.isEmpty())
        return;
    const ArchiveMemberInfo& info = top.members[member];
    // A locked row, and one whose path is past the reader's limit, are not
    // clickable (the lock and the list say so); stepping onto one still
    // lands on its facts, which say why.
    if (info.locked || info.path.toUtf8().size() > static_cast<qsizetype>(extractproto::kMaxMemberPath))
        return;
    loadMember(member);
}

void FilePreview::stepArchiveMember(int step)
{
    if (!m_open || m_external || !m_archiveLive || m_archiveFrames.isEmpty())
        return;
    const ArchiveFrame* context = archiveContext();
    if (!context || context->members.isEmpty())
        return; // the outer list, a folder's tree: nothing to step from
    const int next = std::clamp(context->member + step, 0, static_cast<int>(context->members.size()) - 1);
    if (next == context->member)
        return; // clamped: the inner list is not left for a step that goes nowhere
    if (m_archiveFrames.size() == 2 && m_archiveFrames.last().member < 0) {
        // The inner list: the bar is the outer archive's, so the step
        // leaves the inner list for the outer member it lands on (which
        // may be an archive again, listed in its turn). The outer list
        // comes back under it first, tree and summary as they were left,
        // without a word said of the step between.
        m_archiveFrames.removeLast();
        ArchiveFrame& outer = m_archiveFrames.last();
        outer.member = -1;
        m_archive.restore(outer.tree);
        m_summary = outer.headerSummary;
        loadMember(next); // says the member changed, of the outer frame now
        emit contentChanged(); // what the list holds is the outer archive's again
        emit selectableChanged();
        return;
    }
    loadMember(next);
}

void FilePreview::closeArchiveMember()
{
    if (!m_archiveLive || m_archiveFrames.isEmpty())
        return;
    ArchiveFrame& top = m_archiveFrames.last();
    const bool pop = top.member < 0 && m_archiveFrames.size() == 2;
    if (top.member < 0 && !pop)
        return; // the outer list, a folder's tree: nowhere back to
    ++m_generation; // a member still being read is not shown after all
    m_reading = false;
    m_slowTimer.stop();
    setWaiting(false);
    m_hexAvailable = false; // the member's Hex toggle does not stay on the list
    m_hexMode = false;
    m_hex.clear();
    clearTable();
    closePages(); // and its pages toggle does not stay on the list either
    m_memberPagesFor.clear();
    m_memberPagesIndex = -1;
    m_memberPagesAt = 0;
    m_plain = Formatted;
    m_plainNote.clear();
    m_facts.clear();
    m_message.clear();
    m_lines.setStringList({});
    m_lineNumbers.clear();
    m_spans.clear();
    m_marks.clear();
    m_roles.clear();
    m_codeSymbols.clear();
    m_firstMarkRow = -1;
    m_markdownDoc = {};
    m_structDocument = false;
    setSelection(0, 0, 0, 0);
    m_textInteracted = false; // back to the list: the member's text is gone
    m_images->set({}, {});
    m_images->clearStruct();
    m_imageUrl.clear();
    m_imageSize = {};
    m_kind = Archive;
    if (pop) {
        // The inner list back to the outer: its tree as it was left,
        // folders open or closed as they were, and its scroll place
        // given back last, once the rows are the outer archive's again.
        m_archiveFrames.removeLast();
        ArchiveFrame& outer = m_archiveFrames.last();
        outer.member = -1;
        m_archive.restore(outer.tree);
        m_summary = outer.headerSummary;
        emit archiveMemberChanged();
        emit contentChanged();
        emit selectableChanged();
        m_archiveScrollY = outer.contentY;
        ++m_archiveScrollSerial;
        emit archiveScrollSerialChanged();
    } else {
        // A member back to its list: the model was never taken away, so
        // the list is where it was left, scroll place and all.
        top.member = -1;
        m_summary = top.headerSummary;
        emit archiveMemberChanged();
        emit contentChanged();
        emit selectableChanged();
    }
    m_images->dropBefore();
}

// A file inside the archive shown, in the list's place: on the face its
// kind has as a file -- a picture decoded here from its bytes, a text
// file's head, a csv/tsv as its table, and every face the document
// reader makes (a spreadsheet's cells, a document's structure or text, a
// mail, a font's specimen, a drawing, a tree's rows, a PDF's pages and a
// print-replica book's) read there from the member taken into memory --
// a PDF member's bytes kept there while its pages are looked at --
// nothing unpacked to disk and nothing opened. An archive member is
// listed in the list's place, one level in, and its members shown the
// same way, read in the reader's process out of the inner archive taken
// whole there; an archive in that one, and a PDF in it, are their facts.
// What else has no such face (sound and video, which play from a path; a
// program) is its facts, saying so, as is one past its face's cap; a
// kind nothing reads is its facts with the hex dump a click away, and a
// raw binary kind its dump at once, as files of those kinds are.
// A member has no handler face and no 打开: the switches it does have
// (table and text, structure and source, rows and text, a font's faces,
// dump and facts, a PDF's pages and text) reload the member, not the
// archive.
void FilePreview::loadMember(int member, LoadMode mode, int fontFace)
{
    if (!m_open || m_external || !m_archiveLive || m_archiveFrames.isEmpty() || m_archivePath.isEmpty())
        return;
    ArchiveFrame& frame = m_archiveFrames.last();
    if (frame.folder || member < 0 || member >= frame.members.size())
        return;
    const int depth = static_cast<int>(m_archiveFrames.size()) - 1; // 0: the outer archive's member
    const quint64 generation = ++m_generation;
    frame.member = member;
    emit archiveMemberChanged();
    m_reading = true;
    m_keepPlace = true; // the window stays as the list had it: no jump per member
    setWaiting(false);
    m_slowTimer.start(kSlow);
    if (m_host)
        m_host->hide();
    const ArchiveMemberInfo info = frame.members[member];
    const QString archivePath = m_archivePath;
    const QString parentPath = frame.parentPath; // the inner archive's, at depth 1
    const std::uint32_t parentIndex = frame.parentIndex;
    const QStringList textTypes = m_textExtensions;
    const QString imageScheme = m_imageScheme; // a structured member's pictures are served under it
    const QString suffix = QFileInfo(info.name).suffix().toLower();
    const FaceFlags flags = faceFlags(suffix, textTypes, false, false);
    // A mode this member's kind has no face for is no mode at all: a
    // stale switch must not send it to a face it cannot take. Settled
    // here, as load settles its own, before the worker captures it by
    // copy: in there the capture is const and cannot be normalised.
    switch (mode) {
    case LoadMode::Handler:
    case LoadMode::Follow:
    case LoadMode::SvgPicture:
        mode = LoadMode::Default;
        break;
    case LoadMode::LeaveTable:
        if (!flags.delimited)
            mode = LoadMode::Default;
        break;
    case LoadMode::Table:
        if (!flags.spreadsheet)
            mode = LoadMode::Default;
        break;
    case LoadMode::Source:
        if (!flags.webPage && !flags.rowsKind)
            mode = LoadMode::Default;
        break;
    case LoadMode::Rows:
        if (!flags.rowsKind)
            mode = LoadMode::Default;
        break;
    case LoadMode::PagesText:
    case LoadMode::LeavePagesText:
        if (suffix != u"pdf" || depth > 0) // a book has no text face; an inner PDF no pages
            mode = LoadMode::Default;
        break;
    case LoadMode::Hex:
    case LoadMode::LeaveHex:
    case LoadMode::Default:
        // Hex and LeaveHex pass as they are: only the chain's tail (a kind
        // nothing else reads) takes them up, so a program, a PDF, an
        // archive or a sound member asked for either way still lands on
        // the face above it, a program's and a sound member's bytes never
        // taken.
        break;
    }
    // A PDF member's pages, or its text at the page they were left at:
    // the place is this member's alone, and how wide the view will be,
    // so that its first page is drawn once, as load captures a file's.
    // The window itself stays as the list had it (m_keepPlace).
    struct {
        int at;
        qreal width;
        qreal dpr;
        bool widthIsWindow;
        bool showThumbs;
    } pdfView {depth == 0 && m_memberPagesFor == archivePath && m_memberPagesIndex == member ? m_memberPagesAt : 0,
        m_pages.viewWidth(), m_pages.viewScale(), false, s_pdfThumbnails};
    if (pdfView.width <= 0) { // the first
        const QScreen* screen = m_standalone && m_screen ? m_screen.data() : m_launcher ? m_launcher->screen() : nullptr;
        if (!screen)
            screen = QGuiApplication::primaryScreen();
        pdfView.width = !m_userSize.isEmpty() ? m_userSize.width() : m_standalone ? kPagesWidthAlone : kPagesWidth;
        pdfView.dpr = screen ? screen->devicePixelRatio() : 1;
        pdfView.widthIsWindow = true;
    }
    QPointer<FilePreview> self(this);
    const auto stale = [self, generation] { return !self || self->m_generation.load() != generation; };
    Lane* const lane = laneForNext();
    lane->worker.post([self, lane, info, archivePath, parentPath, parentIndex, depth, textTypes, imageScheme, suffix,
                          flags, member, mode, fontFace, pdfView, generation, stale] {
        if (stale())
            return;
        struct At {
            Lane* lane;
            ~At()
            {
                lane->since = 0;
                lane->step = "";
            }
        } const at {lane};
        lane->step = "a member of the archive";
        lane->since = steadyMs();
        auto loaded = std::make_shared<Loaded>();
        loaded->archiveMember = member;
        loaded->archiveDepth = depth + 1;
        const QString modified = memberTimeText(info.modified);
        QStringList summary {sizeText(info.size), modified};
        const auto fact = [&](const QString& label, const QString& value) {
            if (!value.isEmpty())
                loaded->facts << label << value;
        };
        // Its facts, with why there is no face for it: what is known of the
        // member itself, and where in the archive it is.
        const auto facts = [&](const QString& why) {
            loaded->kind = Facts;
            fact(QCoreApplication::translate("ws::FilePreview", "类型"), fileTypeName(info.name, false));
            fact(QCoreApplication::translate("ws::FilePreview", "预览"), why);
            fact(QCoreApplication::translate("ws::FilePreview", "大小"),
                sizeText(info.size)
                    + (info.size >= 1024 ? u" (%1 B)"_s.arg(QLocale().toString(static_cast<qint64>(info.size)))
                                          : QString()));
            fact(QCoreApplication::translate("ws::FilePreview", "修改时间"), modified);
            const qsizetype slash = info.path.lastIndexOf(u'\\');
            QString where = QFileInfo(archivePath).fileName();
            if (depth > 0)
                where += u"\\" + parentPath; // the inner archive, as the outer list named it
            if (slash > 0)
                where += u"\\" + info.path.left(slash);
            fact(QCoreApplication::translate("ws::FilePreview", "位置"), where);
        };
        const syntax::Language language = syntax::languageFor(info.name);
        const auto split = [language, info](const QString& text, Loaded& into) {
            TextRows rows;
            const int count = splitText(text, language, {}, info.name, rows);
            into.lines = std::move(rows.lines);
            into.numbers = std::move(rows.numbers);
            into.spans = std::move(rows.spans);
            into.marks = std::move(rows.marks);
            into.roles = std::move(rows.roles);
            into.codeSymbols = std::move(rows.codeSymbols);
            into.lineCount = rows.lineCount;
            into.rows = rows.rows;
            return count;
        };
        const std::wstring native = QString(archivePath).replace(u'/', u'\\').toStdWString();
        const DocExtractor::MemberRef ref {info.path.toStdString(), info.index};
        // How the reader is asked for it: the member alone, or the inner
        // archive and then its member. The pages face takes the single
        // ref, and only at depth 0.
        DocExtractor::MemberChain chain;
        if (depth == 0) {
            chain.refs[0] = ref;
        } else {
            chain.refs[0] = {parentPath.toStdString(), parentIndex};
            chain.refs[1] = ref;
            chain.count = 2;
        }
        const auto appendNotes = [&](const QStringList& notes) { summary.append(notes); };
        // The head of a text member, taken partial: the first 1 MB, the
        // rest said to be past it, however large the member is.
        struct HeadRead {
            bool fetched = false;
            bool encrypted = false;
            filetext::Head head;
            QString why; // why there is no head, when there is none
        };
        const auto readHead = [&] {
            HeadRead out;
            const DocExtractor::Member read
                = previewReader().readArchiveMember(native, chain, kTextBytes, true, stale);
            if (stale())
                return out;
            if (read.retry) {
                out.why = QCoreApplication::translate("ws::FilePreview",
                    "读压缩包的后台程序没能启动，返回清单再点一次试试");
            } else if (read.status == extractproto::Status::Encrypted) {
                out.encrypted = true;
                out.why = QCoreApplication::translate("ws::FilePreview", "这个文件加了密码，解压时要输入密码才能看");
            } else if (read.status != extractproto::Status::Ok) {
                out.why = QCoreApplication::translate("ws::FilePreview", "没能读出这个文件：压缩包可能改动过或已损坏");
            } else {
                // Cut at the limit, the member goes on past the head
                // whatever its declared size says.
                const std::uint64_t total = read.truncated
                    ? std::max<std::uint64_t>(info.size, read.bytes.size() + 1)
                    : std::max<std::uint64_t>(info.size, read.bytes.size());
                out.head = filetext::decodeHead(read.bytes, total);
                if (out.head.status != filetext::Status::Ok)
                    out.why = QCoreApplication::translate("ws::FilePreview",
                        "这个文件不是文本，暂时没法在压缩包里预览");
                else
                    out.fetched = true;
            }
            return out;
        };
        // A head shown as its text, `before` the notes ahead of its
        // encoding and lines (or of its lines alone). Its facts or its
        // empty message when there is no head to show; the flags of the
        // face are the caller's, set before, so the way back is there
        // either way.
        const auto showHead = [&](const HeadRead& read, const QStringList& before, bool withEncoding) {
            if (stale())
                return;
            if (!read.fetched) {
                facts(read.why);
                return;
            }
            if (read.head.text.isEmpty()) {
                loaded->kind = Message;
                loaded->message = QCoreApplication::translate("ws::FilePreview", "空文件");
                return;
            }
            QString encoding;
            int count = 0;
            // No folder to resolve a relative picture against: those are
            // placeholders, as a structure's are.
            if (!applyTextHead(*loaded, read.head, language, QUrl(), split, encoding, count)) {
                facts(QCoreApplication::translate("ws::FilePreview", "这个文件不是文本，暂时没法在压缩包里预览"));
                return;
            }
            appendNotes(before);
            if (withEncoding)
                summary.append(encoding);
            summary.append(read.head.cut ? QCoreApplication::translate("ws::FilePreview", "前 %1 行").arg(count)
                                         : QCoreApplication::translate("ws::FilePreview", "%1 行").arg(count));
        };
        // A document's text alone, the fall of a spreadsheet or structure
        // that could not be read: declared past the cap, it is not asked
        // for at all, and the why is the large one's.
        const auto docFallback = [&] {
            DocExtractor::Result read;
            if (info.size > static_cast<std::uint64_t>(kDocumentBytes))
                read.large = true;
            else
                read = previewReader().extractMemberFile(native, chain, stale);
            if (stale())
                return;
            QStringList notes;
            QString why;
            if (applyDocTextResult(*loaded, read, flags.document, isPresentationSuffix(suffix), true, split, stale,
                    notes, why))
                appendNotes(notes);
            else
                facts(why);
        };
        const bool structKind = suffix == u"epub" || suffix == u"docx" || suffix == u"docm" || suffix == u"dotx"
            || suffix == u"dotm" || suffix == u"wps" || suffix == u"wpt" || suffix == u"doc" || suffix == u"dot"
            || suffix == u"rtf" || suffix == u"msg" || isPresentationSuffix(suffix) || flags.webPage
            || flags.savedPage || flags.openDocument || flags.ebook || flags.helpBook;
        if (info.locked) {
            facts(QCoreApplication::translate("ws::FilePreview", "这个文件加了密码，解压时要输入密码才能看"));
        } else if (info.path.toUtf8().size() > static_cast<qsizetype>(extractproto::kMaxMemberPath)) {
            facts(QCoreApplication::translate("ws::FilePreview", "这个文件在压缩包里的路径太长，暂时没法预览"));
        } else if (isVideo(suffix) || isAudio(suffix)) {
            facts(QCoreApplication::translate("ws::FilePreview", "包内音视频暂不支持预览，解压后可以播放"));
        } else if (isArchive(suffix) && depth > 0) {
            facts(QCoreApplication::translate("ws::FilePreview",
                "包中包中包暂不支持预览，解压后可以看里面有什么"));
        } else if (isArchive(suffix)) {
            // An archive in the archive: listed in the list's place, its
            // members then shown as the outer archive's are. Declared
            // past the cap it is not asked for at all; the reader clamps
            // a declared size that lied. One that cannot be listed is
            // its facts, and the outer list is still under it.
            if (info.size > extractproto::kMaxMemberBytes) {
                facts(QCoreApplication::translate("ws::FilePreview",
                    "这个压缩包超过 64 MB，解压后可以预览"));
            } else {
                const DocExtractor::Listed listed
                    = previewReader().listArchiveMember(native, ref, kArchiveTime, stale);
                if (!stale()) {
                    ArchiveListFace face = buildArchiveLoaded(listed, true, isSingleFileKind(suffix));
                    if (!face.okFace) {
                        facts(face.why);
                    } else if (face.loaded.kind == Message) {
                        // Empty, and the list whole: its message, no frame
                        // pushed, the outer list still under it.
                        loaded->kind = Message;
                        loaded->message = face.loaded.message;
                    } else {
                        // Its list over the outer one (apply pushes the
                        // frame; a list cut to no rows is a frame too, its
                        // note saying why it is empty).
                        loaded->kind = Archive;
                        loaded->archive = std::move(face.loaded.archive);
                        loaded->archiveOpen = face.loaded.archiveOpen;
                        loaded->archiveSummary = std::move(face.loaded.archiveSummary);
                        loaded->archiveNote = std::move(face.loaded.archiveNote);
                        loaded->archiveMembers = std::move(face.loaded.archiveMembers);
                        loaded->archivePush = true;
                        loaded->archiveDepth = 2;
                    }
                }
            }
        } else if (isProgram(suffix)) {
            facts(QCoreApplication::translate("ws::FilePreview", "程序文件不在压缩包里预览"));
        } else if (depth > 0 && (suffix == u"pdf" || suffix == u"azw4")) {
            facts(QCoreApplication::translate("ws::FilePreview",
                "包中包里的 PDF 暂不支持预览，解压后可以预览"));
        } else if (suffix == u"pdf" || suffix == u"azw4") {
            // Its pages, as a file's are, and a PDF's text a click away
            // and back to the page it was at. No words searched for are
            // marked on a member's pages or text, as on no member face.
            // Declared past the cap it is not asked for at all, and its
            // text is past the same cap, so that is its facts; the
            // reader clamps a declared size that lied.
            loaded->ebookPdf = flags.ebookPdf;
            const auto startAtPage = [&] {
                for (int page = pdfView.at + 1; page > 1 && loaded->startRow < 0; --page)
                    loaded->startRow = static_cast<int>(loaded->lines.indexOf(pageHeading(page)));
            };
            if (mode == LoadMode::PagesText) {
                loaded->pagesAsText = true; // the pages a click away, whatever its text does
                DocExtractor::Result read;
                if (info.size > static_cast<std::uint64_t>(kDocumentBytes))
                    read.large = true;
                else
                    read = previewReader().extractMemberFile(native, chain, stale);
                if (!stale()) {
                    QStringList notes;
                    QString why;
                    if (applyDocTextResult(*loaded, read, false, false, true, split, stale, notes, why)) {
                        appendNotes(notes);
                        startAtPage();
                    } else {
                        loaded->kind = Message;
                        loaded->message = read.large
                            ? QCoreApplication::translate("ws::FilePreview",
                                  "这份 PDF 太大（超过 64 MB），没有读取里面的文字")
                            : read.status == extractproto::Status::NoText
                                    || read.status == extractproto::Status::Ok
                                ? QCoreApplication::translate("ws::FilePreview",
                                      "这份 PDF 里没有可以复制的文字，多半是扫描的图片")
                                : QCoreApplication::translate("ws::FilePreview", "没能读出这份 PDF 里的文字");
                    }
                }
            } else if (info.size > static_cast<std::uint64_t>(kDocumentBytes)) {
                facts(QCoreApplication::translate("ws::FilePreview",
                    "这个文件超过 64 MB，包内预览暂时读不了这么大的文件，解压后可以预览"));
            } else {
                const PagesAttempt attempt = openPages(*loaded, native, {}, pdfView.at, pdfView.width, pdfView.dpr,
                    pdfView.widthIsWindow, pdfView.showThumbs, flags.ebookPdf, &ref, stale);
                if (attempt.next == PagesAttempt::Next::Done) {
                    summary.append(QCoreApplication::translate("ws::FilePreview", "%n 页", nullptr,
                        static_cast<int>(loaded->pdf.reader->sizes().size())));
                } else if (attempt.next == PagesAttempt::Next::Facts) {
                    facts(attempt.why);
                } else if (attempt.next == PagesAttempt::Next::TextFallback) {
                    // Its text alone, why said over it, and the pages a
                    // click away to try again; the text failing too, its
                    // facts with both whys, the pages still a click away.
                    loaded->pagesAsText = true;
                    const DocExtractor::Result read = previewReader().extractMemberFile(native, chain, stale);
                    if (!stale()) {
                        QStringList notes;
                        QString why;
                        if (applyDocTextResult(*loaded, read, false, false, true, split, stale, notes, why)) {
                            appendNotes(notes);
                            loaded->plain = HandlerFailed;
                            loaded->plainNote = attempt.why;
                            startAtPage();
                        } else {
                            facts(attempt.why);
                            if (!why.isEmpty() && why != attempt.why)
                                summary.append(why);
                        }
                    }
                }
                // Stale: nobody sees it, and the reader it may hold goes
                // with the Loaded on this thread.
            }
        } else if (flags.delimited) {
            loaded->delimited = true;
            loaded->spreadsheet = true;
            if (mode == LoadMode::LeaveTable) {
                showHead(readHead(), {}, true);
            } else {
                const HeadRead read = readHead();
                if (!read.fetched || read.head.text.isEmpty()) {
                    showHead(read, {}, true);
                } else {
                    QStringList notes;
                    QString why;
                    if (applyDelimitedHead(*loaded, read.head, suffix == u"tsv", true, stale, notes, why))
                        appendNotes(notes);
                    else // not a table it can read (one column, say): its text, and why
                        showHead(read, {QCoreApplication::translate("ws::FilePreview", "未能按表格预览")}, false);
                }
            }
        } else if (flags.spreadsheet) {
            loaded->spreadsheet = true;
            DocExtractor::TableResult read;
            if (info.size > static_cast<std::uint64_t>(kDocumentBytes))
                read.large = true;
            else
                read = previewReader().extractTableMemberFile(native, chain, stale);
            if (!stale()) {
                QStringList notes;
                QString why;
                if (applyTableResult(*loaded, std::move(read), flags.sqlite, true, notes, why))
                    appendNotes(notes);
                else if (flags.sqlite)
                    facts(why); // no document text to fall to
                else if (mode == LoadMode::Table) {
                    loaded->kind = Message;
                    loaded->message = why;
                } else if (suffix == u"ods" || suffix == u"ots")
                    facts(why); // no document text to fall to
                else
                    docFallback();
            }
        } else if (isPicture(suffix)) {
            if (info.size > extractproto::kMaxMemberBytes) {
                facts(QCoreApplication::translate("ws::FilePreview",
                    "这个文件超过 64 MB，包内预览暂时读不了这么大的文件，解压后可以预览"));
            } else {
                const DocExtractor::Member read
                    = previewReader().readArchiveMember(native, chain, 0, false, stale);
                if (!stale()) {
                    if (read.retry) {
                        facts(QCoreApplication::translate("ws::FilePreview",
                            "读压缩包的后台程序没能启动，返回清单再点一次试试"));
                    } else if (read.status == extractproto::Status::Encrypted) {
                        facts(QCoreApplication::translate("ws::FilePreview",
                            "这个文件加了密码，解压时要输入密码才能看"));
                    } else if (read.status == extractproto::Status::TooLarge) {
                        facts(QCoreApplication::translate("ws::FilePreview",
                            "这个文件超过 64 MB，包内预览暂时读不了这么大的文件，解压后可以预览"));
                    } else if (read.status != extractproto::Status::Ok) {
                        facts(QCoreApplication::translate("ws::FilePreview",
                            "没能读出这个文件：压缩包可能改动过或已损坏"));
                    } else {
                        QSize original;
                        QImage image = decodePictureData(
                            QByteArray::fromRawData(read.bytes.data(), static_cast<qsizetype>(read.bytes.size())),
                            kLargestPicture, &original, 0, nullptr, kArchiveMemberPixels);
                        if (image.isNull()) {
                            facts(original.width() > 0
                                    && static_cast<qint64>(original.width()) * original.height()
                                        > kArchiveMemberPixels
                                    ? QCoreApplication::translate("ws::FilePreview",
                                          "这张图片像素太多（超过 2.5 亿），暂时没法预览")
                                    : QCoreApplication::translate("ws::FilePreview",
                                          "读不了这张图片的格式，或者它已经损坏"));
                        } else {
                            loaded->kind = Picture;
                            loaded->imageSize = image.size();
                            summary.append(u"%1 × %2"_s.arg(original.width()).arg(original.height()));
                            loaded->image = std::move(image);
                        }
                    }
                }
            }
        } else if (isDrawn(suffix)) {
            DocExtractor::Rendered read;
            if (info.size > extractproto::kMaxMemberBytes)
                read.large = true;
            else
                read = previewReader().renderMemberFile(native, chain, static_cast<std::uint32_t>(kLargestPicture),
                    stale);
            if (!stale()) {
                QStringList notes;
                QString why;
                if (applyRenderResult(*loaded, std::move(read), suffix, true, notes, why))
                    appendNotes(notes);
                else
                    facts(why);
            }
        } else if (flags.font) {
            DocExtractor::FontResult read;
            if (info.size > static_cast<std::uint64_t>(kFontBytes))
                read.large = true;
            else
                read = previewReader().fontMemberFile(native, chain, static_cast<std::uint32_t>(fontFace), stale);
            if (!stale()) {
                QStringList notes;
                QString why;
                if (applyFontResult(*loaded, std::move(read), suffix, true, notes, why))
                    appendNotes(notes);
                else
                    facts(why);
            }
        } else if (flags.mail) {
            DocExtractor::MailResult read;
            if (info.size > static_cast<std::uint64_t>(kDocumentBytes))
                read.large = true;
            else
                read = previewReader().mailMemberFile(native, chain, stale);
            if (!stale()) {
                QStringList notes;
                QString why;
                if (applyMailResult(*loaded, std::move(read), true, split, notes, why))
                    appendNotes(notes);
                else
                    facts(why);
            }
        } else if (structKind) {
            if (flags.webPage && mode == LoadMode::Source) {
                loaded->html = true;
                loaded->sourceMode = true;
                showHead(readHead(), {QCoreApplication::translate("ws::FilePreview", "网页源码")}, true);
            } else {
                DocExtractor::StructResult read;
                if (info.size > static_cast<std::uint64_t>(kDocumentBytes))
                    read.large = true; // a large web page goes straight to its source's head, below
                else
                    read = previewReader().structMemberFile(native, chain, stale);
                if (!stale()) {
                    DocExtractor::StructResult failure;
                    failure.status = read.status;
                    failure.retry = read.retry;
                    failure.large = read.large;
                    QStringList notes;
                    if (applyStructResult(*loaded, std::move(read), suffix, flags, imageScheme, generation, true,
                            split, notes)) {
                        if (flags.webPage)
                            loaded->html = true; // its source a click away
                        appendNotes(notes);
                    } else if (suffix == u"msg" || flags.savedPage || flags.ebook || flags.helpBook
                        || flags.openDocument) {
                        facts(structFailureWhy(failure, suffix, flags, true));
                    } else if (flags.webPage) {
                        loaded->html = true;
                        loaded->sourceMode = true;
                        const QString why = structFailureWhy(failure, suffix, flags, true);
                        const HeadRead head = readHead();
                        if (head.fetched)
                            showHead(head,
                                {QCoreApplication::translate("ws::FilePreview", "未能按结构预览：%1").arg(why)},
                                true);
                        else if (head.encrypted)
                            facts(head.why);
                        else if (!stale())
                            facts(QCoreApplication::translate("ws::FilePreview", "未能按结构预览：%1").arg(why));
                    } else {
                        docFallback();
                    }
                }
            }
        } else if (flags.rowsKind) {
            loaded->rowsFile = true;
            loaded->subtitle = flags.subtitle;
            if (mode == LoadMode::Source) {
                showHead(readHead(), {}, true);
            } else {
                const DocExtractor::RowsResult read = previewReader().rowsMemberFile(native, chain, *flags.rowsKind,
                    stale);
                if (!stale()) {
                    QStringList notes;
                    QString rowsNote;
                    if (applyRowsResult(*loaded, read, *flags.rowsKind, static_cast<qint64>(info.size), notes,
                            rowsNote))
                        appendNotes(notes);
                    else // its text, the way back to its rows still there
                        showHead(readHead(), rowsNote.isEmpty() ? QStringList() : QStringList {rowsNote}, true);
                }
            }
        } else if (isDocumentExtension(suffix.toStdString())) {
            docFallback();
        } else if (suffix.isEmpty() || isText(suffix, textTypes)) {
            showHead(readHead(), {}, true);
        } else if (mode == LoadMode::LeaveHex
            || (mode == LoadMode::Default && !isHexBinarySuffix(suffix))) {
            // A kind nothing reads: its facts, the dump a click away and
            // not taken until asked for, so stepping past such members
            // reads none of them. A raw binary kind asked back to its
            // facts lands here too. Nothing to say why: the button says it.
            loaded->hexAvailable = true;
            facts(QString());
        } else {
            // Its dump, as a file of the kind has: a raw binary kind by
            // default, any kind here on 十六进制. The head alone (256 KB),
            // however large the member is, taken in the reader's process
            // and only formatted here.
            const DocExtractor::Member read = previewReader().readArchiveMember(native, chain,
                kHexPreviewBytes, true, stale);
            if (!stale()) {
                if (read.retry) {
                    loaded->hexAvailable = true; // the button tries again
                    facts(QCoreApplication::translate("ws::FilePreview",
                        "读压缩包的后台程序没能启动，返回清单再点一次试试"));
                } else if (read.status == extractproto::Status::Encrypted) {
                    facts(QCoreApplication::translate("ws::FilePreview",
                        "这个文件加了密码，解压时要输入密码才能看"));
                } else if (read.status != extractproto::Status::Ok) {
                    loaded->hexAvailable = true; // the button tries again
                    facts(QCoreApplication::translate("ws::FilePreview",
                        "没能读出这个文件：压缩包可能改动过或已损坏"));
                } else if (read.bytes.empty()) {
                    if (mode == LoadMode::Hex) {
                        loaded->hexAvailable = true;
                        loaded->hexMode = true; // allow switching back to Facts
                    }
                    loaded->kind = Message;
                    loaded->message = QCoreApplication::translate("ws::FilePreview", "空文件");
                } else {
                    loaded->kind = Hex;
                    loaded->hexAvailable = true;
                    loaded->hexMode = true;
                    loaded->hexBytes = QByteArray(read.bytes.data(),
                        static_cast<qsizetype>(read.bytes.size()));
                    // Cut at the head, the member goes on past it whatever
                    // its declared size says.
                    loaded->hexTotalBytes = static_cast<qint64>(std::max<std::uint64_t>(info.size,
                        read.bytes.size() + (read.truncated ? 1 : 0)));
                    summary.append(read.truncated
                            ? QCoreApplication::translate("ws::FilePreview", "前 %1")
                                  .arg(sizeText(static_cast<std::uint64_t>(read.bytes.size())))
                            : QCoreApplication::translate("ws::FilePreview", "十六进制"));
                }
            }
        }
        if (stale())
            return;
        summary.removeAll(QString());
        loaded->summary = summary.join(u"  ·  "_s);
        QMetaObject::invokeMethod(self, [self, generation, loaded] {
            if (self)
                self->apply(generation, loaded);
        }, Qt::QueuedConnection);
    });
}

void FilePreview::load(const Item& item, LoadMode mode)
{
    // Following the same web page again (it changed under the preview)
    // keeps the face it is on; another file starts on its structure.
    if (mode == LoadMode::Follow && m_sourceMode
        && m_item.path.compare(item.path, Qt::CaseInsensitive) == 0)
        mode = LoadMode::Source;
    // The same tree/timeline file again keeps the face it is on, as a
    // web page does; another file starts on its rows.
    if (mode == LoadMode::Follow && m_rowsFile && !m_rowsMode && m_kind == Text
        && m_item.path.compare(item.path, Qt::CaseInsensitive) == 0)
        mode = LoadMode::Source;
    // The same .svg again on its picture keeps the picture (its source is
    // kept by the source rule above, a failed drawing's source with it,
    // the button retrying by hand); another file starts on its picture,
    // unless words searched for mark its source instead.
    if (mode == LoadMode::Follow && m_svg && !m_sourceMode && m_kind == Picture
        && m_item.path.compare(item.path, Qt::CaseInsensitive) == 0)
        mode = LoadMode::SvgPicture;
    // A member's pages toggle never comes here (loadMember's modes);
    // one that did is no mode at all.
    if (mode == LoadMode::PagesText || mode == LoadMode::LeavePagesText)
        mode = LoadMode::Default;
    // An archive member entry (Explorer's) takes its archive's list and
    // then the member's own face, which loadMember settles: no mode of
    // the archive file's own (its table, its handler, its dump) is the
    // member's, and the hex sides kept for the file are dropped below.
    if (!item.archiveMember.isEmpty() && mode != LoadMode::Follow)
        mode = LoadMode::Default;
    const quint64 generation = ++m_generation;
    // Another file (or this one again, on a toggle): the member bar goes
    // now, not when the new face lands (detachArchive). The old face's
    // pixels stay until the new ones are ready (#186). A member's own
    // toggles go through loadMember, not here, and a re-listed archive
    // refills the frames in apply().
    detachArchive();
    emit archiveMemberChanged();
    const bool asTable = mode == LoadMode::Table;
    m_handlerNotBefore = mode == LoadMode::Follow ? QDeadlineTimer(kFollowedHandlerWait) : QDeadlineTimer();
    m_item = item;
    m_reading = true;
    m_keepPlace = false;
    setWaiting(false);
    m_slowTimer.start(kSlow);
    if (m_host)
        m_host->hide();
    // Text, a picture, a file's facts stay on the screen until this file's
    // are ready, or kSlow has passed: most are read within a frame or two,
    // and an empty window between two files is what made going through
    // the rows look slow (GitHub #186). A document's own window is gone
    // already and a video must stop: those give way at once.
    if (asTable || m_tableMode
        || (m_kind != Text && m_kind != Hex && m_kind != Picture && m_kind != Facts && m_kind != Message && m_kind != Archive
            && m_kind != Pages && m_kind != Rows))
        showReading();

    const QStringList textTypes = m_textExtensions;
    const QString imageScheme = m_imageScheme; // a structured document's pictures are served under it
    // Its handler failed: what is known instead, for as long as it is the
    // file shown. Left for another, or closed, it is asked again: what was in
    // the way (the file held by another program, say) may be over.
    if (m_noHandlerFor.compare(item.path, Qt::CaseInsensitive) != 0)
        m_noHandlerFor.clear();
    if (m_audioFailedFor.compare(item.path, Qt::CaseInsensitive) != 0)
        m_audioFailedFor.clear();
    if (m_fontFaceFor.compare(item.path, Qt::CaseInsensitive) != 0) {
        m_fontFaceFor.clear();
        m_fontFaceIndex = 0;
    }
    const int wantedFontFace = m_fontFaceIndex;
    if (!m_shown.same(item)) { // another file: its pages, from the start
        m_pagesTextFor.clear();
        m_pagesAt = 0;
    }
    // A PDF: its text instead of its pages, or the page to open at, and how
    // wide the view will be, so that this page is drawn once.
    struct {
        bool asText;
        int at;
        qreal width;
        qreal dpr;
        bool widthIsWindow;
        bool showThumbs;
    } pdf {!m_pagesTextFor.isEmpty(), m_pagesAt, m_pages.viewWidth(), m_pages.viewScale(), false, s_pdfThumbnails};
    if (pdf.width <= 0) { // the first
        const QScreen* screen = m_standalone && m_screen ? m_screen.data() : m_launcher ? m_launcher->screen() : nullptr;
        if (!screen)
            screen = QGuiApplication::primaryScreen();
        pdf.width = !m_userSize.isEmpty() ? m_userSize.width() : m_standalone ? kPagesWidthAlone : kPagesWidth;
        pdf.dpr = screen ? screen->devicePixelRatio() : 1;
        pdf.widthIsWindow = true;
    }
    const bool noHandler = !m_noHandlerFor.isEmpty();
    const bool audioFailed = !m_audioFailedFor.isEmpty();
    struct FailedInfo { int step = 0; long error = 0; unsigned detail = 0; bool viaHelper = false; QUuid handler; bool recorded = false; };
    std::optional<FailedInfo> failed;
    if (noHandler && m_host) {
        const PreviewHost::Failure why = m_host->failure();
        failed = FailedInfo {static_cast<int>(why.step), why.error, why.detail, why.viaHelper, m_host->lastHandler(), false};
    }
    QPointer<FilePreview> self(this);
    const auto stale = [self, generation] { return !self || self->m_generation.load() != generation; };
    // Text as rows: a line a row, long ones in pieces (never splitting a
    // surrogate pair).
    // Each row's colours by the kind of file it is, and where the words
    // searched for are in it (GitHub #291).
    const QString fileName = item.name.isEmpty() ? item.path : item.name;
    const syntax::Language language = syntax::languageFor(fileName);
    const QStringList words = item.words;
    const auto split = [language, words, fileName](const QString& text, Loaded& loaded) {
        TextRows rows;
        const int count = splitText(text, language, words, fileName, rows);
        loaded.lines = std::move(rows.lines);
        loaded.numbers = std::move(rows.numbers);
        loaded.spans = std::move(rows.spans);
        loaded.marks = std::move(rows.marks);
        loaded.roles = std::move(rows.roles);
        loaded.codeSymbols = std::move(rows.codeSymbols);
        loaded.firstMark = rows.firstMark;
        loaded.lineCount = rows.lineCount;
        loaded.rows = rows.rows;
        return count;
    };
    // The Hex toggle's kept sides belong to this file alone: any other
    // load (a new file, another face's switch) drops them, and the side
    // being asked for is carried into the reader, which alone may check
    // the file against it -- even a metadata query may block on a
    // network share, so the GUI thread never stats for the cache.
    if (mode != LoadMode::Hex && mode != LoadMode::LeaveHex) {
        m_hexFacts.reset();
        m_hexView.reset();
    }
    const auto cached = mode == LoadMode::Hex ? m_hexView : m_hexFacts;
    Lane* const lane = laneForNext();
    lane->worker.post([self, lane, item, cached, textTypes, imageScheme, noHandler, audioFailed, wantedFontFace, failed, generation, stale, split, language, pdf, mode] {
        if (stale())
            return;
        // What the thread is at, until this file is done with (however it ends).
        struct At {
            Lane* lane;
            ~At()
            {
                lane->since = 0;
                lane->step = "";
            }
        } const at {lane};
        const auto step = [lane](const char* what) { lane->step = what; };
        step("starting");
        lane->since = steadyMs();
        if (!item.inPlace()) {
            std::unique_lock lock(g_readProbeMutex);
            if (const auto probe = g_readProbe) {
                lock.unlock();
                probe(item.path);
            }
        }
        auto loaded = std::make_shared<Loaded>();
        loaded->source = item.path;
        const auto deliver = [self, generation, loaded] {
            QMetaObject::invokeMethod(self, [self, generation, loaded] {
                if (self)
                    self->apply(generation, loaded);
            }, Qt::QueuedConnection);
        };
        const std::wstring native = QString(item.path).replace(u'/', u'\\').toStdWString();
        WIN32_FILE_ATTRIBUTE_DATA data {};
        step("the file's attributes");
        if (!item.message.isEmpty()) {
            loaded->message = item.message;
        } else if (item.text) {
            // A plugin's own text (GitHub #202): its start, as a text file's.
            QString text = item.text->left(static_cast<qsizetype>(kTextBytes / 2));
            text.replace(u"\r\n"_s, u"\n"_s);
            text.replace(u'\r', u'\n');
            if (text.isEmpty()) {
                loaded->message = QCoreApplication::translate("ws::FilePreview", "插件没有提供内容");
            } else {
                loaded->kind = Text;
                const int count = split(text, *loaded);
                loaded->summary = (text.size() < item.text->size()
                        ? QCoreApplication::translate("ws::FilePreview", "插件提供的文字 · 前 %1 行")
                        : QCoreApplication::translate("ws::FilePreview", "插件提供的文字 · %1 行")).arg(count);
            }
        } else if (!::GetFileAttributesExW(native.c_str(), GetFileExInfoStandard, &data)) {
            loaded->message = QCoreApplication::translate("ws::FilePreview", "找不到这个文件，可能已被移动或删除");
        } else {
            // The reader's own stamp, taken before anything is read: a
            // kept Hex side is reused only while the file still matches
            // it whole -- same path, attributes, size and both times --
            // and never through a reparse point, whose target may have
            // been swapped under the same stamp. A miss reads as usual.
            loaded->attributes = data;
            if (cached && cached->source == item.path && !(data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
                const auto& old = cached->attributes;
                if (old.dwFileAttributes == data.dwFileAttributes && old.nFileSizeHigh == data.nFileSizeHigh
                    && old.nFileSizeLow == data.nFileSizeLow && !::CompareFileTime(&old.ftLastWriteTime, &data.ftLastWriteTime)
                    && !::CompareFileTime(&old.ftCreationTime, &data.ftCreationTime)) {
                    static_cast<HexSide&>(*loaded) = *cached;
                    deliver();
                    return;
                }
            }
            const bool isDir = (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            const qint64 bytes = (static_cast<qint64>(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
            const QString suffix = isDir ? QString() : QFileInfo(item.path).suffix().toLower();
            step("the name of its type (the shell)");
            const QString type = fileTypeName(item.path, isDir);
            const QString modified = timeText(data.ftLastWriteTime);
            QStringList summary {type};
            if (!isDir)
                summary.append(sizeText(static_cast<std::uint64_t>(bytes)));
            summary.append(modified);
            const auto fact = [&](const QString& label, const QString& value) {
                if (!value.isEmpty())
                    loaded->facts << label << value;
            };
            constexpr DWORD kNotHere = FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_RECALL_ON_OPEN | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS;
            const bool cloudOnly = (data.dwFileAttributes & kNotHere) != 0;
            if (!item.archiveMember.isEmpty() && (isDir || !isArchive(suffix))) {
                // A member of something that is not an archive kind: no
                // face of the ancestor file's may stand in for it (a
                // spreadsheet ancestor's table least of all), and a
                // cloud-only one is not downloaded for it. Settled before
                // any face is asked for, so the message carries no
                // switch to another face.
                loaded->kind = Message;
                loaded->message = QCoreApplication::translate("ws::FilePreview", "暂不支持在压缩包内预览此类文件");
                summary.removeAll(QString());
                loaded->summary = summary.join(u"  \u00b7  "_s);
                deliver();
                return;
            }
            const FaceFlags flags = faceFlags(suffix, textTypes, cloudOnly, isDir);
            loaded->delimited = flags.delimited;
            const bool sqlite = flags.sqlite;
            loaded->spreadsheet = flags.spreadsheet;
            loaded->document = flags.document;
            const bool font = flags.font;
            const bool audio = flags.audio;
            const bool mail = flags.mail;
            const bool outlook = flags.outlook;
            const bool webPage = flags.webPage;
            const bool svgFile = flags.svgFile;
            const bool savedPage = flags.savedPage;
            const bool openDocument = flags.openDocument;
            const bool ebook = flags.ebook;
            const bool ebookPdf = flags.ebookPdf;
            loaded->ebookPdf = ebookPdf;
            const bool helpBook = flags.helpBook;
            loaded->html = webPage;
            loaded->svg = svgFile;
            const std::optional<rowsproto::Kind> rowsKind = flags.rowsKind;
            loaded->rowsFile = rowsKind.has_value();
            loaded->subtitle = flags.subtitle;
            loaded->switchable = flags.switchable;
            const bool builtinKind = flags.builtinKind;
            if ((loaded->spreadsheet && !loaded->delimited) || loaded->switchable || !builtinKind) {
                loaded->hasHandler = PreviewHost::handlerFor(item.path).has_value();
                if (!builtinKind && loaded->hasHandler)
                    loaded->switchable = true;
                if (loaded->switchable || (loaded->spreadsheet && !loaded->delimited))
                    loaded->fromInternet = fromTheInternet(native);
            }
            bool done = false;
            QString archiveWhy; // an archive that could not be listed: why, among its facts
            QString builtInWhy; // a font/mail/sound file whose built-in face could not be made: why, among its facts
            const bool isPdf = suffix == u"pdf";
            QString pdfWhy; // a PDF whose pages could not be shown: why, among its facts
            QString docWhy; // a document whose text could not be read: why, among its facts
            QString hexWhy; // a binary file whose head bytes could not be read: why, among its facts
            const auto readHex = [&] {
                step("reading binary bytes");
                const auto emptyFile = [&] {
                    if (mode == LoadMode::Hex) {
                        loaded->hexAvailable = true;
                        loaded->hexMode = true; // allow switching back to Facts
                    }
                    loaded->kind = Message;
                    loaded->message = FilePreview::tr("空文件");
                    return true;
                };
                if (bytes == 0)
                    return emptyFile();
                const HexReadResult hex = readHexHead(native, kHexPreviewBytes);
                if (stale())
                    return false;
                if (!hex.ok()) {
                    qWarning("WinShun: hex preview failed for .%s (error %lu)", qUtf8Printable(suffix), hex.error);
                    diagnostics::record(u"preview-hex-read"_s,
                        {{u"ext"_s, suffix}, {u"error"_s, static_cast<qint64>(hex.error)}});
                    if (mode == LoadMode::Hex) {
                        loaded->hexAvailable = true;
                        loaded->hexMode = true; // allow switching back to Facts
                        loaded->kind = Message;
                        loaded->message = hexReadError(hex.error);
                        return true;
                    }
                    hexWhy = hexReadError(hex.error);
                    return false;
                }
                if (hex.bytes.isEmpty())
                    return emptyFile();
                loaded->kind = Hex;
                loaded->hexAvailable = true;
                loaded->hexMode = true;
                loaded->hexBytes = hex.bytes;
                loaded->hexTotalBytes = hex.totalBytes;
                const QString part = hex.truncated()
                    ? FilePreview::tr("前 %1").arg(sizeText(static_cast<std::uint64_t>(hex.bytes.size())))
                    : FilePreview::tr("十六进制");
                summary.insert(1, part);
                return true;
            };
            const auto readTable = [&] {
                if (loaded->delimited) {
                    step("reading its table");
                    const filetext::Head head = filetext::readHead(native, kTextBytes);
                    if (head.status != filetext::Status::Ok) {
                        loaded->tableWhy = FilePreview::tr("没能读出这个文件");
                        return false;
                    }
                    QStringList notes;
                    QString why;
                    if (!applyDelimitedHead(*loaded, head, suffix == u"tsv", false, stale, notes, why)) {
                        loaded->tableWhy = why;
                        return false;
                    }
                    if (!notes.isEmpty())
                        summary.prepend(notes.first()); // 仅显示部分单元格, before its type
                    return true;
                }
                step("reading spreadsheet cells (the document reader)");
                auto result = previewReader().extractTableFile(native, kDocumentBytes, stale);
                if (stale()) {
                    return false;
                }
                QStringList notes;
                QString why;
                if (!applyTableResult(*loaded, std::move(result), sqlite, false, notes, why)) {
                    if (sqlite)
                        builtInWhy = why; // its facts say why; no handler by default
                    if (mode == LoadMode::Table) {
                        loaded->tableMode = true; // the user can switch back from the error
                        loaded->message = why;
                    }
                    return false;
                }
                if (!notes.isEmpty())
                    summary.prepend(notes.first());
                return true;
            };
            // Its text face: a text kind's lines (a web page's source,
            // when its structure could not be read or was not asked for).
            const auto readText = [&] {
                step("reading its text");
                const filetext::Head head = filetext::readHead(native, kTextBytes);
                if (head.status == filetext::Status::Ok && head.text.isEmpty()) {
                    loaded->kind = Message;
                    loaded->message = QCoreApplication::translate("ws::FilePreview", "空文件");
                    return true;
                }
                if (head.status != filetext::Status::Ok)
                    return false;
                step("its lines and their colours");
                QString encoding;
                int count = 0;
                if (!applyTextHead(*loaded, head, language,
                        QUrl::fromLocalFile(QFileInfo(item.path).absolutePath() + u'/'), split, encoding, count))
                    return false;
                summary.insert(1, encoding);
                summary.insert(2, head.cut ? QCoreApplication::translate("ws::FilePreview", "前 %1 行").arg(count)
                                           : QCoreApplication::translate("ws::FilePreview", "%1 行").arg(count));
                return true;
            };
            // The hex dump asked for (#895): before every default face, and
            // done even when the read fails (its message, the way back on
            // the button). A spreadsheet's facts carry no hex button, so
            // this never competes with the table face below.
            if (mode == LoadMode::Hex && !isDir && !cloudOnly) {
                readHex();
                if (stale())
                    return;
                done = true;
            }
            if (!done && loaded->spreadsheet && mode != LoadMode::LeaveTable) {
                // Built-in table by default; the button switches to the
                // handler (or, for csv/tsv, to the text). A table that
                // cannot be read falls through to that other face unless
                // the user asked for the table explicitly.
                done = readTable();
                if (stale())
                    return;
                if (!done && mode == LoadMode::Table && !loaded->delimited)
                    done = true; // the error message, with the way back
                if (!done && mode == LoadMode::Table && loaded->delimited
                    && !loaded->tableWhy.isEmpty())
                    summary.prepend(FilePreview::tr("未能按表格预览：%1").arg(loaded->tableWhy));
                if (!done)
                    loaded->tableMode = false;
            }
            if (done) {
                // The table (or hex) face stands: the chain below must not
                // run over it (csv/tsv are text kinds too, and readText
                // would overwrite kind=Table).
            } else if (isDir) {
                step("counting what the folder holds");
                bool more = false;
                const auto [folders, files] = countFolder(item.path, &more, stale);
                const QString holds = folders + files == 0 ? QCoreApplication::translate("ws::FilePreview", "空文件夹")
                    : more ? QCoreApplication::translate("ws::FilePreview", "%1 项以上").arg(kFolderItemsCounted)
                    : folders == 0 ? QCoreApplication::translate("ws::FilePreview", "%n 个文件", nullptr, files)
                    : files == 0 ? QCoreApplication::translate("ws::FilePreview", "%n 个文件夹", nullptr, folders)
                                 : QCoreApplication::translate("ws::FilePreview", "%1 个文件夹，%2 个文件").arg(folders).arg(files);
                summary.insert(1, holds);
                fact(QCoreApplication::translate("ws::FilePreview", "包含"), holds);
                // Directory tree preview for non-empty, locally accessible folders (#843).
                if (!cloudOnly && folders + files > 0 && !stale()) {
                    step("listing the folder tree");
                    const bool remote = native.starts_with(L"\\\\")
                        || (native.size() >= 3 && native[1] == L':' && ::GetDriveTypeW(native.substr(0, 3).c_str()) == DRIVE_REMOTE);
                    archivetree::FolderScanOptions scanOptions;
                    if (remote) {
                        scanOptions.maxEntries = 500;
                        scanOptions.maxDepth = 2;
                        scanOptions.timeLimit = std::chrono::milliseconds(500);
                    }
                    const archivetree::FolderScan scanned = archivetree::listFolder(native, scanOptions, stale);
                    if (!scanned.members.empty() && !stale()) {
                        const auto tr = [](const char* text, int n = -1) {
                            return QCoreApplication::translate("ws::FilePreview", text, nullptr, n);
                        };
                        const archivetree::Tree tree = archivetree::build(scanned.members, kArchiveRows);
                        loaded->kind = Archive;
                        loaded->archive.reserve(static_cast<qsizetype>(tree.rows.size()));
                        for (const archivetree::Row& row : tree.rows) {
                            ArchiveRows::Row made;
                            made.name = QString::fromUtf8(row.name.data(), static_cast<qsizetype>(row.name.size()));
                            made.depth = static_cast<int>(row.depth);
                            made.folder = row.folder;
                            made.end = static_cast<int>(row.end);
                            if (row.more > 0) {
                                made.more = true;
                                made.name = tr("还有 %n 项没有显示", static_cast<int>(row.more));
                                loaded->archive.append(std::move(made));
                                continue;
                            }
                            if (!row.folder || row.size > 0)
                                made.size = sizeText(row.size);
                            if (row.folder)
                                made.items = tr("%n 项", static_cast<int>(row.items));
                            loaded->archive.append(std::move(made));
                        }
                        loaded->archiveOpen = static_cast<int>(archivetree::openDepth(tree, kArchiveOpenRows));
                        const int treeFiles = static_cast<int>(tree.files);
                        const int treeFolders = static_cast<int>(tree.folders);
                        QString treeHolds = treeFolders == 0 ? tr("%n 个文件", treeFiles)
                            : treeFiles == 0 ? tr("%n 个文件夹", treeFolders)
                                             : tr("%1，%2").arg(tr("%n 个文件夹", treeFolders)).arg(tr("%n 个文件", treeFiles));
                        if (tree.bytes > 0)
                            treeHolds += u"  ·  "_s + sizeText(tree.bytes);
                        loaded->archiveSummary = treeHolds;
                        QStringList notes;
                        if (scanned.cutByTime)
                            notes << tr("文件夹较大，一时读不完，下面只是已经读到的部分");
                        else if (scanned.cutByCount)
                            notes << tr("里面的文件太多，下面只是读到的部分");
                        if (scanned.cutByDepth)
                            notes << tr("子目录层级较深，下面只展开到前 %1 层").arg(scanOptions.maxDepth);
                        if (tree.hidden > 0)
                            notes << tr("还有 %n 项没有显示", static_cast<int>(tree.hidden));
                        loaded->archiveNote = notes.join(u"  ·  "_s);
                        done = true;
                    }
                }
            } else if (!cloudOnly && isVideo(suffix) && VideoView::available()) {
                // Played in the window (VideoView, from the path); here its
                // size for the window's, its length, and a first picture
                // (the shell's thumbnail) until the video's own is up.
                step("its size and length (the shell)");
                const VideoProps props = videoProps(native);
                loaded->kind = Video;
                loaded->imageSize = props.size;
                if (!props.size.isEmpty())
                    summary.insert(1, u"%1 × %2"_s.arg(props.size.width()).arg(props.size.height()));
                if (props.duration > 0)
                    summary.insert(1, durationText(props.duration));
                if (!stale()) {
                    step("its thumbnail (the shell)");
                    loaded->image = FileIconProvider::largeImage(item.path, kThumbnailPx);
                }
                done = true;
            } else if (!cloudOnly && isPicture(suffix)) {
                step("decoding the picture");
                QSize original;
                QImage image = decodePictureFile(QString::fromStdWString(native), kLargestPicture, &original);
                if (!image.isNull()) {
                    loaded->kind = Picture;
                    loaded->imageSize = image.size();
                    summary.insert(1, u"%1 × %2"_s.arg(original.width()).arg(original.height()));
                    loaded->image = std::move(image);
                    done = true;
                }
            } else if (!cloudOnly && isDrawn(suffix)) {
                // One that cannot be drawn (an old .ai without a PDF part, a
                // 32-bit .psd) goes on to whatever handler it has.
                step("drawing it (the document reader)");
                DocExtractor::Rendered drawn = previewReader().renderFile(native, static_cast<std::uint32_t>(kLargestPicture), stale);
                QStringList notes;
                QString why;
                if (applyRenderResult(*loaded, std::move(drawn), suffix, false, notes, why)) {
                    for (qsizetype i = 0; i < notes.size(); ++i)
                        summary.insert(1 + i, notes[i]);
                    done = true;
                }
            } else if (svgFile
                && (mode == LoadMode::SvgPicture || (mode != LoadMode::Source && item.words.isEmpty()))) {
                // Drawn in the document reader's process (QtSvg there,
                // after its outside references are stripped and verified
                // away), premultiplied so its transparent parts show the
                // checkerboard PreviewBody lays under an .svg. Words
                // searched for put its source first instead (the branch
                // is not taken then, and the text face below marks them),
                // as a tree file's rows give way to its text. One that
                // cannot be drawn falls to its source here, with why over
                // it and 图片预览 to try again -- never to a handler.
                step("drawing the svg (the document reader)");
                DocExtractor::SvgRendered drawn = previewReader().renderSvg(native, stale);
                if (stale())
                    return;
                if (drawn.status == extractproto::Status::Ok) {
                    // The picture keeps the bytes it came in (64 MB at the most: no second copy).
                    auto* pixels = new std::string(std::move(drawn.bgra));
                    QImage image(reinterpret_cast<const uchar*>(pixels->data()), static_cast<int>(drawn.header.width),
                        static_cast<int>(drawn.header.height), static_cast<qsizetype>(drawn.header.width) * 4,
                        QImage::Format_ARGB32_Premultiplied,
                        [](void* bytes) { delete static_cast<std::string*>(bytes); }, pixels);
                    loaded->kind = Picture;
                    loaded->imageSize = image.size();
                    summary.insert(1, svgSummary(drawn.header));
                    loaded->image = std::move(image);
                    done = true;
                } else {
                    done = readText();
                    if (done && bytes > 0)
                        summary.insert(1, FilePreview::tr("未能按图片预览：%1").arg(svgWhy(drawn)));
                    else if (!done)
                        builtInWhy = FilePreview::tr("未能按图片预览：%1").arg(svgWhy(drawn));
                }
            } else if (!cloudOnly && isArchive(suffix)) {
                // What is inside it (GitHub #739): listed in the document
                // reader's process, for the archive is anyone's. One that
                // cannot be listed goes on to its facts, with the reason.
                step("listing what is inside it (the document reader)");
                const DocExtractor::Listed listed = previewReader().listArchive(native, kArchiveTime, stale);
                if (!stale()) {
                    step("the tree of what is inside it");
                    ArchiveListFace face = buildArchiveLoaded(listed, false, isSingleFileKind(suffix));
                    if (face.okFace) {
                        loaded->kind = face.loaded.kind;
                        loaded->message = std::move(face.loaded.message);
                        loaded->archive = std::move(face.loaded.archive);
                        loaded->archiveOpen = face.loaded.archiveOpen;
                        loaded->archiveSummary = std::move(face.loaded.archiveSummary);
                        loaded->archiveNote = std::move(face.loaded.archiveNote);
                        loaded->archiveMembers = std::move(face.loaded.archiveMembers);
                        loaded->archiveDepth = 1;
                        if (!item.archiveMember.isEmpty() && loaded->kind == Archive) {
                            // Explorer's entry names a member and nothing
                            // else: it is opened only when the list
                            // proves it is the one member of that name.
                            // A cut list, a name twice over, a member the
                            // tree's cap left out of the member table --
                            // none of them is guessed at; the list shows
                            // with why, and the member is chosen there.
                            // Written after the copy above, which would
                            // otherwise overwrite the note and drop the
                            // member to open.
                            const auto guard = [&loaded](const char* why) {
                                const QString note = QCoreApplication::translate("ws::FilePreview", why);
                                loaded->archiveNote = loaded->archiveNote.isEmpty()
                                    ? note
                                    : note + u"  \u00b7  "_s + loaded->archiveNote;
                            };
                            if (listed.list.cut != archiveproto::Cut::None) {
                                guard("无法唯一确定压缩包内的文件，请在清单中选择");
                            } else {
                                int matches = 0;
                                std::size_t at = 0;
                                for (std::size_t i = 0; i < listed.list.members.size(); ++i) {
                                    const archiveproto::Member& member = listed.list.members[i];
                                    if (!member.folder
                                        && QString::fromUtf8(member.path.data(),
                                               static_cast<qsizetype>(member.path.size()))
                                            == item.archiveMember) {
                                        ++matches;
                                        at = i;
                                    }
                                }
                                if (matches == 0) {
                                    guard("没能在清单里找到这个文件，请在清单中选择");
                                } else if (matches > 1) {
                                    guard("无法唯一确定压缩包内的文件，请在清单中选择");
                                } else {
                                    int place = -1;
                                    for (int i = 0; i < loaded->archiveMembers.size(); ++i) {
                                        if (loaded->archiveMembers[i].index == at) {
                                            place = i;
                                            break;
                                        }
                                    }
                                    if (place < 0)
                                        guard("无法唯一确定压缩包内的文件，请在清单中选择");
                                    else
                                        loaded->archiveOpenMember = place;
                                }
                            }
                        }
                        done = true;
                    } else {
                        archiveWhy = std::move(face.why);
                    }
                }
            } else if (font && mode != LoadMode::Handler) {
                // Its specimen, drawn in the document reader's process: the
                // font itself is never loaded here. One that cannot be drawn
                // (WOFF2, too large, damaged) goes to its facts, with the
                // reason and the button to its handler.
                step("drawing its specimen (the document reader)");
                DocExtractor::FontResult read = previewReader().fontFile(
                    native, kFontBytes, static_cast<std::uint32_t>(wantedFontFace), stale);
                if (stale())
                    return;
                QStringList notes;
                QString why;
                if (applyFontResult(*loaded, std::move(read), suffix, false, notes, why)) {
                    for (qsizetype i = 0; i < notes.size(); ++i)
                        summary.insert(1 + i, notes[i]);
                    done = true;
                } else {
                    builtInWhy = why;
                }
            } else if (audio && mode != LoadMode::Handler) {
                // Played in the window (VideoView, audioOnly, from the path);
                // here its length, and a thumbnail (its cover, as the shell
                // has it) over the controls. One that would not play comes
                // back through audioFailed and lands on its facts below.
                if (audioFailed) {
                    builtInWhy = QCoreApplication::translate("ws::FilePreview",
                        "播放不了这个音频：这台电脑没有它的解码器，或者文件已损坏");
                } else if (!VideoView::available()) {
                    builtInWhy = QCoreApplication::translate("ws::FilePreview",
                        "这台电脑没有媒体播放组件，播放不了这个音频");
                } else {
                    step("its length (the shell)");
                    const VideoProps props = videoProps(native);
                    loaded->kind = Audio;
                    if (props.duration > 0)
                        summary.insert(1, durationText(props.duration));
                    summary.insert(1, QCoreApplication::translate("ws::FilePreview", "内置预览 · 音频播放"));
                    if (!stale()) {
                        step("its thumbnail (the shell)");
                        loaded->image = FileIconProvider::largeImage(item.path, kThumbnailPx);
                    }
                    done = true;
                }
            } else if (mail && mode != LoadMode::Handler) {
                // Its headers, body and attachment list, parsed in the
                // document reader's process (MIME is anyone's). One that
                // cannot be read goes to its facts, with the reason.
                step("reading its headers and body (the document reader)");
                DocExtractor::MailResult read = previewReader().mailFile(native, kDocumentBytes, stale);
                if (stale())
                    return;
                QStringList notes;
                QString why;
                step("its lines and their colours");
                if (applyMailResult(*loaded, std::move(read), false, split, notes, why)) {
                    for (qsizetype i = 0; i < notes.size(); ++i)
                        summary.insert(1 + i, notes[i]);
                    done = true;
                } else {
                    builtInWhy = why;
                }
            } else if (!cloudOnly && mode != LoadMode::Handler && mode != LoadMode::Source
                && (suffix == u"epub" || suffix == u"docx" || suffix == u"docm" || suffix == u"dotx"
                    || suffix == u"dotm" || suffix == u"wps" || suffix == u"wpt" || suffix == u"doc"
                    || suffix == u"dot" || suffix == u"rtf" || suffix == u"msg" || isPresentationSuffix(suffix)
                    || webPage || savedPage || openDocument || ebook || helpBook)) {
                // Its structure (an e-book's chapters, a Word or
                // OpenDocument document's headings, lists, tables and
                // saved page breaks, a presentation's slides as cards, an
                // Outlook mail's body, a web page's headings and words,
                // a Mobipocket e-book's chapters, a help file's pages;
                // the older binary Office forms and RTF too), read in
                // the document
                // reader's process and shown on the Markdown face. One
                // that cannot be read so (too large, encrypted, damaged)
                // falls through to its text below, as before; a mail, a
                // saved page, an OpenDocument document, an e-book or a
                // help file that cannot be read falls to its facts, with
                // why (a container's bytes are never its text); a web
                // page falls to its source, the way back to its
                // structure still there.
                step("reading its structure (the document reader)");
                DocExtractor::StructResult read = previewReader().structFile(native, kDocumentBytes, stale);
                if (stale())
                    return;
                {
                    QStringList notes;
                    step("its lines and their colours");
                    // The why is read after the attempt, which takes the
                    // document: what it is read from is kept aside.
                    DocExtractor::StructResult failure;
                    failure.status = read.status;
                    failure.retry = read.retry;
                    failure.large = read.large;
                    if (applyStructResult(*loaded, std::move(read), suffix, flags, imageScheme, generation, false,
                            split, notes)) {
                        for (qsizetype i = 0; i < notes.size(); ++i)
                            summary.insert(1 + i, notes[i]);
                        done = true;
                    } else if (webPage) {
                        // Its source, as before structure -- with why the
                        // structure is not what shows, so the button back
                        // to it does not look dead when it fails the same way.
                        const QString why = structFailureWhy(failure, suffix, flags, false);
                        done = readText();
                        if (done && bytes > 0)
                            summary.insert(1,
                                QCoreApplication::translate("ws::FilePreview", "未能按结构预览：%1").arg(why));
                        else if (!done)
                            builtInWhy = QCoreApplication::translate("ws::FilePreview", "未能按结构预览：%1").arg(why);
                    } else {
                        builtInWhy = structFailureWhy(failure, suffix, flags, false);
                    }
                }
            } else if (rowsKind && mode != LoadMode::Source && (mode == LoadMode::Rows || item.words.isEmpty())) {
                // Its rows (a tree, a subtitle's timeline), parsed in the
                // document reader's process: the untrusted text is never
                // parsed here. One that cannot be read so (damaged, past
                // a cap, a JSON file longer than the head read, a YAML
                // shape the light reader declines, no timed entry) falls
                // to its text, the way back still there. Words searched
                // for are marked in the text instead (the default face
                // then), as a Markdown file's are.
                step("reading its rows (the document reader)");
                const DocExtractor::RowsResult read = previewReader().rowsFile(native, *rowsKind, stale);
                if (stale())
                    return;
                QString rowsNote; // why the text face, when that is what shows
                QStringList notes;
                if (applyRowsResult(*loaded, read, *rowsKind, bytes, notes, rowsNote)) {
                    for (qsizetype i = 0; i < notes.size(); ++i)
                        summary.insert(1 + i, notes[i]);
                    done = true;
                }
                if (!done) {
                    done = readText();
                    if (done && !rowsNote.isEmpty())
                        summary.insert(1, rowsNote);
                }
            } else if (!cloudOnly && mode != LoadMode::LeaveHex && mode != LoadMode::Handler
                && isHexBinarySuffix(suffix) && !textTypes.contains(suffix)) {
                // A raw binary kind (#895): its dump by default, unless the
                // user named the kind a text kind. One that cannot be read
                // goes on to its handler or facts, with why (hexWhy).
                done = readHex();
            } else if (!cloudOnly && !isPdf && !ebookPdf && !savedPage && !ebook && !helpBook
                && mode != LoadMode::LeaveHex
                // A spreadsheet export can be HTML. Let the document reader try
                // its cells and then its text, before treating markup as plain text.
                && !(loaded->spreadsheet && !loaded->delimited && mode != LoadMode::LeaveTable)
                && !loaded->switchable
                && (isText(suffix, textTypes) || suffix.isEmpty() || noHandler || !PreviewHost::handlerFor(item.path))) {
                // A text kind; or no extension, or nothing else would show
                // it: text if it reads as text. (A saved page's MIME source
                // is never this face: its facts say why instead.)
                done = readText();
            }
            // Downloaded from the internet (the mark of the web): Explorer's
            // preview pane does not hand such a file to its handler (a
            // document can make it fetch from a server, and so give away the
            // user's sign-in, KB5070960); nor does Win顺.
            if ((loaded->html && !loaded->structDocument) || (loaded->svg && loaded->kind != Picture))
                loaded->sourceMode = true; // its source face (or its facts, the way back there)
            step("where it came from, and its preview handler");
            const bool fromInternet = !done && !isDir && !cloudOnly && (loaded->fromInternet || fromTheInternet(native));
            const bool pdfAsText = isPdf && pdf.asText;
            if (!done && !isDir && !cloudOnly && !isPdf && !ebookPdf && !noHandler && !fromInternet && !webPage && !savedPage
                && mode != LoadMode::LeaveHex // back to its info card, not its handler (#895)
                && !svgFile // nor an .svg, whose picture and source are both built in
                && !(ebook && mode != LoadMode::Handler) // its structure, or its facts: a handler only when asked
                && !(helpBook && mode != LoadMode::Handler) // a help file likewise
                && !(loaded->spreadsheet && mode != LoadMode::LeaveTable)
                && !(loaded->switchable && mode != LoadMode::Handler)) {
                if (const std::optional<QUuid> handler = PreviewHost::handlerFor(item.path)) {
                    loaded->kind = Handler;
                    loaded->handlerMode = loaded->switchable;
                    loaded->handler = *handler;
                    // Under the handler's window until that has drawn (Word
                    // and Edge take their time): the thumbnail Windows has
                    // of it already, else its icon. Never one made now.
                    step("its thumbnail, if Windows has one (the shell)");
                    loaded->image = FileIconProvider::largeImage(item.path, kThumbnailPx, true);
                    done = true;
                }
            }
            // PDFs are always drawn page by page in Win顺's own restricted,
            // offline document reader (GitHub #813) so every PDF gets instant
            // opening, sidebar thumbnails, a scrollbar, keyword highlights and
            // text-mode switching regardless of installed COM handlers.
            if (!done && (isPdf || ebookPdf) && !cloudOnly && !pdfAsText) {
                step("its pages (the document reader)");
                const PagesAttempt attempt = openPages(*loaded, native, item.words, pdf.at, pdf.width, pdf.dpr,
                    pdf.widthIsWindow, pdf.showThumbs, ebookPdf, nullptr, stale);
                done = attempt.next == PagesAttempt::Next::Done;
                if (done) {
                    summary.insert(1, QCoreApplication::translate("ws::FilePreview", "%n 页", nullptr,
                        static_cast<int>(loaded->pdf.reader->sizes().size())));
                } else {
                    // Facts or TextFallback alike here: its text is tried
                    // below (a book has none to try), and pdfWhy is said
                    // over it or among its facts. Stale says nothing.
                    pdfWhy = attempt.why;
                }
            }
            // Not drawn by a handler, though it has one or is a document that
            // should: why, said under it. A switchable file's built-in face
            // is already up then (its text, specimen, body or facts): the
            // failure is still said, and the button retries the handler.
            // Not on the hex faces (#895) or an .svg's: the dump, the
            // info card or the svg's own face was asked for, and a
            // FromInternet/HandlerFailed plain there would take the hex
            // button (and the way back) away.
            if ((!done || (loaded->switchable && mode != LoadMode::Handler)) && !isDir && !cloudOnly && !isPdf && !ebookPdf
                && !webPage && !savedPage && !svgFile
                && mode != LoadMode::Hex && mode != LoadMode::LeaveHex) {
                if (noHandler || PreviewHost::gaveUpOn(item.path)) {
                    const bool skippedEarlier = !noHandler;
                    PreviewHost::Failure why;
                    QUuid clsid;
                    if (failed) {
                        why.step = static_cast<PreviewHost::Failure::Step>(failed->step);
                        why.error = failed->error;
                        why.detail = failed->detail;
                        why.viaHelper = failed->viaHelper;
                        clsid = failed->handler;
                    } else {
                        why.step = PreviewHost::Failure::NoAnswer;
                    }
                    const PreviewHost::HandlerInfo info = PreviewHost::inspect(item.path, clsid, true);
                    // The host has already tried registered alternatives. Leaving the grid
                    // explicitly must reveal the repair instructions and Retry, not reopen it.
                    std::optional<bool> tableFallback;
                    if (loaded->spreadsheet && mode != LoadMode::LeaveTable && !fromInternet && bytes <= kDocumentBytes
                        && PreviewHost::missingRegistration(why) && info.isWps() && !stale()) {
                        done = readTable();
                        if (stale())
                            return;
                        tableFallback = done;
                        if (done) {
                            if (!loaded->workbook->truncated)
                                summary.prepend(FilePreview::tr("内置表格"));
                        }
                    }
                    if (!done || loaded->switchable) {
                        loaded->plain = HandlerFailed;
                        loaded->plainNote = PreviewHost::failureMessage(why, info, skippedEarlier);
                    }
                    if (failed && !failed->recorded)
                        recordPreviewFailure(why, info, integrity::processElevated(), tableFallback);
                } else if (const bool has = !done && PreviewHost::handlerFor(item.path).has_value(); has && fromInternet
                    && !loaded->switchable) {
                    loaded->plain = FromInternet;
                } else if (!has && isDocumentPath(native) && !loaded->document && !done) {
                    loaded->plain = NoHandler; // (an e-book or RTF has no Office handler to wish for: its text is shown)
                    loaded->plainNote = PreviewHost::noHandlerMessage(PreviewHost::inspect(item.path, {}, false));
                }
            }
            // A document nothing here shows (no Office, only WPS; its handler
            // failed; or it came from the internet): its text, read in the
            // document reader's locked-down process.
            if (!done && !isDir && !cloudOnly && !stale() && isDocumentPath(native)) {
                step("reading its text (the document reader)");
                const DocExtractor::Result read = previewReader().extractFile(native, kDocumentBytes, stale);
                QStringList notes;
                QString why;
                step("its lines and their colours");
                if (applyDocTextResult(*loaded, read, loaded->document, isPresentationSuffix(suffix), false, split,
                        stale, notes, why)) {
                    for (qsizetype i = 0; i < notes.size(); ++i)
                        summary.insert(1 + i, notes[i]);
                    // Where its pages were being looked at; one with no text has no heading.
                    for (int page = pdfAsText ? pdf.at + 1 : 0; page > 1 && loaded->startRow < 0; --page)
                        loaded->startRow = static_cast<int>(loaded->lines.indexOf(pageHeading(page)));
                    done = true;
                }
                loaded->pagesAsText = pdfAsText;
                if (done && !pdfWhy.isEmpty()) { // its text only, for its pages could not be drawn: said under it
                    loaded->plain = HandlerFailed;
                    loaded->plainNote = pdfWhy;
                }
                if (!done && pdfAsText) {
                    loaded->kind = Message;
                    loaded->message = read.large
                        ? QCoreApplication::translate("ws::FilePreview", "这份 PDF 太大（超过 64 MB），没有读取里面的文字")
                        : read.status == extractproto::Status::NoText || read.status == extractproto::Status::Ok
                        ? QCoreApplication::translate("ws::FilePreview", "这份 PDF 里没有可以复制的文字，多半是扫描的图片")
                        : QCoreApplication::translate("ws::FilePreview", "没能读出这份 PDF 里的文字");
                    done = true;
                } else if (!done && !pdfAsText) {
                    docWhy = why;
                }
            }
            if (!done) {
                loaded->kind = Facts;
                if (outlook && builtInWhy.isEmpty())
                    builtInWhy = loaded->hasHandler
                        ? QCoreApplication::translate("ws::FilePreview", "没能读出这封邮件的正文，可点「原样预览」查看")
                        : QCoreApplication::translate("ws::FilePreview", "没能读出这封邮件的正文，请用 Outlook 打开查看");
                // The hex toggle (#895) on an info card with nothing else
                // to say why: not where a built-in face failed (builtInWhy,
                // the outlook fill just above included) or a spreadsheet's
                // card, which already carries its two switches.
                if (!isDir && !cloudOnly && bytes > 0 && loaded->plain == Formatted
                    && archiveWhy.isEmpty() && pdfWhy.isEmpty() && docWhy.isEmpty()
                    && builtInWhy.isEmpty() && !loaded->spreadsheet)
                    loaded->hexAvailable = true;
                fact(QCoreApplication::translate("ws::FilePreview", "类型"), type);
                fact(QCoreApplication::translate("ws::FilePreview", "里面的文件"), archiveWhy);
                fact(QCoreApplication::translate("ws::FilePreview", "预览"),
                    !pdfWhy.isEmpty() ? pdfWhy : !builtInWhy.isEmpty() ? builtInWhy : !docWhy.isEmpty() ? docWhy : hexWhy);
                if (!isDir)
                    fact(QCoreApplication::translate("ws::FilePreview", "大小"), sizeText(static_cast<std::uint64_t>(bytes)) + (bytes >= 1024 ? u" (%1 B)"_s.arg(QLocale().toString(bytes)) : QString()));
                fact(QCoreApplication::translate("ws::FilePreview", "修改时间"), modified);
                fact(QCoreApplication::translate("ws::FilePreview", "创建时间"), timeText(data.ftCreationTime));
                fact(QCoreApplication::translate("ws::FilePreview", "位置"), QFileInfo(item.path).absolutePath().replace(u'/', u'\\'));
                if (cloudOnly)
                    fact(QCoreApplication::translate("ws::FilePreview", "状态"), QCoreApplication::translate("ws::FilePreview", "仅在云端，未下载到这台电脑"));
                else if (loaded->plain == Formatted && !stale()) {
                    step("its thumbnail (the shell)");
                    loaded->image = FileIconProvider::largeImage(item.path, kThumbnailPx);
                }
            }
            summary.removeAll(QString());
            loaded->summary = summary.join(u"  ·  "_s);
        }
        deliver();
    });
}

void FilePreview::apply(quint64 generation, std::shared_ptr<Loaded> loaded)
{
    if (generation != m_generation.load() || !m_open) {
        if (loaded->pdf.reader) // its process ends on that thread: this one is not to wait for it
            m_lane->worker.post([gone = std::shared_ptr(std::move(loaded->pdf.reader))]() mutable { gone.reset(); });
        return;
    }
    // The face and the switch must agree (a device showed text under a
    // "文本预览" button): correct a contradictory result rather than
    // show it, and say so in the log with the values as produced.
    if (const int guard = contenttable::tableModeGuard(loaded->kind == Table,
            loaded->kind == Message, loaded->tableMode, !loaded->message.isEmpty(),
            loaded->workbook != nullptr)) {
        qWarning("WinShun: preview table guard %d kind %d tableMode %d workbook %d suffix %s",
            guard, int(loaded->kind), int(loaded->tableMode),
            int(loaded->workbook != nullptr), qPrintable(QFileInfo(m_item.path).suffix().toLower()));
        if (guard == 1) {
            loaded->tableMode = false;
        } else {
            loaded->kind = Message;
            loaded->message = loaded->archiveMember >= 0 ? tr("表格没能读出来，解压后可以打开查看")
                                                          : tr("表格没能读出来，请直接打开查看");
            loaded->tableMode = true; // the button still switches back
        }
    }
    // Kept before the fields below are moved out: the side the Hex
    // toggle comes back to (GitHub #901). Only the two sides that can
    // toggle -- a failed hex read's Message card is read again instead.
    // A member's sides are never kept: they carry no source or stamp of
    // their own, and would stand in for the archive file's.
    if (loaded->archiveMember < 0 && loaded->hexAvailable
        && (loaded->kind == Hex || loaded->kind == Facts)) {
        auto& side = loaded->kind == Hex ? m_hexView : m_hexFacts;
        side = std::make_shared<HexSide>(*loaded);
    }
    m_slowTimer.stop();
    setWaiting(false);
    m_reading = false;
    m_shown = m_item;
    m_kind = loaded->kind;
    m_spreadsheet = loaded->spreadsheet;
    m_delimited = loaded->delimited;
    m_hasHandler = loaded->hasHandler;
    m_fromInternet = loaded->fromInternet;
    m_tableMode = loaded->tableMode;
    m_switchable = loaded->switchable;
    m_handlerMode = loaded->handlerMode;
    m_html = loaded->html;
    m_svg = loaded->svg;
    m_sourceMode = loaded->sourceMode;
    m_ebookPdf = loaded->ebookPdf;
    m_rowsFile = loaded->rowsFile;
    m_rowsMode = loaded->rowsMode;
    m_subtitle = loaded->subtitle;
    m_fontFaces = loaded->fontFaces;
    m_fontFaceIndex = loaded->fontFaceIndex;
    if (loaded->kind == Rows)
        m_previewRows.reset(std::move(loaded->previewRows), loaded->previewOpenDepth);
    else
        m_previewRows.clear();
    m_hexAvailable = loaded->hexAvailable;
    m_hexMode = loaded->hexMode;
    if (loaded->kind == Hex)
        m_hex.reset(std::move(loaded->hexBytes), loaded->hexTotalBytes);
    else
        m_hex.clear();
    m_plain = loaded->plain;
    m_plainNote = loaded->plainNote;
    m_summary = loaded->summary;
    m_facts = loaded->facts;
    m_message = loaded->message;
    m_imageSize = loaded->imageSize;
    m_lineNumbers = loaded->numbers;
    m_spans = loaded->spans;
    m_marks = loaded->marks;
    m_roles = loaded->roles;
    m_codeSymbols = loaded->codeSymbols;
    m_firstMarkRow = loaded->firstMark;
    m_markdownDoc = std::move(loaded->markdownDoc);
    m_markdownBase = loaded->markdownBase;
    m_structDocument = loaded->structDocument;
    ++m_revision;
    setSelection(0, 0, 0, 0);
    // New content: the click that was in the old text is spent. The
    // pointer is not cleared: resting in the face still, it is in the new
    // text too, and no hover word comes for a pointer that never moved.
    m_textInteracted = false;
    if (loaded->workbook) {
        m_workbook = std::move(loaded->workbook);
        m_table = std::make_unique<ContentTableModel>();
        connect(m_table.get(), &ContentTableModel::selectionChanged, this, [this] {
            const int row = m_table->selectedRow();
            const int col = m_table->selectedCol();
            setPickedText(row >= 0 && col < 0 ? m_table->formatTsv(false, row) : m_table->cellTextAt(row, col));
        });
        showSheet(0);
    }
    m_lineCount = loaded->lineCount;
    m_textRows = loaded->rows;
    m_lines.setStringList(loaded->lines);
    // The archive frames this face belongs to, in the order that tells
    // them apart: an inner archive's list pushed over the outer one, a
    // member's face in its frame, a new outer list, a folder's tree, and
    // everything else (no archive in it: the frames go). The generation
    // was checked above, so a push lands on the list it was read from.
    if (loaded->archivePush && m_archiveFrames.size() == 1 && !m_archiveFrames.first().folder
        && loaded->archiveMember >= 0 && loaded->archiveMember < m_archiveFrames.first().members.size()) {
        ArchiveFrame& outer = m_archiveFrames.first();
        outer.tree = m_archive.snapshot(); // as it was left, folders and all
        outer.member = loaded->archiveMember;
        ArchiveFrame inner;
        inner.members = std::move(loaded->archiveMembers);
        inner.headerSummary = loaded->summary;
        inner.summary = std::move(loaded->archiveSummary);
        inner.note = std::move(loaded->archiveNote);
        inner.parentPath = outer.members[loaded->archiveMember].path;
        inner.parentIndex = outer.members[loaded->archiveMember].index;
        m_archiveFrames.append(std::move(inner));
        m_archive.reset(std::move(loaded->archive), loaded->archiveOpen);
        ++m_archiveRevision;
        m_archiveLive = true; // the outer archive's path stands
        emit archiveRevisionChanged();
        emit archiveMemberChanged();
    } else if (loaded->archiveMember >= 0 && !loaded->archivePush && !m_archiveFrames.isEmpty()) {
        // A member's face: its list stays under it, scroll place and all,
        // for the return; no frame's tree or summary is touched.
        m_archiveFrames.last().member = loaded->archiveMember;
        m_archiveLive = true;
        emit archiveMemberChanged();
    } else if (loaded->archiveDepth == 1 && loaded->kind == Archive) {
        ArchiveFrame frame;
        frame.members = std::move(loaded->archiveMembers);
        frame.headerSummary = loaded->summary;
        frame.summary = std::move(loaded->archiveSummary);
        frame.note = std::move(loaded->archiveNote);
        m_archivePath = frame.members.isEmpty() ? QString() : m_item.path;
        m_archiveFrames = {std::move(frame)};
        m_archive.reset(std::move(loaded->archive), loaded->archiveOpen);
        ++m_archiveRevision;
        m_archiveLive = true;
        emit archiveRevisionChanged();
        emit archiveMemberChanged();
    } else if (loaded->archiveDepth == 0 && loaded->kind == Archive) {
        // A folder's tree: a frame that shows as a list does and opens
        // nothing (no members, no archive path).
        ArchiveFrame frame;
        frame.folder = true;
        frame.headerSummary = loaded->summary;
        frame.summary = std::move(loaded->archiveSummary);
        frame.note = std::move(loaded->archiveNote);
        m_archiveFrames = {std::move(frame)};
        m_archivePath.clear();
        m_archive.reset(std::move(loaded->archive), loaded->archiveOpen);
        ++m_archiveRevision;
        m_archiveLive = true;
        emit archiveRevisionChanged();
        emit archiveMemberChanged();
    } else {
        clearArchiveStack();
        emit archiveMemberChanged();
    }
    const QString id = QString::number(generation);
    m_imageUrl = loaded->image.isNull() ? QString() : u"image://%1/%2"_s.arg(m_imageScheme, id);
    const QSize firstPage = loaded->image.size();
    m_images->set(id, std::move(loaded->image));
    m_images->setStruct(id + u"-s"_s, std::move(loaded->structImages));
    closePages();
    m_pagesAsText = loaded->pagesAsText;
    m_startRow = loaded->startRow;
    if (m_kind == Pages) {
        PdfPageModel::Document pages;
        pages.sizes = loaded->pdf.reader->sizes();
        pages.serial = m_pageRenderer->open(std::move(loaded->pdf));
        pages.scheme = m_imageScheme + u"-pages"_s;
        pages.page = loaded->page;
        pages.down = loaded->down;
        pages.firstSource = m_imageUrl;
        pages.firstSize = firstPage;
        m_pages.open(std::move(pages));
    }
    // Told first: sizing the window draws it at once, and that frame is to
    // be this file's at this file's size (the picture before it, which may
    // have stayed until now, is no longer the provider's to give).
    emit contentChanged();
    emit selectableChanged();
    m_images->dropBefore();
    QSize wanted;
    if (m_kind == Picture || m_kind == Video)
        wanted = m_imageSize;
    if (!std::exchange(m_keepPlace, false) || m_embedded || !m_window || !m_window->isVisible())
        showWindow(wanted);
    if (m_kind == Handler)
        startHandlerOnceStayed(generation, loaded->handler);
    // Explorer's entry: the list has landed and its frame stands, so the
    // member it named opens in the list's place, as a click on its row
    // would -- a locked or over-long member on its facts, which say why.
    // The window already stands at the list's size; the member keeps it.
    if (loaded->archiveOpenMember >= 0)
        loadMember(loaded->archiveOpenMember);
}

void FilePreview::showReading()
{
    clearTable();
    m_hexAvailable = false;
    m_hexMode = false;
    m_hex.clear();
    setSelection(0, 0, 0, 0);
    m_textInteracted = false; // the old face is gone; the pointer's word stands
    m_shown = m_item;
    m_kind = Loading;
    closePages();
    m_markdownDoc = {};
    m_structDocument = false;
    m_images->clearStruct();
    m_plain = Formatted;
    m_plainNote.clear();
    m_message.clear();
    m_summary.clear();
    m_facts.clear();
    emit contentChanged();
    emit selectableChanged();
}

// ---- the window --------------------------------------------------------------------

void FilePreview::showWindow(QSize wanted)
{
    if (m_embedded)
        return; // in its host's page, which is already there
    if (!m_window) {
        if (!m_makeWindow)
            return;
        m_window = m_makeWindow();
        if (!m_window)
            return;
        // Moved without changing size: the handler's popup goes along too
        // (a new size reaches it from PreviewWindow.qml).
        connect(m_window, &QWindow::xChanged, this, &FilePreview::placeHandler);
        connect(m_window, &QWindow::yChanged, this, &FilePreview::placeHandler);
    }
    const QRect place = m_standalone ? placeCentred(wanted) : placeBeside(wanted);
    if (place.isValid() && m_window->geometry() != place)
        m_window->setGeometry(place);
    if (m_standalone)
        m_placed = m_window->geometry();
    if (!m_window->isVisible()) {
        // Not activated: the launcher keeps the focus (and so stays open).
        m_window->setProperty("_q_showWithoutActivating", true);
        m_window->show();
        m_window->setProperty("_q_showWithoutActivating", QVariant());
    }
    restack();
}

// Beside the launcher: just under it. Over its far side (no room beside it):
// in front of it. Among the windows the launcher is among: over every other
// one, or, pinned and not kept so (or standing back for what it opened,
// PinnedStacking), covered with it by the window in front.
void FilePreview::restack()
{
    if (m_embedded || !m_window || !m_window->isVisible())
        return;
    win::stackBy(m_window, m_launcher, m_overLauncher);
    placeHandler(); // the handler's popup just above it again
}

// The window's place on the launcher's screen, all in logical pixels: beside
// the launcher where there is the most room for `wanted` (right, left or
// below; the work area, not the taskbar), as large as fits there; with no
// room beside it, in front of its far side (placePreview).
QRect FilePreview::placeBeside(QSize wanted)
{
    QScreen* screen = m_launcher ? m_launcher->screen() : QGuiApplication::primaryScreen();
    if (!screen)
        return {};
    const QRect area = screen->availableGeometry();
    const QRect launcher = m_launcher && m_launcher->isVisible() ? m_launcher->geometry() : QRect();
    if (m_enlarged) { // one size for every file: nothing jumps as the arrows go through them
        const QRect rect = enlargedPreview(area, launcher);
        m_overLauncher = rect.intersects(launcher);
        return rect;
    }
    using previewplacement::kGap;
    constexpr int kHeader = 64; // the header row and a margin, about
    constexpr int kPad = 32;
    const int tallest = area.height() - 2 * kGap;
    // Keep the chosen side through small launcher moves and content-size
    // changes. placePreview decides when there is no longer enough room;
    // a different monitor/work area starts a fresh placement (#186).
    if (m_sideArea != area) {
        m_side = PreviewSide::None;
        m_sideArea = area;
    }
    const auto placed = [&](const PreviewPlacement& place) {
        m_side = place.side;
        m_overLauncher = place.rect.intersects(launcher);
        return place.rect;
    };
    // The size its user dragged it to: that one, whatever the file is.
    if (!m_userSize.isEmpty()) {
        const QSize chosen = m_userSize;
        return placed(placePreview(area, launcher, m_side, chosen, [chosen](QSize room) { return chosenPreview(chosen, room); }));
    }
    // What it would like to be.
    QSize want;
    switch (m_pagesAsText ? Handler : m_kind) { // a PDF's text: as large as its pages
    case Picture:
        want = QSize(std::max(360, wanted.width() > 0 ? qCeil(wanted.width() / screen->devicePixelRatio()) + kPad : 720),
            std::max(280, wanted.height() > 0 ? qCeil(wanted.height() / screen->devicePixelRatio()) + kPad + kHeader : 540));
        break;
    case Text:
    case Rows: {
        // As tall as the text, about (a line of the code font, by 界面大小).
        const int step = uisize::fontStep(uisize::parse(SystemTheme::uiSize()));
        const int line = step == 0 ? 18 : step == 2 ? 22 : 20;
        want = QSize(820, std::clamp(kHeader + kPad + m_textRows * line, 280, tallest * 85 / 100));
        break;
    }
    case Hex: {
        const int step = uisize::fontStep(uisize::parse(SystemTheme::uiSize()));
        const int line = step == 0 ? 18 : step == 2 ? 22 : 20;
        const int hexWidth = step == 0 ? 600 : step == 2 ? 760 : 680;
        constexpr int kHexHead = 32;
        const int rows = std::max(1, (m_hex.byteCount() + 15) / 16);
        want = QSize(hexWidth, std::clamp(kHeader + kPad + kHexHead + rows * line, 280, tallest * 85 / 100));
        break;
    }
    case Archive: {
        // As tall as its rows at first (the ones the folders left open), and what is said above them.
        const int step = uisize::fontStep(uisize::parse(SystemTheme::uiSize()));
        const int row = step == 0 ? 26 : step == 2 ? 30 : 28;
        // With members to open, tall enough for one of them: clicking a row
        // does not make the window jump.
        const bool archiveSized = !m_archiveFrames.isEmpty()
            && (!m_archiveFrames.last().members.isEmpty() || m_archiveFrames.size() == 2);
        const int least = std::min(archiveSized ? 560 : 320, tallest * 85 / 100);
        want = QSize(760, std::clamp(kHeader + kPad + kArchiveHead + m_archive.rowCount() * row, least, tallest * 85 / 100));
        break;
    }
    case Video:
        // Its own size, but no larger than this (a 4K one is not a wall of a
        // window); its proportions (fit) as a picture's. Not known: 16:9.
        if (wanted.isEmpty())
            wanted = QSize(16, 9) * 60 * screen->devicePixelRatio();
        wanted = wanted.scaled(wanted.boundedTo(QSize(960, 600) * screen->devicePixelRatio()), Qt::KeepAspectRatio);
        want = QSize(std::max(360, qCeil(wanted.width() / screen->devicePixelRatio()) + kPad),
            std::max(280, qCeil(wanted.height() / screen->devicePixelRatio()) + kPad + kHeader));
        break;
    case Table:
    case Handler: want = QSize(900, tallest * 90 / 100); break;
    case Pages: { // as tall as they are, up to that: a single slide leaves no bare half of a window under it
        const int pageWidth = s_pdfThumbnails && m_pages.pageCount() > 1 && kPagesWidth >= kPdfThumbsMinWidth
            ? kPagesWidth - kPdfThumbsRailWidth
            : kPagesWidth;
        want = QSize(kPagesWidth,
            std::max(320, kHeader + qCeil(m_pages.heightFor(pageWidth, screen->devicePixelRatio(), tallest * 90 / 100 - kHeader))));
        break;
    }
    case Loading:
        if (m_window && m_window->isVisible())
            return m_window->geometry(); // stays as it is until it is known what comes
        want = QSize(560, 460);
        break;
    default: want = QSize(560, 460); break;
    }
    want = want.boundedTo(QSize(area.width() - 2 * kGap, tallest));
    // `want` within `room`; a picture keeps its proportions (narrowed, it
    // is not as tall either: no bands of nothing above and below it).
    const auto fit = [&](QSize room) {
        const QSize bounded = want.boundedTo(room).expandedTo(QSize(std::min(360, room.width()), std::min(280, room.height())));
        if ((m_kind != Picture && m_kind != Video) || wanted.isEmpty())
            return bounded;
        const QSizeF picture = QSizeF(wanted) / screen->devicePixelRatio();
        const qreal scale = std::min({1.0, (bounded.width() - kPad) / picture.width(), (bounded.height() - kPad - kHeader) / picture.height()});
        return QSize(std::max(360, qCeil(picture.width() * scale) + kPad), std::max(280, qCeil(picture.height() * scale) + kPad + kHeader))
            .boundedTo(bounded);
    };

    const QSize document = QSize(820, tallest * 85 / 100).boundedTo(QSize(area.width() - 2 * kGap, tallest));
    return placed(placePreview(area, launcher, m_side, document, fit));
}

void FilePreview::setStandalone(QScreen* screen)
{
    m_standalone = true;
    m_builtInOnly = true;
    if (m_screen != screen) { // another monitor: its middle, not where it was dragged on the last
        m_draggedTo.reset();
        m_placed = {};
    }
    m_screen = screen;
}

// 空格预览's window: in the middle of the screen the folder is on (where its
// user dragged it, once they have), as large as the file is worth looking at.
QRect FilePreview::placeCentred(QSize wanted)
{
    QScreen* screen = m_screen ? m_screen.data() : QGuiApplication::primaryScreen();
    if (!screen)
        return {};
    const QRect area = screen->availableGeometry();
    if (m_window && m_window->isVisible() && m_placed.isValid() && m_window->geometry() != m_placed)
        m_draggedTo = m_window->geometry().center();
    if (m_enlarged)
        return enlargedPreview(area, {});
    using previewplacement::kGap;
    const int chrome = 64 + m_footerHeight; // the header row, and what is under the content
    constexpr int kPad = 32;
    const QSize most(area.width() * 80 / 100, area.height() - 2 * kGap - area.height() / 20);
    if (!m_userSize.isEmpty())
        return centredPreview(area, chosenPreview(m_userSize, area.size()), m_draggedTo);
    const qreal dpr = screen->devicePixelRatio();
    QSize want(640, 480); // a folder, a file's facts, a reason there is nothing
    switch (m_pagesAsText ? Handler : m_kind) { // a PDF's text: as large as its pages
    case Picture:
    case Video: {
        // Its own size, scaled down to fit; a small one is not blown up. A
        // video no larger than 1280 × 800 (a 4K one is not a wall).
        QSizeF content = wanted.isEmpty() ? QSizeF(960, 540) : QSizeF(wanted) / dpr;
        QSizeF room(most.width() - kPad, most.height() - kPad - chrome);
        if (m_kind == Video)
            room = room.boundedTo(QSizeF(1280, 800));
        const qreal scale = std::min({1.0, room.width() / content.width(), room.height() / content.height()});
        content *= scale;
        want = QSize(std::max(480, qCeil(content.width()) + kPad), std::max(360, qCeil(content.height()) + kPad + chrome));
        break;
    }
    case Text:
    case Rows: {
        const int step = uisize::fontStep(uisize::parse(SystemTheme::uiSize()));
        const int line = step == 0 ? 18 : step == 2 ? 22 : 20;
        want = QSize(960, std::clamp(chrome + kPad + m_textRows * line, 360, most.height()));
        break;
    }
    case Hex: {
        const int step = uisize::fontStep(uisize::parse(SystemTheme::uiSize()));
        const int line = step == 0 ? 18 : step == 2 ? 22 : 20;
        const int hexWidth = step == 0 ? 620 : step == 2 ? 780 : 700;
        constexpr int kHexHead = 32;
        const int rows = std::max(1, (m_hex.byteCount() + 15) / 16);
        want = QSize(hexWidth, std::clamp(chrome + kPad + kHexHead + rows * line, 360, most.height()));
        break;
    }
    case Archive: {
        const int step = uisize::fontStep(uisize::parse(SystemTheme::uiSize()));
        const int row = step == 0 ? 26 : step == 2 ? 30 : 28;
        const bool archiveSized = !m_archiveFrames.isEmpty()
            && (!m_archiveFrames.last().members.isEmpty() || m_archiveFrames.size() == 2);
        const int least = std::min(archiveSized ? 600 : 360, most.height());
        want = QSize(820, std::clamp(chrome + kPad + kArchiveHead + m_archive.rowCount() * row, least, most.height()));
        break;
    }
    case Table:
    case Handler:
        want = QSize(1040, most.height());
        break;
    case Pages: { // as tall as they are, up to the most
        const int pageWidth = s_pdfThumbnails && m_pages.pageCount() > 1 && kPagesWidthAlone >= kPdfThumbsMinWidth
            ? kPagesWidthAlone - kPdfThumbsRailWidth
            : kPagesWidthAlone;
        want = QSize(kPagesWidthAlone, std::max(360, chrome + qCeil(m_pages.heightFor(pageWidth, dpr, most.height() - chrome))));
        break;
    }
    case Loading:
        if (m_window && m_window->isVisible())
            return m_window->geometry(); // as it is until it is known what comes
        break;
    default:
        break;
    }
    return centredPreview(area, want.boundedTo(most), m_draggedTo);
}

bool FilePreview::screenRect(QQuickItem* item, int* left, int* top, int* right, int* bottom) const
{
    QQuickWindow* window = item ? item->window() : nullptr; // ours, or the page's that holds it (embedded)
    if (!window || !window->isVisible())
        return false;
    // Logical within the window to physical on the screen, by the window's
    // own scale (its monitor's), from where its client area is.
    POINT origin {0, 0};
    if (!::ClientToScreen(reinterpret_cast<HWND>(window->winId()), &origin))
        return false;
    const qreal dpr = window->devicePixelRatio();
    const QPointF at = item->mapToScene(QPointF(0, 0));
    *left = origin.x + qRound(at.x() * dpr);
    *top = origin.y + qRound(at.y() * dpr);
    *right = origin.x + qRound((at.x() + item->width()) * dpr);
    *bottom = origin.y + qRound((at.y() + item->height()) * dpr);
    return *right > *left && *bottom > *top;
}

void FilePreview::setHandlerArea(QQuickItem* area)
{
    m_handlerArea = area;
    placeHandler();
}

void FilePreview::placeHandler()
{
    int left, top, right, bottom;
    if (m_kind == Handler && screenRect(m_handlerArea, &left, &top, &right, &bottom))
        m_host->move(left, top, right, bottom);
}

std::optional<QRect> FilePreview::handlerRect() const
{
    return m_open && m_kind == Handler ? m_host->visibleRect() : std::nullopt;
}

// A row only passed over does not start Word, PowerPoint or Excel on its
// file: going over big ones kept the PC busy and the preview behind (GitHub
// #224). Once the row stayed (postponeHandler puts that off); the window is
// the document's already, its thumbnail in it.
void FilePreview::startHandlerOnceStayed(quint64 generation, const QUuid& handler)
{
    if (m_handlerNotBefore.hasExpired()) {
        startHandler(generation, handler);
        return;
    }
    QTimer::singleShot(m_handlerNotBefore.remainingTimeAsDuration(), this, [this, generation, handler] {
        if (generation == m_generation.load() && m_open && m_kind == Handler)
            startHandlerOnceStayed(generation, handler);
    });
}

void FilePreview::startHandler(quint64 generation, const QUuid& handler)
{
    // Over the area, owned by the window that holds it (ours, or the page's).
    const auto start = [this, generation, handler] {
        int left, top, right, bottom;
        if (!screenRect(m_handlerArea, &left, &top, &right, &bottom))
            return false;
        m_host->show(generation, m_item.path, handler, left, top, right, bottom, reinterpret_cast<HWND>(m_handlerArea->window()->winId()), m_dark);
        return true;
    };
    if (start())
        return;
    // The area is laid out a moment later (the window just resized): then.
    QMetaObject::invokeMethod(this, [this, generation, start] {
        if (generation != m_generation.load() || m_kind != Handler)
            return;
        if (!start())
            handlerFailed(generation);
    }, Qt::QueuedConnection);
}

// The handler could not be made, would not take the file, or did not answer
// in time: what is known of the file instead (a thumbnail, its facts).
void FilePreview::handlerFailed(quint64 generation)
{
    if (generation != m_generation.load() || !m_open || m_external || archiveMember() >= 0)
        return;
    m_noHandlerFor = m_item.path;
    load(m_item);
}

void FilePreview::showFormatted()
{
    if (!m_open || m_external || m_reading || archiveMember() >= 0)
        return;
    if (m_plain == FromInternet) {
        // As 解除锁定 in the file's properties does: its mark of the web goes.
        // (Office's handlers refuse a marked file whoever asks.)
        const std::wstring mark = QString(m_item.path).replace(u'/', u'\\').toStdWString() + L":Zone.Identifier";
        if (!::DeleteFileW(mark.c_str())) {
            m_plain = StaysLocked;
            m_plainNote.clear();
            emit contentChanged();
            return;
        }
    } else if (m_plain == HandlerFailed) {
        m_noHandlerFor.clear();
        PreviewHost::tryAgain(m_item.path);
    } else {
        return;
    }
    m_handlerNotBefore = {};
    // A switchable file's retry is for its handler face; the built-in face
    // is the default.
    load(m_item, m_switchable ? LoadMode::Handler : LoadMode::Default);
}

QRectF FilePreview::screenArea(QPointF globalPos) const
{
    QScreen* screen = QGuiApplication::screenAt(globalPos.toPoint());
    if (!screen && m_window)
        screen = m_window->screen();
    return screen ? QRectF(screen->availableGeometry()) : QRectF();
}

void FilePreview::prepareMenuWindow(QWindow* menu) const
{
    if (!menu)
        return;
    menu->setProperty("_q_showWithoutActivating", true);
    const bool dark = QGuiApplication::styleHints()->colorScheme() == Qt::ColorScheme::Dark;
    win::styleFramelessWindow(menu);
    win::setDarkFrame(menu, dark);
    // Keep detached tooltips above a native PreviewHost popup over the preview body (#833).
    if (const HWND hwnd = reinterpret_cast<HWND>(menu->winId()))
        ::SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

} // namespace ws
