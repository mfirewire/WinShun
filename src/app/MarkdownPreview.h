#pragma once

#include <QString>
#include <QTextDocument>

class QColor;
class QUrl;

// A Markdown file shown as it reads (GitHub #691): what the preview's text
// view is given, and what is done to its document afterwards.
namespace ws::markdownpreview {

// Files longer than this stay source: laying one out takes the window's thread.
inline constexpr qsizetype kMostChars = 200'000;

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

// The view's document once it has the source: pictures of the file's folder
// (`base`) no wider than `width`, links in `link`, code on `code`, tables
// ruled in `rule` over `page`, their lines `line` thick (ws::ruleTable).
void style(QTextDocument& document, const QUrl& base, qreal width, const QColor& link, const QColor& code, const QColor& rule,
    const QColor& page, qreal line);

} // namespace ws::markdownpreview
