#include "app_icon.h"

#include "android_manifest.h"
#include "encoding.h"

#include <windows.h>
#include <d2d1_3.h>
#include <d3d11.h>
#include <shlwapi.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <filesystem>
#include <optional>

namespace winand::cli {
namespace {

constexpr UINT side = 256;
constexpr size_t icon_limit = 8 * 1024 * 1024;
using Pixel = std::array<BYTE, 4>;
using Raster = std::vector<Pixel>;
using Resources = std::map<std::uint32_t, std::wstring>;
using Microsoft::WRL::ComPtr;

struct ComApartment {
    HRESULT result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ~ComApartment() {
        if (SUCCEEDED(result))
            CoUninitialize();
    }
};

void Number(std::vector<char>& bytes, unsigned value, unsigned width) {
    for (unsigned index = 0; index < width; ++index)
        bytes.push_back(static_cast<char>((value >> (index * 8)) & 0xff));
}

std::vector<char> Ico(const Raster& pixels) {
    constexpr unsigned mask_stride = (side + 31) / 32 * 4;
    constexpr unsigned image_size = 40 + side * side * 4 + side * mask_stride;
    std::vector<char> ico{0, 0, 1, 0, 1, 0,
        static_cast<char>(side == 256 ? 0 : side),
        static_cast<char>(side == 256 ? 0 : side), 0, 0};
    Number(ico, 1, 2);
    Number(ico, 32, 2);
    Number(ico, image_size, 4);
    Number(ico, 22, 4);
    Number(ico, 40, 4);
    Number(ico, side, 4);
    Number(ico, side * 2, 4);
    Number(ico, 1, 2);
    Number(ico, 32, 2);
    ico.resize(22 + 40);
    for (UINT row = side; row > 0; --row) {
        const auto* first = reinterpret_cast<const char*>(pixels.data() + (row - 1) * side);
        ico.insert(ico.end(), first, first + side * 4);
    }
    for (UINT row = side; row > 0; --row) {
        std::array<unsigned char, mask_stride> mask{};
        for (UINT col = 0; col < side; ++col)
            if (!pixels[(row - 1) * side + col][3])
                mask[col / 8] |= static_cast<unsigned char>(0x80 >> (col % 8));
        ico.insert(ico.end(), mask.begin(), mask.end());
    }
    return ico;
}

std::optional<Raster> Decode(IWICImagingFactory& factory, std::vector<char>& bytes) {
    if (bytes.empty())
        return {};
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICBitmapScaler> scaler;
    ComPtr<IWICFormatConverter> converter;
    UINT width{}, height{};
    if (FAILED(factory.CreateStream(&stream)) ||
        FAILED(stream->InitializeFromMemory(reinterpret_cast<BYTE*>(bytes.data()), static_cast<DWORD>(bytes.size()))) ||
        FAILED(factory.CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder)) ||
        FAILED(decoder->GetFrame(0, &frame)) || FAILED(frame->GetSize(&width, &height)) ||
        !width || !height || width > 4096 || height > 4096 ||
        FAILED(factory.CreateBitmapScaler(&scaler)) ||
        FAILED(scaler->Initialize(frame.Get(), side, side, WICBitmapInterpolationModeFant)) ||
        FAILED(factory.CreateFormatConverter(&converter)) ||
        FAILED(converter->Initialize(scaler.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone,
            nullptr, 0, WICBitmapPaletteTypeCustom)))
        return {};
    Raster pixels(side * side);
    if (FAILED(converter->CopyPixels(nullptr, side * 4, side * side * 4, pixels.front().data())))
        return {};
    return pixels;
}

std::optional<Raster> Solid(std::wstring_view reference) {
    if (!reference.starts_with(L'#') || (reference.size() != 7 && reference.size() != 9))
        return {};
    const auto hex = encode_text(reference.substr(1), Encoding::Utf8);
    unsigned color = 0;
    const auto parsed = std::from_chars(hex.data(), hex.data() + hex.size(), color, 16);
    if (parsed.ec != std::errc{} || parsed.ptr != hex.data() + hex.size())
        return {};
    return Raster(side * side, Pixel{static_cast<BYTE>(color), static_cast<BYTE>(color >> 8),
        static_cast<BYTE>(color >> 16), static_cast<BYTE>(hex.size() == 8 ? color >> 24 : 255)});
}

Raster Composite(const Raster& foreground, const Raster& background) {
    Raster result(side * side);
    for (UINT y = 0; y < side; ++y) {
        for (UINT x = 0; x < side; ++x) {
            const int dx = int(x * 2) + 1 - int(side);
            const int dy = int(y * 2) + 1 - int(side);
            if (dx * dx + dy * dy > int(side * side))
                continue;
            // Adaptive layers include an outer margin for Android launcher effects.
            const auto sample = ((y * 2 / 3 + side / 6) * side) + x * 2 / 3 + side / 6;
            const auto& front = foreground[sample];
            const auto& back = background[sample];
            auto& pixel = result[y * side + x];
            const unsigned back_alpha = unsigned(back[3]) * (255 - front[3]) / 255;
            const unsigned alpha = front[3] + back_alpha;
            if (!alpha)
                continue;
            for (unsigned channel = 0; channel < 3; ++channel)
                pixel[channel] = static_cast<BYTE>((front[channel] * front[3] + back[channel] * back_alpha) / alpha);
            pixel[3] = static_cast<BYTE>(alpha);
        }
    }
    return result;
}

std::optional<float> Decimal(std::wstring_view text) {
    const auto ascii = encode_text(text, Encoding::Utf8);
    float number = 0;
    const auto parsed = std::from_chars(ascii.data(), ascii.data() + ascii.size(), number);
    if (parsed.ec != std::errc{} || parsed.ptr != ascii.data() + ascii.size() || !std::isfinite(number))
        return {};
    return number;
}

std::string Svg(const AndroidManifest& icon) {
    const auto width = Decimal(icon.viewport_width);
    const auto height = Decimal(icon.viewport_height);
    if (icon.unsupported_vector || icon.paths.empty() || !width || !height ||
        *width <= 0 || *height <= 0 || *width > 10000 || *height > 10000)
        return {};
    const auto dims = std::to_string(*width) + " " + std::to_string(*height);
    std::string svg = "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 " + dims + "\">";
    for (const auto& path : icon.paths) {
        if (path.data.empty() || path.data.find_first_not_of(
                L"0123456789+-.eE MmZzLlHhVvCcSsQqTtAa,\t\r\n") != path.data.npos)
            return {};
        if (path.fill.empty())
            continue;
        const auto color = encode_text(path.fill, Encoding::Utf8);
        if ((color.size() != 7 && color.size() != 9) || !color.starts_with('#') ||
            color.find_first_not_of("0123456789abcdefABCDEF", 1) != color.npos)
            return {};
        float opacity = Decimal(path.opacity).value_or(1.0f);
        if (color.size() == 9) {
            unsigned alpha = 0;
            std::from_chars(color.data() + 1, color.data() + 3, alpha, 16);
            opacity *= static_cast<float>(alpha) / 255.0f;
        }
        svg += "<path d=\"" + encode_text(path.data, Encoding::Utf8) + "\" fill=\"#" + color.substr(color.size() - 6) +
            "\" fill-rule=\"" + (path.even_odd ? "evenodd" : "nonzero") +
            "\" fill-opacity=\"" + std::to_string(std::clamp(opacity, 0.0f, 1.0f)) + "\"/>";
    }
    return svg + "</svg>";
}

std::optional<Raster> DrawVector(const AndroidManifest& icon) {
    const auto svg = Svg(icon);
    if (svg.empty())
        return {};
    ComPtr<ID3D11Device> d3d;
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<ID2D1Device> device;
    ComPtr<ID2D1DeviceContext> context;
    ComPtr<ID2D1DeviceContext5> svg_context;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
            nullptr, 0, D3D11_SDK_VERSION, &d3d, nullptr, nullptr)) ||
        FAILED(d3d.As(&dxgi)) || FAILED(D2D1CreateDevice(dxgi.Get(), nullptr, &device)) ||
        FAILED(device->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &context)) ||
        FAILED(context.As(&svg_context)))
        return {};
    ComPtr<IStream> stream;
    stream.Attach(SHCreateMemStream(reinterpret_cast<const BYTE*>(svg.data()), static_cast<UINT>(svg.size())));
    ComPtr<ID2D1SvgDocument> document;
    if (!stream || FAILED(svg_context->CreateSvgDocument(stream.Get(), D2D1::SizeF(side, side), &document)))
        return {};

    const auto format = D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED);
    ComPtr<ID2D1Bitmap1> target;
    const auto target_props = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET, format, 96, 96);
    if (FAILED(context->CreateBitmap(D2D1::SizeU(side, side), nullptr, 0, &target_props, &target)))
        return {};
    context->SetTarget(target.Get());
    context->BeginDraw();
    context->Clear(D2D1::ColorF(0, 0, 0, 0));
    svg_context->DrawSvgDocument(document.Get());
    if (FAILED(context->EndDraw()))
        return {};
    context->SetTarget(nullptr);

    ComPtr<ID2D1Bitmap1> staging;
    const auto staging_props = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_CPU_READ | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
                                                      format, 96, 96);
    D2D1_MAPPED_RECT mapped{};
    if (FAILED(context->CreateBitmap(D2D1::SizeU(side, side), nullptr, 0, &staging_props, &staging)) ||
        FAILED(staging->CopyFromBitmap(nullptr, target.Get(), nullptr)) ||
        FAILED(staging->Map(D2D1_MAP_OPTIONS_READ, &mapped)))
        return {};
    Raster pixels(side * side);
    for (UINT y = 0; y < side; ++y) {
        for (UINT x = 0; x < side; ++x) {
            const auto* raw = mapped.bits + y * mapped.pitch + x * 4;
            auto& pixel = pixels[y * side + x];
            pixel[3] = raw[3];
            if (pixel[3])
                for (size_t channel = 0; channel < 3; ++channel)
                    pixel[channel] = static_cast<BYTE>(unsigned(raw[channel]) * 255 / pixel[3]);
        }
    }
    staging->Unmap();
    if (std::none_of(pixels.begin(), pixels.end(), [](const Pixel& pixel) { return pixel[3] != 0; }))
        return {};
    return pixels;
}

std::optional<Raster> ReadIcon(IWICImagingFactory& factory, const PackageArchive& archive,
    std::wstring_view reference, bool bundle, const Resources& resources, bool defaults, unsigned depth) {
    if (depth == 5)
        return {};
    if (auto color = Solid(reference))
        return color;
    auto filename = encode_text(reference, Encoding::Utf8);
    if (filename.starts_with("@0x")) {
        unsigned id = 0;
        const auto number = std::from_chars(filename.data() + 3, filename.data() + filename.size(), id, 16);
        const auto found = resources.find(id);
        if (number.ec == std::errc{} && number.ptr == filename.data() + filename.size() && found != resources.end())
            return ReadIcon(factory, archive, found->second, bundle, resources, defaults, depth + 1);
    }
    const auto read = [&](std::string_view path) {
        auto bytes = archive.Read(path, icon_limit);
        if (!path.ends_with(".xml"))
            return Decode(factory, bytes);
        const auto icon = ReadAndroidManifest(bytes, bundle, resources);
        if (icon.foreground.empty() || icon.background.empty())
            return DrawVector(icon);
        auto foreground = ReadIcon(factory, archive, icon.foreground, bundle, resources, false, depth + 1);
        auto background = ReadIcon(factory, archive, icon.background, bundle, resources, false, depth + 1);
        if (!foreground || !background)
            return std::optional<Raster>{};
        return std::optional(Composite(*foreground, *background));
    };

    if (!filename.empty() && filename.front() != '@') {
        auto path = bundle && filename.starts_with("res/") ? "base/" + filename : filename;
        if (auto icon = read(path))
            return icon;
    }

    const auto stem = std::filesystem::path(reference).stem().wstring();
    const auto expected = encode_text(stem, Encoding::Utf8);
    for (const bool xml : {false, true}) {
        for (const auto path : archive.Names()) {
            if ((!path.starts_with("res/") && !path.starts_with("base/res/")) || path.ends_with(".xml") != xml)
                continue;
            const auto name = path.substr(path.rfind('/') + 1);
            const auto dot = name.rfind('.');
            if (dot == name.npos)
                continue;
            const auto key = name.substr(0, dot);
            if ((expected.empty() || key != expected) &&
                (!defaults || (key != "ic_launcher" && key != "ic_launcher_round")))
                continue;
            if (auto icon = read(path))
                return icon;
        }
    }
    return {};
}

} // namespace

std::vector<char> FindPackageIcon(const PackageArchive& archive, std::wstring_view reference,
    bool bundle, const Resources& resources, bool use_default_names) {
    const ComApartment com;
    ComPtr<IWICImagingFactory> factory;
    if (FAILED(com.result) && com.result != RPC_E_CHANGED_MODE)
        return {};
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))))
        return {};
    if (auto pixels = ReadIcon(*factory.Get(), archive, reference, bundle, resources, use_default_names, 0))
        return Ico(*pixels);
    return {};
}

} // namespace winand::cli
