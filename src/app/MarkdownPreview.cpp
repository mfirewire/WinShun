#include "MarkdownPreview.h"

#include "SyntaxSpans.h"
#include "TableRules.h"

#include <QColor>
#include <QDir>
#include <QFileInfo>
#include <QImageReader>
#include <QList>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextTable>
#include <QUrl>

#include <algorithm>
#include <cmath>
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

constexpr int kMaxCodeBlockLines = 40;
constexpr int kMaxTableDataRows = 32;
constexpr int kMaxListChunkLines = 10;
constexpr qsizetype kMaxListChunkChars = 700;
constexpr int kMaxQuoteChunkLines = 12;
constexpr qsizetype kMaxQuoteChunkChars = 800;
constexpr int kMaxParaChunkLines = 16;
constexpr qsizetype kMaxParaChunkChars = 1200;
// Shown-height cap for pictures (audit A P2-3): width was capped to the
// preview, height was not, so a width="1" height="100000" hint or a
// 100x100000 natural size made a delegate a hundred thousand pixels tall
// and broke the ListView's content height/scroll positioning. 1600
// logical pixels matches the standalone decode-width cap in PreviewBody.
constexpr qreal kMaxImageShownHeight = 1600.0;

// The size a picture is shown at inside `maxWidth`, aspect kept, height
// capped: an extreme-aspect picture narrows instead of towering.
QSizeF shownImageSize(QSize own, qreal maxWidth)
{
    const qreal width = std::min({qreal(own.width()), std::max<qreal>(1.0, maxWidth),
        kMaxImageShownHeight * own.width() / own.height()});
    return {width, own.height() * width / own.width()};
}

// Split paragraph/quote lines into bounded Rich chunks (audit A P2-2): a
// document with no blank lines -- or one huge line -- must not become a
// single Rich block the GUI thread lays out whole, which is what the 1M
// char cap would otherwise expose. Splits prefer line boundaries; a line
// longer than the cap is sliced at a space near the cap when there is one
// (hard slice otherwise, never inside a surrogate pair). Continuation
// slices of a quote line regain the "> " prefix so they stay quoted.
// Inline markup spanning a split point renders as literal text in the two
// chunks -- the same heuristic trade the list chunker already makes.
QStringList chunkRichLines(const QStringList& lines, int maxLines, qsizetype maxChars, const QString& continuationPrefix)
{
    QStringList slices;
    for (const QString& line : lines) {
        QString rest = line;
        bool first = true;
        while (true) {
            const QString prefix = first ? QString() : continuationPrefix;
            const qsizetype budget = std::max<qsizetype>(1, maxChars - prefix.size());
            if (rest.size() <= budget) {
                slices.append(prefix + rest);
                break;
            }
            qsizetype cut = rest.lastIndexOf(u' ', budget);
            if (cut < budget / 2) {
                cut = budget;
                if (cut > 0 && rest[cut - 1].isHighSurrogate())
                    --cut;
                slices.append(prefix + rest.left(cut));
                rest = rest.sliced(cut);
            } else {
                slices.append(prefix + rest.left(cut));
                rest = rest.sliced(cut + 1); // the space goes
            }
            first = false;
        }
    }
    QStringList chunks;
    QStringList chunk;
    qsizetype chars = 0;
    for (const QString& slice : slices) {
        if (!chunk.isEmpty() && (chunk.size() >= maxLines || chars + 1 + slice.size() > maxChars)) {
            chunks.append(chunk.join(u'\n'));
            chunk.clear();
            chars = 0;
        }
        chars += (chunk.isEmpty() ? 0 : 1) + slice.size();
        chunk.append(slice);
    }
    if (!chunk.isEmpty())
        chunks.append(chunk.join(u'\n'));
    return chunks;
}

QSize lookupImageSize(const QHash<QString, QSize>& cache, const QUrl& base, const QString& rawName)
{
    if (const auto it = cache.constFind(rawName); it != cache.constEnd())
        return *it;
    const QString local = base.resolved(QUrl(rawName)).toLocalFile();
    if (const auto it = cache.constFind(local); it != cache.constEnd())
        return *it;
    return {};
}

QSize probeLocalImageSize(const QUrl& base, const QString& rawSrc, QHash<QString, QSize>& cache, QUrl* resolvedOut = nullptr)
{
    // The folder guard first (B8.3): a picture outside the file's folder is
    // not opened, not sized and not cached, however it is spelled.
    if (rawSrc.isEmpty() || !localImageAllowed(base, QUrl(rawSrc))) {
        if (resolvedOut)
            *resolvedOut = QUrl();
        return {};
    }
    const QUrl url = base.resolved(QUrl(rawSrc));
    if (resolvedOut)
        *resolvedOut = url;
    if (!url.isLocalFile())
        return {};
    const QString local = url.toLocalFile();
    if (const auto it = cache.constFind(local); it != cache.constEnd()) {
        cache.insert(rawSrc, *it);
        return *it;
    }
    const QSize own = QImageReader(local).size();
    cache.insert(local, own);
    cache.insert(rawSrc, own);
    return own;
}

void collectInlineImageSizes(const QString& text, const QUrl& base, QHash<QString, QSize>& cache)
{
    if (!text.contains(u"!["_s) && !text.contains(u"<img"_s, Qt::CaseInsensitive))
        return;
    static const QRegularExpression mdImg(u"!\\[[^\\]]*\\]\\(\\s*<?([^\\s)>\"']+)>?"_s);
    auto it = mdImg.globalMatch(text);
    while (it.hasNext())
        probeLocalImageSize(base, it.next().captured(1), cache);
    static const QRegularExpression htmlImg(u"<img\\b[^>]*?\\bsrc\\s*=\\s*(?:\"([^\"]+)\"|'([^']+)'|([^\\s>]+))"_s,
        QRegularExpression::CaseInsensitiveOption);
    auto hit = htmlImg.globalMatch(text);
    while (hit.hasNext()) {
        const auto m = hit.next();
        const QString src = !m.captured(1).isEmpty() ? m.captured(1) : !m.captured(2).isEmpty() ? m.captured(2) : m.captured(3);
        probeLocalImageSize(base, src, cache);
    }
}

bool isFenceStart(QStringView line, QChar* marker, int* count, QString* lang)
{
    qsizetype i = 0;
    while (i < line.size() && i < 3 && line[i] == u' ')
        ++i;
    if (i >= line.size() || (line[i] != u'`' && line[i] != u'~'))
        return false;
    const QChar ch = line[i];
    int n = 0;
    while (i + n < line.size() && line[i + n] == ch)
        ++n;
    if (n < 3)
        return false;
    const QStringView rest = line.mid(i + n);
    if (ch == u'`' && rest.contains(u'`'))
        return false; // inline code span like ```foo``` on one line
    if (marker)
        *marker = ch;
    if (count)
        *count = n;
    if (lang)
        *lang = rest.trimmed().toString();
    return true;
}

bool isFenceEnd(QStringView line, QChar marker, int minCount)
{
    qsizetype i = 0;
    while (i < line.size() && i < 3 && line[i] == u' ')
        ++i;
    int n = 0;
    while (i + n < line.size() && line[i + n] == marker)
        ++n;
    if (n < minCount)
        return false;
    return line.mid(i + n).trimmed().isEmpty();
}

int atxHeadingLevel(QStringView line)
{
    qsizetype i = 0;
    while (i < line.size() && i < 3 && line[i] == u' ')
        ++i;
    int hashes = 0;
    while (i + hashes < line.size() && line[i + hashes] == u'#')
        ++hashes;
    if (hashes < 1 || hashes > 6)
        return 0;
    return (i + hashes == line.size() || line[i + hashes] == u' ' || line[i + hashes] == u'\t') ? hashes : 0;
}

bool isAtxHeading(QStringView line)
{
    return atxHeadingLevel(line) > 0;
}

bool isSetextUnderline(QStringView line)
{
    const QStringView t = line.trimmed();
    if (t.isEmpty())
        return false;
    const QChar ch = t.front();
    if (ch != u'=' && ch != u'-')
        return false;
    return std::ranges::all_of(t, [ch](QChar c) { return c == ch; });
}

bool isHorizontalRule(QStringView line)
{
    qsizetype i = 0;
    while (i < line.size() && i < 3 && line[i] == u' ')
        ++i;
    if (i >= line.size())
        return false;
    const QChar ch = line[i];
    if (ch != u'-' && ch != u'*' && ch != u'_')
        return false;
    int count = 0;
    for (; i < line.size(); ++i) {
        if (line[i] == ch)
            ++count;
        else if (line[i] != u' ' && line[i] != u'\t')
            return false;
    }
    return count >= 3;
}

bool isTableSeparator(QStringView line)
{
    const QStringView t = line.trimmed();
    if (!t.contains(u'-') || !t.contains(u'|'))
        return false;
    for (QChar c : t) {
        if (c != u'|' && c != u'-' && c != u':' && c != u' ' && c != u'\t')
            return false;
    }
    return true;
}

bool isListLine(QStringView line, int* indentOut = nullptr)
{
    int indent = 0;
    while (indent < line.size() && line[indent] == u' ')
        ++indent;
    if (indentOut)
        *indentOut = indent;
    if (indent >= line.size())
        return false;
    const QChar c = line[indent];
    if ((c == u'-' || c == u'*' || c == u'+') && indent + 1 < line.size() && (line[indent + 1] == u' ' || line[indent + 1] == u'\t'))
        return true;
    int j = indent;
    while (j < line.size() && line[j].isDigit() && j - indent < 9)
        ++j;
    return j > indent && j + 1 < line.size() && (line[j] == u'.' || line[j] == u')')
        && (line[j + 1] == u' ' || line[j + 1] == u'\t');
}

bool isBlockquoteLine(QStringView line)
{
    qsizetype i = 0;
    while (i < line.size() && i < 3 && line[i] == u' ')
        ++i;
    return i < line.size() && line[i] == u'>';
}

bool isHtmlParagraphWrapper(QStringView line)
{
    const QString t = line.trimmed().toString().toLower();
    return t == u"</p>"_s || t == u"<p>"_s || (t.startsWith(u"<p "_s) && t.endsWith(u'>') && !t.contains(u"<img"_s));
}

struct ParsedImageLine {
    QString src;
    QString alt;
    int hintW = 0;
    int hintH = 0;
};

std::optional<ParsedImageLine> parseStandaloneImage(QStringView line)
{
    const QString t = line.trimmed().toString();
    if (t.isEmpty())
        return std::nullopt;
    // ![alt](path "optional title")
    static const QRegularExpression mdImg(u"^!\\[([^\\]]*)\\]\\(\\s*<?([^\\s)>\"']+)>?(?:\\s+(?:\"[^\"]*\"|'[^']*'))?\\s*\\)$"_s);
    if (const auto m = mdImg.match(t); m.hasMatch())
        return ParsedImageLine {m.captured(2), m.captured(1), 0, 0};
    // <img ...> (optionally wrapped in <p ...>...</p> on the same line)
    static const QRegularExpression htmlImg(u"^(?:<p\\b[^>]*>\\s*)?<img\\b([^>]+)>\\s*(?:</p>)?$"_s,
        QRegularExpression::CaseInsensitiveOption);
    if (const auto m = htmlImg.match(t); m.hasMatch()) {
        const QString attrs = m.captured(1);
        const auto attr = [&](const QString& name) -> QString {
            const QRegularExpression re(u"\\b"_s + name + u"\\s*=\\s*(?:\"([^\"]*)\"|'([^']*)'|([^\\s>]+))"_s,
                QRegularExpression::CaseInsensitiveOption);
            const auto am = re.match(attrs);
            if (!am.hasMatch())
                return {};
            return !am.captured(1).isEmpty() ? am.captured(1) : !am.captured(2).isEmpty() ? am.captured(2) : am.captured(3);
        };
        const QString src = attr(u"src"_s);
        if (src.isEmpty())
            return std::nullopt;
        return ParsedImageLine {src, attr(u"alt"_s), attr(u"width"_s).toInt(), attr(u"height"_s).toInt()};
    }
    return std::nullopt;
}

// Convert a Markdown rich chunk to clean rendered plain text (without '#' / '**'
// syntax markers) for off-screen cross-block copy.
QString markdownToPlain(const QString& md)
{
    static const QRegularExpression headingPrefix(u"^[ ]{0,3}#{1,6}[ \\t]+"_s);
    static const QRegularExpression headingSuffix(u"[ \\t]+#+[ \\t]*$"_s);
    static const QRegularExpression quotePrefix(u"^[ ]{0,3}>[ ]?"_s);
    static const QRegularExpression imgInline(u"!\\[([^\\]]*)\\]\\([^)]*\\)"_s);
    static const QRegularExpression linkInline(u"\\[([^\\]]+)\\]\\([^)]*\\)"_s);
    static const QRegularExpression linkRef(u"\\[([^\\]]+)\\]\\[[^\\]]*\\]"_s);
    static const QRegularExpression boldStar(u"\\*\\*([^*]+)\\*\\*"_s);
    static const QRegularExpression boldUnder(u"__([^_]+)__"_s);
    static const QRegularExpression strike(u"~~([^~]+)~~"_s);
    static const QRegularExpression inlineCode(u"`([^`]+)`"_s);
    static const QRegularExpression brTag(u"<br\\s*/?>"_s, QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression htmlTag(u"</?[a-zA-Z][^>]*>"_s);

    const QStringList lines = md.split(u'\n');
    QStringList out;
    out.reserve(lines.size());
    for (QString line : lines) {
        if (isTableSeparator(line) || isSetextUnderline(line))
            continue;
        line.replace(headingPrefix, {});
        line.replace(headingSuffix, {});
        while (quotePrefix.match(line).hasMatch())
            line.replace(quotePrefix, {});
        line.replace(imgInline, u"\\1"_s);
        line.replace(linkInline, u"\\1"_s);
        line.replace(linkRef, u"\\1"_s);
        line.replace(boldStar, u"\\1"_s);
        line.replace(boldUnder, u"\\1"_s);
        line.replace(strike, u"\\1"_s);
        line.replace(inlineCode, u"\\1"_s);
        line.replace(brTag, u" "_s);
        line.replace(htmlTag, {});
        // Unescape common Markdown backslash escapes (\* \[ \] etc.)
        QString unescaped;
        unescaped.reserve(line.size());
        for (qsizetype i = 0; i < line.size(); ++i) {
            if (line[i] == u'\\' && i + 1 < line.size() && QStringView(u"\\`*_{}[]()#+-.!|").contains(line[i + 1]))
                ++i;
            unescaped += line[i];
        }
        // Pipe table row -> tab-separated cells.
        const QString trimmed = unescaped.trimmed();
        if (trimmed.contains(u'|') && (trimmed.startsWith(u'|') || trimmed.endsWith(u'|'))) {
            QString inner = trimmed;
            if (inner.startsWith(u'|'))
                inner.remove(0, 1);
            if (inner.endsWith(u'|'))
                inner.chop(1);
            QStringList cells = inner.split(u'|');
            for (QString& c : cells)
                c = c.trimmed();
            out.append(cells.join(u'\t'));
        } else {
            out.append(unescaped);
        }
    }
    return out.join(u'\n').trimmed();
}

void appendReferencedDefs(QString& text, const QHash<QString, QString>& refDefs)
{
    if (refDefs.isEmpty() || !text.contains(u']'))
        return;
    static const QRegularExpression refUse(u"\\[([^\\]]+)\\](?:\\[([^\\]]*)\\])?"_s);
    QSet<QString> added;
    QStringList defs;
    auto it = refUse.globalMatch(text);
    while (it.hasNext()) {
        const auto m = it.next();
        const QString label = (!m.captured(2).isEmpty() ? m.captured(2) : m.captured(1)).trimmed().toLower();
        if (added.contains(label))
            continue;
        if (const auto found = refDefs.constFind(label); found != refDefs.constEnd()) {
            added.insert(label);
            defs.append(*found);
        }
    }
    if (!defs.isEmpty())
        text += u"\n\n"_s + defs.join(u'\n');
}

bool isCode(const QTextBlock& block)
{
    const QTextBlockFormat paragraph = block.blockFormat();
    return block.isValid() && (paragraph.hasProperty(QTextFormat::BlockCodeFence) || paragraph.hasProperty(QTextFormat::BlockCodeLanguage));
}

bool applyBlockStyle(QTextDocument& document, const QUrl& base, qreal width, const QHash<QString, QSize>* imageSizes,
    const QColor& link, const QColor& code, const QColor& rule, const QColor& page, qreal line, bool singleBlock)
{
    QList<std::pair<std::pair<int, int>, QTextCharFormat>> spans;
    QList<std::pair<int, std::pair<qreal, qreal>>> margins;
    bool hasImages = false;
    QTextCursor probe(&document);
    for (QTextBlock block = document.begin(); block.isValid(); block = block.next()) {
        const bool fenced = isCode(block);
        probe.setPosition(block.position());
        if (!probe.currentTable()) {
            const int heading = block.blockFormat().headingLevel();
            const qreal above = block.position() == 0 ? 0
                : heading > 0                         ? 14
                : fenced && !isCode(block.previous()) ? 6
                                                      : 0;
            const bool isLast = !block.next().isValid();
            const qreal below = (singleBlock && isLast) ? 0
                : heading > 0                           ? 8
                : fenced                                ? (isCode(block.next()) ? 0 : 10)
                : block.textList()                      ? 3
                                                        : 8;
            if (above > 0 || below > 0)
                margins.append({block.position(), {above, below}});
        }
        for (auto it = block.begin(); !it.atEnd(); ++it) {
            const QTextFragment fragment = it.fragment();
            QTextCharFormat format = fragment.charFormat();
            if (format.isImageFormat()) {
                hasImages = true;
                QTextImageFormat image = format.toImageFormat();
                if (!localImageAllowed(base, QUrl(image.name())))
                    continue; // not this folder's: never opened, not even to size it
                QSize own = imageSizes ? lookupImageSize(*imageSizes, base, image.name()) : QSize();
                if (own.isEmpty() && !imageSizes)
                    own = QImageReader(base.resolved(QUrl(image.name())).toLocalFile()).size();
                if (own.isEmpty())
                    continue;
                const QSizeF shown = shownImageSize(own, width);
                image.setWidth(shown.width());
                image.setHeight(shown.height());
                format = image;
            } else if (fenced || format.fontFixedPitch()) {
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
    const QList<QTextFrame*> frames = document.rootFrame()->childFrames();
    const bool hasTables = std::ranges::any_of(frames, [](QTextFrame* f) { return qobject_cast<QTextTable*>(f) != nullptr; });
    if (spans.isEmpty() && margins.isEmpty() && !hasTables)
        return hasImages;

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
    for (QTextFrame* frame : frames) {
        if (auto* table = qobject_cast<QTextTable*>(frame)) {
            QTextTableFormat format = table->format();
            ruleTable(format, rule, page, line);
            format.setCellPadding(6);
            format.setTopMargin(singleBlock ? 2 : 8);
            format.setBottomMargin(singleBlock ? 2 : 10);
            table->setFormat(format);
        }
    }
    cursor.endEditBlock();
    return hasImages;
}

} // namespace

Document prepare(const QString& source, const QUrl& base)
{
    Document doc;
    doc.cleaned = withoutRemoteImages(source);
    if (doc.cleaned.trimmed().isEmpty())
        return doc;

    QString normalized = doc.cleaned;
    normalized.replace(u"\r\n"_s, u"\n"_s);
    normalized.replace(u'\r', u'\n');
    const QStringList lines = normalized.split(u'\n');

    // Pass 1: collect reference link definitions outside fenced code blocks.
    static const QRegularExpression refDefRe(u"^[ ]{0,3}\\[([^\\]]+)\\]:\\s*\\S+"_s);
    QHash<QString, QString> refDefs;
    std::vector<bool> isRefDefLine(static_cast<std::size_t>(lines.size()), false);
    {
        bool inFence = false;
        QChar fenceChar;
        int fenceCount = 0;
        for (qsizetype i = 0; i < lines.size(); ++i) {
            const QString& ln = lines[i];
            if (inFence) {
                if (isFenceEnd(ln, fenceChar, fenceCount))
                    inFence = false;
                continue;
            }
            if (isFenceStart(ln, &fenceChar, &fenceCount, nullptr)) {
                inFence = true;
                continue;
            }
            if (const auto m = refDefRe.match(ln); m.hasMatch()) {
                refDefs.insert(m.captured(1).trimmed().toLower(), ln);
                isRefDefLine[static_cast<std::size_t>(i)] = true;
            }
        }
    }

    const auto pushRich = [&](QString text, qreal topGap, qreal bottomGap, QString customPlain = {}) {
        const QString plain = customPlain.isNull() ? markdownToPlain(text) : customPlain;
        collectInlineImageSizes(text, base, doc.imageSizes);
        appendReferencedDefs(text, refDefs);
        Block b;
        b.kind = BlockKind::Rich;
        b.text = std::move(text);
        b.plain = plain;
        b.topGap = doc.blocks.empty() ? 0 : topGap;
        b.bottomGap = bottomGap;
        doc.blocks.push_back(std::move(b));
    };

    const qsizetype n = lines.size();
    qsizetype i = 0;
    while (i < n) {
        const QString& ln = lines[i];
        if (ln.trimmed().isEmpty() || isRefDefLine[static_cast<std::size_t>(i)] || isHtmlParagraphWrapper(ln)) {
            ++i;
            continue;
        }

        // 1. Fenced code block
        QChar fenceChar;
        int fenceCount = 0;
        QString lang;
        if (isFenceStart(ln, &fenceChar, &fenceCount, &lang)) {
            ++i;
            QStringList codeLines;
            while (i < n && !isFenceEnd(lines[i], fenceChar, fenceCount)) {
                codeLines.append(lines[i]);
                ++i;
            }
            if (i < n)
                ++i; // consume closing fence
            if (codeLines.isEmpty())
                codeLines.append(QString());
            const syntax::Language codeLang = syntax::languageForTag(lang);
            syntax::State codeState;
            for (qsizetype start = 0; start < codeLines.size(); start += kMaxCodeBlockLines) {
                const QStringList chunkLines = codeLines.mid(start, kMaxCodeBlockLines);
                const QString slice = chunkLines.join(u'\n');
                const bool firstSlice = start == 0;
                const bool lastSlice = start + kMaxCodeBlockLines >= codeLines.size();
                Block b;
                b.kind = BlockKind::Code;
                b.text = slice;
                b.plain = slice;
                b.language = firstSlice ? lang : QString();
                if (codeLang != syntax::Language::None) {
                    int offset = 0;
                    for (const QString& codeLine : chunkLines) {
                        for (const syntax::Span& span : syntax::highlight(codeLang, codeLine, codeState)) {
                            b.codeSpans.append(offset + span.start);
                            b.codeSpans.append(span.length);
                            b.codeSpans.append(static_cast<int>(span.kind));
                        }
                        offset += static_cast<int>(codeLine.size()) + 1;
                    }
                }
                b.topGap = doc.blocks.empty() ? 0 : (firstSlice ? 6 : 0);
                b.bottomGap = lastSlice ? 10 : 0;
                doc.blocks.push_back(std::move(b));
            }
            continue;
        }

        // 2. ATX Heading
        if (const int level = atxHeadingLevel(ln); level > 0) {
            const int blockIndex = static_cast<int>(doc.blocks.size());
            pushRich(ln, 14, 8);
            if (static_cast<std::size_t>(blockIndex) < doc.blocks.size()) {
                const QString title = doc.blocks[static_cast<std::size_t>(blockIndex)].plain.trimmed();
                if (!title.isEmpty())
                    doc.headings.push_back({level, title, blockIndex});
            }
            ++i;
            continue;
        }

        // 3. Horizontal rule
        if (isHorizontalRule(ln)) {
            Block b;
            b.kind = BlockKind::Rule;
            b.topGap = doc.blocks.empty() ? 0 : 8;
            b.bottomGap = 10;
            doc.blocks.push_back(std::move(b));
            ++i;
            continue;
        }

        // 4. Standalone local image
        if (const auto img = parseStandaloneImage(ln)) {
            QUrl resolved;
            QSize own = probeLocalImageSize(base, img->src, doc.imageSizes, &resolved);
            if (!own.isEmpty()) {
                // Hints are author-controlled and unbounded (height="100000"):
                // work in double, then scale down to the shown-height cap,
                // aspect kept, before the size reaches QML.
                double shownW = own.width();
                double shownH = own.height();
                if (img->hintW > 0 && img->hintH > 0) {
                    shownW = img->hintW;
                    shownH = img->hintH;
                } else if (img->hintW > 0) {
                    shownW = img->hintW;
                    shownH = double(own.height()) * img->hintW / own.width();
                } else if (img->hintH > 0) {
                    shownH = img->hintH;
                    shownW = double(own.width()) * img->hintH / own.height();
                }
                if (shownH > kMaxImageShownHeight) {
                    shownW *= kMaxImageShownHeight / shownH;
                    shownH = kMaxImageShownHeight;
                }
                const QSize shown(std::max(1, static_cast<int>(std::lround(shownW))),
                    std::max(1, static_cast<int>(std::lround(shownH))));
                Block b;
                b.kind = BlockKind::Image;
                b.text = img->alt;
                b.plain = img->alt;
                b.imageUrl = resolved;
                b.imageSize = shown;
                b.topGap = doc.blocks.empty() ? 0 : 6;
                b.bottomGap = 10;
                doc.blocks.push_back(std::move(b));
                ++i;
                continue;
            }
            // Broken/missing local image: show alt text if any, skip empty tag.
            if (!img->alt.trimmed().isEmpty())
                pushRich(u"[%1]"_s.arg(img->alt), 0, 8, img->alt);
            ++i;
            continue;
        }

        // 5. GFM Pipe Table
        if (i + 1 < n && ln.contains(u'|') && isTableSeparator(lines[i + 1])) {
            const QString header = ln;
            const QString sep = lines[i + 1];
            i += 2;
            QStringList dataRows;
            while (i < n && !lines[i].trimmed().isEmpty() && lines[i].contains(u'|') && !isFenceStart(lines[i], nullptr, nullptr, nullptr)) {
                dataRows.append(lines[i]);
                ++i;
            }
            if (dataRows.size() <= kMaxTableDataRows) {
                QStringList all {header, sep};
                all.append(dataRows);
                pushRich(all.join(u'\n'), 6, 10);
            } else {
                for (qsizetype start = 0; start < dataRows.size(); start += kMaxTableDataRows) {
                    const QStringList slice = dataRows.mid(start, kMaxTableDataRows);
                    QStringList chunk {header, sep};
                    chunk.append(slice);
                    const QString plain = start == 0 ? markdownToPlain(chunk.join(u'\n')) : markdownToPlain(slice.join(u'\n'));
                    pushRich(chunk.join(u'\n'), start == 0 ? 6 : 2, start + kMaxTableDataRows >= dataRows.size() ? 10 : 4, plain);
                }
            }
            continue;
        }

        // 6. Blockquote (bounded chunks even with no empty quote line to
        // split at; continuation chunks sit flush under the previous one)
        if (isBlockquoteLine(ln)) {
            QStringList quote;
            while (i < n && isBlockquoteLine(lines[i])) {
                quote.append(lines[i]);
                ++i;
            }
            const QStringList chunks = chunkRichLines(quote, kMaxQuoteChunkLines, kMaxQuoteChunkChars, u"> "_s);
            for (qsizetype c = 0; c < chunks.size(); ++c)
                pushRich(chunks[c], c == 0 ? 4 : 0, c + 1 == chunks.size() ? 8 : 0);
            continue;
        }

        // 7. Bullet or ordered list (chunked between top-level items so huge lists stay virtualized)
        int firstIndent = 0;
        if (isListLine(ln, &firstIndent)) {
            QStringList chunk;
            qsizetype chars = 0;
            while (i < n) {
                const QString& cur = lines[i];
                if (cur.trimmed().isEmpty()) {
                    // Blank line: continue list only if next non-blank line is a list item or indented continuation.
                    qsizetype next = i + 1;
                    while (next < n && lines[next].trimmed().isEmpty())
                        ++next;
                    int nextIndent = 0;
                    if (next < n && (isListLine(lines[next], &nextIndent) || lines[next].startsWith(u"  "_s) || lines[next].startsWith(u'\t'))) {
                        if (!chunk.isEmpty() && (chunk.size() >= kMaxListChunkLines || chars >= kMaxListChunkChars)
                            && isListLine(lines[next], &nextIndent) && nextIndent <= firstIndent) {
                            pushRich(chunk.join(u'\n'), 0, 4);
                            chunk.clear();
                            chars = 0;
                        } else {
                            chunk.append(QString());
                        }
                        i = next;
                        continue;
                    }
                    break;
                }
                if (isFenceStart(cur, nullptr, nullptr, nullptr) || isAtxHeading(cur) || isHorizontalRule(cur) || isBlockquoteLine(cur))
                    break;
                int curIndent = 0;
                const bool startsItem = isListLine(cur, &curIndent);
                if (startsItem && curIndent <= firstIndent && !chunk.isEmpty()
                    && (chunk.size() >= kMaxListChunkLines || chars >= kMaxListChunkChars)) {
                    pushRich(chunk.join(u'\n'), 0, 4);
                    chunk.clear();
                    chars = 0;
                }
                chunk.append(cur);
                chars += cur.size();
                ++i;
            }
            if (!chunk.isEmpty())
                pushRich(chunk.join(u'\n'), 0, 8);
            continue;
        }

        // 8. Paragraph (or Setext heading)
        QStringList para;
        para.append(ln);
        ++i;
        if (i < n && isSetextUnderline(lines[i])) {
            const int level = lines[i].trimmed().startsWith(u'=') ? 1 : 2;
            para.append(lines[i]);
            ++i;
            const int blockIndex = static_cast<int>(doc.blocks.size());
            pushRich(para.join(u'\n'), 14, 8);
            if (static_cast<std::size_t>(blockIndex) < doc.blocks.size()) {
                const QString title = doc.blocks[static_cast<std::size_t>(blockIndex)].plain.trimmed();
                if (!title.isEmpty())
                    doc.headings.push_back({level, title, blockIndex});
            }
            continue;
        }
        while (i < n) {
            const QString& cur = lines[i];
            if (cur.trimmed().isEmpty() || isRefDefLine[static_cast<std::size_t>(i)] || isHtmlParagraphWrapper(cur)
                || isFenceStart(cur, nullptr, nullptr, nullptr) || isAtxHeading(cur) || isHorizontalRule(cur)
                || isBlockquoteLine(cur) || isListLine(cur) || parseStandaloneImage(cur).has_value()
                || (i + 1 < n && cur.contains(u'|') && isTableSeparator(lines[i + 1])))
                break;
            para.append(cur);
            ++i;
        }
        const QStringList chunks = chunkRichLines(para, kMaxParaChunkLines, kMaxParaChunkChars, QString());
        for (qsizetype c = 0; c < chunks.size(); ++c)
            pushRich(chunks[c], 0, c + 1 == chunks.size() ? 8 : 0);
    }
    return doc;
}

bool styleBlock(QTextDocument& document, const QUrl& base, qreal width, const QHash<QString, QSize>& imageSizes,
    const QColor& link, const QColor& code, const QColor& rule, const QColor& page, qreal line)
{
    return applyBlockStyle(document, base, width, &imageSizes, link, code, rule, page, line, true);
}

void resizeBlockImages(QTextDocument& document, const QUrl& base, qreal width, const QHash<QString, QSize>& imageSizes)
{
    if (width <= 0)
        return;
    QList<std::pair<std::pair<int, int>, QTextCharFormat>> updates;
    for (QTextBlock block = document.begin(); block.isValid(); block = block.next()) {
        for (auto it = block.begin(); !it.atEnd(); ++it) {
            const QTextFragment fragment = it.fragment();
            const QTextCharFormat format = fragment.charFormat();
            if (!format.isImageFormat())
                continue;
            QTextImageFormat image = format.toImageFormat();
            if (!localImageAllowed(base, QUrl(image.name())))
                continue;
            const QSize own = lookupImageSize(imageSizes, base, image.name());
            if (own.isEmpty())
                continue;
            const QSizeF shown = shownImageSize(own, width);
            if (std::abs(image.width() - shown.width()) < 0.5 && std::abs(image.height() - shown.height()) < 0.5)
                continue;
            image.setWidth(shown.width());
            image.setHeight(shown.height());
            updates.append({{fragment.position(), fragment.length()}, image});
        }
    }
    if (updates.isEmpty())
        return;
    QTextCursor cursor(&document);
    cursor.beginEditBlock();
    for (const auto& [at, format] : std::as_const(updates)) {
        cursor.setPosition(at.first);
        cursor.setPosition(at.first + at.second, QTextCursor::KeepAnchor);
        cursor.setCharFormat(format);
    }
    cursor.endEditBlock();
}

void style(QTextDocument& document, const QUrl& base, qreal width, const QColor& link, const QColor& code, const QColor& rule,
    const QColor& page, qreal line)
{
    applyBlockStyle(document, base, width, nullptr, link, code, rule, page, line, false);
}

} // namespace ws::markdownpreview
