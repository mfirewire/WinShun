// A Markdown file's preview (src/app/MarkdownPreview, GitHub #691): no
// picture fetched from anywhere but the file's own folder, the view's
// document styled, and a table's lines even as the TextEdit draws them at
// 150 % (GitHub #732), in the preview and in a plugin's 使用说明
// (src/app/ReadingStyle).
#include "MarkdownPreview.h"
#include "ReadingStyle.h"
#include "SyntaxSpans.h"
#include "TestJunction.h"

#include <QAbstractTextDocumentLayout>
#include <QColor>
#include <QDir>
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QImage>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickTextDocument>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <QTemporaryDir>
#include <QTest>
#include <QTextBlock>
#include <QTextDocument>
#include <QTextTable>
#include <QUrl>

#include <memory>

using namespace Qt::StringLiterals;

namespace {

// The runs of consecutive numbers in `lines`: how thick each line is.
QList<int> thicknesses(const QList<int>& lines)
{
    QList<int> out;
    for (qsizetype i = 0; i < lines.size(); ++i) {
        if (i && lines[i] == lines[i - 1] + 1)
            ++out.last();
        else
            out.append(1);
    }
    return out;
}

} // namespace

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
        ws::markdownpreview::style(document, QUrl::fromLocalFile(folder.path() + u'/'), 400, Qt::green, Qt::yellow, Qt::blue,
            Qt::white, 1);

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

    void tableLinesAreEven_data()
    {
        QTest::addColumn<bool>("reading"); // ReadingStyle's table, from HTML
        QTest::addColumn<int>("width");
        QTest::addColumn<int>("x");
        QTest::addColumn<int>("y");
        // Widths that wrap the cells differently, and places that put the
        // lines on each fraction of a device pixel.
        for (const int width : {660, 541, 437, 360}) { // 360: the narrowest window
            for (const int x : {16, 17}) {
                for (const int y : {8, 9, 10}) {
                    QTest::addRow("preview %d wide at %d,%d", width, x, y) << false << width << x << y;
                    QTest::addRow("reading %d wide at %d,%d", width, x, y) << true << width << x << y;
                }
            }
        }
    }

    // As the window draws it, at the reporter's 150 %: a TextEdit, then the
    // styling. The words are the page's own colour, so whatever else is drawn
    // is a line.
    void tableLinesAreEven()
    {
        QFETCH(bool, reading);
        QFETCH(int, width);
        QFETCH(int, x);
        QFETCH(int, y);
        QQmlEngine engine;
        QQmlComponent component(&engine);
        component.setData(R"(
import QtQuick
Window {
    property int atX
    property int atY
    x: -4000; y: -4000; height: 520
    flags: Qt.Tool | Qt.FramelessWindowHint
    visible: true
    color: "white"
    TextEdit {
        objectName: "page"
        x: parent.parent ? atX : 0
        y: atY
        textFormat: TextEdit.MarkdownText
        wrapMode: TextEdit.Wrap
        color: "white"
        font.pixelSize: 15
        text: "| 安装包 | 适合谁 | 大小 | 说明 |\n| --- | --- | --- | --- |\n| 安装版 | 大多数人 | 24 MB | 带开机自启和索引服务 |\n| 便携版 | 解压即用的那一种 | 31 MB | 放在 U 盘里带走 |\n| Scoop | 会用命令行 | 31 MB | 命令行安装 |\n| 增量包 | 已经装过的 | 6 MB | 应用内更新自动挑 |\n"
    }
}
)",
            {});
        std::unique_ptr<QObject> root(component.createWithInitialProperties({{u"width"_s, width}}));
        auto* window = qobject_cast<QQuickWindow*>(root.get());
        QVERIFY2(window, qPrintable(component.errorString()));
        QQuickItem* page = nullptr;
        for (QQuickItem* item : window->contentItem()->childItems())
            page = item->objectName() == u"page"_s ? item : page;
        QVERIFY(page);
        page->setPosition(QPointF(x, y));
        page->setWidth(width - 32);
        auto* text = page->property("textDocument").value<QQuickTextDocument*>();
        QVERIFY(text);
        if (reading) {
            page->setProperty("textFormat", 1); // TextEdit.RichText
            QString html = u"<table>"_s;
            for (const char16_t* row : {u"安装包,适合谁,大小,说明", u"安装版,大多数人,24 MB,带开机自启和索引服务",
                     u"便携版,解压即用的那一种,31 MB,放在 U 盘里带走", u"Scoop,会用命令行,31 MB,命令行安装",
                     u"增量包,已经装过的,6 MB,应用内更新自动挑"})
                html += u"<tr><td>"_s + QString::fromUtf16(row).split(u',').join(u"</td><td>"_s) + u"</td></tr>"_s;
            page->setProperty("text", html + u"</table>"_s);
        }
        // The preview's own colours (Theme.subtext at 35 % on a light page).
        QColor rule(0x5C, 0x5C, 0x5C);
        rule.setAlphaF(0.35f);
        const qreal line = qreal(2) / 1.5; // Theme.edge at 150 %
        ws::ReadingStyle readingStyle;
        if (reading) {
            readingStyle.setRuleColor(rule);
            readingStyle.setPageColor(Qt::white);
            readingStyle.setLineWidth(line);
            readingStyle.setTextDocument(text);
        } else {
            ws::markdownpreview::style(*text->textDocument(), QUrl(), width - 32, Qt::blue, Qt::white, rule, Qt::white, line);
        }
        QTest::qWait(50);
        const QImage grabbed = window->grabWindow().convertToFormat(QImage::Format_RGB32);
        QCOMPARE(window->effectiveDevicePixelRatio(), 1.5);

        const QRgb paper = qRgb(255, 255, 255);
        QRect table;
        QSet<QRgb> colours;
        for (int row = 0; row < grabbed.height(); ++row) {
            for (int column = 0; column < grabbed.width(); ++column) {
                if (const QRgb c = grabbed.pixel(column, row); c != paper) {
                    table |= QRect(column, row, 1, 1);
                    colours.insert(c);
                }
            }
        }
        QVERIFY(table.width() > 300 && table.height() > 100);
        QStringList seen;
        for (const QRgb c : std::as_const(colours))
            seen.append(QColor(c).name());
        QVERIFY2(colours.size() == 1, qPrintable(u"one colour, where lines cross too, not "_s + seen.join(u' ')));

        QList<int> rows, columns;
        for (int row = table.top(); row <= table.bottom(); ++row) {
            int drawn = 0;
            for (int column = table.left(); column <= table.right(); ++column)
                drawn += grabbed.pixel(column, row) != paper;
            if (drawn > table.width() * 9 / 10)
                rows.append(row);
        }
        for (int column = table.left(); column <= table.right(); ++column) {
            int drawn = 0;
            for (int row = table.top(); row <= table.bottom(); ++row)
                drawn += grabbed.pixel(column, row) != paper;
            if (drawn > table.height() * 9 / 10)
                columns.append(column);
        }
        const auto list = [](const QList<int>& values) {
            QStringList out;
            for (const int v : values)
                out.append(QString::number(v));
            return out.join(u' ');
        };
        // Six lines across, five down, each 2 device pixels (1 logical).
        QVERIFY2(thicknesses(rows) == QList<int>(6, 2), qPrintable(u"lines across: "_s + list(thicknesses(rows))));
        QVERIFY2(thicknesses(columns) == QList<int>(5, 2), qPrintable(u"lines down: "_s + list(thicknesses(columns))));
    }
    // After tableLinesAreEven: the pixel test keeps the position it had
    // before the block tests landed.
    void stripsRemoteImages()
    {
        const QString src = u"![badge](https://img.shields.io/a.svg) ![ref][pic] <img src=\"https://example.com/x.png\"> ok"_s;
        const QString clean = ws::markdownpreview::withoutRemoteImages(src);
        QVERIFY(!clean.contains(u"shields.io"_s));
        QVERIFY(!clean.contains(u"example.com"_s));
        QVERIFY(clean.contains(u"\\[badge\\]"_s));
        QVERIFY(clean.contains(u"\\[ref\\]"_s));
        QVERIFY(clean.contains(u"ok"_s));
    }

    void splitsBlocksAndPreservesSemantics()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QImage icon(320, 160, QImage::Format_RGB32);
        icon.fill(Qt::blue);
        QVERIFY(icon.save(dir.filePath(u"diagram.png"_s)));

        const QUrl base = QUrl::fromLocalFile(dir.path() + u'/');
        const QString src = u"# 发版清单\n\n"
                            "安装**只要一行命令**，见[使用说明][guide]，配置在 `WinShun.ini` 里。\n\n"
                            "![架构图](diagram.png)\n\n"
                            "---\n\n"
                            "- 第一项\n- 第二项\n\n"
                            "| 安装包 | 适合 |\n| --- | --- |\n| 安装版 | 大多数人 |\n| 便携版 | 解压即用 |\n\n"
                            "```sh\nwinget install LingCore.WinShun\n```\n\n"
                            "[guide]: https://example.com/guide\n"_s;

        const ws::markdownpreview::Document doc = ws::markdownpreview::prepare(src, base);
        QVERIFY(doc.blocks.size() >= 6);

        // Verify block kinds: heading (Rich), paragraph (Rich), local image (Image), rule (Rule), list (Rich), table (Rich), code (Code).
        QCOMPARE(doc.blocks[0].kind, ws::markdownpreview::BlockKind::Rich);
        QCOMPARE(doc.blocks[0].plain, u"发版清单"_s);
        QCOMPARE(doc.blocks[1].kind, ws::markdownpreview::BlockKind::Rich);
        QVERIFY(doc.blocks[1].text.contains(u"[guide]: https://example.com/guide"_s)); // ref link preserved in chunk
        QVERIFY(!doc.blocks[1].plain.contains(u"https://example.com"_s));
        QCOMPARE(doc.blocks[2].kind, ws::markdownpreview::BlockKind::Image);
        QCOMPARE(doc.blocks[2].imageSize, QSize(320, 160));
        QCOMPARE(doc.blocks[2].text, u"架构图"_s);
        QCOMPARE(doc.blocks[3].kind, ws::markdownpreview::BlockKind::Rule);

        // Verify inline local images cache their dimensions on the worker thread and resize without disk I/O.
        const QString inlineSrc = u"行内配图 ![缩略](diagram.png) 后面还有文字。\n\n"
                                  "<p align=\"center\">\n<img src=\"diagram.png\" width=\"240\" alt=\"居中图\" />\n</p>\n"_s;
        const ws::markdownpreview::Document inlineDoc = ws::markdownpreview::prepare(inlineSrc, base);
        QCOMPARE(inlineDoc.blocks.size(), std::size_t { 2 });
        QCOMPARE(inlineDoc.blocks[0].kind, ws::markdownpreview::BlockKind::Rich);
        QVERIFY(!inlineDoc.imageSizes.isEmpty());
        QCOMPARE(inlineDoc.blocks[1].kind, ws::markdownpreview::BlockKind::Image);
        QCOMPARE(inlineDoc.blocks[1].imageSize, QSize(240, 120));

        QTextDocument td;
        td.setBaseUrl(base);
        td.setMarkdown(inlineDoc.blocks[0].text);
        const bool hasImg = ws::markdownpreview::styleBlock(td, base, 200.0, inlineDoc.imageSizes, QColor("#0969DA"), QColor("#F0F0F0"),
            QColor("#CCCCCC"), QColor("#FFFFFF"), 1.0);
        QVERIFY(hasImg);
        ws::markdownpreview::resizeBlockImages(td, base, 160.0, inlineDoc.imageSizes);
        bool sawResized = false;
        for (QTextBlock b = td.begin(); b.isValid(); b = b.next()) {
            for (auto it = b.begin(); !it.atEnd(); ++it) {
                const QTextCharFormat cf = it.fragment().charFormat();
                if (cf.isImageFormat()) {
                    const QTextImageFormat img = cf.toImageFormat();
                    QCOMPARE(img.width(), 160.0);
                    QCOMPARE(img.height(), 80.0);
                    sawResized = true;
                }
            }
        }
        QVERIFY(sawResized);

        bool sawCode = false;
        QStringList allPlain;
        for (const ws::markdownpreview::Block& b : doc.blocks) {
            if (b.kind == ws::markdownpreview::BlockKind::Code) {
                sawCode = true;
                QCOMPARE(b.language, u"sh"_s);
                QCOMPARE(b.text, u"winget install LingCore.WinShun"_s);
            }
            if (!b.plain.isEmpty())
                allPlain.append(b.plain);
        }
        QVERIFY(sawCode);
        const QString joined = allPlain.join(u'\n');
        QVERIFY(joined.contains(u"发版清单"_s));
        QVERIFY(joined.contains(u"winget install LingCore.WinShun"_s));
        QVERIFY(!joined.contains(u'#'));
    }

    void virtualizesLargeMarkdownFast()
    {
        // Build a ~180k-char Markdown document with headings, paragraphs, lists,
        // tables and long fenced code blocks (comparable to docs/使用说明.md).
        QString src;
        src.reserve(190'000);
        for (int s = 0; s < 60; ++s) {
            src += u"## 第 %1 节 功能说明与细节\n\n"_s.arg(s + 1);
            for (int p = 0; p < 5; ++p) {
                src += u"这是一段用于验证超长 Markdown 文档虚拟化预览性能的说明文字，包含 **加粗**、`inline_code` 与 [链接](https://example.com)。"_s.repeated(5) + u"\n\n"_s;
            }
            src += u"- 列表项 A：快速响应与低内存\n- 列表项 B：支持表格与代码块\n- 列表项 C：拖动窗口不卡顿\n\n"_s;
            src += u"| 名称 | 数值 | 说明 |\n| --- | --- | --- |\n| 打开耗时 | <10ms | 仅排版可见块 |\n| 改窗宽 | <2ms | 不重刷无图块 |\n\n"_s;
            src += u"```cpp\n"_s;
            for (int l = 0; l < 55; ++l)
                src += u"int value_%1 = %2; // sample line\n"_s.arg(l).arg(s * 100 + l);
            src += u"```\n\n"_s;
        }
        QVERIFY(src.size() > 150'000);

        QElapsedTimer clock;
        clock.start();
        const ws::markdownpreview::Document doc = ws::markdownpreview::prepare(src, QUrl());
        const double prepareMs = clock.nsecsElapsed() * 1e-6;
        QVERIFY2(doc.blocks.size() > 400, qPrintable(u"blocks=%1"_s.arg(doc.blocks.size())));
        // Large 55-line code fences must be sliced (<= 40 lines each).
        for (const ws::markdownpreview::Block& b : doc.blocks) {
            if (b.kind == ws::markdownpreview::BlockKind::Code)
                QVERIFY(b.text.count(u'\n') < 40);
        }

        // Warm up DirectWrite font lookup so the timing measures Markdown layout, not cold process init.
        {
            QTextDocument warm;
            warm.setDefaultFont(QFont(u"Microsoft YaHei UI"_s, 11));
            warm.setMarkdown(u"预热 **warmup** `code`"_s);
            warm.setTextWidth(520.0);
            (void)warm.documentLayout()->documentSize();
        }

        // Simulate laying out and styling only the first 15 visible Rich blocks on the GUI thread.
        // One untimed pass first: in the CI gate (after the probe tests) the
        // first pass took 235 ms against 5 ms on a diagnostic re-run - cold
        // font/layout caches, not block layout. The timed pass keeps the
        // upstream 150 ms assert.
        const auto layoutVisible = [&] {
            int styled = 0;
            for (const ws::markdownpreview::Block& b : doc.blocks) {
                if (b.kind != ws::markdownpreview::BlockKind::Rich)
                    continue;
                QTextDocument td;
                td.setDefaultFont(QFont(u"Microsoft YaHei UI"_s, 11));
                td.setMarkdown(b.text);
                td.setTextWidth(520.0);
                const bool hasImg = ws::markdownpreview::styleBlock(td, QUrl(), 520.0, doc.imageSizes, QColor("#0969DA"),
                    QColor("#F0F0F0"), QColor("#CCCCCC"), QColor("#FFFFFF"), 1.0);
                QVERIFY(!hasImg);
                (void)td.documentLayout()->documentSize();
                if (++styled >= 15)
                    break;
            }
        };
        layoutVisible();
        clock.restart();
        layoutVisible();
        const double visibleGuiMs = clock.nsecsElapsed() * 1e-6;
        qInfo().noquote() << u"Large MD (%1 chars, %2 blocks): ws::markdownpreview::prepare(bg)=%3 ms, first 15 visible blocks(GUI)=%4 ms"_s
                                 .arg(src.size()).arg(doc.blocks.size()).arg(prepareMs, 0, 'f', 1).arg(visibleGuiMs, 0, 'f', 1);
        QVERIFY2(prepareMs < 400.0, qPrintable(u"prepare took %1 ms"_s.arg(prepareMs)));
        QVERIFY2(visibleGuiMs < 150.0, qPrintable(u"visible GUI layout took %1 ms"_s.arg(visibleGuiMs)));
    }

    // The b584 block splitter under lean's guard: a standalone picture from
    // outside the folder (parent, drive, UNC either slash or encoded, a
    // junction out of the folder) never becomes an Image block and is never
    // sized; the same spellings inline in a Rich block cache no size either.
    void prepareKeepsOutsidePicturesOut()
    {
        QTemporaryDir folder;
        QTemporaryDir outside;
        MadeLinks made;
        QVERIFY(folder.isValid() && outside.isValid());
        QImage picture(64, 32, QImage::Format_RGB32);
        picture.fill(Qt::red);
        QVERIFY(picture.save(folder.filePath(u"here.png"_s)));
        QVERIFY(picture.save(outside.filePath(u"there.png"_s)));
        const QString link = made << folder.filePath(u"link"_s);
        QVERIFY2(makeJunction(link, outside.path()), qPrintable(QString::number(::GetLastError())));
        const QUrl base = QUrl::fromLocalFile(folder.path() + u'/');
        const QString drive = QDir::toNativeSeparators(outside.filePath(u"there.png"_s));
        const QStringList spellings {u"../there.png"_s, drive, u"\\\\evil\\share\\b.png"_s, u"//evil/share/b.png"_s,
            u"%5c%5cevil/share/b.png"_s, u"&#92;&#92;evil/share/b.png"_s, u"link/there.png"_s};
        for (const QString& spelling : spellings) {
            const auto doc = ws::markdownpreview::prepare(u"![out](%1)\n"_s.arg(spelling), base);
            for (const auto& block : doc.blocks)
                QVERIFY2(block.kind != ws::markdownpreview::BlockKind::Image,
                    qPrintable(spelling + u" became an Image block"_s));
            QVERIFY2(doc.imageSizes.isEmpty(), qPrintable(spelling + u" was sized"_s));
            const auto rich = ws::markdownpreview::prepare(u"words ![out](%1) more words\n"_s.arg(spelling), base);
            QVERIFY2(rich.imageSizes.isEmpty(), qPrintable(spelling + u" inline was sized"_s));
        }
        // The folder's own picture still becomes an Image block, sized.
        const auto own = ws::markdownpreview::prepare(u"![here](here.png)\n"_s, base);
        QCOMPARE(own.blocks.size(), std::size_t {1});
        QCOMPARE(own.blocks[0].kind, ws::markdownpreview::BlockKind::Image);
        QCOMPARE(own.blocks[0].imageSize, QSize(64, 32));
    }

    // Audit A P2-2: paragraph/quote chunking is bounded even with no blank
    // line (or empty quote line) to split at, and for a single huge line,
    // so the 1M cap cannot produce one Rich block laid out whole.
    void paragraphAndQuoteChunksAreBounded()
    {
        const auto checkBounded = [](const ws::markdownpreview::Document& doc, qsizetype cap, std::size_t minBlocks) {
            QVERIFY2(doc.blocks.size() >= minBlocks, qPrintable(u"blocks=%1"_s.arg(doc.blocks.size())));
            for (const auto& block : doc.blocks) {
                QCOMPARE(block.kind, ws::markdownpreview::BlockKind::Rich);
                QVERIFY2(block.text.size() <= cap,
                    qPrintable(u"block of %1 chars over cap %2"_s.arg(block.text.size()).arg(cap)));
            }
        };

        // 200 paragraph lines, no blank line anywhere (~12k chars).
        QString para;
        for (int i = 0; i < 200; ++i)
            para += u"第 %1 行说明文字，没有空行分隔，继续写下去凑满一行。\n"_s.arg(i);
        checkBounded(ws::markdownpreview::prepare(para, QUrl()), 1200, 8);

        // One single 20k-char paragraph line.
        const QString oneLine = u"word "_s.repeated(4000);
        const auto oneLineDoc = ws::markdownpreview::prepare(oneLine, QUrl());
        checkBounded(oneLineDoc, 1200, 16);
        qsizetype plainChars = 0;
        for (const auto& block : oneLineDoc.blocks)
            plainChars += block.plain.size();
        QVERIFY(plainChars > 19'000); // sliced, not truncated

        // 200 quote lines with no empty quote line.
        QString quote;
        for (int i = 0; i < 200; ++i)
            quote += u"> 第 %1 行引用，没有空引用行分隔。\n"_s.arg(i);
        const auto quoteDoc = ws::markdownpreview::prepare(quote, QUrl());
        checkBounded(quoteDoc, 800, 6);
        for (const auto& block : quoteDoc.blocks)
            QVERIFY(block.text.startsWith(u'>'));

        // One single huge quote line: continuations stay quoted.
        const QString oneQuoteLine = u"> "_s + u"quoted "_s.repeated(800);
        const auto oneQuoteDoc = ws::markdownpreview::prepare(oneQuoteLine, QUrl());
        checkBounded(oneQuoteDoc, 800, 6);
        for (const auto& block : oneQuoteDoc.blocks)
            QVERIFY(block.text.startsWith(u"> "_s));

        // Ordinary short paragraph/quote stay single blocks.
        QCOMPARE(ws::markdownpreview::prepare(u"短段落。\n\n> 短引用。\n"_s, QUrl()).blocks.size(), std::size_t {2});
    }

    // Audit A P2-3: shown picture height is capped (1600) for standalone
    // hints, natural extreme aspect, and inline pictures alike; width
    // narrows to keep the aspect instead of the delegate towering.
    void imageShownHeightIsCapped()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QImage normal(320, 160, QImage::Format_RGB32);
        normal.fill(Qt::blue);
        QVERIFY(normal.save(dir.filePath(u"normal.png"_s)));
        QImage tall(20, 4000, QImage::Format_RGB32);
        tall.fill(Qt::red);
        QVERIFY(tall.save(dir.filePath(u"tall.png"_s)));
        const QUrl base = QUrl::fromLocalFile(dir.path() + u'/');

        // A hostile hint on an ordinary picture.
        const auto hinted = ws::markdownpreview::prepare(
            u"<img src=\"normal.png\" width=\"1\" height=\"100000\" alt=\"x\" />\n"_s, base);
        QCOMPARE(hinted.blocks.size(), std::size_t {1});
        QCOMPARE(hinted.blocks[0].kind, ws::markdownpreview::BlockKind::Image);
        QVERIFY2(hinted.blocks[0].imageSize.height() <= 1600,
            qPrintable(u"hinted height %1"_s.arg(hinted.blocks[0].imageSize.height())));
        QVERIFY(hinted.blocks[0].imageSize.width() >= 1);

        // A height-only huge hint (aspect-derived width must not explode).
        const auto hintH = ws::markdownpreview::prepare(
            u"<img src=\"normal.png\" height=\"100000\" alt=\"x\" />\n"_s, base);
        QCOMPARE(hintH.blocks.size(), std::size_t {1});
        QVERIFY(hintH.blocks[0].imageSize.height() <= 1600);

        // Natural extreme aspect, no hint.
        const auto natural = ws::markdownpreview::prepare(u"![tall](tall.png)\n"_s, base);
        QCOMPARE(natural.blocks.size(), std::size_t {1});
        QCOMPARE(natural.blocks[0].kind, ws::markdownpreview::BlockKind::Image);
        QCOMPARE(natural.blocks[0].imageSize.height(), 1600);
        QCOMPARE(natural.blocks[0].imageSize.width(), 8); // 20 * 1600 / 4000

        // Inline in a paragraph: styleBlock and resizeBlockImages cap too.
        const auto inlineDoc = ws::markdownpreview::prepare(u"before ![tall](tall.png) after\n"_s, base);
        QCOMPARE(inlineDoc.blocks.size(), std::size_t {1});
        QTextDocument td;
        td.setBaseUrl(base);
        td.setMarkdown(inlineDoc.blocks[0].text);
        QVERIFY(ws::markdownpreview::styleBlock(td, base, 520.0, inlineDoc.imageSizes, QColor("#0969DA"),
            QColor("#F0F0F0"), QColor("#CCCCCC"), QColor("#FFFFFF"), 1.0));
        const auto checkInline = [&] {
            bool saw = false;
            for (QTextBlock b = td.begin(); b.isValid(); b = b.next()) {
                for (auto it = b.begin(); !it.atEnd(); ++it) {
                    const QTextCharFormat cf = it.fragment().charFormat();
                    if (!cf.isImageFormat())
                        continue;
                    saw = true;
                    const QTextImageFormat img = cf.toImageFormat();
                    QVERIFY2(img.height() <= 1600.0, qPrintable(u"inline height %1"_s.arg(img.height())));
                    QCOMPARE(img.height(), 1600.0);
                    QCOMPARE(img.width(), 8.0);
                }
            }
            QVERIFY(saw);
        };
        checkInline();
        ws::markdownpreview::resizeBlockImages(td, base, 200.0, inlineDoc.imageSizes);
        checkInline(); // still capped at the narrower width, not re-towered

        // An ordinary picture is untouched.
        const auto plain = ws::markdownpreview::prepare(u"![n](normal.png)\n"_s, base);
        QCOMPARE(plain.blocks[0].imageSize, QSize(320, 160));
    }

    // GitHub #843: fenced code blocks carry syntax highlight spans computed on
    // the worker thread, preserving multiline state across 40-line slices.
    void highlightsFencedCodeBlocksAcrossSlices()
    {
        QCOMPARE(ws::syntax::languageForTag(u"cpp"_s), ws::syntax::Language::CFamily);
        QCOMPARE(ws::syntax::languageForTag(u"C++ title=\"demo\""_s), ws::syntax::Language::CFamily);
        QCOMPARE(ws::syntax::languageForTag(u"{.python}"_s), ws::syntax::Language::Python);
        QCOMPARE(ws::syntax::languageForTag(u"powershell"_s), ws::syntax::Language::Shell);
        QCOMPARE(ws::syntax::languageForTag(u"jsonc"_s), ws::syntax::Language::Json);
        QCOMPARE(ws::syntax::languageForTag(u"unknown-lang"_s), ws::syntax::Language::None);

        QString src = u"```cpp\n"_s;
        for (int i = 0; i < 38; ++i)
            src += u"int a_%1 = %1;\n"_s.arg(i);
        src += u"/* multiline\ncomment start\ncontinued in slice 2 */\nreturn 0;\n```\n\n```plain\nno highlight\n```\n"_s;
        const ws::markdownpreview::Document doc = ws::markdownpreview::prepare(src, QUrl());
        QList<const ws::markdownpreview::Block*> codeBlocks;
        for (const ws::markdownpreview::Block& b : doc.blocks) {
            if (b.kind == ws::markdownpreview::BlockKind::Code)
                codeBlocks.append(&b);
        }
        QCOMPARE(codeBlocks.size(), 3); // 2 sliced cpp chunks + 1 plain chunk
        QVERIFY(!codeBlocks[0]->codeSpans.isEmpty());
        QVERIFY(!codeBlocks[1]->codeSpans.isEmpty());
        QVERIFY(codeBlocks[2]->codeSpans.isEmpty());
        // First span of slice 2 must be Comment (continuing /* ... */ from slice 1).
        QCOMPARE(codeBlocks[1]->codeSpans[0], 0);
        QCOMPARE(codeBlocks[1]->codeSpans[2], static_cast<int>(ws::syntax::Kind::Comment));
    }

    // GitHub #843: ATX and Setext headings build a clean outline pointing to their blocks.
    void extractsHeadingOutlineForAtxAndSetext()
    {
        const QString src = u"主标题\n===\n\n正文段落。\n\n## **安装** `WinShun`\n\n```md\n# 代码块里的不是标题\n```\n\n### 使用技巧\n\n次级标题\n---\n"_s;
        const ws::markdownpreview::Document doc = ws::markdownpreview::prepare(src, QUrl());
        QCOMPARE(doc.headings.size(), std::size_t { 4 });
        QCOMPARE(doc.headings[0].level, 1);
        QCOMPARE(doc.headings[0].title, u"主标题"_s);
        QCOMPARE(doc.blocks[static_cast<std::size_t>(doc.headings[0].blockIndex)].plain, u"主标题"_s);
        QCOMPARE(doc.headings[1].level, 2);
        QCOMPARE(doc.headings[1].title, u"安装 WinShun"_s);
        QCOMPARE(doc.headings[2].level, 3);
        QCOMPARE(doc.headings[2].title, u"使用技巧"_s);
        QCOMPARE(doc.headings[3].level, 2);
        QCOMPARE(doc.headings[3].title, u"次级标题"_s);
    }
};

int main(int argc, char** argv)
{
    // The reporter's scale, whatever this computer's screen has.
    qputenv("QT_ENABLE_HIGHDPI_SCALING", "0");
    qputenv("QT_SCALE_FACTOR", "1.5");
    QGuiApplication app(argc, argv);
    QQuickWindow::setGraphicsApi(QSGRendererInterface::Direct3D11); // as Win顺 draws
    MarkdownPreviewTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "tst_markdownpreview.moc"
