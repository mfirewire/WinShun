#pragma once

#include <QHash>
#include <QImage>
#include <QList>
#include <QSize>
#include <QString>
#include <QTextDocument>
#include <QUrl>

#include <vector>

class QColor;

// A Markdown file shown as it reads (GitHub #691): parsed on FilePreview's
// background worker thread into virtualized logical blocks so long documents
// with tables and local images open in milliseconds and resize/scroll
// smoothly at display refresh rate without stalling the GUI thread. Only
// pictures from the file's own folder are ever read (localImageAllowed).
namespace ws::markdownpreview {

// Same 1 MiB ceiling as FilePreview::kTextBytes: virtualized blocks only lay
// out the ~10-20 visible items, so large documents stay smooth.
inline constexpr qsizetype kMostChars = 1'000'000;

enum class BlockKind : int {
    Rich = 0, // heading, paragraph, list, blockquote or table (Markdown in a guarded document)
    Code = 1, // fenced code block (monospace card)
    Image = 2, // standalone local image (async QML Image)
    Rule = 3, // horizontal rule (--- / *** / ___)
};

struct Block {
    BlockKind kind = BlockKind::Rich;
    QString text; // Rich: self-contained Markdown chunk; Code: raw code; Image: alt text
    QString plain; // rendered plain text for off-screen cross-block copy
    QString language; // Code: optional fence language tag
    QList<int> codeSpans; // Code: flat [start, length, syntax::Kind] spans across the slice (#843)
    QUrl imageUrl; // Image: resolved local file URL, or a structured document's
                   // picture under the preview's image scheme (FilePreview)
    QSize imageSize; // Image: natural/hinted pixel size read off the GUI thread
    QImage image; // Image: a structured document's decoded picture, when it has one
    qreal topGap = 0; // logical px spacing above this block
    qreal bottomGap = 8; // logical px spacing below this block
};

struct Heading {
    int level = 1; // 1..6
    QString title;
    int blockIndex = 0;
};

struct Document {
    QString cleaned; // source with remote images stripped
    std::vector<Block> blocks;
    std::vector<Heading> headings; // ATX / Setext headings in document order (#843)
    // Header-only local image sizes pre-read on the worker thread for any inline
    // images inside Rich blocks, keyed by both raw src and resolved local path.
    QHash<QString, QSize> imageSizes;
};

// Whether an image `url` in a file in folder `base` (a file: URL of the
// folder) may be read from disk. Only a relative path that stays inside
// `base` (subfolders included), or a file: URL inside it: a parent-relative
// path, an absolute path, a UNC share, any other scheme or host, and an
// entity- or percent-encoded spelling of any of those are refused, as is a
// path whose canonical form leaves `base` through a junction or symlink.
// Looking at a file must not fetch anything, from the internet or a share.
bool localImageAllowed(const QUrl& base, const QUrl& url);

// The source with no picture from the internet, each in its place as its own
// words: looking at a file must not fetch anything. Display only: the
// document below is what actually keeps a picture out.
QString withoutRemoteImages(const QString& source);

// The preview's document: an image is loaded only when localImageAllowed
// says so for the document's base URL, and no other resource at all (a
// stylesheet the file names is not fetched either). `blocked` counts the
// images refused, for the tests.
class GuardedDocument : public QTextDocument {
public:
    using QTextDocument::QTextDocument;

    int blocked() const { return m_blocked; }
    QVariant loadResource(int type, const QUrl& name) override;

private:
    int m_blocked = 0;
};

// Background-thread preparation: strips remote images, splits into virtualized
// blocks, preserves reference links, pre-reads local image header dimensions,
// and computes plain text per block.
Document prepare(const QString& source, const QUrl& base);

// Styles one small Rich block's QTextDocument on the GUI thread (called only
// when text, theme colors, or ruleWidth change — not on width changes). Uses
// `imageSizes` so it never performs disk I/O on the GUI thread.
// Returns true if the block contains any inline image that needs width updates.
bool styleBlock(QTextDocument& document, const QUrl& base, qreal width, const QHash<QString, QSize>& imageSizes,
    const QColor& link, const QColor& code, const QColor& rule, const QColor& page, qreal line);

// Width-only update for the rare Rich block containing inline images.
void resizeBlockImages(QTextDocument& document, const QUrl& base, qreal width, const QHash<QString, QSize>& imageSizes);

// Legacy single-document entry point (kept for direct callers/tests).
void style(QTextDocument& document, const QUrl& base, qreal width, const QColor& link, const QColor& code, const QColor& rule,
    const QColor& page, qreal line);

} // namespace ws::markdownpreview
