// A structured document's pictures, decoded in the sandbox (see
// StructImages.h): the bytes' own magic decides the kind, only
// png/jpeg/gif/bmp reach WIC, and the WIC container must be the kind
// the magic said -- no other codec (HEIF, WebP, a Store add-on) is
// ever asked to read a document's picture. Scaled inside the protocol
// caps before the pixels are copied out; a picture too large at its
// source is left out from its header, before any decoding of it.

#include "StructImages.h"

#include <windows.h>
#include <propvarutil.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstring>

using Microsoft::WRL::ComPtr;

namespace ws::extract {

namespace {

using structproto::ImageReason;

enum class Kind { Unknown, Png, Jpeg, Gif, Bmp, Placeholder };

char lower(char c)
{
    return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
}

// The kind a name/media type/extension names, by its last component:
// "word/media/a.JPG" and "image/jpeg" both jpeg.
Kind hintKind(std::string_view hint)
{
    std::string tail;
    for (const char c : hint) {
        if (c == '/' || c == '\\' || c == '.' || c == ';' || c == ' ' || c == '\t')
            tail.clear();
        else
            tail.push_back(lower(c));
    }
    if (tail == "png")
        return Kind::Png;
    if (tail == "jpg" || tail == "jpeg" || tail == "jpe" || tail == "jfif")
        return Kind::Jpeg;
    if (tail == "gif")
        return Kind::Gif;
    if (tail == "bmp" || tail == "dib")
        return Kind::Bmp;
    if (tail == "webp" || tail == "tif" || tail == "tiff" || tail == "emf" || tail == "wmf" || tail == "svg"
        || tail == "ico" || tail == "cur" || tail == "heic" || tail == "heif" || tail == "avif" || tail == "jxl"
        || tail == "jxr" || tail == "wdp" || tail == "hdp" || tail == "dds" || tail == "pict" || tail == "pct")
        return Kind::Placeholder;
    return Kind::Unknown;
}

bool startsWith(std::string_view bytes, std::string_view magic)
{
    return bytes.size() >= magic.size() && bytes.substr(0, magic.size()) == magic;
}

// The kind the bytes themselves are, by magic. Placeholder: a kind
// known and not decoded here. Unknown: nothing this preview decodes,
// and WIC is not asked either.
Kind sniffKind(std::string_view bytes)
{
    if (startsWith(bytes, "\x89PNG\r\n\x1A\n"))
        return Kind::Png;
    if (startsWith(bytes, "\xFF\xD8\xFF"))
        return Kind::Jpeg;
    if (startsWith(bytes, "GIF87a") || startsWith(bytes, "GIF89a"))
        return Kind::Gif;
    if (bytes.size() >= 18 && startsWith(bytes, "BM")) {
        // A BMP file header, then a DIB header of a known size.
        std::uint32_t dib = 0;
        std::memcpy(&dib, bytes.data() + 14, 4);
        if (dib == 12 || dib == 40 || dib == 52 || dib == 56 || dib == 108 || dib == 124)
            return Kind::Bmp;
    }
    if (bytes.size() >= 12 && startsWith(bytes, "RIFF") && bytes.substr(8, 4) == "WEBP")
        return Kind::Placeholder; // webp
    if (startsWith(bytes, "II\x2A\x00") || startsWith(bytes, "MM\x00\x2A"))
        return Kind::Placeholder; // tiff
    if (bytes.size() >= 44 && bytes.substr(40, 4) == " EMF")
        return Kind::Placeholder; // emf: the header's signature
    if (startsWith(bytes, "\xD7\xCD\xC6\x9A"))
        return Kind::Placeholder; // a placeable wmf
    if (startsWith(bytes, "\x00\x00\x01\x00") || startsWith(bytes, "\x00\x00\x02\x00"))
        return Kind::Placeholder; // ico/cur
    if (bytes.size() >= 12 && bytes.substr(4, 4) == "ftyp")
        return Kind::Placeholder; // heic/heif/avif and kin
    // svg: XML text with an <svg element near its start (after a BOM, an
    // XML declaration or a doctype). The whole of it is never parsed.
    {
        std::string head;
        for (const char c : bytes.substr(0, std::min<std::size_t>(bytes.size(), 1024)))
            head.push_back(lower(c));
        if (head.find("<svg") != std::string::npos)
            return Kind::Placeholder;
    }
    return Kind::Unknown;
}

const GUID& containerOf(Kind kind)
{
    switch (kind) {
    case Kind::Png:
        return GUID_ContainerFormatPng;
    case Kind::Jpeg:
        return GUID_ContainerFormatJpeg;
    case Kind::Gif:
        return GUID_ContainerFormatGif;
    default:
        return GUID_ContainerFormatBmp;
    }
}

// The size a source is shown at: inside the side and pixel caps, aspect
// kept, never grown.
void shownSize(std::uint32_t width, std::uint32_t height, std::uint32_t& outWidth, std::uint32_t& outHeight)
{
    const double scale = std::min({1.0, double(structproto::kMaxImageSide) / std::max(width, height),
        std::sqrt(double(structproto::kMaxImagePixels) / (double(width) * height))});
    outWidth = std::max(1u, static_cast<std::uint32_t>(width * scale));
    outHeight = std::max(1u, static_cast<std::uint32_t>(height * scale));
    while (std::uint64_t {outWidth} * outHeight > structproto::kMaxImagePixels) {
        if (outWidth >= outHeight && outWidth > 1)
            --outWidth;
        else if (outHeight > 1)
            --outHeight;
        else
            break;
    }
}

// EXIF orientation applied to BGRA pixels (as PictureFile does for a
// picture file): 2-8 flip/turn it upright, 5-8 swap the sides.
structproto::Image oriented(structproto::Image image, unsigned orientation)
{
    if (orientation < 2 || orientation > 8)
        return image;
    const std::uint32_t w = image.width;
    const std::uint32_t h = image.height;
    const bool swap = orientation >= 5;
    structproto::Image out;
    out.width = swap ? h : w;
    out.height = swap ? w : h;
    out.bgra.resize(image.bgra.size());
    for (std::uint32_t y = 0; y < h; ++y) {
        for (std::uint32_t x = 0; x < w; ++x) {
            std::uint32_t dx = x;
            std::uint32_t dy = y;
            switch (orientation) {
            case 2: dx = w - 1 - x; break;
            case 3: dx = w - 1 - x; dy = h - 1 - y; break;
            case 4: dy = h - 1 - y; break;
            case 5: dx = y; dy = x; break;
            case 6: dx = h - 1 - y; dy = x; break;
            case 7: dx = h - 1 - y; dy = w - 1 - x; break;
            case 8: dx = y; dy = w - 1 - x; break;
            default: break;
            }
            std::memcpy(&out.bgra[(std::size_t {dy} * out.width + dx) * 4],
                &image.bgra[(std::size_t {y} * w + x) * 4], 4);
        }
    }
    return out;
}

// A source past this is left out from its header: decoding it to scale
// it down would take the sandbox's memory for one picture.
constexpr std::uint64_t kMaxSourcePixels = 64'000'000;
constexpr std::uint32_t kMaxSourceSide = 32768;

} // namespace

bool structImageHintDecoded(std::string_view hint)
{
    const Kind kind = hintKind(hint);
    return kind == Kind::Png || kind == Kind::Jpeg || kind == Kind::Gif || kind == Kind::Bmp;
}

bool structImageHintPlaceholder(std::string_view hint)
{
    return hintKind(hint) == Kind::Placeholder;
}

StructImages::StructImages(structproto::Builder& out)
    : m_out(out)
{
    // WIC is COM. The extractor's thread may have no apartment yet; a
    // changed-mode answer means one is already there and is WIC's too.
    const HRESULT hr = ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    m_comInit = SUCCEEDED(hr);
}

StructImages::~StructImages()
{
    if (m_comInit)
        ::CoUninitialize();
}

std::optional<StructImageRef> StructImages::cached(std::string_view key) const
{
    const auto it = m_byKey.find(std::string(key));
    return it == m_byKey.end() ? std::nullopt : std::optional<StructImageRef>(it->second);
}

StructImageRef StructImages::addKeyed(std::string_view key, std::string_view bytes, std::string_view hint)
{
    if (const auto hit = cached(key))
        return *hit;
    const StructImageRef ref = add(bytes, hint);
    if (m_byKey.size() < 256) // a document of thousands of parts: the cache stays small
        m_byKey.emplace(std::string(key), ref);
    return ref;
}

StructImageRef StructImages::add(std::string_view bytes, std::string_view hint)
{
    if (bytes.size() > kMaxEncodedImageBytes)
        return placeholder(ImageReason::Omitted);
    if (m_out.images() >= static_cast<std::size_t>(structproto::kMaxImages)) {
        m_out.document().truncated = true;
        return placeholder(ImageReason::Omitted);
    }
    const Kind sniffed = sniffKind(bytes);
    if (sniffed == Kind::Placeholder)
        return placeholder(ImageReason::Unsupported);
    if (sniffed == Kind::Unknown)
        return placeholder(hintKind(hint) == Kind::Placeholder ? ImageReason::Unsupported : ImageReason::Failed);

    ComPtr<IWICImagingFactory> wic;
    if (FAILED(::CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))))
        return placeholder(ImageReason::Failed);
    ComPtr<IWICStream> stream;
    if (FAILED(wic->CreateStream(&stream))
        || FAILED(stream->InitializeFromMemory(reinterpret_cast<BYTE*>(const_cast<char*>(bytes.data())),
            static_cast<DWORD>(bytes.size()))))
        return placeholder(ImageReason::Failed);
    ComPtr<IWICBitmapDecoder> decoder;
    if (FAILED(wic->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder)))
        return placeholder(ImageReason::Failed);
    GUID container {};
    if (FAILED(decoder->GetContainerFormat(&container)) || !::IsEqualGUID(container, containerOf(sniffed)))
        return placeholder(ImageReason::Failed); // not the kind its magic said: not decoded
    UINT frames = 0;
    if (FAILED(decoder->GetFrameCount(&frames)) || frames == 0)
        return placeholder(ImageReason::Failed);
    ComPtr<IWICBitmapFrameDecode> frame; // a gif's first frame: the picture, not the animation
    if (FAILED(decoder->GetFrame(0, &frame)))
        return placeholder(ImageReason::Failed);
    UINT width = 0;
    UINT height = 0;
    if (FAILED(frame->GetSize(&width, &height)) || width == 0 || height == 0)
        return placeholder(ImageReason::Failed);
    if (width > kMaxSourceSide || height > kMaxSourceSide
        || std::uint64_t {width} * height > kMaxSourcePixels) {
        m_out.document().truncated = true;
        return placeholder(ImageReason::Omitted);
    }
    unsigned orientation = 1;
    ComPtr<IWICMetadataQueryReader> metadata;
    if (SUCCEEDED(frame->GetMetadataQueryReader(&metadata))) {
        PROPVARIANT value;
        ::PropVariantInit(&value);
        if (SUCCEEDED(metadata->GetMetadataByName(L"System.Photo.Orientation", &value)) && value.vt == VT_UI2)
            orientation = value.uiVal;
        ::PropVariantClear(&value);
    }
    std::uint32_t shownWidth = 0;
    std::uint32_t shownHeight = 0;
    shownSize(width, height, shownWidth, shownHeight);
    if (std::uint64_t {shownWidth} * shownHeight
        > structproto::kMaxTotalImagePixels - m_out.imagePixels()) {
        m_out.document().truncated = true;
        return placeholder(ImageReason::Omitted); // the pixel total is spent; a smaller one may still fit
    }
    ComPtr<IWICBitmapSource> source = frame;
    if (shownWidth != width || shownHeight != height) {
        ComPtr<IWICBitmapScaler> scaler;
        if (FAILED(wic->CreateBitmapScaler(&scaler))
            || FAILED(scaler->Initialize(frame.Get(), shownWidth, shownHeight,
                WICBitmapInterpolationModeHighQualityCubic)))
            return placeholder(ImageReason::Failed);
        source = scaler;
    }
    ComPtr<IWICFormatConverter> converter;
    if (FAILED(wic->CreateFormatConverter(&converter))
        || FAILED(converter->Initialize(source.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone,
            nullptr, 0, WICBitmapPaletteTypeMedianCut)))
        return placeholder(ImageReason::Failed);
    structproto::Image image;
    image.width = shownWidth;
    image.height = shownHeight;
    image.bgra.resize(std::size_t {shownWidth} * shownHeight * 4);
    if (FAILED(converter->CopyPixels(nullptr, shownWidth * 4, static_cast<UINT>(image.bgra.size()),
            reinterpret_cast<BYTE*>(image.bgra.data()))))
        return placeholder(ImageReason::Failed);
    const std::int32_t index = m_out.addImage(oriented(std::move(image), orientation));
    return index >= 0 ? StructImageRef {index, ImageReason::None} : placeholder(ImageReason::Omitted);
}

} // namespace ws::extract
