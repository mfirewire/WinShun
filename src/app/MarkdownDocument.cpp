#include "MarkdownDocument.h"

namespace ws {

MarkdownDocument::MarkdownDocument(QObject* parent)
    : QObject(parent)
{
    m_document.setUndoRedoEnabled(false); // read only: nothing to undo
}

MarkdownDocument::~MarkdownDocument()
{
    // Detach before the guarded document goes: the TextEdit must not be
    // left holding it.
    if (m_quick && m_quick->textDocument() == &m_document)
        m_quick->setTextDocument(nullptr);
}

void MarkdownDocument::setTextDocument(QQuickTextDocument* document)
{
    if (m_quick == document)
        return;
    m_quick = document;
    emit textDocumentChanged();
}

void MarkdownDocument::install()
{
    if (m_quick && m_quick->textDocument() != &m_document)
        m_quick->setTextDocument(&m_document);
}

void MarkdownDocument::setContent(const QUrl& base, const QString& markdown)
{
    install();
    m_document.setBaseUrl(base);
    m_document.setMarkdown(markdown);
}

} // namespace ws
