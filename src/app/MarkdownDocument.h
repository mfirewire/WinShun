#pragma once

#include "MarkdownPreview.h"

#include <QObject>
#include <QPointer>
#include <QQuickTextDocument>
#include <QString>
#include <QUrl>
#include <QtQml/qqmlregistration.h>

namespace ws {

// A Markdown preview's document, guarded (MarkdownPreview.h): one per
// PreviewBody, a child of its TextEdit. The TextEdit never gets the source
// as its text (that would lay it out in the TextEdit's own document, which
// loads whatever the file names); this installs the guarded document first
// and only then gives it the source, so the first layout is guarded too.
//
// The guarded document is owned by the QQuickTextDocument it is installed
// in, the way that object's own document is, and this helper never detaches
// it on the way out: a whole PreviewBody goes together, and detaching from
// the destructor emits into a TextEdit that may already be destructing
// (tst_previewinteractions segfaulted there). If the installed document is
// replaced behind this helper's back, the next setContent makes and installs
// a fresh guarded one.
class MarkdownDocument : public QObject {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(QQuickTextDocument* textDocument READ textDocument WRITE setTextDocument NOTIFY textDocumentChanged FINAL)

public:
    explicit MarkdownDocument(QObject* parent = nullptr);

    QQuickTextDocument* textDocument() const { return m_quick; }
    void setTextDocument(QQuickTextDocument* document);

    // The guarded document into the TextEdit, before any source is given.
    Q_INVOKABLE void install();
    // The source into the guarded document, its folder first so relative
    // pictures resolve (and are judged) against it. Never the TextEdit's
    // text.
    Q_INVOKABLE void setContent(const QUrl& base, const QString& markdown);

signals:
    void textDocumentChanged();

private:
    markdownpreview::GuardedDocument* guarded();

    QPointer<QQuickTextDocument> m_quick;
    QPointer<markdownpreview::GuardedDocument> m_document;
};

} // namespace ws
