#pragma once

#include <d2d1.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace cmm::ui {

// [GameCSS] templatecommon.css:1535,1538 与 cdcommon.css:75 的 multiply 同时保留源 RGB 和 alpha。
// [GameCSS] templatecommon.css:1535,1538 and cdcommon.css:75 multiply preserves both source RGB and alpha.
struct UiTexturePixels {
    UINT width = 0, height = 0;
    std::vector<std::uint8_t> bgra;
};

inline bool ReadUiTextureCrop(IWICImagingFactory* wic, HMODULE module, int resourceId,
                               const WICRect& crop, UiTexturePixels& output) {
    output = {};
    if (!wic || !module || crop.Width <= 0 || crop.Height <= 0) return false;
    const HRSRC resource = FindResourceW(module, MAKEINTRESOURCEW(resourceId), RT_RCDATA);
    if (!resource) return false;
    const auto handle = LoadResource(module, resource);
    auto* bytes = handle ? static_cast<BYTE*>(LockResource(handle)) : nullptr;
    const DWORD size = SizeofResource(module, resource);
    if (!bytes || !size) return false;
    using Microsoft::WRL::ComPtr;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICFormatConverter> converter;
    if (FAILED(wic->CreateStream(&stream)) || FAILED(stream->InitializeFromMemory(bytes, size)) ||
        FAILED(wic->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnLoad, &decoder)) ||
        FAILED(decoder->GetFrame(0, &frame)) || FAILED(wic->CreateFormatConverter(&converter)) ||
        FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone,
                                     nullptr, 0.0, WICBitmapPaletteTypeCustom))) return false;
    output.width = static_cast<UINT>(crop.Width); output.height = static_cast<UINT>(crop.Height);
    output.bgra.resize(std::size_t(output.width) * output.height * 4);
    if (FAILED(converter->CopyPixels(&crop, output.width * 4, static_cast<UINT>(output.bgra.size()), output.bgra.data()))) {
        output = {}; return false;
    }
    return true;
}

// [GameCSS] templatecommon.css:1538 background-blend-mode:multiply：源颜色乘 tint 后仅预乘一次 alpha。
// [GameCSS] templatecommon.css:1538 background-blend-mode:multiply: multiply source color by tint, then premultiply alpha once.
inline void MultiplyUiTexture(const UiTexturePixels& source, const D2D1_COLOR_F& tint,
                               std::vector<std::uint8_t>& output) {
    output.resize(source.bgra.size());
    const float channels[3] = {tint.b, tint.g, tint.r};
    for (std::size_t p = 0; p < source.bgra.size(); p += 4) {
        const float a = source.bgra[p + 3] / 255.0f * std::clamp(tint.a, 0.0f, 1.0f);
        for (int c = 0; c < 3; ++c) output[p + c] = static_cast<std::uint8_t>(
            std::lround(source.bgra[p + c] * std::clamp(channels[c], 0.0f, 1.0f) * a));
        output[p + 3] = static_cast<std::uint8_t>(std::lround(255.0f * a));
    }
}

}
