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
// An OpenDocument text or presentation (odt/ott, odp/otp): headings,
// paragraphs, lists and table rows, or slides as cards, its pictures from
// the package. A spreadsheet (ods) is Unsupported here (its table face
// instead, below); an encrypted package is Encrypted.
Status extractOdfStruct(Zip& zip, structproto::Document& out);
// An OpenDocument spreadsheet (ods/ots): its sheets of cells, a cell's
// formatted text or its typed value raw, repeated empty rows/columns
// unmaterialised. A text or presentation is Unsupported.
Status extractOdfTable(Zip& zip, tableproto::Workbook& out);
// Whether the zip is an OpenDocument package: its mimetype entry names
// one (read to 128 bytes only), or it holds content.xml with a manifest.
bool isOdfPackage(Zip& zip);
// A Mobipocket e-book's (.mobi/.azw/.azw3) structure: title, cover,
// author, publisher and description from its headers, then its HTML's
// blocks with its picture records in place; a KF8 book's skeletons
// and fragments are spliced back first (a combined file reads its
// KF8 half). DRM is Encrypted; HUFF/CDIC compression is Unsupported.
Status extractMobiStruct(Source& source, structproto::Document& out);
// The PDF inside a print-replica book (.azw4, the same container):
// where it lies in the file when the records holding it are whole
// (offset/length, read in place through an OffsetSource), or the
// PDF itself spliced out of its records, their trailing data
// stripped (bytes). DRM is Encrypted, never decrypted; no PDF in
// the records, or a spliced one past the cap, is Unsupported; a
// container that does not parse is Broken.
struct Azw4Pdf {
    std::uint64_t offset = 0; // continuous: where in the file
    std::uint64_t length = 0; // ... and how much of it
    std::string bytes; // spliced: the PDF itself; empty when continuous
};
Status locateAzw4Pdf(Source& source, Azw4Pdf& out);
// A compiled HTML help file's (.chm) structure: its title, then its
// HTML pages in reading order -- the table of contents' (.hhc)
// order and nesting when it reads, unlisted pages after; else the
// default page first, then directory order -- plain and
// compressed-section pages alike (the LZX stream decompressed
// whole), their pictures resolved inside the container and decoded
// in place.
// `codePage` is the system's, for names and strings the help's own
// language does not name a page for.
Status extractChmStruct(Source& source, unsigned codePage, structproto::Document& out);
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
// A saved web page's structure: the first text/html part's blocks, its
// pictures from the parts they name (Content-Location, then the last
// segment of it, or cid: to a Content-ID); a part nothing names is not
// shown, and one past the caps is a placeholder. No html part is
// Unsupported (its text face instead).
Status extractMhtmlStruct(std::string_view bytes, unsigned codePage, structproto::Document& out);
// Base64 as MIME and data URIs write it (Mhtml.cpp): characters outside
// the alphabet are passed over, padding ends it.
std::string decodeBase64(std::string_view in);
// A text file under a document's name: HTML or XML (an "xls" or "doc" exported
// by a web system), or plain text (a "csv" saved as xls).
Status extractMarkup(std::string_view bytes, Writer& out, unsigned codePage);
// A page's structure (an EPUB chapter's XHTML): h1-h6, paragraphs, list
// items and blockquotes as blocks. Styles and scripts are not read. An
// <img> (or an SVG <image>) is a picture block in place when `image`
// resolves its src (the EPUB reader's manifest lookup); without it, as
// in a mail's HTML body, pictures are not blocks of their own. With
// `titleAsHeading` (a web page, not a chapter) the first <title> is the
// document's first heading, unless the body's first heading says the
// same, and an embedded frame/object/media element is a placeholder
// block in place, its fallback not read.
using StructImageFn = std::function<StructImageRef(std::string_view src, std::string_view alt)>;
void extractMarkupStruct(std::string_view bytes, unsigned codePage, structproto::Builder& out,
    const StructImageFn& image = {}, bool titleAsHeading = false);
// A web page's structure: extractMarkupStruct with its title as heading,
// a data: picture decoded in place (inside the encoded cap), and any
// other picture an external placeholder -- a local or remote src is
// never read or fetched.
Status extractHtmlStruct(std::string_view bytes, unsigned codePage, structproto::Document& out);
// The picture a web page's <img> names when nothing else resolves it:
// data: decoded, anything else external (Markup.cpp, for MHTML too).
StructImageRef webImage(StructImages& images, std::string_view src);
Status extractMarkupTable(std::string_view bytes, unsigned codePage, const Options& options, tableproto::Workbook& out);
Status extractPlain(std::string_view bytes, Writer& out, unsigned codePage);
bool looksLikeMarkup(std::string_view head); // <html, <?xml, <table...

// Single-byte and double-byte code pages to UTF-16 (MultiByteToWideChar),
// for formats that store text in one.
std::u16string decodeCodePage(std::string_view bytes, unsigned codePage);
// A text file as UTF-16: a byte order mark, else (markup) what it
// declares, else UTF-8 if it is valid, else the legacy code page.
std::u16string decodeText(std::string_view bytes, unsigned codePage, bool markup);

} // namespace ws::extract
