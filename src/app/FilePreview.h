#pragma once

#include <QDeadlineTimer>
#include <QElapsedTimer>
#include <QImage>
#include <QMutex>
#include <QObject>
#include <QPointer>
#include <QQuickImageProvider>
#include <QQuickTextDocument>
#include <QQuickWindow>
#include <QRect>
#include <QSet>
#include <QSize>
#include <QStringList>
#include <QStringListModel>
#include <QTimer>
#include <QUrl>
#include <QUuid>
#include <QVector>
#include <QtQml/qqmlregistration.h>

#include "ContentTable.h"
#include "HexRows.h"
#include "MarkdownPreview.h"
#include "ArchiveRows.h"
#include "PdfPageModel.h"
#include "PreviewRows.h"
#include "PictureFile.h"
#include "PreviewPlacement.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

class QQmlEngine;
class QQuickItem;
class QScreen;
class QWindow;
using HWND = struct HWND__*;

namespace ws {

class ComWorker;
class PreviewHost;
namespace preview {
struct SpreadsheetProbe;
}
namespace extpreview {
enum class Engine;
}

// A look at a result's file without opening it (Alt+P on a row, 预览 in its
// menu; the forum's #157, #162, #225): QuickLook (QL-Win) or Seer when one of
// them runs in the background and the settings leave it to them (预览方式:
// 自动), else Win顺's own window (PreviewWindow.qml): a picture (Windows
// Imaging Component decodes it, any format Windows reads), a video or a
// sound file (played by Windows' media engine, VideoView), the start of a
// text file (decoded as the content search decodes), a PDF drawn page by
// page here (PdfPageModel, GitHub #813), and by default a built-in face of
// everything a preview handler would draw (a document's text, a spreadsheet's
// cells, a font's specimen, a mail's body, else what is known of the file),
// the handler Explorer's preview pane uses (PreviewHost) one click away
// （原样预览）; a folder, its icon and what it holds.
//
// The launcher stays open and keeps the keyboard (the window never takes
// the focus): Alt+P again or the × closes the preview (Esc closes the
// launcher, and the preview comes back with it), the arrows show the next
// row's file in it (follow). Reading the file is never done on the GUI
// thread; a newer request makes an older one's result go unseen.
class FilePreview : public QObject {
    Q_OBJECT
    QML_ELEMENT
    friend struct preview::SpreadsheetProbe;
    QML_UNCREATABLE("Provided by the application")
    Q_PROPERTY(Kind kind READ kind NOTIFY contentChanged FINAL)
    Q_PROPERTY(QString name READ name NOTIFY contentChanged FINAL)
    Q_PROPERTY(QString path READ path NOTIFY contentChanged FINAL)
    Q_PROPERTY(QString iconUrl READ iconUrl NOTIFY contentChanged FINAL)
    // A line under the name: the type, the size, when written, and per kind
    // the picture's size, the text's encoding ("UTF-8 · 120 行"), …
    Q_PROPERTY(QString summary READ summary NOTIFY contentChanged FINAL)
    // Picture: the decoded picture (pixels); Facts: a thumbnail or the icon;
    // Handler: likewise, under the handler's window until that has drawn.
    Q_PROPERTY(QString imageUrl READ imageUrl NOTIFY contentChanged FINAL)
    Q_PROPERTY(QSize imageSize READ imageSize NOTIFY contentChanged FINAL)
    // Text: a line a row, long ones in pieces (lineNumberAt: 0 for a piece
    // that goes on from the row before).
    Q_PROPERTY(QStringListModel* lines READ lines CONSTANT FINAL)
    Q_PROPERTY(int lineCount READ lineCount NOTIFY contentChanged FINAL)
    // Text (GitHub #291): changes with the text, for what QML asks row by
    // row (spansAt, marksAt); the first row with a word searched for in it
    // (-1: none), which the view brings into sight.
    Q_PROPERTY(int revision READ revision NOTIFY contentChanged FINAL)
    // Text: a code file's symbols for the outline beside its lines
    // (title, indent, row …), heuristic; empty for other kinds.
    Q_PROPERTY(QVariantList codeSymbols READ codeSymbols NOTIFY contentChanged FINAL)
    Q_PROPERTY(int firstMarkRow READ firstMarkRow NOTIFY contentChanged FINAL)
    // Facts: label, value, label, value …
    Q_PROPERTY(QStringList facts READ facts NOTIFY contentChanged FINAL)
    Q_PROPERTY(QString message READ message NOTIFY contentChanged FINAL) // Message: why nothing shows
    Q_PROPERTY(bool slow READ slow NOTIFY slowChanged FINAL) // Loading for a moment already
    // Loading for seconds (GitHub #307): the place the file is in does not
    // answer (a share gone, a disk asleep, a program holding the read back).
    Q_PROPERTY(bool stalled READ stalled NOTIFY slowChanged FINAL)
    // The window as large as the screen lets it be instead of the size the
    // file would like (enlargedPreview): the key in its header, a double
    // click on the header. Kept from one file to the next, and by whoever
    // owns it from one run to the next.
    Q_PROPERTY(bool enlarged READ enlarged WRITE setEnlarged NOTIFY enlargedChanged FINAL)
    // A document shown without its formatting (its text, or only what is
    // known of it): why, which PreviewBody says under it.
    Q_PROPERTY(Plain plain READ plain NOTIFY contentChanged FINAL)
    // Specific reason when plain === HandlerFailed or NoHandler (what failed and what to do).
    Q_PROPERTY(QString plainNote READ plainNote NOTIFY contentChanged FINAL)
    // A Markdown file (GitHub #691): shown laid out unless its user chose
    // the source (toggleMarkdownSource) or words searched for are in it
    // (the source's lines mark them); `markdown`: it can be laid out.
    Q_PROPERTY(bool markdown READ markdown NOTIFY contentChanged FINAL)
    Q_PROPERTY(bool markdownRendered READ markdownRendered NOTIFY contentChanged FINAL)
    Q_PROPERTY(QString markdownText READ markdownText NOTIFY contentChanged FINAL)
    Q_PROPERTY(QUrl markdownBase READ markdownBase NOTIFY contentChanged FINAL) // its folder
    Q_PROPERTY(int markdownBlockCount READ markdownBlockCount NOTIFY contentChanged FINAL)
    Q_PROPERTY(QVariantList markdownHeadings READ markdownHeadings NOTIFY contentChanged FINAL)
    Q_PROPERTY(bool markdownOutline READ markdownOutline NOTIFY markdownOutlineChanged FINAL)
    // A document's structure (an EPUB's chapters, a Word document's headings) shown on the
    // Markdown face: no source to toggle to, the outline is its headings.
    Q_PROPERTY(bool structDocument READ structDocument NOTIFY contentChanged FINAL)
    // Archive (GitHub #739): the tree of what is inside it, a folder a click
    // opens or closes (toggleArchiveFolder); what the archive holds in all
    // ("3 个文件夹，12 个文件 · 解压后 4.1 MB"); and what is not all there is
    // to say of it (cut short, names hidden, a password). An archive inside
    // it is listed in its place, one level in, and its members shown the
    // same way; the summary and note are the list shown's (the inner
    // archive's while its list or a member of it shows).
    Q_PROPERTY(QAbstractItemModel* archiveRows READ archiveRows CONSTANT FINAL)
    Q_PROPERTY(QString archiveSummary READ archiveSummary NOTIFY contentChanged FINAL)
    Q_PROPERTY(QString archiveNote READ archiveNote NOTIFY contentChanged FINAL)
    // A file inside the archive, shown in the list's place (openArchiveMember):
    // which of its members (-1: the outer list, or a folder's tree), how
    // many there are to step through (every file row of the tree, in its
    // order), and its name. The inner archive's list itself counts as its
    // member shown -- the bar steps the outer archive's members from it,
    // and there is no 打开 for it -- so these read the member the bar is
    // about, at either level. The face is the kind's own (a picture,
    // text, a table, its facts); the list is kept under it, its scroll
    // place too, for closeArchiveMember.
    Q_PROPERTY(int archiveMember READ archiveMember NOTIFY archiveMemberChanged FINAL)
    Q_PROPERTY(int archiveMemberCount READ archiveMemberCount NOTIFY archiveMemberChanged FINAL)
    Q_PROPERTY(QString archiveMemberName READ archiveMemberName NOTIFY archiveMemberChanged FINAL)
    // Changes when a new archive's list is shown (not on a member's return):
    // the list's scroll place is reset then, and only then.
    Q_PROPERTY(int archiveRevision READ archiveRevision NOTIFY archiveRevisionChanged FINAL)
    // The outer list's scroll place, given back when the inner archive's
    // list is left for it: archiveScrollSerial changes then, and only
    // then, and the list is put at archiveScrollY.
    Q_PROPERTY(qreal archiveScrollY READ archiveScrollY NOTIFY archiveScrollSerialChanged FINAL)
    Q_PROPERTY(int archiveScrollSerial READ archiveScrollSerial NOTIFY archiveScrollSerialChanged FINAL)
    // Pages (GitHub #813): a PDF's, laid out for PdfPreview.qml. `paged`: it is
    // one shown so, or its text in place of them (togglePages).
    Q_PROPERTY(ws::PdfPageModel* pages READ pages CONSTANT FINAL)
    Q_PROPERTY(bool paged READ paged NOTIFY contentChanged FINAL)
    // A print-replica book (.azw4): its pages, but no text face to
    // toggle to (the PDF inside it is not extracted as text).
    Q_PROPERTY(bool ebookPdf READ ebookPdf NOTIFY contentChanged FINAL)
    Q_PROPERTY(bool spreadsheet READ spreadsheet NOTIFY contentChanged FINAL)
    Q_PROPERTY(bool delimited READ delimited NOTIFY contentChanged FINAL)
    Q_PROPERTY(bool hasHandler READ hasHandler NOTIFY contentChanged FINAL)
    Q_PROPERTY(bool fromInternet READ fromInternet NOTIFY contentChanged FINAL)
    Q_PROPERTY(bool tableMode READ tableMode NOTIFY contentChanged FINAL)
    // A file whose handler's face is one click away, never the default
    // (toggleHandler): a Word/slides/RTF/EPUB document's extracted text, a
    // font's specimen, a sound file playing, a mail's headers and body, or
    // only what is known of it (an Outlook .msg, any other kind a handler
    // is registered for). handlerMode: the handler's face is the one shown.
    Q_PROPERTY(bool switchable READ switchable NOTIFY contentChanged FINAL)
    Q_PROPERTY(bool handlerMode READ handlerMode NOTIFY contentChanged FINAL)
    // A web page (html/htm): its structure by default, its source one
    // click away (toggleSource) -- both built in, never a handler's.
    // An .svg likewise: drawn as a picture by default (in the document
    // reader's process, over a checkerboard where it is transparent),
    // its source one click away, and words searched for put the source
    // first so their marks have somewhere to show.
    // sourceMode: the source face is the one shown (or the other face
    // could not be made and the source is, the way back still there).
    Q_PROPERTY(bool html READ html NOTIFY contentChanged FINAL)
    Q_PROPERTY(bool svg READ svg NOTIFY contentChanged FINAL)
    Q_PROPERTY(bool sourceMode READ sourceMode NOTIFY contentChanged FINAL)
    // A text file with a second built-in face (toggleRows): a
    // .json/.jsonc/.yaml/.yml tree or a subtitle's timeline, parsed in
    // the document reader's process, its text one click away -- both
    // built in, never a handler's, and the choice is not remembered.
    // rowsMode: the rows face is the one shown (not: its text is, the
    // way back still there). subtitle: the rows are a timeline.
    Q_PROPERTY(bool rowsFile READ rowsFile NOTIFY contentChanged FINAL)
    Q_PROPERTY(bool rowsMode READ rowsMode NOTIFY contentChanged FINAL)
    Q_PROPERTY(bool subtitle READ subtitle NOTIFY contentChanged FINAL)
    Q_PROPERTY(QAbstractItemModel* previewRows READ previewRows CONSTANT FINAL)
    Q_PROPERTY(ws::ContentTableModel* tableModel READ tableModel NOTIFY contentChanged FINAL)
    Q_PROPERTY(QStringList sheetNames READ sheetNames NOTIFY contentChanged FINAL)
    // A font collection's faces (showFontFace draws another's specimen);
    // empty for anything else, one name for a single-face font.
    Q_PROPERTY(QStringList fontFaces READ fontFaces NOTIFY contentChanged FINAL)
    Q_PROPERTY(int fontFaceIndex READ fontFaceIndex NOTIFY contentChanged FINAL)
    // A binary file's read-only hex dump (GitHub #895): hexAvailable, the
    // header's Hex/Info toggle is there; hexMode, the dump is the face shown.
    Q_PROPERTY(ws::HexRows* hexRows READ hexRows CONSTANT FINAL)
    Q_PROPERTY(bool hexAvailable READ hexAvailable NOTIFY contentChanged FINAL)
    Q_PROPERTY(bool hexMode READ hexMode NOTIFY contentChanged FINAL)
    // Sidebar page thumbnails for multi-page PDFs (togglePdfThumbnails), kept
    // across previews; auto-hidden when the preview area is too narrow.
    Q_PROPERTY(bool pdfThumbnails READ pdfThumbnails NOTIFY pdfThumbnailsChanged FINAL)
    // Text: the row the view begins at (the page its user was at); -1: the first.
    Q_PROPERTY(int startRow READ startRow NOTIFY contentChanged FINAL)
    // Ctrl+A / 复制全部 (GitHub #755): the face shown has text to take whole
    // (the lines, the laid-out blocks, the hex dump, the table's sheet, the
    // rows and the archive list as shown, the facts), and all of it is the
    // pick now. Their own signal: contentChanged would reset the view.
    Q_PROPERTY(bool hasSelectableText READ hasSelectableText NOTIFY selectableChanged FINAL)
    Q_PROPERTY(bool allSelected READ allSelected NOTIFY selectionChanged FINAL)

public:
    // Audio: played as a Video is, its cover (imageUrl, if it has one) and
    // its title, artist and album (facts) where a video's picture would be.
    // Hex: a binary file's read-only dump (GitHub #895), at the end so the
    // kinds before it keep their numbers.
    enum Kind { Loading, Picture, Text, Handler, Facts, Message, Video, Archive, Pages, Table, Audio, Rows, Hex };
    Q_ENUM(Kind)
    // Formatted: nothing to say. NoHandler: nothing on this PC draws its
    // kind. HandlerFailed: what does would not, this time. FromInternet:
    // downloaded, so not handed to it until unblocked (showFormatted).
    // StaysLocked: it could not be unblocked.
    enum Plain { Formatted, NoHandler, HandlerFailed, FromInternet, StaysLocked };
    Q_ENUM(Plain)
    // A text face the pointer can be in (setPointerInText): PreviewBody's
    // overlays report by face, so one face's overlay letting go cannot clear
    // the next face's report when they change places under a still pointer.
    enum TextFace { LinesFace, MarkdownFace, HexFace, TableFace, RowsFace, ArchiveFace, FactsFace };
    Q_ENUM(TextFace)

    struct Item {
        QString path; // the file; a plugin's row with none of its own: that row's (winshun-plugin:…)
        QString name;
        bool isDir = false;
        // A plugin's details in place of a file (GitHub #202): its text, or
        // why there is none (yet).
        std::shared_ptr<const QString> text;
        QString message;
        // The words searched for, marked in a text file's lines (GitHub #291).
        QStringList words;
        // Path inside path's archive (Explorer's virtual entry), never a
        // file-system path; empty: path itself.
        QString archiveMember;
        bool inPlace() const { return text || !message.isEmpty(); }
        bool same(const Item& other) const
        {
            // The member exactly: two members differing only in case are
            // two members, and moving between them in Explorer reloads.
            return path.compare(other.path, Qt::CaseInsensitive) == 0 && text == other.text && message == other.message
                && words == other.words && archiveMember == other.archiveMember;
        }
    };

    explicit FilePreview(QObject* parent = nullptr);
    ~FilePreview() override;

    // Shown inside another window's page (the search panel's 预览 tab,
    // GitHub #224) rather than a window of its own: never QuickLook or
    // Seer, no window made or placed; a document's handler goes over the
    // area of the page it is given (setHandlerArea), in that page's window.
    // Its pictures under "image://<scheme>/".
    explicit FilePreview(QString imageScheme, bool embedded, QObject* parent = nullptr);

    // The app's part: the window (made the first time it is wanted, with
    // its frame ready), the launcher it goes beside, the settings.
    void setWindowFactory(std::function<QQuickWindow*()> factory) { m_makeWindow = std::move(factory); }
    void setLauncherWindow(QWindow* launcher);
    // The launcher went over every other window, or back among them: its
    // window goes with it, beside (or over) the launcher as before.
    void restack();
    // A window of its own with no launcher to go by (空格预览, QuickLook):
    // centred on `screen`, larger than beside the search box, and where its
    // user drags it for as long as it stays open.
    void setStandalone(QScreen* screen);
    void setBuiltInOnly(bool on) { m_builtInOnly = on || m_embedded; } // 预览方式: 内置
    void setDark(bool dark);
    // Text files besides the usual ones (the content search's kinds).
    void setTextExtensions(QStringList extensions);

    bool isOpen() const { return m_open; }
    // A file shown now would go to QuickLook or Seer (预览方式 自动, one runs).
    bool showsElsewhere() const;
    // Shown in QuickLook or Seer, which the user closed there (its own
    // Space or Esc, a click): no longer open here either. Not every key
    // (Seer is asked through a message), only when it matters: Alt+P, Esc.
    void forgetClosedExternal();
    bool isShowing(const QString& path) const;
    // A file asked for and not on the screen yet. What was there before it
    // stays meanwhile (kind, name and the rest are what is drawn), for a
    // moment: then the window says it is reading (Loading).
    bool reading() const { return m_reading; }
    void show(const Item& item);
    // Open: the current row's file now (none: a row that is not a file).
    void follow(const std::optional<Item>& item);
    // The pointer went on to another row: a followed file's handler that has
    // not started yet waits again (load).
    void postponeHandler();
    Q_INVOKABLE void close();
    // The × in the header: closes, and says so (the launcher then does not
    // bring the preview back the next time it opens).
    Q_INVOKABLE void closeByUser();
    // The window in front belongs to the preview (ours, or the external
    // previewer's): the launcher is not to go for that.
    bool ownsForeground() const;
    bool foregroundIsOurs() const; // ...and it is a window of Win顺's own (handed back to the launcher)
    // That window is the preview's (a click on it is not a click elsewhere).
    bool owns(HWND window) const;
    QQuickWindow* window() const { return m_window; }

    Kind kind() const { return m_kind; }
    QString name() const { return archiveMember() >= 0 ? archiveMemberName() : m_shown.name; }
    QString path() const { return m_shown.path; }
    QString iconUrl() const;
    QString summary() const { return m_summary; }
    QString imageUrl() const { return m_imageUrl; }
    QSize imageSize() const { return m_imageSize; }
    QStringListModel* lines() { return &m_lines; }
    int lineCount() const { return m_lineCount; }
    Q_INVOKABLE int lineNumberAt(int row) const { return row >= 0 && row < m_lineNumbers.size() ? m_lineNumbers[row] : 0; }
    Q_INVOKABLE QString lineAt(int row) const { return m_lines.stringList().value(row); }
    // A row's colours (start, length, syntax::Kind …) and where the words
    // searched for are in it (start, length …): LineHighlighter draws them.
    Q_INVOKABLE QList<int> spansAt(int row) const { return m_spans.value(row); }
    Q_INVOKABLE QList<int> marksAt(int row) const { return m_marks.value(row); }
    // A row's whole-line kind (syntax::LineRole: a log level, a diff
    // line), 0 for none.
    Q_INVOKABLE int roleAt(int row) const { return m_roles.value(row); }
    QVariantList codeSymbols() const { return m_codeSymbols; }
    int revision() const { return m_revision; }
    int firstMarkRow() const { return m_firstMarkRow; }
    // The text picked with the mouse, from a position in a row to one in a
    // later row (the window draws it); selectedText: as in the file, pieces
    // of one long line joined again. Gone with the content.
    Q_INVOKABLE void setSelection(int fromRow, int fromPos, int toRow, int toPos);
    Q_INVOKABLE QString selectedText() const;
    bool hasSelection() const { return !m_picked.isEmpty() || m_selFromRow != m_selToRow || m_selFromPos != m_selToPos; }
    // All of the text shown, taken whole (Ctrl+A, GitHub #755): the lines
    // first to last, the laid-out blocks' plain words joined, the hex dump's
    // rows, the table's current sheet as TSV, the rows and the archive list
    // as shown (folded-away rows are not in it), the facts label and value
    // a line -- what is loaded and shown, never the file read again. False
    // when the face has none (a picture, a PDF's pages, QuickLook's or
    // Seer's window instead of ours): the key then stays its owner's.
    // selectAllRequested tells PreviewBody to draw the whole pick.
    bool hasSelectableText() const;
    bool allSelected() const;
    Q_INVOKABLE bool selectAll();
    Q_INVOKABLE QString allText() const;
    Q_INVOKABLE bool copyAllText() const; // 复制全部: allText to the clipboard; false: none
    Q_INVOKABLE bool copySelection() const; // the pick to the clipboard; false: none
    // Whether Ctrl+A is the preview's to take (the hosts ask): its user has
    // clicked or dragged in the text (markTextInteracted, kept until a host
    // clears it -- a row moved to, words typed, another target clicked), or
    // the pointer rests in the text face now (setPointerInText, by face).
    // A pick alone does not count: cleared of the click, Ctrl+A is the
    // list's again even while the pick still shows.
    Q_INVOKABLE void markTextInteracted() { m_textInteracted = true; }
    Q_INVOKABLE void setPointerInText(TextFace face, bool hovered);
    Q_INVOKABLE bool textInteracted() const { return m_textInteracted || pointerInText(); }
    bool pointerInText() const { return !m_pointerFaces.isEmpty(); }
    bool interactedWithText() const { return m_textInteracted; } // the click alone, for the launcher's gate
    Q_INVOKABLE void clearTextInteracted() { m_textInteracted = false; }
    bool markdown() const { return m_kind == Text && !m_markdownDoc.blocks.empty() && m_firstMarkRow < 0; }
    bool markdownRendered() const { return markdown() && (m_structDocument || !s_markdownSource); }
    bool structDocument() const { return m_structDocument; }
    QString markdownText() const { return markdownRendered() ? m_markdownDoc.cleaned : QString(); }
    QUrl markdownBase() const { return m_markdownBase; }
    int markdownBlockCount() const { return markdownRendered() ? static_cast<int>(m_markdownDoc.blocks.size()) : 0; }
    QVariantList markdownHeadings() const;
    bool markdownOutline() const { return s_markdownOutline; }
    Q_INVOKABLE void toggleMarkdownOutline();
    static void setMarkdownOutline(bool on, std::function<void(bool)> keep);
    Q_INVOKABLE int markdownBlockKind(int index) const;
    Q_INVOKABLE QString markdownBlockText(int index) const;
    Q_INVOKABLE QList<int> markdownBlockSpans(int index) const;
    Q_INVOKABLE QUrl markdownBlockImageUrl(int index) const;
    Q_INVOKABLE QSize markdownBlockImageSize(int index) const;
    Q_INVOKABLE qreal markdownBlockTopGap(int index) const;
    Q_INVOKABLE qreal markdownBlockBottomGap(int index) const;
    // The source instead, or laid out again: every preview's from then on.
    Q_INVOKABLE void toggleMarkdownSource();
    // Kept by the app: what was chosen last, and where a new choice goes.
    static void setMarkdownSource(bool source, std::function<void(bool)> keep);
    // The words picked in the laid out view (Ctrl+C and the header's 复制).
    Q_INVOKABLE void setPickedText(const QString& text);
    // A pick across the laid-out blocks (PreviewBody's drag): the words from
    // one block position to another, first/last slices as the view read them.
    Q_INVOKABLE void setMarkdownSelection(int fromBlock, int fromPos, int toBlock, int toPos,
        const QString& firstText = {}, const QString& lastText = {});
    // One Rich block's guarded document styled / its inline pictures resized
    // (the document after MarkdownDocument install()+setContent()).
    Q_INVOKABLE bool styleMarkdownBlock(QQuickTextDocument* document, qreal width, const QColor& link, const QColor& code,
        const QColor& rule, const QColor& page, qreal line) const;
    Q_INVOKABLE void resizeMarkdownBlockImages(QQuickTextDocument* document, qreal width) const;
    Q_INVOKABLE void styleMarkdown(QQuickTextDocument* document, qreal width, const QColor& link, const QColor& code,
        const QColor& rule, const QColor& page, qreal line) const;
    // A link clicked in it: a web or mail address is opened, nothing else.
    Q_INVOKABLE void openLink(const QString& link) const;
    QAbstractItemModel* archiveRows() { return &m_archive; }
    QString archiveSummary() const { return m_archiveFrames.isEmpty() ? QString() : m_archiveFrames.last().summary; }
    QString archiveNote() const { return m_archiveFrames.isEmpty() ? QString() : m_archiveFrames.last().note; }
    Q_INVOKABLE void toggleArchiveFolder(int row);
    int archiveMember() const
    {
        const ArchiveFrame* frame = archiveContext();
        return frame ? frame->member : -1;
    }
    int archiveMemberCount() const
    {
        if (!m_archiveLive || m_archiveFrames.isEmpty())
            return 0;
        const ArchiveFrame& top = m_archiveFrames.last();
        const ArchiveFrame& frame = top.member >= 0 || m_archiveFrames.size() == 1 ? top : m_archiveFrames.first();
        return static_cast<int>(frame.members.size());
    }
    QString archiveMemberName() const
    {
        const ArchiveFrame* frame = archiveContext();
        return frame && frame->member >= 0 && frame->member < frame->members.size()
            ? frame->members[frame->member].name
            : QString();
    }
    // The member `member` of the list shown (ArchiveRows::Row::member), in
    // the list's place -- an archive member's own list, one level in;
    // closeArchiveMember: back a level (a member to its list, the inner
    // list to the outer); stepArchiveMember: the one before or after the
    // member the bar is about (clamped, never round; from the inner list,
    // the outer archive's next member).
    Q_INVOKABLE void openArchiveMember(int member);
    Q_INVOKABLE void closeArchiveMember();
    Q_INVOKABLE void stepArchiveMember(int step);
    int archiveRevision() const { return m_archiveRevision; }
    qreal archiveScrollY() const { return m_archiveScrollY; }
    int archiveScrollSerial() const { return m_archiveScrollSerial; }
    // The list shown was scrolled to `y`: kept for the return to it.
    Q_INVOKABLE void noteArchiveScroll(qreal y);
    PdfPageModel* pages() { return &m_pages; }
    bool paged() const { return m_kind == Pages || m_pagesAsText; }
    bool ebookPdf() const { return m_ebookPdf; }
    bool pdfThumbnails() const { return s_pdfThumbnails; }
    Q_INVOKABLE void togglePdfThumbnails();
    static void setPdfThumbnails(bool on, std::function<void(bool)> keep);
    int startRow() const { return m_startRow; }
    // A PDF's text instead of its pages (to pick and copy), from the page it
    // is at; or its pages again, at that one. For as long as it is the file shown.
    Q_INVOKABLE void togglePages();
    bool spreadsheet() const { return m_spreadsheet; }
    bool delimited() const { return m_delimited; }
    bool hasHandler() const { return m_hasHandler; }
    bool fromInternet() const { return m_fromInternet; }
    bool tableMode() const { return m_tableMode; }
    ContentTableModel* tableModel() const { return m_table.get(); }
    QStringList sheetNames() const;
    Q_INVOKABLE void toggleTable();
    bool switchable() const { return m_switchable; }
    bool handlerMode() const { return m_handlerMode; }
    Q_INVOKABLE void toggleHandler();
    bool html() const { return m_html; }
    bool svg() const { return m_svg; }
    bool sourceMode() const { return m_sourceMode; }
    Q_INVOKABLE void toggleSource();
    bool rowsFile() const { return m_rowsFile; }
    bool rowsMode() const { return m_rowsMode; }
    bool subtitle() const { return m_subtitle; }
    QAbstractItemModel* previewRows() { return &m_previewRows; }
    Q_INVOKABLE void toggleRows();
    Q_INVOKABLE void togglePreviewRow(int row);
    // The sound file shown would not play (no decoder for it here, or it is
    // damaged): what is known of it instead, the handler a click away. The
    // engine is the QML item's (AudioPreview), so it says so from there.
    Q_INVOKABLE void audioFailed();
    Q_INVOKABLE void showSheet(int sheet);
    QStringList fontFaces() const { return m_fontFaces; }
    int fontFaceIndex() const { return m_fontFaceIndex; }
    Q_INVOKABLE void showFontFace(int face);
    Q_INVOKABLE void copyTableRow(int row, bool withHeader) const;
    Q_INVOKABLE void copyTableColumn(int column) const;
    HexRows* hexRows() { return &m_hex; }
    bool hexAvailable() const { return m_hexAvailable; }
    bool hexMode() const { return m_hexMode; }
    Q_INVOKABLE void toggleHex();
    Q_INVOKABLE QString hexRowAt(int row) const { return m_hex.rowText(row); }
    Q_INVOKABLE QList<int> hexSpansAt(int row) const { return m_hex.spansAt(row); }
    QStringList facts() const { return m_facts; }
    QString message() const { return m_message; }
    bool slow() const { return m_slow; }
    bool stalled() const { return m_stalled; }
    bool enlarged() const { return m_enlarged; }
    void setEnlarged(bool on);
    Q_INVOKABLE void toggleEnlarged() { setEnlarged(!m_enlarged); }
    // What the window has under the content (空格预览's hint, logical px): a
    // window sized to a file (placeCentred) is that much taller.
    Q_INVOKABLE void setFooterHeight(int height) { m_footerHeight = height; }
    // The size its user dragged the window to at an edge (GitHub #186; kept
    // by the window's owner, SavedWindowSize): the window's for every file
    // from then on, as much of it as there is room for beside the launcher,
    // in place of the size each file would like. Empty: none. Enlarged still
    // goes over it, and comes back to it.
    void setUserSize(QSize size);
    QSize userSize() const { return m_userSize; }

    Q_INVOKABLE void openFile(); // 打开 in the header: as Enter on the row
    Plain plain() const { return m_plain; }
    QString plainNote() const { return m_plainNote; }
    // The button under it: the downloaded file unblocked and drawn, or the
    // handler that failed asked once more.
    Q_INVOKABLE void showFormatted();
    // The content area, where a preview handler draws (PreviewBody.qml).
    Q_INVOKABLE void setHandlerArea(QQuickItem* area);
    // Detached HoverTip host for header buttons above a native PreviewHost (#833).
    Q_INVOKABLE QRectF screenArea(QPointF globalPos) const;
    Q_INVOKABLE void prepareMenuWindow(QWindow* menu) const;
    // The window holding the area moved: the handler's window goes along.
    void placeHandler();
    // Where a handler draws on the screen now (physical), if one does.
    std::optional<QRect> handlerRect() const;

    // Gives `engine` its pictures, "image://<scheme>/<n>" (the picture, or the
    // thumbnail, of the file shown) and "image://<scheme>-pages/…" (a PDF's
    // pages), in place of another preview's by that name.
    void addImageProviders(QQmlEngine* engine);

    // For the checks: called on the reading thread with each file's path
    // before it is read (one that does not return is a place that does not
    // answer).
    static void setReadProbe(std::function<void(const QString& path)> probe);

signals:
    void contentChanged();
    void archiveMemberChanged();
    void archiveRevisionChanged();
    void archiveScrollSerialChanged();
    void pdfThumbnailsChanged();
    void markdownOutlineChanged();
    void slowChanged();
    void enlargedChanged();
    void selectionChanged(); // text picked, or none any more (hasSelection, allSelected)
    void selectableChanged(); // hasSelectableText may be another now
    void selectAllRequested(); // selectAll took it: PreviewBody draws the whole pick
    void closedByUser();
    void openRequested(const QString& path); // 打开: the launcher opens it, as Enter would

private:
    struct Loaded; // what the worker found out
    struct Lane; // a thread files are read on, and what it is at
    class Images;

    QString textRange(int firstRow, int firstPos, int lastRow, int lastPos) const;
    // Follow: a handler waits until the row stayed. Table/LeaveTable: a
    // spreadsheet's faces. Handler: a switchable file's handler face, asked
    // for. Source: a web page's or an .svg's source, or a tree/timeline
    // file's text, asked for (the other face is the default). Rows: that
    // file's rows, asked for (the default face, unless words searched for
    // are marked in its text instead). SvgPicture: an .svg's picture,
    // asked for (the default face, unless words searched for are marked
    // in its source instead). Hex/LeaveHex: a binary file's dump, asked
    // for, or its info card again (GitHub #895). PagesText/LeavePagesText:
    // a PDF member's text, asked for, or its pages again (a PDF file's
    // toggle is m_pagesTextFor's, not a mode's).
    enum class LoadMode {
        Default,
        Follow,
        Table,
        LeaveTable,
        Handler,
        Source,
        Rows,
        SvgPicture,
        Hex,
        LeaveHex,
        PagesText,
        LeavePagesText
    };
    void load(const Item& item, LoadMode mode = LoadMode::Default);
    // A member of the archive shown, on its face (the toggles of a face with
    // two of them come back here, not to load: the archive is not re-listed).
    void loadMember(int member, LoadMode mode = LoadMode::Default, int fontFace = 0);
    void clearArchiveStack(); // closed, or a face with no archive in it: no frames, no list kept
    void detachArchive(); // another file loading: the bar goes now, the list stays until its face lands
    // What listing an archive came to, for the face: the tree when it was
    // listed (an empty one its message, unless the list was cut), else
    // why not, in the words of the level it was listed at. The caller
    // puts the summary and the frame around it.
    struct ArchiveListFace;
    static ArchiveListFace buildArchiveLoaded(const DocExtractor::Listed& listed, bool inner, bool singleFileKind);
    void clearTable();
    void showReading(); // nothing of the file yet: its name, and that it is being read
    void apply(quint64 generation, std::shared_ptr<Loaded> loaded);
    void showWindow(QSize wanted); // logical
    void placeAgain(); // the window, if it is up: its size or its place is another now
    QRect placeBeside(QSize wanted); // the window's place by the launcher (logical)
    QRect placeCentred(QSize wanted); // ... with none (setStandalone)
    void startHandlerOnceStayed(quint64 generation, const QUuid& handler);
    void startHandler(quint64 generation, const QUuid& handler);
    void handlerFailed(quint64 generation);
    bool screenRect(QQuickItem* item, int* left, int* top, int* right, int* bottom) const; // physical
    void showExternal(const Item& item);
    void setWaiting(bool slow, bool stalled = false);
    // What opening a PDF's pages came to, and what its caller shows next:
    // Done, the pages are on the Loaded; Stale, nobody sees it; Facts, its
    // facts with `why`; TextFallback, its text with `why` said over it.
    struct PagesAttempt {
        enum class Next { Done, Stale, Facts, TextFallback } next;
        QString why; // empty when Done or Stale
    };
    // `member` null: the file at `path`; else that member of the archive
    // there. On the reading thread.
    static PagesAttempt openPages(Loaded& loaded, const std::wstring& path, const QStringList& words, int at,
        qreal width, qreal dpr, bool widthIsWindow, bool showThumbs, bool ebookPdf,
        const DocExtractor::MemberRef* member, const std::function<bool()>& stale);
    void closePages();
    Lane* laneForNext();

    std::function<QQuickWindow*()> m_makeWindow;
    QPointer<QQuickWindow> m_window;
    QPointer<QWindow> m_launcher;
    QPointer<QQuickItem> m_handlerArea;
    const QString m_imageScheme = QStringLiteral("preview");
    const bool m_embedded = false;
    bool m_builtInOnly = false;
    bool m_dark = false;
    QStringList m_textExtensions;

    bool m_open = false;
    std::optional<extpreview::Engine> m_external; // open in QuickLook or Seer
    QElapsedTimer m_externalSince; // its window comes a moment after it is asked
    Item m_item; // the file asked for
    Item m_shown; // the one drawn: m_item's once it is read (reading)
    bool m_reading = false;
    std::atomic<quint64> m_generation {0};
    QDeadlineTimer m_handlerNotBefore; // load(followed): when its handler may start (expired: at once)
    // The threads files are read on, never deleted: a shell call may still
    // be running at exit. One for all, until a file keeps it (laneForNext).
    std::vector<Lane*> m_lanes;
    Lane* m_lane = nullptr; // the one the next file goes to
    std::unique_ptr<PreviewHost> m_host;
    std::shared_ptr<Images> m_images;
    std::shared_ptr<PdfPageRenderer> m_pageRenderer;
    PdfPageModel m_pages;
    QString m_pagesTextFor; // togglePages: the file whose text is shown
    int m_pagesAt = 0; // ... the page it was at then (from 0)
    bool m_pagesAsText = false; // ... and it is shown now
    // togglePages in an archive: the member whose text was asked for, by
    // the archive's path and its index in the list, and the page it was
    // at then (from 0). Another member is not that one: its pages open
    // at the first, and the list forgets the place (closeArchiveMember).
    QString m_memberPagesFor;
    int m_memberPagesIndex = -1;
    int m_memberPagesAt = 0;
    bool m_ebookPdf = false; // a print-replica book (.azw4): pages, no text face
    bool m_spreadsheet = false;
    bool m_delimited = false; // csv/tsv: the switch is table <-> text, no handler
    bool m_hasHandler = false; // a handler is registered (the switch has somewhere to go)
    bool m_fromInternet = false; // mark of the web: unlock before any handler
    bool m_tableMode = false; // also true when reading the cells failed, to allow switching back
    bool m_switchable = false; // the built-in face by default, the handler's on 原样预览 (toggleHandler)
    bool m_handlerMode = false; // ... and its handler's face is the one shown
    bool m_html = false; // a web page: structure and source, both built in (toggleSource)
    bool m_svg = false; // an .svg: picture and source, both built in (toggleSource)
    bool m_sourceMode = false; // ... and its source is the face shown
    bool m_rowsFile = false; // a tree/timeline file: rows and text, both built in (toggleRows)
    bool m_rowsMode = false; // ... and its rows are the face shown
    bool m_subtitle = false; // ... a subtitle's timeline, not a tree
    QStringList m_fontFaces; // a font's faces by name (the specimen's file)
    int m_fontFaceIndex = 0; // ... the face its specimen draws
    QString m_fontFaceFor; // showFontFace: the file the face was picked for
    PreviewRows m_previewRows;
    std::shared_ptr<const tableproto::Workbook> m_workbook;
    std::unique_ptr<ContentTableModel> m_table;
    HexRows m_hex;
    bool m_hexAvailable = false;
    bool m_hexMode = false;
    // Both sides of the Hex toggle, as last loaded (GitHub #901): going
    // back to a side of the same, unchanged file shows what was kept
    // instead of reading it again. Released on a file change or close.
    struct HexSide;
    std::shared_ptr<const HexSide> m_hexFacts;
    std::shared_ptr<const HexSide> m_hexView;
    bool m_keepPlace = false; // ... in the window as it is: the button stays under the pointer
    int m_startRow = -1;

    Kind m_kind = Loading;
    Plain m_plain = Formatted;
    QString m_plainNote; // why it is plain, in plainer words than the kind's (a PDF's)
    QString m_summary;
    QString m_imageUrl;
    QSize m_imageSize;
    QStringListModel m_lines;
    QVector<int> m_lineNumbers;
    QVector<QList<int>> m_spans; // by row; shorter than the rows when the last ones have none
    QVector<QList<int>> m_marks;
    QVector<int> m_roles; // by row: syntax::LineRole
    QVariantList m_codeSymbols;
    int m_revision = 0;
    int m_firstMarkRow = -1;
    int m_selFromRow = 0, m_selFromPos = 0, m_selToRow = 0, m_selToPos = 0; // empty when equal
    int m_lineCount = 0;
    int m_textRows = 0;
    markdownpreview::Document m_markdownDoc; // virtualized blocks prepared on the worker thread
    QUrl m_markdownBase;
    bool m_structDocument = false; // m_markdownDoc is a document's structure, not a Markdown file's
    QString m_picked; // setPickedText
    bool m_allPicked = false; // the pick is all of it (selectAll on a picked face)
    bool m_selectingAll = false; // selectAll is setting that pick: setPickedText keeps m_allPicked
    bool m_textInteracted = false; // clicked or dragged in the text (markTextInteracted)
    QSet<TextFace> m_pointerFaces; // text faces the pointer rests in now, by face
    static inline bool s_markdownSource = false;
    static inline std::function<void(bool)> s_keepMarkdownSource;
    static inline bool s_pdfThumbnails = true;
    static inline std::function<void(bool)> s_keepPdfThumbnails;
    static inline bool s_markdownOutline = true;
    static inline std::function<void(bool)> s_keepMarkdownOutline;
    static inline std::vector<FilePreview*> s_instances; // GUI-thread registry for shared toggle broadcasts
    PreviewSide m_side = PreviewSide::None; // placeBeside's side; None: not chosen yet
    QRect m_sideArea; // reset the side only when the monitor/work area changes
    bool m_overLauncher = false; // no room beside it: in front of it
    bool m_enlarged = false;
    bool m_standalone = false;
    QPointer<QScreen> m_screen; // setStandalone
    QRect m_placed; // where placeCentred put it last
    std::optional<QPoint> m_draggedTo; // its middle, once its user moved it
    int m_footerHeight = 0; // setFooterHeight
    QSize m_userSize; // setUserSize; empty: none
    QStringList m_facts;
    QString m_message;
    ArchiveRows m_archive; // the list shown: the top frame's tree
    // An archive's file rows, in the tree's order (a folder tree fills
    // none: its rows are not members of anything): what a click opens and
    // the arrows step through. `path` is the member's whole path in the
    // archive (as listed), `index` its place in that list: the two
    // together name it to the reader.
    struct ArchiveMemberInfo {
        QString path;
        QString name;
        std::uint32_t index = 0;
        std::uint64_t size = 0;
        std::int64_t modified = 0; // seconds since 1970, UTC; 0: not known
        bool locked = false;
    };
    // One level of archive listing: the outer archive's, and under it an
    // archive member's own (never a third). A member's face is a state of
    // its frame, not a frame of its own. The model holds the top frame's
    // tree; the frame under it keeps its tree as a snapshot, folders as
    // they were left, with its scroll place, for the return. A folder's
    // tree is a frame of its own kind (folder, no members, no archive
    // path): it shows as a list does and opens nothing.
    struct ArchiveFrame {
        QList<ArchiveMemberInfo> members;
        int member = -1; // -1: this level's list; else which member's face shows
        QString headerSummary; // the summary the list returns to
        QString summary; // what it holds (archiveSummary)
        QString note; // what is not all there is to say of it (archiveNote)
        ArchiveRows::Snapshot tree; // the frame under the top: its rows as left
        qreal contentY = 0; // its scroll place
        bool folder = false;
        // The inner frame's archive, as the outer list named it: the
        // addressing of everything in it, and where its facts say it is.
        QString parentPath;
        std::uint32_t parentIndex = 0;
    };
    QList<ArchiveFrame> m_archiveFrames; // at most two; empty: no archive face
    // The frames are the face shown's (not the last one's, kept while
    // another file loads): the bar and its stepping read them only then.
    bool m_archiveLive = false;
    QString m_archivePath; // the outer archive (m_item's, while it is shown)
    int m_archiveRevision = 0;
    qreal m_archiveScrollY = 0;
    int m_archiveScrollSerial = 0;
    // The frame the member bar is about, when there is one: the top
    // frame's member face, or the outer frame while the inner list shows
    // (its member is the inner archive). Null on the outer list, a
    // folder's tree, and while another file loads.
    const ArchiveFrame* archiveContext() const
    {
        if (!m_archiveLive || m_archiveFrames.isEmpty())
            return nullptr;
        const ArchiveFrame& top = m_archiveFrames.last();
        if (top.member >= 0)
            return &top;
        return m_archiveFrames.size() == 2 ? &m_archiveFrames.first() : nullptr;
    }
    // The member whose face shows, in the top frame (-1: a list): what
    // the face switches reload. The inner list is not one.
    int archiveFaceMember() const
    {
        return m_archiveLive && !m_archiveFrames.isEmpty() ? m_archiveFrames.last().member : -1;
    }
    bool m_slow = false;
    bool m_stalled = false;
    QTimer m_slowTimer; // Loading: slow after a moment, stalled after seconds
    QTimer m_relayout; // the launcher moved or changed size: placed again
    QTimer m_externalCheck; // Seer asked: did it show anything? (GitHub #131)
    QString m_noHandlerFor; // the file shown, its handler having failed: its text or facts instead
    QString m_audioFailedFor; // the sound file shown, which would not play: its facts instead
};

} // namespace ws
