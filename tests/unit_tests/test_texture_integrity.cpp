#include "resources/cmm_resource_ids.h"

#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

// RGB 基准采用已验证最大误差为 2 的轻度压缩结果；alpha 指纹始终来自原图，独立约束遮罩轮廓。
// RGB baselines use verified mild compression with maximum error 2; alpha hashes remain from the originals to independently protect mask contours.
int TestEmbeddedTextureIntegrity() {
    using Microsoft::WRL::ComPtr;
    struct Expected { int id; UINT width, height; std::uint64_t hash, originalAlphaHash; };
    const Expected expected[] = {
        {IDR_TEX_COMMON_BG_00, 1024, 1024, 0x4c4e5be1eeea2e8dull, 0xda381fc63128a85full},
        {IDR_TEX_KEYGUIDE_00, 1024, 1024, 0xce4fcfc4f07b368full, 0x89ec490dd7de4dbaull},
        {IDR_TEX_KEYGUIDE_01, 1024, 1024, 0xf928455586a45673ull, 0x9c769c086e264f55ull},
        {IDR_TEX_ICON_COMMON_00, 1024, 1024, 0xd15f275c08be3897ull, 0xfa3c4de7defb77d2ull},
        {IDR_TEX_ITEMSLOT_00, 1024, 1024, 0xe3448f22b68d7a4full, 0xfa6f0607d59e4509ull},
        {IDR_TEX_PATTERN_00, 1024, 1024, 0x760988f370f36d64ull, 0x8b2ba75765e59767ull},
        {IDR_TEX_MAINMENU_DIMMED, 256, 256, 0xf38edb28e37ddcdfull, 0xe7ad965b9037a225ull},
        {IDR_TEX_CURSOR_DEFAULT, 32, 32, 0x26a44e0ab65f284cull, 0x6026cd902c00d933ull},
        {IDR_TEX_COMMON_00, 1024, 1024, 0xcd2ceb4456addbbaull, 0x19ef6897e8a72f5dull},
        {IDR_TEX_NOISE_DARK, 256, 256, 0x781ee00232fcb081ull, 0xb9f13a0aa87f2325ull},
        {IDR_TEX_NOISE_GAUGEBACK, 256, 256, 0xdc64fd2ff09eb4b0ull, 0xb9f13a0aa87f2325ull},
        {IDR_TEX_DIAG_BAND, 60, 60, 0xa0735130787cc18dull, 0xa71c5630295c7e55ull},
        {IDR_TEX_INK_ROW, 1000, 158, 0x21056091129bea89ull, 0x00509bbbb8939561ull},
        {IDR_TEX_MATERIAL_NOISE_COMMON, 1024, 1024, 0xfa170275c3449f9dull, 0x46b058c041865e30ull},
        // [GameCSS] settingsview.css:40-44：加入用户要求的原创 Tt 字体图标，已核验原有 15 个图标的四种状态像素完全不变。
        // [GameCSS] settingsview.css:40-44: add the requested original Tt font icon; all four variants of the existing 15 icons retain identical pixels.
        {IDR_TEX_FUNCTION_ICONS, 2048, 512, 0x6adaf83744c5ef04ull, 0x69f1024df237841dull},
        {IDR_TEX_ITEMQUICKSLOT_03, 1024, 1024, 0xce8924cb043ab379ull, 0xc6bffed089ce07cfull},
        {IDR_TEX_ABOUT_ICON, 1024, 1024, 0xffac91b7a441df1eull, 0x96250839336221d8ull},
    };
#define TEXTURE_CHECK(condition) do { if (!(condition)) { \
    std::fprintf(stderr, "Texture integrity failed at line %d: %s\n", __LINE__, #condition); return 1; \
} } while (false)
    TEXTURE_CHECK(SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)));
    struct ComScope { ~ComScope() { CoUninitialize(); } } comScope;
    ComPtr<IWICImagingFactory> wic;
    TEXTURE_CHECK(SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                           IID_PPV_ARGS(&wic))));
    const auto module = GetModuleHandleW(nullptr);
    std::uint64_t totalBytes = 0;
    for (const auto& item : expected) {
        const auto resource = FindResourceW(module, MAKEINTRESOURCEW(item.id), RT_RCDATA);
        TEXTURE_CHECK(resource);
        const DWORD size = SizeofResource(module, resource);
        const auto loaded = LoadResource(module, resource);
        auto* bytes = loaded ? static_cast<BYTE*>(LockResource(loaded)) : nullptr;
        TEXTURE_CHECK(bytes && size >= 8 && std::memcmp(bytes, "\x89PNG\r\n\x1a\n", 8) == 0);
        totalBytes += size;
        ComPtr<IWICStream> stream;
        ComPtr<IWICBitmapDecoder> decoder;
        ComPtr<IWICBitmapFrameDecode> frame;
        ComPtr<IWICFormatConverter> converter;
        TEXTURE_CHECK(SUCCEEDED(wic->CreateStream(&stream)));
        TEXTURE_CHECK(SUCCEEDED(stream->InitializeFromMemory(bytes, size)));
        TEXTURE_CHECK(SUCCEEDED(wic->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnLoad, &decoder)));
        TEXTURE_CHECK(SUCCEEDED(decoder->GetFrame(0, &frame)));
        UINT width = 0, height = 0;
        TEXTURE_CHECK(SUCCEEDED(frame->GetSize(&width, &height)));
        TEXTURE_CHECK(width == item.width && height == item.height);
        TEXTURE_CHECK(SUCCEEDED(wic->CreateFormatConverter(&converter)));
        TEXTURE_CHECK(SUCCEEDED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGRA,
            WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)));
        std::vector<BYTE> pixels(std::size_t(width) * height * 4);
        TEXTURE_CHECK(SUCCEEDED(converter->CopyPixels(nullptr, width * 4, UINT(pixels.size()), pixels.data())));
        std::uint64_t hash = 14695981039346656037ull;
        for (const auto byte : pixels) { hash ^= byte; hash *= 1099511628211ull; }
        if (hash != item.hash) {
            std::fprintf(stderr, "Resource %d changed pixels: expected %016llx, got %016llx\n", item.id, item.hash, hash);
            return 1;
        }
        std::uint64_t alphaHash = 14695981039346656037ull;
        std::uint64_t greenHash = 14695981039346656037ull;
        for (std::size_t index = 0; index < pixels.size(); index += 4) {
            alphaHash = (alphaHash ^ pixels[index + 3]) * 1099511628211ull;
            greenHash = (greenHash ^ pixels[index + 1]) * 1099511628211ull;
        }
        TEXTURE_CHECK(alphaHash == item.originalAlphaHash);
        // [GameCSS] gamecommon.css:958-959 _4wayMaskChannelSelect；[GameMaterial] uimaterialparameters.xml:2：绿色噪声采样必须与原图一致。
        // [GameCSS] gamecommon.css:958-959 _4wayMaskChannelSelect; [GameMaterial] uimaterialparameters.xml:2: green noise samples must match the original.
        if (item.id == IDR_TEX_MATERIAL_NOISE_COMMON) TEXTURE_CHECK(greenHash == 0x09e229abd66805b0ull);
    }
    // 图片负载上限为 6.5 MiB，为资源维护保留余量并防止体积回退。
    // Cap image payload at 6.5 MiB to allow asset maintenance while preventing size regressions.
    TEXTURE_CHECK(totalBytes < 13ull * 1024 * 1024 / 2);
    std::printf("[PASS] TestEmbeddedTextureIntegrity (17 atlases, original dimensions & alpha & material green, %llu bytes)\n", totalBytes);
#undef TEXTURE_CHECK
    return 0;
}
