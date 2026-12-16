// A Markdown file's preview (src/app/MarkdownPreview, GitHub #691): no
// picture fetched from anywhere but the file's own folder, and the view's
// document styled.
#include "MarkdownPreview.h"
#include "TestJunction.h"

#include <QAbstractTextDocumentLayout>
#include <QColor>
#include <QDir>
#include <QImage>
#include <QTemporaryDir>
#include <QTest>
#include <QTextBlock>
#include <QTextDocument>
#include <QTextTable>
#include <QUrl>

using namespace Qt::StringLiterals;

class MarkdownPreviewTest : public QObject {
    Q_OBJECT

private slots:
    void picturesFromTheInternetAreLeftOut()
    {
        const QString source = u"![build](https://img.shields.io/x.svg) ![cdn](//cdn.example/a.png \"t\")\n"
                               "![ref][badge] <img width=\"9\" src='http://example.com/b.png'>\n"
                               "![here](pics/here.png) <img src=\"pics/too.png\"> [a link](https://example.com)\n"_s;
        const QString out = ws::markdownpreview::withoutRemoteImages(source);
        QVERIFY2(!out.contains(u"shields") && !out.contains(u"cdn.example") && !out.contains(u"b.png") && !out.contains(u"[badge]"),
            qPrintable(out));
        QVERIFY2(out.contains(u"\\[build\\]") && out.contains(u"\\[cdn\\]") && out.contains(u"\\[ref\\]"), qPrintable(out));
        QVERIFY2(out.contains(u"![here](pics/here.png)") && out.contains(u"<img src=\"pics/too.png\">")
                && out.contains(u"[a link](https://example.com)"),
            qPrintable(out));
    }

    // The one judgement the document, the styler and the source filter share:
    // this folder's pictures, and nothing else however it is spelled.
    void onlyThisFoldersPicturesAreAllowed()
    {
        QTemporaryDir folder;
        QTemporaryDir outside;
        MadeLinks made; // the junction below, taken away as a link before the dirs go
        QVERIFY(folder.isValid() && outside.isValid());
        QVERIFY(QDir(folder.path()).mkpath(u"pics"_s));
        QImage picture(8, 8, QImage::Format_RGB32);
        picture.fill(Qt::red);
        QVERIFY(picture.save(folder.filePath(u"pics/here.png"_s)));
        QVERIFY(picture.save(outside.filePath(u"there.png"_s)));
        const QUrl base = QUrl::fromLocalFile(folder.path() + u'/');
        const auto allowed = [&](const QString& url) {
            return ws::markdownpreview::localImageAllowed(base, QUrl(url));
        };
        QVERIFY(allowed(u"pics/here.png"_s)); // a subfolder of the file's own
        QVERIFY(allowed(u"here.png"_s));
        QVERIFY(allowed(QUrl::fromLocalFile(folder.filePath(u"pics/here.png"_s)).toString())); // file: inside
        QVERIFY(!allowed(u"../up.png"_s)); // the parent: refused on purpose
        QVERIFY(!allowed(u"pics/../../up.png"_s));
        QVERIFY(!allowed(u"%2e%2e/up.png"_s));
        QVERIFY(!allowed(QUrl::fromLocalFile(outside.filePath(u"there.png"_s)).toString())); // file: outside
        QVERIFY(!allowed(u"https://example.com/a.png"_s));
        QVERIFY(!allowed(u"//example.com/a.png"_s));
        QVERIFY(!allowed(u"\\\\evil\\share\\b.png"_s)); // a UNC share
        QVERIFY(!allowed(u"//evil/share/b.png"_s));
        QVERIFY(!allowed(u"file://evil/share/b.png"_s));
        QVERIFY(!allowed(u"%5c%5cevil/share/b.png"_s)); // the share, percent-encoded
        QVERIFY(!allowed(u"&#92;&#92;evil/share/b.png"_s)); // the share, entity-encoded
        QVERIFY(!allowed(u"&bsol;&bsol;evil/share/b.png"_s));
        QVERIFY(!allowed(u"&#104;ttps://example.com/a.png"_s));
        QVERIFY(!allowed(u"/absolute/a.png"_s));
        QVERIFY(!allowed(folder.filePath(u"pics/here.png"_s))); // an absolute path, even inside
        QVERIFY(!allowed(u"data:image/png;base64,iVBORw0KGgo="_s));
        QVERIFY(!allowed(QString()));
        // A junction inside the folder pointing out of it: canonical form
        // leaves the folder, so it is refused, there or not.
        const QString link = made << folder.filePath(u"link"_s);
        QVERIFY2(makeJunction(link, outside.path()), qPrintable(QString::number(::GetLastError())));
        QVERIFY(!allowed(u"link/there.png"_s));
        QVERIFY(!allowed(u"link/missing.png"_s));
    }

    // The guarded document itself: laying the source out asks for each
    // picture, and only the folder's own is given.
    void theGuardedDocumentLoadsOnlyThisFoldersPictures()
    {
        QTemporaryDir folder;
        QVERIFY(folder.isValid());
        QVERIFY(QDir(folder.path()).mkpath(u"pics"_s));
        QImage picture(8, 8, QImage::Format_RGB32);
        picture.fill(Qt::red);
        QVERIFY(picture.save(folder.filePath(u"pics/here.png"_s)));
        const QUrl base = QUrl::fromLocalFile(folder.path() + u'/');

        ws::markdownpreview::GuardedDocument document;
        document.setBaseUrl(base);
        // The spellings Qt's importer hands the document as they are. A
        // backslash UNC it resolves into this folder (nothing is fetched)
        // and an entity-encoded <img> makes no picture at all, so those
        // spellings are asserted at loadResource directly below.
        document.setMarkdown(u"![web](https://example.com/a.png)\n\n"
                             "![share](//evil/share/b.png)\n\n"
                             "![host](file://evil/share/c.png)\n\n"
                             "![nested [words]](<https://example.com/a(1).png>)\n\n"
                             "![up](../up.png)\n\n"
                             "![here](pics/here.png)\n"_s);
        QVERIFY(document.documentLayout()->documentSize().height() > 0); // laid out: pictures asked for
        QStringList pictures;
        for (QTextBlock block = document.begin(); block.isValid(); block = block.next())
            for (auto it = block.begin(); !it.atEnd(); ++it)
                if (it.fragment().charFormat().isImageFormat())
                    pictures.append(it.fragment().charFormat().toImageFormat().name());
        QVERIFY2(document.blocked() >= 5,
            qPrintable(QString::number(document.blocked()) + u" blocked, pictures: "_s + pictures.join(u" | "_s)));
        // The folder's own picture is given, and nothing else is a resource.
        // resource(), as the layout asks: it resolves against the base first.
        QVERIFY(!document.resource(QTextDocument::ImageResource, QUrl(u"pics/here.png"_s)).value<QImage>().isNull());
        const int blocked = document.blocked();
        QVERIFY(document.loadResource(QTextDocument::ImageResource, QUrl(u"https://example.com/a.png"_s)).isNull());
        QCOMPARE(document.blocked(), blocked + 1);
        // Each spelling refused at the document itself, parser or no parser.
        for (const QString& spelling : {u"\\\\evil\\share\\b.png"_s, u"//evil/share/b.png"_s,
                 u"&#92;&#92;evil/share/c.png"_s, u"%5c%5cevil/share/d.png"_s, u"../up.png"_s}) {
            const int before = document.blocked();
            QVERIFY2(document.loadResource(QTextDocument::ImageResource, QUrl(spelling)).isNull(), qPrintable(spelling));
            QCOMPARE(document.blocked(), before + 1);
        }
        QVERIFY(document.loadResource(QTextDocument::StyleSheetResource, QUrl(u"pics/here.png"_s)).isNull());
    }

    // The source filter, display only: the spellings the guard refuses are
    // left out of what is shown, this folder's pictures stay.
    void remoteSpellingsAreLeftOutOfTheSource()
    {
        const QString source = u"![share](\\\\\\\\evil\\\\share\\\\b.png) ![nested [words]](https://example.com/a(1).png)\n"
                               "<img src=\"\\\\\\\\evil\\\\share\\\\c.png\"> <img src=\"pics/here.png\" srcset=\"https://example.com/d.png 1x\">\n"
                               "<img src=\"&#92;&#92;evil/share/e.png\"> ![here](pics/here.png) <img src=\"pics/too.png\">\n"_s;
        const QString out = ws::markdownpreview::withoutRemoteImages(source);
        QVERIFY2(!out.contains(u"evil") && !out.contains(u"example.com"), qPrintable(out));
        QVERIFY2(out.contains(u"![here](pics/here.png)") && out.contains(u"<img src=\"pics/too.png\">"), qPrintable(out));
    }

    void theDocumentIsStyled()
    {
        QTemporaryDir folder;
        QImage wide(1600, 400, QImage::Format_RGB32);
        wide.fill(Qt::red);
        QVERIFY(wide.save(folder.filePath(u"wide.png"_s)));
        QTextDocument document;
        document.setMarkdown(u"# T\n\n[link](https://example.com) and `code`\n\n```\nblock\n```\n\n|a|b|\n|-|-|\n|1|2|\n\n![w](wide.png)\n\n![s](\\\\evil\\share\\b.png)\n"_s);
        ws::markdownpreview::style(document, QUrl::fromLocalFile(folder.path() + u'/'), 400, Qt::green, Qt::yellow, Qt::blue);

        bool link = false, inlineCode = false, block = false, picture = false;
        for (QTextBlock b = document.begin(); b.isValid(); b = b.next()) {
            if (b.text() == u"block")
                block = b.begin().fragment().charFormat().background().color() == QColor(Qt::yellow)
                    && b.blockFormat().bottomMargin() > 0;
            for (auto it = b.begin(); !it.atEnd(); ++it) {
                const QTextCharFormat format = it.fragment().charFormat();
                if (format.isAnchor())
                    link = format.foreground().color() == QColor(Qt::green);
                if (it.fragment().text() == u"code")
                    inlineCode = format.background().color() == QColor(Qt::yellow);
                if (format.isImageFormat() && format.toImageFormat().name().contains(u"wide"_s))
                    picture = format.toImageFormat().width() == 400 && format.toImageFormat().height() == 100;
                if (format.isImageFormat() && format.toImageFormat().name().contains(u"evil"_s))
                    QVERIFY2(format.toImageFormat().width() <= 0, "a share picture was sized: it was opened");
            }
        }
        QVERIFY(link);
        QVERIFY(inlineCode);
        QVERIFY(block);
        QVERIFY(picture);
        QTextTable* table = nullptr;
        for (QTextFrame* frame : document.rootFrame()->childFrames())
            table = table ? table : qobject_cast<QTextTable*>(frame);
        QVERIFY(table);
        QCOMPARE(table->format().borderBrush().color(), QColor(Qt::blue));
    }
};

QTEST_MAIN(MarkdownPreviewTest)
#include "tst_markdownpreview.moc"
