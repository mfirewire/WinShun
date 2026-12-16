#include "MarkdownPreview.h"

#include <QColor>
#include <QDir>
#include <QFileInfo>
#include <QHash>
#include <QImageReader>
#include <QList>
#include <QRegularExpression>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextTable>
#include <QUrl>

#include <algorithm>
#include <utility>

#include <windows.h>

using namespace Qt::StringLiterals;

namespace ws::markdownpreview {

namespace {

// `text` with HTML entities read (&#92; &#x5c; &bsol; and the like), so an
// encoded spelling is judged by what it spells. One pass is enough: what is
// still encoded after it names a file with those characters in it, inside
// the folder, and opens nothing else.
QString entitiesRead(QString text)
{
    static const QRegularExpression entity(u"&(?:#([0-9]+)|#[xX]([0-9a-fA-F]+)|([a-zA-Z]+));"_s);
    static const QHash<QString, QChar> named {{u"amp"_s, u'&'}, {u"lt"_s, u'<'}, {u"gt"_s, u'>'},
        {u"quot"_s, u'"'}, {u"apos"_s, u'\''}, {u"bsol"_s, u'\\'}, {u"sol"_s, u'/'}, {u"colon"_s, u':'},
        {u"period"_s, u'.'}, {u"percnt"_s, u'%'}, {u"num"_s, u'#'}};
    QString out;
    qsizetype at = 0;
    for (auto it = entity.globalMatch(text); it.hasNext();) {
        const QRegularExpressionMatch match = it.next();
        out += text.sliced(at, match.capturedStart() - at);
        bool ok = false;
        const char32_t code = !match.captured(1).isEmpty() ? static_cast<char32_t>(match.captured(1).toUInt(&ok))
            : !match.captured(2).isEmpty()             ? static_cast<char32_t>(match.captured(2).toUInt(&ok, 16))
                                                       : 0;
        if (ok && code > 0 && code < 0x110000 && !(code >= 0xD800 && code <= 0xDFFF))
            out += QString::fromUcs4(&code, 1);
        else if (const auto found = named.constFind(match.captured(3).toLower()); found != named.constEnd())
            out += *found;
        else
            out += match.captured();
        at = match.capturedEnd();
    }
    out += text.sliced(at);
    return out;
}

// A cleaned absolute path, `/`-separated, no trailing slash (a drive root
// keeps its own: "C:/").
QString cleanedPath(const QString& path)
{
    QString cleaned = QDir::cleanPath(path);
    while (cleaned.size() > 1 && cleaned.endsWith(u'/') && !cleaned.endsWith(u":/"_s))
        cleaned.chop(1);
    return cleaned;
}

// Whether cleaned `path` is cleaned `folder` or inside it. Case does not
// matter: the paths are a Windows folder's.
bool insideFolder(const QString& folder, const QString& path)
{
    if (path.compare(folder, Qt::CaseInsensitive) == 0)
        return true;
    const QString prefix = folder.endsWith(u'/') ? folder : folder + u'/';
    return path.startsWith(prefix, Qt::CaseInsensitive);
}

// The path `path` really is, junctions and symlinks followed, cleaned and
// `/`-separated; empty when it is not there. QFileInfo::canonicalFilePath
// does not follow a junction, so it cannot judge one.
QString realPath(const QString& path)
{
    const HANDLE handle = ::CreateFileW(reinterpret_cast<const wchar_t*>(QDir::toNativeSeparators(path).utf16()), 0,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS,
        nullptr);
    if (handle == INVALID_HANDLE_VALUE)
        return {};
    wchar_t buffer[MAX_PATH * 4] = {};
    const DWORD n = ::GetFinalPathNameByHandleW(handle, buffer, static_cast<DWORD>(std::size(buffer)), FILE_NAME_NORMALIZED);
    ::CloseHandle(handle);
    if (n == 0 || n >= std::size(buffer))
        return {};
    QString real = QString::fromWCharArray(buffer, static_cast<qsizetype>(n));
    if (real.startsWith(u"\\\\?\\UNC\\"_s))
        real = u"\\\\"_s + real.mid(8);
    else if (real.startsWith(u"\\\\?\\"_s))
        real = real.mid(4);
    return cleanedPath(QDir::fromNativeSeparators(real));
}

} // namespace

bool localImageAllowed(const QUrl& base, const QUrl& url)
{
    if (!base.isLocalFile() || !base.host().isEmpty())
        return false;
    const QString folder = cleanedPath(base.toLocalFile());
    if (folder.isEmpty())
        return false;

    if (!url.host().isEmpty())
        return false; // //host/…, file://host/…, a share the parser recognised
    // Judged by what it spells: entities and percent-escapes read first, so
    // &#92;&#92;share, %5c%5cshare and %2e%2e%2f are the share and the parent
    // they are. (toString(FullyDecoded) is not permitted for a whole URL and
    // left \\share percent-encoded, a relative name inside the folder.)
    QString spelled = entitiesRead(QUrl::fromPercentEncoding(url.toEncoded()));
    spelled.replace(u'\\', u'/');
    const QString trimmed = spelled.trimmed();
    if (trimmed.isEmpty() || trimmed.startsWith(u"//"_s) || trimmed.startsWith(u'/'))
        return false; // a share, a protocol-relative address, an absolute path
    if (trimmed.size() >= 2 && trimmed[1] == u':' && trimmed[0].isLetter())
        return false; // a drive path, written out

    const QUrl judged(trimmed);
    QString path;
    if (judged.scheme().isEmpty()) {
        // Relative: resolved against the folder, and the parent of it is
        // outside however it is spelled (../, pics/../../, %2e%2e/).
        path = cleanedPath(base.resolved(judged).toLocalFile());
    } else if (judged.scheme().compare(u"file"_s, Qt::CaseInsensitive) == 0 && judged.host().isEmpty()) {
        path = cleanedPath(judged.toLocalFile());
    } else {
        return false; // http:, data:, file://host/, anything with a host
    }
    if (path.isEmpty() || !insideFolder(folder, path))
        return false;

    // A junction or symlink inside the folder pointing out of it: the
    // canonical path of the longest part that is there must stay inside the
    // folder's own canonical path. (The folder of a previewed file is
    // there; a folder that is not leaves the spelling above to judge.)
    const QString realFolder = realPath(folder);
    if (realFolder.isEmpty())
        return true;
    QString existing = path;
    while (!existing.isEmpty() && !QFileInfo::exists(existing)) {
        const qsizetype slash = existing.lastIndexOf(u'/');
        if (slash < 0)
            break;
        existing = existing.left(slash);
    }
    const QString real = existing.isEmpty() ? QString() : realPath(existing);
    return !real.isEmpty() && insideFolder(realFolder, real);
}

QVariant GuardedDocument::loadResource(int type, const QUrl& name)
{
    if (type != ImageResource)
        return {}; // a stylesheet or anything else the file names: not fetched
    if (!localImageAllowed(baseUrl(), name)) {
        ++m_blocked;
        return {};
    }
    return QTextDocument::loadResource(type, name);
}

QString withoutRemoteImages(const QString& source)
{
    // What makes an address not this folder's, at its start: a scheme or a
    // protocol-relative //, a UNC \\ (either slash), or those spelled with
    // entities (&#92;&#92;, &#x2f;&#x2f;, &bsol;&bsol;).
    static const QString remote = u"(?:[a-z][a-z0-9+.-]*:)?//|\\\\\\\\|//|"
                                  "(?:&#0*92;|&#x0*5c;|&bsol;){2}|(?:&#0*47;|&#x0*2f;|&sol;){2}"_s;
    // ![words](https://…), words with a bracketed piece, an address with a
    // parenthesised piece, a title after the address or not.
    static const QRegularExpression inlineImage(
        u"!\\[((?:[^\\[\\]]|\\[[^\\]]*\\])*)\\]\\(\\s*<?(?:"_s + remote + u")(?:[^()]|\\([^()]*\\))*\\)"_s,
        QRegularExpression::CaseInsensitiveOption);
    // ![words][name]: where it points is written elsewhere, so any of them.
    static const QRegularExpression referenceImage(u"!\\[([^\\]]*)\\]\\[[^\\]]*\\]"_s);
    // <img src="https://…">, as READMEs write their pictures and badges; a
    // srcset pointing away takes the tag with it too.
    static const QRegularExpression htmlImage(
        u"<img\\b[^>]*?\\b(?:src|srcset)\\s*=\\s*[\"']?[^>\"']*?(?:"_s + remote + u")[^>]*>"_s,
        QRegularExpression::CaseInsensitiveOption);
    QString out = source;
    out.replace(inlineImage, u"\\[\\1\\]"_s);
    out.replace(referenceImage, u"\\[\\1\\]"_s);
    out.remove(htmlImage);
    return out;
}

namespace {

bool isCode(const QTextBlock& block)
{
    const QTextBlockFormat paragraph = block.blockFormat();
    return block.isValid() && (paragraph.hasProperty(QTextFormat::BlockCodeFence) || paragraph.hasProperty(QTextFormat::BlockCodeLanguage));
}

} // namespace

void style(QTextDocument& document, const QUrl& base, qreal width, const QColor& link, const QColor& code, const QColor& rule)
{
    // Gathered first: a format set splits and joins the fragments being walked.
    QList<std::pair<std::pair<int, int>, QTextCharFormat>> spans;
    QList<std::pair<int, std::pair<qreal, qreal>>> margins; // a block's position: above, below
    for (QTextBlock block = document.begin(); block.isValid(); block = block.next()) {
        const bool fenced = isCode(block);
        // The importer sets no space between paragraphs: a page as it reads
        // has some, more round a heading and a block of code.
        if (!QTextCursor(block).currentTable()) {
            const qreal above = block.blockFormat().headingLevel() > 0 ? 14 : fenced && !isCode(block.previous()) ? 6 : 0;
            const qreal below = block.blockFormat().headingLevel() > 0 ? 8
                : fenced                                          ? (isCode(block.next()) ? 0 : 10)
                : block.textList()                                ? 3
                                                                  : 8;
            margins.append({block.position(), {block.position() == 0 ? 0 : above, below}});
        }
        for (auto it = block.begin(); !it.atEnd(); ++it) {
            const QTextFragment fragment = it.fragment();
            QTextCharFormat format = fragment.charFormat();
            if (format.isImageFormat()) {
                QTextImageFormat image = format.toImageFormat();
                if (!localImageAllowed(base, QUrl(image.name())))
                    continue; // not this folder's: never opened, not even to size it
                const QSize own = QImageReader(base.resolved(QUrl(image.name())).toLocalFile()).size();
                if (own.isEmpty())
                    continue;
                const qreal shown = std::min<qreal>(own.width(), width);
                image.setWidth(shown);
                image.setHeight(own.height() * shown / own.width());
                format = image;
            } else if (fenced || format.fontFixedPitch()) {
                // The view draws no block's background: each piece has it.
                format.setBackground(code);
                format.setFontFamilies(QStringList {u"Consolas"_s});
                format.setFontFixedPitch(true);
            } else if (format.isAnchor()) {
                format.setForeground(link);
            } else {
                continue;
            }
            spans.append({{fragment.position(), fragment.length()}, format});
        }
    }
    QTextCursor cursor(&document);
    cursor.beginEditBlock();
    for (const auto& [at, format] : std::as_const(spans)) {
        cursor.setPosition(at.first);
        cursor.setPosition(at.first + at.second, QTextCursor::KeepAnchor);
        cursor.setCharFormat(format);
    }
    for (const auto& [at, space] : std::as_const(margins)) {
        cursor.setPosition(at);
        QTextBlockFormat paragraph = cursor.blockFormat();
        paragraph.setTopMargin(space.first);
        paragraph.setBottomMargin(space.second);
        cursor.setBlockFormat(paragraph);
    }
    for (QTextFrame* frame : document.rootFrame()->childFrames()) {
        if (auto* table = qobject_cast<QTextTable*>(frame)) {
            QTextTableFormat format = table->format();
            format.setBorder(1);
            format.setBorderBrush(rule);
            format.setBorderStyle(QTextFrameFormat::BorderStyle_Solid);
            format.setBorderCollapse(true);
            format.setCellPadding(6);
            format.setCellSpacing(0);
            format.setTopMargin(8);
            format.setBottomMargin(10);
            table->setFormat(format);
        }
    }
    cursor.endEditBlock();
}

} // namespace ws::markdownpreview
