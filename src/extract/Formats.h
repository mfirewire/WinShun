#pragma once

// The readers behind extract(), one per family of formats.

#include "Extract.h"
#include "StructImages.h"
#include "StructProtocol.h"
#include "Writer.h"

#include <functional>
#include <string>
#include <string_view>

namespace ws::extract {

class Cfb;
class Zip;

Status extractOoxml(Zip& zip, Writer& out, doctext::DocText& doc); // docx, xlsx, pptx
Status extractOoxmlTable(Zip& zip, const Options& options, tableproto::Workbook& out); // xlsx, xlsm, xltx, xltm
Status extractDoc(Cfb& cfb, Writer& out, unsigned codePage); // Word 97–2003 and Word 6.0/95
Status extractXls(Cfb& cfb, Writer& out, unsigned codePage); // Excel 97–2003, 5.0/95
Status extractXlsTable(Cfb& cfb, unsigned codePage, const Options& options, tableproto::Workbook& out);
Status extractPpt(Cfb& cfb, Writer& out); // PowerPoint 97–2003
Status extractPdf(Source& source, Writer& out);
// An e-book: the title, the authors and the pages' text in reading order.
Status extractEpub(Zip& zip, Writer& out, unsigned codePage);
// An e-book's structure for its preview: title, authors, then each spine
// page's chapter block and its headings, paragraphs, list items and quotes.
Status extractEpubStruct(Zip& zip, unsigned codePage, structproto::Document& out);
// A Word document's or a presentation's structure for its preview: a
// Word document's headings, paragraphs, list items, table rows and page
// breaks, then its notes, comments, headers and footers labelled; a
// presentation's slides as cards (title, body, the speaker's notes). A
// workbook is Unsupported.
Status extractOoxmlStruct(Zip& zip, structproto::Document& out);
// A Word 97–2003 document's structure: paragraphs and table rows, page
// breaks, headings from its style table where they can be read, the
// stories after the body as notes. Word 6.0/95 is Unsupported.
Status extractDocStruct(Cfb& cfb, structproto::Document& out);
// A PowerPoint 97–2003 presentation's slides as cards, from the slide
// list's placeholder text and the notes list's.
Status extractPptStruct(Cfb& cfb, structproto::Document& out);
// An Outlook mail's (.msg) headers, body and attachment list as blocks,
// as an .eml is shown. Unsupported when the compound file is not a mail.
Status extractMsgStruct(Cfb& cfb, unsigned codePage, structproto::Document& out);
// Rich Text Format (often saved with a ".doc" extension by WordPad/WPS/OA systems).
Status extractRtf(std::string_view bytes, Writer& out, unsigned codePage);
// RTF's structure: headings from its stylesheet, paragraphs, list items,
// table rows and page breaks, footnotes and headers/footers as notes,
// pictures from \pict. `images`, when given, is the caller's collector
// (a .msg body's RTF: its pictures land in the mail's document, whose
// blocks the RTF blocks are copied into); else the RTF's own.
Status extractRtfStruct(std::string_view bytes, unsigned codePage, structproto::Document& out,
    StructImages* images = nullptr);
bool looksLikeRtf(std::string_view head);
// MHTML / MIME HTML (Single File Web Page saved as ".doc" or ".xls").
Status extractMhtml(std::string_view bytes, Writer& out, unsigned codePage);
bool looksLikeMhtml(std::string_view head);
// A text file under a document's name: HTML or XML (an "xls" or "doc" exported
// by a web system), or plain text (a "csv" saved as xls).
Status extractMarkup(std::string_view bytes, Writer& out, unsigned codePage);
// A page's structure (an EPUB chapter's XHTML): h1-h6, paragraphs, list
// items and blockquotes as blocks. Styles and scripts are not read. An
// <img> (or an SVG <image>) is a picture block in place when `image`
// resolves its src (the EPUB reader's manifest lookup); without it, as
// in a mail's HTML body, pictures are not blocks of their own.
using StructImageFn = std::function<StructImageRef(std::string_view src, std::string_view alt)>;
void extractMarkupStruct(std::string_view bytes, unsigned codePage, structproto::Builder& out,
    const StructImageFn& image = {});
Status extractMarkupTable(std::string_view bytes, unsigned codePage, const Options& options, tableproto::Workbook& out);
Status extractPlain(std::string_view bytes, Writer& out, unsigned codePage);
bool looksLikeMarkup(std::string_view head); // <html, <?xml, <table...

// Single-byte and double-byte code pages to UTF-16 (MultiByteToWideChar),
// for formats that store text in one.
std::u16string decodeCodePage(std::string_view bytes, unsigned codePage);

} // namespace ws::extract
