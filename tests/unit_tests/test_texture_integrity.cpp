#include "resources/cmm_resource_ids.h"

#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

// 基准来自压缩前 17 个资源的 WIC 32bppBGRA 解码；包含透明像素下的 RGB 与四通道噪声。
// Baselines come from WIC 32bppBGRA decoding of all 17 original resources, including hidden RGB and four-channel noise.
int TestEmbeddedTextureIntegrity() {
    using Microsoft::WRL::ComPtr;
    struct Expected { int id; UINT width, height; std::uint64_t hash; };
    const Expected expected[] = {
        {IDR_TEX_COMMON_BG_00, 1024, 1024, 0x3fc2735d1f911e9aull},
        {IDR_TEX_KEYGUIDE_00, 1024, 1024, 0xc83dc22872285841ull},
        {IDR_TEX_KEYGUIDE_01, 1024, 1024, 0x395bce22309f8f45ull},
        {IDR_TEX_ICON_COMMON_00, 1024, 1024, 0x9161fea2ceb9b0f2ull},
        {IDR_TEX_ITEMSLOT_00, 1024, 1024, 0x541e8b6b369780a2ull},
        {IDR_TEX_PATTERN_00, 1024, 1024, 0xbe0b1a49454716c8ull},
        {IDR_TEX_MAINMENU_DIMMED, 256, 256, 0xf38edb28e37ddcdfull},
        {IDR_TEX_CURSOR_DEFAULT, 32, 32, 0x26a44e0ab65f284cull},
        {IDR_TEX_COMMON_00, 1024, 1024, 0xd9a3ac3aaf56da88ull},
        {IDR_TEX_NOISE_DARK, 256, 256, 0xd46bc9699d15fa49ull},
        {IDR_TEX_NOISE_GAUGEBACK, 256, 256, 0x3474b6403c90b682ull},
        {IDR_TEX_DIAG_BAND, 60, 60, 0xa0735130787cc18dull},
        {IDR_TEX_INK_ROW, 1000, 158, 0xe23930cfc515a229ull},
        {IDR_TEX_MATERIAL_NOISE_COMMON, 1024, 1024, 0x2f89417afaaaf842ull},
        {IDR_TEX_FUNCTION_ICONS, 2048, 512, 0xde24f357ce84d23eull},
        {IDR_TEX_ITEMQUICKSLOT_03, 1024, 1024, 0x2ba0326feedb30b4ull},
        {IDR_TEX_ABOUT_ICON, 1024, 1024, 0x1db47c6d7218bebaull},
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
    }
    // 为未来资源更新保留余量，同时阻止回归到原始 10.2 MiB 的图片负载。
    // Allow room for future asset updates while preventing a return to the original 10.2 MiB image payload.
    TEXTURE_CHECK(totalBytes < 8ull * 1024 * 1024);
    std::printf("[PASS] TestEmbeddedTextureIntegrity (17 pixel-identical atlases, %llu bytes)\n", totalBytes);
#undef TEXTURE_CHECK
    return 0;
}
