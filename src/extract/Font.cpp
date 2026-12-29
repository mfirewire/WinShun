#include "Font.h"

#include "miniz.h"

#include <windows.h>
#include <dwrite.h>
#include <dwrite_2.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <memory>
#include <utility>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace ws::extract {

namespace {

constexpr std::uint32_t kCanvasWidth = 1280;
constexpr std::uint32_t kCanvasHeight = 880;
constexpr float kMargin = 48.0f;

struct FontData {
    std::string bytes;
};

// The font's bytes as a DirectWrite file stream: fragments point into the
// bytes, which outlive the face (renderFont holds them).
class FontStream final : public IDWriteFontFileStream {
public:
    explicit FontStream(std::shared_ptr<const FontData> data)
        : m_data(std::move(data))
    {
    }
    STDMETHODIMP QueryInterface(REFIID riid, void** out) override
    {
        if (!out)
            return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IDWriteFontFileStream)) {
            *out = static_cast<IDWriteFontFileStream*>(this);
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return ++m_refs; }
    STDMETHODIMP_(ULONG) Release() override
    {
        const ULONG left = --m_refs;
        if (left == 0)
            delete this;
        return left;
    }
    STDMETHODIMP ReadFileFragment(const void** fragmentStart, UINT64 offset, UINT64 size, void** fragmentContext) override
    {
        if (!fragmentStart || !fragmentContext || offset > m_data->bytes.size()
            || size > m_data->bytes.size() - static_cast<std::size_t>(offset))
            return E_FAIL;
        *fragmentStart = m_data->bytes.data() + static_cast<std::size_t>(offset);
        *fragmentContext = nullptr;
        return S_OK;
    }
    STDMETHODIMP_(void) ReleaseFileFragment(void*) override {}
    STDMETHODIMP GetFileSize(UINT64* size) override
    {
        if (!size)
            return E_POINTER;
        *size = m_data->bytes.size();
        return S_OK;
    }
    STDMETHODIMP GetLastWriteTime(UINT64* time) override
    {
        if (!time)
            return E_POINTER;
        *time = 0;
        return S_OK;
    }

private:
    ~FontStream() = default;
    std::atomic<ULONG> m_refs {1};
    std::shared_ptr<const FontData> m_data;
};

// The key of a custom font file reference is the address of the shared bytes
// holder renderFont keeps on its stack until the face is gone.
class FontLoader final : public IDWriteFontFileLoader {
public:
    STDMETHODIMP QueryInterface(REFIID riid, void** out) override
    {
        if (!out)
            return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IDWriteFontFileLoader)) {
            *out = static_cast<IDWriteFontFileLoader*>(this);
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return ++m_refs; }
    STDMETHODIMP_(ULONG) Release() override
    {
        const ULONG left = --m_refs;
        if (left == 0)
            delete this;
        return left;
    }
    STDMETHODIMP CreateStreamFromKey(const void* key, UINT32 keySize, IDWriteFontFileStream** stream) override
    {
        if (!key || keySize != sizeof(std::shared_ptr<const FontData>) || !stream)
            return E_INVALIDARG;
        *stream = new FontStream(*static_cast<const std::shared_ptr<const FontData>*>(key));
        return S_OK;
    }

private:
    ~FontLoader() = default;
    std::atomic<ULONG> m_refs {1};
};

std::uint16_t be16(const unsigned char* p)
{
    return static_cast<std::uint16_t>((p[0] << 8) | p[1]);
}

std::uint32_t be32(const unsigned char* p)
{
    return (std::uint32_t {p[0]} << 24) | (std::uint32_t {p[1]} << 16) | (std::uint32_t {p[2]} << 8) | p[3];
}

void put16(std::string& out, std::size_t at, std::uint16_t value)
{
    out[at] = static_cast<char>(value >> 8);
    out[at + 1] = static_cast<char>(value);
}

void put32(std::string& out, std::size_t at, std::uint32_t value)
{
    out[at] = static_cast<char>(value >> 24);
    out[at + 1] = static_cast<char>(value >> 16);
    out[at + 2] = static_cast<char>(value >> 8);
    out[at + 3] = static_cast<char>(value);
}

void appendUtf8(std::string& out, char32_t c)
{
    if (c < 0x80) {
        out += static_cast<char>(c);
    } else if (c < 0x800) {
        out += static_cast<char>(0xC0 | (c >> 6));
        out += static_cast<char>(0x80 | (c & 0x3F));
    } else if (c < 0x10000) {
        out += static_cast<char>(0xE0 | (c >> 12));
        out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (c & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (c >> 18));
        out += static_cast<char>(0x80 | ((c >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (c & 0x3F));
    }
}

// One 'name' table string as UTF-8 (UTF-16BE of a Windows/Unicode record,
// else the bytes of a Mac record as far as they are ASCII), of a bounded
// length and on one line.
std::string nameString(const unsigned char* p, std::size_t bytes, bool utf16)
{
    std::string out;
    if (utf16) {
        for (std::size_t i = 0; i + 1 < bytes && out.size() < fontproto::kMaxNameBytes; i += 2) {
            char32_t c = be16(p + i);
            if (c >= 0xD800 && c <= 0xDBFF && i + 3 < bytes) {
                const char32_t low = be16(p + i + 2);
                if (low >= 0xDC00 && low <= 0xDFFF) {
                    c = 0x10000 + ((c - 0xD800) << 10) + (low - 0xDC00);
                    i += 2;
                }
            }
            if (c >= 0x20 && c != 0x7F)
                appendUtf8(out, c);
        }
    } else {
        for (std::size_t i = 0; i < bytes && out.size() < fontproto::kMaxNameBytes; ++i) {
            if (p[i] >= 0x20 && p[i] < 0x7F)
                out += static_cast<char>(p[i]);
        }
    }
    while (!out.empty() && out.back() == ' ')
        out.pop_back();
    const std::size_t first = out.find_first_not_of(' ');
    return first == std::string::npos ? std::string() : out.substr(first);
}

// The face's names by name ID (1 family, 2 subfamily, 4 full, 5 version,
// 16/17 the typographic pair, preferred): the 'name' table read here, every
// offset checked — a font's tables are anyone's.
std::string faceName(IDWriteFontFace* face, std::uint16_t wanted, std::uint16_t fallback)
{
    const void* data = nullptr;
    UINT32 size = 0;
    void* context = nullptr;
    BOOL exists = FALSE;
    if (FAILED(face->TryGetFontTable(DWRITE_MAKE_OPENTYPE_TAG('n', 'a', 'm', 'e'), &data, &size, &context, &exists))
        || !exists || !data || size < 6)
        return {};
    const auto* table = static_cast<const unsigned char*>(data);
    const std::uint16_t count = be16(table + 2);
    const std::uint16_t stringsAt = be16(table + 4);
    std::string best;
    int bestScore = -1;
    for (std::uint16_t i = 0; i < count; ++i) {
        const std::size_t at = 6 + std::size_t {i} * 12;
        if (at + 12 > size)
            break;
        const std::uint16_t platform = be16(table + at);
        const std::uint16_t encoding = be16(table + at + 2);
        const std::uint16_t language = be16(table + at + 4);
        const std::uint16_t nameId = be16(table + at + 6);
        const std::uint16_t length = be16(table + at + 8);
        const std::uint16_t offset = be16(table + at + 10);
        if (nameId != wanted && nameId != fallback)
            continue;
        const bool utf16 = platform == 0 || (platform == 3 && (encoding == 1 || encoding == 10));
        if (!utf16 && platform != 1)
            continue;
        const std::size_t from = std::size_t {stringsAt} + offset;
        if (from > size || length > size - from)
            continue;
        int score = nameId == wanted ? 100 : 0;
        score += utf16 ? 10 : 0;
        score += language == 0x0804 ? 4 : language == 0x0409 ? 3 : language == 0 ? 1 : 0;
        if (score <= bestScore)
            continue;
        std::string text = nameString(table + from, length, utf16);
        if (!text.empty()) {
            best = std::move(text);
            bestScore = score;
        }
    }
    face->ReleaseFontTable(context);
    return best;
}

std::vector<char32_t> codepointsOf(std::string_view utf8)
{
    std::vector<char32_t> out;
    for (std::size_t i = 0; i < utf8.size();) {
        const auto c = static_cast<unsigned char>(utf8[i]);
        if (c < 0x80) {
            out.push_back(c);
            ++i;
            continue;
        }
        const std::size_t n = (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 ? 4 : 0;
        if (n == 0 || i + n > utf8.size()) {
            ++i;
            continue;
        }
        char32_t value = c & (0x7F >> n);
        bool valid = true;
        for (std::size_t k = 1; k < n; ++k) {
            const auto next = static_cast<unsigned char>(utf8[i + k]);
            if ((next & 0xC0) != 0x80)
                valid = false;
            value = (value << 6) | (next & 0x3F);
        }
        if (valid && value <= 0x10FFFF)
            out.push_back(value);
        i += n;
    }
    return out;
}

// One specimen line drawn into the picture (black on white) at `baseline`:
// glyphs past the right margin are left off. False: DirectWrite would not
// draw it (the other lines still show).
bool drawLine(IDWriteFactory* factory, IDWriteFactory2* factory2, IDWriteFontFace* face, std::string_view utf8,
    float emSize, float baseline, std::string& bgra)
{
    std::vector<char32_t> points = codepointsOf(utf8);
    if (points.empty())
        return false;
    std::vector<UINT16> glyphs(points.size());
    if (FAILED(face->GetGlyphIndices(reinterpret_cast<const UINT32*>(points.data()),
            static_cast<UINT32>(points.size()), glyphs.data())))
        return false;
    DWRITE_FONT_METRICS metrics {};
    face->GetMetrics(&metrics);
    if (metrics.designUnitsPerEm == 0)
        return false;
    const float scale = emSize / metrics.designUnitsPerEm;
    std::vector<DWRITE_GLYPH_METRICS> design(points.size());
    if (FAILED(face->GetDesignGlyphMetrics(glyphs.data(), static_cast<UINT32>(glyphs.size()), design.data(), FALSE)))
        return false;
    std::vector<float> advances(points.size());
    std::size_t count = 0;
    float width = 0;
    for (std::size_t i = 0; i < points.size(); ++i) {
        const float advance = design[i].advanceWidth * scale;
        if (count > 0 && width + advance > kCanvasWidth - 2 * kMargin)
            break;
        advances[i] = advance;
        width += advance;
        ++count;
    }
    DWRITE_GLYPH_RUN run {};
    run.fontFace = face;
    run.fontEmSize = emSize;
    run.glyphCount = static_cast<UINT32>(count);
    run.glyphIndices = glyphs.data();
    run.glyphAdvances = advances.data();
    run.glyphOffsets = nullptr;
    run.isSideways = FALSE;
    run.bidiLevel = 0;
    ComPtr<IDWriteGlyphRunAnalysis> analysis;
    // ALIASED_1x1 below is a single-byte texture: it pairs only with the
    // aliased mode or Factory2 grayscale antialiasing. NATURAL with it
    // succeeds with zeroed bounds, which drew a blank specimen as Ok.
    if (factory2) {
        const DWRITE_MATRIX identity {1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f};
        if (FAILED(factory2->CreateGlyphRunAnalysis(&run, &identity, DWRITE_RENDERING_MODE_NATURAL,
                DWRITE_MEASURING_MODE_NATURAL, DWRITE_GRID_FIT_MODE_ENABLED,
                DWRITE_TEXT_ANTIALIAS_MODE_GRAYSCALE, kMargin, baseline, &analysis)))
            return false;
    } else if (FAILED(factory->CreateGlyphRunAnalysis(&run, 1.0f, nullptr, DWRITE_RENDERING_MODE_ALIASED,
                   DWRITE_MEASURING_MODE_NATURAL, kMargin, baseline, &analysis))) {
        return false;
    }
    RECT bounds {};
    if (FAILED(analysis->GetAlphaTextureBounds(DWRITE_TEXTURE_ALIASED_1x1, &bounds)))
        return false;
    const LONG w = bounds.right - bounds.left;
    const LONG h = bounds.bottom - bounds.top;
    if (w <= 0 || h <= 0 || w > static_cast<LONG>(kCanvasWidth) || h > static_cast<LONG>(kCanvasHeight))
        return false;
    std::vector<unsigned char> alpha(static_cast<std::size_t>(w) * h);
    if (FAILED(analysis->CreateAlphaTexture(DWRITE_TEXTURE_ALIASED_1x1, &bounds, alpha.data(),
            static_cast<UINT32>(alpha.size()))))
        return false;
    for (LONG y = 0; y < h; ++y) {
        const LONG top = bounds.top + y;
        if (top < 0 || top >= static_cast<LONG>(kCanvasHeight))
            continue;
        for (LONG x = 0; x < w; ++x) {
            const LONG left = bounds.left + x;
            if (left < 0 || left >= static_cast<LONG>(kCanvasWidth))
                continue;
            const unsigned char a = alpha[static_cast<std::size_t>(y) * w + x];
            if (a == 0)
                continue;
            char* pixel = &bgra[(static_cast<std::size_t>(top) * kCanvasWidth + left) * 4];
            const unsigned char grey = static_cast<unsigned char>(255 - a);
            // Over white, and over what an earlier glyph of the line left.
            pixel[0] = pixel[1] = pixel[2]
                = static_cast<char>(std::min(static_cast<unsigned char>(pixel[0]), grey));
            pixel[3] = static_cast<char>(255);
        }
    }
    return true;
}

} // namespace

bool woffToSfnt(std::string_view woff, std::string& sfnt)
{
    sfnt.clear();
    const auto* bytes = reinterpret_cast<const unsigned char*>(woff.data());
    if (woff.size() < 44 || woff.substr(0, 4) != "wOFF")
        return false;
    const std::uint32_t flavor = be32(bytes + 4);
    if (flavor != 0x00010000 && flavor != 0x4F54544F /* OTTO */ && flavor != 0x74727565 /* true */
        && flavor != 0x74797031 /* typ1 */)
        return false;
    const std::uint32_t length = be32(bytes + 8);
    const std::uint16_t tables = be16(bytes + 12);
    const std::uint32_t totalSfnt = be32(bytes + 16);
    if (tables == 0 || tables > 256 || length < 44 || length > woff.size()
        || 44ull + std::uint64_t {tables} * 20 > length || totalSfnt > kFontBytes)
        return false;
    struct Table {
        std::uint32_t tag = 0;
        std::uint32_t offset = 0; // in the WOFF
        std::uint32_t compressed = 0;
        std::uint32_t original = 0;
        std::uint32_t checksum = 0;
        std::uint32_t at = 0; // in the rebuilt sfnt
    };
    std::vector<Table> directory;
    directory.reserve(tables);
    std::uint64_t rebuilt = 12ull + std::uint64_t {tables} * 16;
    for (std::uint16_t i = 0; i < tables; ++i) {
        const unsigned char* entry = bytes + 44 + std::size_t {i} * 20;
        Table table {be32(entry), be32(entry + 4), be32(entry + 8), be32(entry + 12), be32(entry + 16), 0};
        if (table.compressed > table.original || table.offset > length
            || table.compressed > length - table.offset)
            return false;
        for (const Table& seen : directory) {
            if (seen.tag == table.tag)
                return false; // a tag twice is not a font directory
        }
        rebuilt = (rebuilt + 3) & ~std::uint64_t {3};
        if (rebuilt > kFontBytes || table.original > kFontBytes - rebuilt)
            return false;
        table.at = static_cast<std::uint32_t>(rebuilt);
        rebuilt += table.original;
        directory.push_back(table);
    }
    if (rebuilt > totalSfnt)
        return false; // the header's own size for the font it came from
    sfnt.assign(static_cast<std::size_t>(rebuilt), '\0');
    put32(sfnt, 0, flavor);
    put16(sfnt, 4, tables);
    std::uint16_t selector = 0;
    while ((1u << (selector + 1)) <= tables)
        ++selector;
    const std::uint16_t searchRange = static_cast<std::uint16_t>(16u << selector);
    put16(sfnt, 6, searchRange);
    put16(sfnt, 8, selector);
    put16(sfnt, 10, static_cast<std::uint16_t>(16u * tables - searchRange));
    for (std::size_t i = 0; i < directory.size(); ++i) {
        const Table& table = directory[i];
        const std::size_t entry = 12 + i * 16;
        put32(sfnt, entry, table.tag);
        put32(sfnt, entry + 4, table.checksum);
        put32(sfnt, entry + 8, table.at);
        put32(sfnt, entry + 12, table.original);
        char* into = sfnt.data() + table.at;
        if (table.compressed == table.original) {
            std::memcpy(into, bytes + table.offset, table.original);
            continue;
        }
        mz_stream stream {};
        stream.next_in = bytes + table.offset;
        stream.avail_in = table.compressed;
        stream.next_out = reinterpret_cast<unsigned char*>(into);
        stream.avail_out = table.original;
        if (mz_inflateInit(&stream) != MZ_OK)
            return false;
        const int ended = mz_inflate(&stream, MZ_FINISH);
        const bool whole = ended == MZ_STREAM_END && stream.total_out == table.original;
        mz_inflateEnd(&stream);
        if (!whole)
            return false;
    }
    return true;
}

Status renderFont(Source& source, std::uint32_t faceIndex, fontproto::Specimen& out)
{
    out = {};
    const std::uint64_t size = source.size();
    if (size < 12 || size > kFontBytes)
        return size > kFontBytes ? Status::Unsupported : Status::Broken;
    auto data = std::make_shared<FontData>();
    data->bytes.resize(static_cast<std::size_t>(size));
    if (!source.readExact(0, data->bytes.data(), data->bytes.size()))
        return Status::Broken;
    const std::string_view head(data->bytes.data(), 4);
    if (head == "wOF2")
        return Status::Unsupported; // Brotli is not taken for one format: the handler's face instead
    if (head == "wOFF") {
        std::string sfnt;
        if (!woffToSfnt(data->bytes, sfnt))
            return Status::Broken;
        data->bytes = std::move(sfnt);
    }
    const std::string_view sfntHead(data->bytes.data(), 4); // head's bytes may have been replaced
    const bool collection = sfntHead == "ttcf";
    if (!collection && sfntHead != "OTTO" && sfntHead != "true" && sfntHead != "typ1"
        && !(static_cast<unsigned char>(sfntHead[0]) == 0 && static_cast<unsigned char>(sfntHead[1]) == 1
            && sfntHead[2] == 0 && sfntHead[3] == 0))
        return Status::Unsupported;

    // Isolated, not shared: no font cache outlives the request, so the
    // loader's key (the bytes holder above) is never asked for again once
    // this returns.
    ComPtr<IDWriteFactory> factory;
    if (FAILED(::DWriteCreateFactory(DWRITE_FACTORY_TYPE_ISOLATED, __uuidof(IDWriteFactory),
            reinterpret_cast<IUnknown**>(factory.GetAddressOf()))))
        return Status::Broken;
    // Grayscale antialiasing when the system has it (Win8.1+); without it
    // drawLine falls back to aliased rendering rather than failing.
    ComPtr<IDWriteFactory2> factory2;
    factory.As(&factory2);
    ComPtr<FontLoader> loader(new FontLoader());
    if (FAILED(factory->RegisterFontFileLoader(loader.Get())))
        return Status::Broken;
    // Whatever happens below, the loader goes and the bytes outlive the face.
    struct Unregister {
        IDWriteFactory* factory;
        IDWriteFontFileLoader* loader;
        ~Unregister() { factory->UnregisterFontFileLoader(loader); }
    } const unregister {factory.Get(), loader.Get()};

    const std::shared_ptr<const FontData> held = data;
    ComPtr<IDWriteFontFile> file;
    if (FAILED(factory->CreateCustomFontFileReference(&held, sizeof held, loader.Get(), &file)))
        return Status::Broken;
    BOOL supported = FALSE;
    DWRITE_FONT_FILE_TYPE fileType = DWRITE_FONT_FILE_TYPE_UNKNOWN;
    DWRITE_FONT_FACE_TYPE faceType = DWRITE_FONT_FACE_TYPE_UNKNOWN;
    UINT32 faces = 0;
    if (FAILED(file->Analyze(&supported, &fileType, &faceType, &faces)) || !supported || faces == 0)
        return Status::Unsupported;
    if (faceIndex >= faces)
        return Status::Unsupported; // a face the file does not hold
    IDWriteFontFile* files[] = {file.Get()};
    ComPtr<IDWriteFontFace> face;
    if (FAILED(factory->CreateFontFace(faceType, 1, files, faceIndex, DWRITE_FONT_SIMULATIONS_NONE, &face)))
        return Status::Broken;

    out.faces = std::min<std::uint32_t>(faces, fontproto::kMaxFaces);
    out.faceIndex = faceIndex;
    // The faces' names, so the preview can offer the others of a
    // collection; a face that will not be made is named by its place.
    const std::uint32_t named = std::min<std::uint32_t>(faces, fontproto::kMaxFaceNames);
    out.faceNames.reserve(named);
    for (std::uint32_t i = 0; i < named; ++i) {
        if (i == faceIndex) {
            out.faceNames.push_back({}); // filled from the specimen's own names below
            continue;
        }
        ComPtr<IDWriteFontFace> other;
        std::string name;
        if (SUCCEEDED(factory->CreateFontFace(faceType, 1, files, i, DWRITE_FONT_SIMULATIONS_NONE, &other))) {
            name = faceName(other.Get(), 4, 1);
            if (name.empty())
                name = faceName(other.Get(), 16, 1);
        }
        out.faceNames.push_back(std::move(name));
    }
    out.glyphs = face->GetGlyphCount();
    out.family = faceName(face.Get(), 16, 1);
    out.subfamily = faceName(face.Get(), 17, 2);
    out.fullName = faceName(face.Get(), 4, 1);
    out.version = faceName(face.Get(), 5, 5);
    if (faceIndex < out.faceNames.size())
        out.faceNames[faceIndex] = !out.fullName.empty() ? out.fullName : out.family;
    {
        const void* table = nullptr;
        UINT32 tableSize = 0;
        void* context = nullptr;
        BOOL exists = FALSE;
        if (SUCCEEDED(face->TryGetFontTable(DWRITE_MAKE_OPENTYPE_TAG('O', 'S', '/', '2'), &table, &tableSize,
                &context, &exists))
            && exists && table && tableSize >= 6) {
            const auto* os2 = static_cast<const unsigned char*>(table);
            out.weight = be16(os2 + 4);
            if (tableSize >= 64)
                out.italic = (be16(os2 + 62) & 1) != 0; // fsSelection's italic bit
            face->ReleaseFontTable(context);
        }
    }

    out.width = kCanvasWidth;
    out.height = kCanvasHeight;
    out.bgra.assign(std::size_t {kCanvasWidth} * kCanvasHeight * 4, static_cast<char>(255));
    DWRITE_FONT_METRICS metrics {};
    face->GetMetrics(&metrics);
    const float upem = metrics.designUnitsPerEm != 0 ? metrics.designUnitsPerEm : 1000.0f;
    const std::string title = !out.fullName.empty() ? out.fullName
        : !out.family.empty() ? out.family
                              : "AaBbCc";
    const std::pair<std::string_view, float> lines[] = {
        {title, 54.0f},
        {"ABCDEFGHIJKLMNOPQRSTUVWXYZ", 34.0f},
        {"abcdefghijklmnopqrstuvwxyz", 34.0f},
        {"0123456789 .,;:!?@#%&*()[]{}", 30.0f},
        {"The quick brown fox jumps over the lazy dog.", 28.0f},
        {"永和九年，岁在癸丑，暮春之初，会于会稽山阴之兰亭。", 30.0f},
        {"Pack my box with five dozen liquor jugs. 1234567890", 20.0f},
    };
    float top = kMargin * 0.75f;
    int drawn = 0;
    for (const auto& [text, emSize] : lines) {
        const float ascent = metrics.ascent / upem * emSize;
        const float lineHeight = (metrics.ascent + metrics.descent) / upem * emSize * 1.3f;
        if (top + lineHeight > kCanvasHeight - kMargin * 0.5f)
            break;
        drawn += drawLine(factory.Get(), factory2.Get(), face.Get(), text, emSize, top + ascent, out.bgra) ? 1 : 0;
        top += std::max(lineHeight, emSize * 1.35f);
    }
    // A specimen with no ink is a failure, not a blank picture: lines can
    // report success with an all-zero alpha texture (missing glyphs), and
    // every line failing must land on Facts with its reason, not white.
    bool ink = false;
    for (const char byte : out.bgra) {
        if (static_cast<unsigned char>(byte) != 255) {
            ink = true;
            break;
        }
    }
    if (drawn == 0 || !ink) {
        out.bgra.clear();
        return Status::Broken;
    }
    return Status::Ok;
}

} // namespace ws::extract
