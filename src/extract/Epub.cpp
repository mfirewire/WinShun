// EPUB: a zip of XHTML pages. META-INF/container.xml names the package (an
// OPF file), whose manifest lists the files and whose spine puts the pages in
// reading order. Read here: the title, the authors and the text of the pages,
// in that order; for the structured preview, their pictures too (an <img>
// resolved through the manifest, decoded in the sandbox). Styles, the table
// of contents (the pages' own headings say as much) and fonts are not read.

#include "Formats.h"
#include "Xml.h"
#include "Zip.h"

#include <algorithm>
#include <cstdint>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace ws::extract {

namespace {

using Token = XmlReader::Token;

constexpr std::size_t kMaxPageBytes = 32u << 20; // of one page; the rest of it is not read
constexpr std::size_t kMaxItems = 100000; // manifest entries and spine pages
constexpr std::size_t kMaxNameBytes = 4096; // of a title or an author
constexpr std::size_t kMaxAuthors = 16;

XmlReader::Fill fillFrom(Zip::Entry& entry)
{
    return [&entry](char* buffer, std::size_t capacity) { return entry.read(buffer, capacity); };
}

int hexValue(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

// An href is a URL: "Text/Chapter%201.xhtml#top" names the file "Text/Chapter 1.xhtml".
std::string pathOfHref(std::string_view href)
{
    const std::size_t cut = href.find_first_of("#?");
    if (cut != std::string_view::npos)
        href = href.substr(0, cut);
    std::string out;
    out.reserve(href.size());
    for (std::size_t i = 0; i < href.size(); ++i) {
        if (href[i] == '%' && i + 2 < href.size() && hexValue(href[i + 1]) >= 0 && hexValue(href[i + 2]) >= 0) {
            out.push_back(static_cast<char>(hexValue(href[i + 1]) * 16 + hexValue(href[i + 2])));
            i += 2;
        } else {
            out.push_back(href[i]);
        }
    }
    return out;
}

// A path as names are compared: no leading or doubled slashes, no ASCII capitals.
std::string folded(std::string_view path)
{
    std::string out = resolvePartPath({}, path);
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z')
            c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

bool equalsFolded(std::string_view a, std::string_view b)
{
    if (a.size() != b.size())
        return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        const char x = a[i] >= 'A' && a[i] <= 'Z' ? static_cast<char>(a[i] - 'A' + 'a') : a[i];
        const char y = b[i] >= 'A' && b[i] <= 'Z' ? static_cast<char>(b[i] - 'A' + 'a') : b[i];
        if (x != y)
            return false;
    }
    return true;
}

struct Item {
    std::string id;
    std::string path; // in the zip, resolved
    std::string type; // media type
    std::string href; // as the manifest wrote it, percent-escapes read
};

// A manifest or container path the structured preview refuses: absolute,
// or with a ".." step in it. Nothing is ever written to disk, so this is
// belt and braces; the text reader still reads such a book (it resolves
// the path inside the zip), so refusing here only falls back to text.
bool refusedPath(std::string_view path)
{
    if (path.starts_with('/') || path.starts_with('\\'))
        return true;
    if (path.size() >= 2 && path[1] == ':' && ((path[0] >= 'A' && path[0] <= 'Z') || (path[0] >= 'a' && path[0] <= 'z')))
        return true;
    std::size_t start = 0;
    while (start <= path.size()) {
        std::size_t end = path.find_first_of("/\\", start);
        if (end == std::string_view::npos)
            end = path.size();
        if (path.substr(start, end - start) == "..")
            return true;
        start = end + 1;
    }
    return false;
}

struct Package {
    std::string title;
    std::vector<std::string> authors;
    std::vector<Item> manifest;
    std::vector<std::string> spine; // item ids, in reading order
};

// The package file META-INF/container.xml points to, as a path in the zip.
// `written` (when asked for) is the path as the container wrote it.
std::string packagePath(Zip& zip, std::string* written = nullptr)
{
    const auto index = zip.find("META-INF/container.xml");
    if (!index)
        return {};
    const auto entry = zip.open(*index);
    if (!entry)
        return {};
    XmlReader xml(fillFrom(*entry));
    for (Token t = xml.next(); t != Token::Done; t = xml.next()) {
        if (t == Token::Start && xml.name() == "rootfile") {
            const std::string path = pathOfHref(xml.attribute("full-path"));
            if (!path.empty()) {
                if (written)
                    *written = path;
                return resolvePartPath({}, path);
            }
        }
    }
    return {};
}

// False if the package cannot be read, or lists no files.
bool readPackage(Zip& zip, const std::string& opf, Package& out)
{
    const auto index = zip.find(opf);
    if (!index)
        return false;
    const auto entry = zip.open(*index);
    if (!entry)
        return false;
    XmlReader xml(fillFrom(*entry));
    enum class Field { None, Title, Creator } field = Field::None;
    bool inMetadata = false;
    std::string text;
    for (Token t = xml.next(); t != Token::Done; t = xml.next()) {
        const std::string_view name = xml.name();
        if (t == Token::Start) {
            if (name == "metadata") {
                inMetadata = true;
            } else if (inMetadata && (name == "title" || name == "creator")) {
                field = name == "title" ? Field::Title : Field::Creator;
                text.clear();
            } else if (name == "item" && out.manifest.size() < kMaxItems) {
                std::string href = pathOfHref(xml.attribute("href"));
                out.manifest.push_back({xml.attribute("id"), resolvePartPath(opf, href),
                    xml.attribute("media-type"), std::move(href)});
            } else if (name == "itemref" && out.spine.size() < kMaxItems) {
                out.spine.push_back(xml.attribute("idref"));
            }
        } else if (t == Token::Text) {
            if (field != Field::None && text.size() < kMaxNameBytes)
                text.append(xml.text());
        } else if (t == Token::End) {
            if (name == "metadata") {
                inMetadata = false;
            } else if (field == Field::Title && name == "title") {
                if (out.title.empty())
                    out.title = text;
                field = Field::None;
            } else if (field == Field::Creator && name == "creator") {
                if (!text.empty() && out.authors.size() < kMaxAuthors)
                    out.authors.push_back(text);
                field = Field::None;
            }
        }
    }
    return !out.manifest.empty();
}

// The files a publisher's copy protection (Adobe's, Apple's, ...) scrambled:
// META-INF/encryption.xml lists them. Fonts are listed there too (the open
// "font obfuscation"); they are not pages.
std::unordered_set<std::string> scrambledFiles(Zip& zip)
{
    std::unordered_set<std::string> out;
    const auto index = zip.find("META-INF/encryption.xml");
    if (!index)
        return out;
    const auto entry = zip.open(*index);
    if (!entry)
        return out;
    XmlReader xml(fillFrom(*entry));
    for (Token t = xml.next(); t != Token::Done && out.size() < kMaxItems; t = xml.next()) {
        if (t == Token::Start && xml.name() == "CipherReference")
            out.insert(folded(pathOfHref(xml.attribute("URI"))));
    }
    return out;
}

bool isPage(const Item& item)
{
    return equalsFolded(item.type, "application/xhtml+xml") || equalsFolded(item.type, "text/html");
}

// A page a protection scrambled without listing it in encryption.xml reads
// as bytes, not as text: a NUL in its first bytes (UTF-16 pages have them,
// and begin with a byte order mark).
bool looksScrambled(std::string_view bytes)
{
    if (bytes.starts_with("\xFF\xFE") || bytes.starts_with("\xFE\xFF"))
        return false;
    return bytes.substr(0, 4096).find('\0') != std::string_view::npos;
}

} // namespace

Status extractEpub(Zip& zip, Writer& out, unsigned codePage)
{
    const std::string opf = packagePath(zip);
    Package package;
    if (opf.empty() || !readPackage(zip, opf, package))
        return Status::Broken;

    // The pages in reading order; a package with no usable spine reads the
    // pages of its manifest as they stand.
    std::unordered_map<std::string_view, const Item*> byId;
    for (const Item& item : package.manifest)
        byId.emplace(item.id, &item);
    std::vector<const Item*> pages;
    for (const std::string& id : package.spine) {
        const auto it = byId.find(id);
        if (it != byId.end() && isPage(*it->second))
            pages.push_back(it->second);
    }
    if (pages.empty()) {
        for (const Item& item : package.manifest) {
            if (isPage(item))
                pages.push_back(&item);
        }
    }

    const std::unordered_set<std::string> scrambled = scrambledFiles(zip);
    const auto readable = [&](const Item* page) { return !scrambled.contains(folded(page->path)); };
    if (!pages.empty() && std::none_of(pages.begin(), pages.end(), readable))
        return Status::Encrypted;

    if (!package.title.empty()) {
        out.putUtf8(package.title);
        out.newline();
    }
    for (const std::string& author : package.authors) {
        out.putUtf8(author);
        out.newline();
    }
    std::string bytes;
    for (const Item* page : pages) {
        if (out.full())
            break;
        const auto index = zip.find(page->path);
        if (!readable(page) || !index || !zip.readAll(*index, bytes, kMaxPageBytes) || looksScrambled(bytes))
            continue;
        extractMarkup(bytes, out, codePage);
    }
    return Status::Ok;
}

Status extractEpubStruct(Zip& zip, unsigned codePage, structproto::Document& out)
{
    out = {};
    std::string written;
    const std::string opf = packagePath(zip, &written);
    Package package;
    if (opf.empty() || refusedPath(written) || !readPackage(zip, opf, package))
        return Status::Broken;

    std::unordered_map<std::string_view, const Item*> byId;
    for (const Item& item : package.manifest)
        byId.emplace(item.id, &item);
    std::vector<const Item*> pages;
    for (const std::string& id : package.spine) {
        const auto it = byId.find(id);
        if (it != byId.end() && isPage(*it->second) && !refusedPath(it->second->href))
            pages.push_back(it->second);
    }
    if (pages.empty()) {
        for (const Item& item : package.manifest) {
            if (isPage(item) && !refusedPath(item.href))
                pages.push_back(&item);
        }
    }
    if (pages.empty())
        return Status::Broken;

    const std::unordered_set<std::string> scrambled = scrambledFiles(zip);
    const auto readable = [&](const Item* page) { return !scrambled.contains(folded(page->path)); };
    if (std::none_of(pages.begin(), pages.end(), readable))
        return Status::Encrypted;

    structproto::Builder made;
    StructImages images(made);
    // Manifest entries by folded path, for an <img> src to resolve to.
    std::unordered_map<std::string, const Item*> byPath;
    for (const Item& item : package.manifest)
        byPath.emplace(folded(item.path), &item);
    if (!package.title.empty())
        made.add(structproto::Kind::Heading, 1, package.title);
    for (const std::string& author : package.authors)
        made.add(structproto::Kind::Para, 0, author);
    std::string bytes;
    int chapters = 0;
    for (const Item* page : pages) {
        if (made.full())
            break;
        const auto index = zip.find(page->path);
        // The entry's own name too: one that climbs out of the zip is not
        // read, though nothing here would ever write it to disk.
        if (!readable(page) || !index || refusedPath(zip.name(*index))
            || !zip.readAll(*index, bytes, kMaxPageBytes) || looksScrambled(bytes))
            continue;
        structproto::Builder chapter;
        // A picture in the page: its src resolved against the page and
        // matched to a manifest entry (never fetched, never read from
        // outside the zip); anything else is a placeholder in place.
        const StructImageFn picture = [&](std::string_view src, std::string_view) -> StructImageRef {
            using structproto::ImageReason;
            while (!src.empty() && (src.front() == ' ' || src.front() == '\t'))
                src.remove_prefix(1);
            while (!src.empty() && (src.back() == ' ' || src.back() == '\t'))
                src.remove_suffix(1);
            if (src.empty())
                return StructImages::placeholder(ImageReason::Failed);
            if (src.starts_with("//"))
                return StructImages::placeholder(ImageReason::External);
            // A scheme (http:, https:, file:, data:, cid:): outside the
            // book, or embedded in the page -- neither is fetched/read.
            const std::size_t colon = src.find(':');
            const std::size_t slash = src.find('/');
            if (colon != std::string_view::npos && (slash == std::string_view::npos || colon < slash)
                && colon > 0 && ((src[0] >= 'a' && src[0] <= 'z') || (src[0] >= 'A' && src[0] <= 'Z'))) {
                std::string scheme;
                for (const char c : src.substr(0, colon))
                    scheme.push_back(c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c);
                return StructImages::placeholder(scheme == "http" || scheme == "https" || scheme == "file"
                        ? ImageReason::External
                        : ImageReason::Unsupported);
            }
            const std::string resolved = resolvePartPath(page->path, pathOfHref(src));
            const auto found = byPath.find(folded(resolved));
            if (found == byPath.end())
                return StructImages::placeholder(ImageReason::Failed); // not in the manifest
            const Item& item = *found->second;
            if (const auto hit = images.cached(folded(item.path)))
                return *hit;
            if (refusedPath(item.href) || scrambled.contains(folded(item.path)))
                return StructImages::placeholder(ImageReason::Failed);
            const auto entry = zip.find(item.path);
            std::string encoded;
            if (!entry || refusedPath(zip.name(*entry))
                || !zip.readAll(*entry, encoded, kMaxEncodedImageBytes + 1))
                return StructImages::placeholder(ImageReason::Failed);
            return images.addKeyed(folded(item.path), encoded,
                structImageHintDecoded(item.type) || structImageHintPlaceholder(item.type)
                    ? std::string_view(item.type)
                    : std::string_view(item.path));
        };
        extractMarkupStruct(bytes, codePage, chapter, picture);
        if (chapter.blocks() == 0)
            continue;
        ++chapters;
        // The page's own first heading names the chapter and is not said
        // twice; a page with none is numbered.
        std::size_t first = 0;
        std::string label;
        const structproto::Block& head = chapter.document().blocks.front();
        if (head.kind == structproto::Kind::Heading && !head.text.empty()) {
            label = head.text;
            first = 1;
        } else {
            label = "\xE7\xAC\xAC " + std::to_string(chapters) + " \xE7\xAB\xA0"; // 第 N 章
        }
        made.add(structproto::Kind::Chapter, 0, label);
        for (std::size_t i = first; i < chapter.blocks() && !made.full(); ++i) {
            const structproto::Block& block = chapter.document().blocks[i];
            made.add(block.kind, block.level, block.text, block.imageIndex, block.imageReason);
        }
        if (chapter.document().truncated)
            made.document().truncated = true;
    }
    out = made.take();
    return out.blocks.empty() ? Status::NoText : Status::Ok;
}

} // namespace ws::extract
