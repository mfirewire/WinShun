#include "MarkdownDocument.h"

namespace ws {

MarkdownDocument::MarkdownDocument(QObject* parent)
    : QObject(parent)
{
}

void MarkdownDocument::setTextDocument(QQuickTextDocument* document)
{
    if (m_quick == document)
        return;
    m_quick = document;
    emit textDocumentChanged();
}

markdownpreview::GuardedDocument* MarkdownDocument::guarded()
{
    if (!m_document) {
        m_document = new markdownpreview::GuardedDocument(m_quick ? static_cast<QObject*>(m_quick.data()) : this);
        m_document->setUndoRedoEnabled(false); // read only: nothing to undo
    } else if (m_quick && m_document->parent() != m_quick) {
        m_document->setParent(m_quick);
    }
    return m_document;
}

void MarkdownDocument::install()
{
    if (m_quick && m_quick->textDocument() != guarded())
        m_quick->setTextDocument(m_document);
}

void MarkdownDocument::setContent(const QUrl& base, const QString& markdown)
{
    install();
    guarded()->setBaseUrl(base);
    guarded()->setMarkdown(markdown);
}

} // namespace ws
