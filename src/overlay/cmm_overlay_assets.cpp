// 覆盖层图集资源加载与绘制：把内嵌 WebP 素材解码为预乘 BGRA 位图，并在 CPU 上完成裁剪、染色、遮罩与覆盖率合成
// Overlay atlas loading and drawing: decode embedded WebP assets to premultiplied BGRA bitmaps and do cropping,
// tinting, masking and coverage composition on the CPU
#include "cmm_overlay_assets.h"
#include "../resources/cmm_resource_ids.h"
#include "../core/cmm_log.h"
#include "../core/cmm_com_release.h"
#include "ui/cmm_ui_texture.h"
#include "ui/cmm_ui_webp.h"
#include "ui/cmm_ui_mask_gradient.h"
#include "ui/cmm_ui_native_opacity.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace cmm {

namespace {
// 图集资源 ID 表：顺序必须与 AtlasId 枚举一一对应，加载与运行时合成共用同一份表。
// Atlas resource table: the order must match the AtlasId enum one to one, shared by loading and runtime composition.
constexpr int kAtlasResourceIds[] = {
    IDR_TEX_COMMON_BG_00,
    IDR_TEX_KEYGUIDE_00,
    IDR_TEX_KEYGUIDE_01,
    IDR_TEX_ICON_COMMON_00,
    IDR_TEX_ITEMSLOT_00,
    IDR_TEX_PATTERN_00,
    IDR_TEX_MAINMENU_DIMMED,
    IDR_TEX_CURSOR_DEFAULT,
    IDR_TEX_COMMON_00,
    IDR_TEX_NOISE_DARK,
    IDR_TEX_NOISE_GAUGEBACK,
    IDR_TEX_DIAG_BAND,
    IDR_TEX_FUNCTION_ICONS,
    IDR_TEX_ITEMQUICKSLOT_03,
    IDR_TEX_ABOUT_ICON,
    IDR_TEX_KNOWLEDGE_INK_MASK,
    IDR_TEX_KNOWLEDGE_CHARACTER_BG,
    IDR_TEX_TOOLTIP_DECOLINE,
    IDR_TEX_ITEMQUICKSLOT_WASH,
    IDR_TEX_KEYBOARD_ICONS,
    IDR_TEX_INTERACTION_00,
    IDR_TEX_PAFX_CIRCLE_01A_KSH,
    IDR_TEX_PAFX_CLICK_KEY,
    IDR_TEX_PAFX_CLICK_SPACE,
    IDR_TEX_PAFX_CLICK_CENTER,
    IDR_TEX_PAFX_CLICK_LB,
    IDR_TEX_PAFX_CLICK_RB,
    IDR_TEX_PAFX_CLICK_LT,
    IDR_TEX_PAFX_CLICK_RT
};
constexpr std::size_t kAtlasResourceIdCount = sizeof(kAtlasResourceIds) / sizeof(kAtlasResourceIds[0]);

// 取图集对应的内嵌资源 ID
// Look up the embedded resource ID of an atlas
int AtlasResourceId(AtlasId id) {
    const auto index = static_cast<std::size_t>(id);
    return index < kAtlasResourceIdCount ? kAtlasResourceIds[index] : 0;
}

// 已解码的直通 alpha BGRA 图集缓存：跨绘制目标重建保留，避免重绑时重复 CPU 解码
// Decoded straight-alpha BGRA atlas cache: retained across drawing-target rebuilds to avoid repeated CPU decoding on rebinds
struct DecodedAtlasCache {
    std::mutex mutex;
    std::unordered_map<int, ui::UiTexturePixels> atlases;
};

DecodedAtlasCache& AtlasCache() {
    static auto* cache = new DecodedAtlasCache;
    return *cache;
}

const ui::UiTexturePixels* DecodeAndCacheAtlas(HMODULE mod, int resourceId) {
    {
        auto& cache = AtlasCache();
        std::lock_guard<std::mutex> lock(cache.mutex);
        if (const auto it = cache.atlases.find(resourceId); it != cache.atlases.end()) {
            return &it->second;
        }
    }
    const HRSRC hRes = FindResourceW(mod, MAKEINTRESOURCEW(resourceId), RT_RCDATA);
    if (!hRes) return nullptr;
    const HGLOBAL hLoaded = LoadResource(mod, hRes);
    if (!hLoaded) return nullptr;
    const DWORD size = SizeofResource(mod, hRes);
    const void* pData = LockResource(hLoaded);
    if (!pData || size == 0 || !ui::IsWebpImage(pData, size)) return nullptr;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    ui::UiTexturePixels decoded;
    if (!ui::DecodeWebpBgra(pData, size, width, height, decoded.bgra) || !width || !height) {
        return nullptr;
    }
    decoded.width = width;
    decoded.height = height;
    auto& cache = AtlasCache();
    std::lock_guard<std::mutex> lock(cache.mutex);
    return &cache.atlases.try_emplace(resourceId, std::move(decoded)).first->second;
}

// 图集裁剪矩形；保留既有的 {left, top, width, height} 字面写法。
// An atlas crop rectangle; keeps the existing {left, top, width, height} literal spelling.
struct AtlasCrop {
    int left = 0;
    int top = 0;
    int width = 0;
    int height = 0;
};

// 从解码缓存取一块直通 alpha 的 BGRA 子图，等价于原先经图像工厂的裁剪读取。
// Read one straight-alpha BGRA sub-rect from the decode cache, equivalent to the former imaging-factory crop read.
bool ReadAtlasCrop(HMODULE mod, int resourceId, const AtlasCrop& crop, ui::UiTexturePixels& output) {
    output = {};
    if (!mod || crop.width <= 0 || crop.height <= 0) return false;
    const auto* atlas = DecodeAndCacheAtlas(mod, resourceId);
    if (!atlas || !atlas->width || !atlas->height) return false;
    if (crop.left < 0 || crop.top < 0 ||
        static_cast<UINT>(crop.left) + static_cast<UINT>(crop.width) > atlas->width ||
        static_cast<UINT>(crop.top) + static_cast<UINT>(crop.height) > atlas->height) {
        return false;
    }
    output.width = static_cast<UINT>(crop.width);
    output.height = static_cast<UINT>(crop.height);
    output.bgra.resize(std::size_t(output.width) * output.height * 4);
    for (UINT row = 0; row < output.height; ++row) {
        const auto* source = atlas->bgra.data() +
            (std::size_t(crop.top + static_cast<int>(row)) * atlas->width +
             static_cast<std::size_t>(crop.left)) * 4;
        std::memcpy(output.bgra.data() + std::size_t(row) * output.width * 4, source,
                    std::size_t(output.width) * 4);
    }
    return true;
}

// 把预乘 BGRA 像素注册为绘制目标位图；界面图集只上传一次，之后按引用复用。
// Register premultiplied BGRA pixels as a drawing-target bitmap; the UI atlas uploads it once and reuses it by reference.
bool RegisterBitmap(gfx::Surface* dc, const std::vector<std::uint8_t>& premultiplied, unsigned width,
                    unsigned height, gfx::Bitmap** out) {
    if (!dc || !out || !width || !height) return false;
    if (premultiplied.size() < std::size_t(width) * height * 4) return false;
    return dc->CreateBitmapFromPixels(premultiplied.data(), width, height, width * 4, out);
}

// [GameCSS] templatecommon.css:1538 background-blend-mode:multiply：源颜色乘 tint 后仅预乘一次 alpha。
// [GameCSS] templatecommon.css:1538 background-blend-mode:multiply: multiply the source colour by the tint, then premultiply alpha once.
// 本地实现：绘制目标只接受预乘 BGRA，纹理合成辅助函数随旧绘制管线一并退场，这里保留同样的像素算法。
// Local implementation: the drawing target only takes premultiplied BGRA and the shared composition helpers retired
// with the old drawing pipeline, so the same pixel math lives here.
void MultiplyStraight(const ui::UiTexturePixels& source, const gfx::Color& tint,
                      std::vector<std::uint8_t>& output) {
    output.resize(source.bgra.size());
    const float channels[3] = {tint.b, tint.g, tint.r};
    for (std::size_t p = 0; p + 3 < source.bgra.size(); p += 4) {
        const float a = source.bgra[p + 3] / 255.0f * std::clamp(tint.a, 0.0f, 1.0f);
        for (int c = 0; c < 3; ++c) {
            output[p + c] = static_cast<std::uint8_t>(
                std::lround(source.bgra[p + c] * std::clamp(channels[c], 0.0f, 1.0f) * a));
        }
        output[p + 3] = static_cast<std::uint8_t>(std::lround(255.0f * a));
    }
}

// [GameCSS] knowledgepanel2.css:174 #KnowledgeInfoDiscriptionText：背景色与底图以 multiply 合成且结果不透明。
// [GameCSS] knowledgepanel2.css:174 #KnowledgeInfoDiscriptionText: background colour and image multiply into an opaque result.
// 按 CSS 的分层覆盖计算：底图不透明处乘上底色，其余位置保留底色本身。
// The layered CSS coverage keeps the base colour where the image is transparent and multiplies it where the image is opaque.
void MultiplyOverBase(const ui::UiTexturePixels& source, const gfx::Color& base,
                      std::vector<std::uint8_t>& output) {
    output.resize(source.bgra.size());
    const float baseChannels[3] = {base.b, base.g, base.r};
    for (std::size_t p = 0; p + 3 < source.bgra.size(); p += 4) {
        const float a = source.bgra[p + 3] / 255.0f;
        for (int c = 0; c < 3; ++c) {
            const float baseValue = std::clamp(baseChannels[c], 0.0f, 1.0f);
            const float blended = baseValue * (1.0f - a) + baseValue * (source.bgra[p + c] / 255.0f) * a;
            output[p + c] = static_cast<std::uint8_t>(std::lround(255.0f * blended));
        }
        output[p + 3] = 255u;
    }
}

// [GameCSS] knowledgepanel2.css:163,188、templatecommon.css:588：源图按平铺铺放后，用遮罩 alpha、不透明度、multiply 底色与边缘渐隐合成预乘像素。
// [GameCSS] knowledgepanel2.css:163,188, templatecommon.css:588: lay the source out (tiled or 1:1) and compose premultiplied pixels with mask alpha, opacity, a multiply tint and edge fades.
bool ComposeMasked(const ui::UiTexturePixels& source, bool tile, const ui::UiTexturePixels* mask,
                   float opacity, const gfx::Color* tint, float fadeX, float fadeY, UINT width,
                   UINT height, ui::UiTexturePixels& output) {
    output = {};
    if (!source.width || !source.height || !width || !height) return false;
    // 非平铺时源图必须与目标等大，合成保持 1:1 像素对应。
    // A non-tiled source must match the target size so composition stays pixel for pixel.
    if (!tile && (source.width != width || source.height != height)) return false;
    if (mask && (mask->width != width || mask->height != height)) return false;
    output.width = width;
    output.height = height;
    output.bgra.assign(std::size_t(width) * height * 4, 0);
    const float channels[3] = {
        std::clamp(tint ? tint->b : 1.0f, 0.0f, 1.0f),
        std::clamp(tint ? tint->g : 1.0f, 0.0f, 1.0f),
        std::clamp(tint ? tint->r : 1.0f, 0.0f, 1.0f)};
    for (UINT y = 0; y < height; ++y) {
        for (UINT x = 0; x < width; ++x) {
            const UINT sx = tile ? x % source.width : x;
            const UINT sy = tile ? y % source.height : y;
            const std::size_t si = (std::size_t(sy) * source.width + sx) * 4;
            float alpha = opacity * (source.bgra[si + 3] / 255.0f);
            if (mask) {
                const std::size_t mi = (std::size_t(y) * mask->width + x) * 4;
                alpha *= mask->bgra[mi + 3] / 255.0f;
            }
            // 渐隐带按到最近边缘的距离线性收边，等价于 CSS 的 mask-gradient-width。
            // Each fade band ramps linearly from the nearest edge, matching CSS mask-gradient-width.
            if (fadeX > 0.0f) {
                alpha *= std::min(1.0f, std::min(static_cast<float>(x), static_cast<float>(width - 1 - x)) / fadeX);
            }
            if (fadeY > 0.0f) {
                alpha *= std::min(1.0f, std::min(static_cast<float>(y), static_cast<float>(height - 1 - y)) / fadeY);
            }
            alpha = std::clamp(alpha, 0.0f, 1.0f);
            const std::size_t di = (std::size_t(y) * width + x) * 4;
            for (int c = 0; c < 3; ++c) {
                output.bgra[di + c] = static_cast<std::uint8_t>(
                    std::lround(255.0f * (source.bgra[si + c] / 255.0f) * channels[c] * alpha));
            }
            output.bgra[di + 3] = static_cast<std::uint8_t>(std::lround(255.0f * alpha));
        }
    }
    return true;
}

// [GameCSS] templatecommon.css:360-363 .interaction-keyguide-set-bg-center, -left, -right：中央图按目标宽度铺放，左右底板各按 35×27px 适配；
// [GameCSS] templatecommon.css:360-363 .interaction-keyguide-set-bg-center, -left, -right: stretch the center and fit each side into 35x27px;
// [GameCSS] templatecommon.css:355 .interaction-keyguide-set-bg：真实 alpha 作为遮罩，body 颜色由 multiply 预先生成。
// [GameCSS] templatecommon.css:355 .interaction-keyguide-set-bg: the real alpha masks the body colour already produced by multiply.
bool StretchBilinear(const ui::UiTexturePixels& source, UINT width, UINT height, ui::UiTexturePixels& output) {
    output = {};
    if (!source.width || !source.height || !width || !height) return false;
    output.width = width;
    output.height = height;
    output.bgra.assign(std::size_t(width) * height * 4, 0);
    // 双线性取样以像素中心对齐，中心与两角使用相同的游戏 UV。
    // Bilinear sampling aligns on pixel centers so the center and both corners preserve the game's source UVs.
    const auto sample = [](float value, UINT sourceSize, UINT targetSize) {
        const float sourcePixel = (value + .5f) * static_cast<float>(sourceSize) /
                                  static_cast<float>(targetSize) - .5f;
        const float clamped = std::clamp(sourcePixel, 0.0f, static_cast<float>(sourceSize - 1));
        const UINT low = static_cast<UINT>(std::floor(clamped));
        return std::pair<UINT, UINT>{low, std::min(low + 1, sourceSize - 1)};
    };
    for (UINT y = 0; y < height; ++y) {
        const auto [y0, y1] = sample(static_cast<float>(y), source.height, height);
        const float fy = height > 1 ? std::clamp(
            (static_cast<float>(y) + .5f) * static_cast<float>(source.height) /
                static_cast<float>(height) - .5f, 0.0f,
            static_cast<float>(source.height - 1)) - static_cast<float>(y0) : 0.0f;
        for (UINT x = 0; x < width; ++x) {
            const auto [x0, x1] = sample(static_cast<float>(x), source.width, width);
            const float fx = width > 1 ? std::clamp(
                (static_cast<float>(x) + .5f) * static_cast<float>(source.width) /
                    static_cast<float>(width) - .5f, 0.0f,
                static_cast<float>(source.width - 1)) - static_cast<float>(x0) : 0.0f;
            const auto index = [&](UINT sx, UINT sy) {
                return (std::size_t(sy) * source.width + sx) * 4;
            };
            const std::size_t topLeft = index(x0, y0);
            const std::size_t topRight = index(x1, y0);
            const std::size_t bottomLeft = index(x0, y1);
            const std::size_t bottomRight = index(x1, y1);
            const std::size_t destination = (std::size_t(y) * width + x) * 4;
            for (int channel = 0; channel < 4; ++channel) {
                const float top = source.bgra[topLeft + channel] * (1.0f - fx) +
                                  source.bgra[topRight + channel] * fx;
                const float bottom = source.bgra[bottomLeft + channel] * (1.0f - fx) +
                                     source.bgra[bottomRight + channel] * fx;
                output.bgra[destination + channel] = static_cast<std::uint8_t>(
                    std::lround(top * (1.0f - fy) + bottom * fy));
            }
        }
    }
    return true;
}

// 单位方波空间里的顺时针扇区覆盖率，12 点方向起；与原先 D2D 路径几何的填充规则一致。
// Coverage of the clockwise sector in unit-square space, from twelve o'clock; matches the former D2D
// path-geometry fill rule.
// 半径必须取 1.0 而不是 0.5：原几何是 BeginFigure(.5,.5) -> AddArc(SizeF(1,1)) 的半径 1.0 圆扇区，
// 单位正方形四角到中心的距离只有 √0.5≈0.707，半径 1.0 的圆完整包住整个正方形，任何角度都不裁角；
// 进度条原图（KeyProgressBar/PadProgressBar）是方形边框而非圆形环，旧的 0.5 半径会把四角整块切掉，
// 表现为进度显示「折角」。Radius must be 1.0, not 0.5: the original geometry was a radius-1.0 circle
// sector (AddArc SizeF(1,1) about (.5,.5)); the unit square's corners lie only √0.5≈0.707 from the
// centre, so a radius-1.0 circle fully encloses the square and never clips corners at any angle. The
// progress bar sprites are square frames, not circular rings, so the old 0.5 radius cut their corners
// off entirely — the visible "folded corner" artifact on the key timer progress.
bool InsideSector(float u, float v, float sweepTurns) {
    const float dx = u - 0.5f;
    const float dy = v - 0.5f;
    if (dx * dx + dy * dy > 1.0f) return false;
    float turns = std::atan2(dx, -dy) / 6.28318530718f;
    if (turns < 0.0f) turns += 1.0f;
    return turns <= sweepTurns;
}

} // namespace

// 单例访问
// Singleton accessor
OverlayAssets& OverlayAssets::Instance() {
    static auto* s_instance = new OverlayAssets;
    return *s_instance;
}

// 在后台线程预先解码全部内嵌 WebP 图集，避免首次打开或重绑时在 Present 线程解码
// Pre-decode all embedded WebP atlases on a background thread so first open or rebinds never decode on the Present thread
void OverlayAssets::PrewarmWebpResources(HMODULE module) {
    HMODULE mod = module;
    if (!mod) {
        GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(&OverlayAssets::Instance),
            &mod
        );
    }
    if (!mod) return;
    for (int resourceId : kAtlasResourceIds) {
        (void)DecodeAndCacheAtlas(mod, resourceId);
    }
}

// 加载全部图集位图与预裁剪平铺画刷
// Load all atlas bitmaps and pre-cropped tile brushes
bool OverlayAssets::LoadResources(gfx::Surface* dc, HMODULE module) {
    if (!dc) return false;

    HMODULE mod = module;
    // 未显式传入模块时，解析出包含本代码的模块
    // When no module is passed, resolve the module containing this code
    if (!mod) {
        GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(&OverlayAssets::Instance),
            &mod
        );
    }

    // 图像和画刷是宿主的 CPU 对象，常规批次和排除批次各自按稳定标识登记同一份资源。
    // Images and brushes are host CPU objects. Both batches register the same assets by stable identity.
    if (m_initialized && m_resourceModule == mod) return true;
    ReleaseResources();
    m_resourceModule = mod;

    // 图集资源 ID 顺序必须与 AtlasId 枚举一致（下方 static_assert 校验）。
    // Atlas resource IDs must match the AtlasId enum order (checked by the static_assert below).
    const int* resIds = kAtlasResourceIds;

    // 编译期校验：资源数组数量与 AtlasId::Count 一致
    // Compile-time check: resource array size matches AtlasId::Count
    static_assert(kAtlasResourceIdCount == static_cast<std::size_t>(AtlasId::Count));

    // 只解码并缓存图集像素：位图改为按绘制到的子区域裁剪登记，整图不再占用界面图集。
    // Decode and cache atlas pixels only: bitmaps are cropped and registered per drawn sub-rect,
    // so whole atlases no longer occupy the UI atlas.
    // 解码失败计数：任一图集失败都使本次加载不完整（见函数尾部），不能再无条件标记为已初始化。
    // Decode failure count: any atlas failure makes this load incomplete (see the function tail), so it can no
    // longer be unconditionally marked initialized.
    std::size_t atlasFailures = 0;
    for (std::size_t i = 0; i < m_atlasLoaded.size(); ++i) {
        m_atlasLoaded[i] = DecodeAndCacheAtlas(mod, resIds[i]) != nullptr;
        if (!m_atlasLoaded[i]) {
            ++atlasFailures;
            LogWarn("Failed to load atlas index %zu (res %d)", i, resIds[i]);
        }
    }
    // 图集版本推进：本次真正重跑了解码循环，基于旧图集像素构建的缓存（如进度楔形）必须失配重建。
    // Advance the atlas revision: this run really re-ran the decode loop, so caches built from the old
    // atlas pixels (such as the progress wedges) must miss and rebuild.
    ++m_atlasRevision;

    // 预裁剪平铺小图块（噪点 / 斜纹 / 预乘材质），供 DrawTiled 使用
    // Pre-crop tiled tile bitmaps (noise / diagonal / premultiplied materials) for DrawTiled
    // 前 3 个：原样平铺（1 CSS px = 1 纹理 px）
    // First 3: tiled 1:1 (1 CSS px = 1 texture px)
    // 后 3 个：预乘 tile（CPU multiply），256 噪点在 CSS 中平铺 128px（.common-decoline-noise 128px），故 scale 0.5
    // Last 3: premultiplied tiles (CPU-side multiply); the 256px noise is tiled at 128px in CSS (.common-decoline-noise 128px), hence scale 0.5
    // 平铺槽位顺序：与 DrawTiled 内的 slot 映射一一对应
    // Tile slot order: matches the slot mapping inside DrawTiled one to one
    const SpriteId tileIds[kTileSlotCount] = {
        SpriteId::Pattern_Noise01,
        SpriteId::Pattern_Diagonal01Alpha,
        SpriteId::Pattern_Diagonal02,
        SpriteId::Tile_Noise_Dark,
        SpriteId::Tile_Noise_GaugeBack,
        SpriteId::Tile_Band_Diag,
        SpriteId::Pattern_Diagonal06,
        SpriteId::Pattern_Noise02Alpha
    };
    // 严格对齐 CSS background-size：
    // Strictly match the CSS background-size values:
    // - Pattern_Diagonal01Alpha (60px 源图): itemlist.css:40 background-size: 30px 30px (scale 0.5), tint #f1e9da
    // - Pattern_Diagonal01Alpha (60px source): [GameCSS] itemlist.css:40 background-size: 30px 30px (scale 0.5), tint #f1e9da
    // - Pattern_Diagonal02 (60px 源图): itemlist.css:30 background-size: 64px 64px (scale 64/60), tint #f9d598
    // - Pattern_Diagonal02 (60px source): [GameCSS] itemlist.css:30 background-size: 64px 64px (scale 64/60), tint #f9d598
    // - Tile_Noise_Dark / GaugeBack (256px 源图): 128px (scale 0.5)
    // - Tile_Noise_Dark / GaugeBack (256px source): [GameCSS] CSS tile 128px (scale 0.5)
    // - Tile_Band_Diag (60px 源图): settingsview.css:77 background-size: 60px 60px (scale 1.0)
    // - Tile_Band_Diag (60px source): [GameCSS] settingsview.css:77 background-size: 60px 60px (scale 1.0)
    // - Pattern_Diagonal06 (64px 源图): knowledgepanel2.css:174 background-size: 30px 30px (scale 30/64)
    // - Pattern_Diagonal06 (64px source): [GameCSS] knowledgepanel2.css:174 background-size: 30px 30px (scale 30/64)
    // - Pattern_Noise02Alpha (128px 源图): cdcommon.css:46 background-size: 128px 128px (scale 1.0)
    // - Pattern_Noise02Alpha (128px source): [GameCSS] cdcommon.css:46 background-size: 128px 128px (scale 1.0)
    // 各平铺的缩放系数，与上方 CSS background-size 一一对应
    // Per-tile scale factors, one-to-one with the CSS background-size values above
    // [GameCSS] cdcommon.css:9 #MainMenuDimmed 未指定 background-size，cd_common_pattern_noise_01 以原始 256px (scale 1.0) 平铺
    // [GameCSS] cdcommon.css:9 #MainMenuDimmed omits background-size, so cd_common_pattern_noise_01 tiles at native 256px (scale 1.0)
    const float tileScales[kTileSlotCount] = { 1.0f, 0.5f, 64.0f / 60.0f, 1.0f, 0.5f, 1.0f, 30.0f / 64.0f, 1.0f };
    // 逐个生成平铺位图并创建对应的位图画刷
    // Generate each tile bitmap and create its bitmap brush
    for (std::size_t i = 0; i < kTileSlotCount; ++i) {
        const SpriteInfo info = GetSpriteInfo(tileIds[i]);
        // 斜纹图案按 CSS 主题色染色（正片叠底效果）
        // Diagonal patterns are tinted with the CSS theme color (multiply-blend look)
        if (tileIds[i] == SpriteId::Pattern_Diagonal01Alpha) {
            m_tiles[i] = CreateTintedTileBitmap(dc, info.atlas, info.rect,
                                                gfx::MakeColor(241.0f / 255.0f, 233.0f / 255.0f, 218.0f / 255.0f, 1.0f)); // #f1e9da
        } else if (tileIds[i] == SpriteId::Pattern_Diagonal02) {
            m_tiles[i] = CreateTintedTileBitmap(dc, info.atlas, info.rect,
                                                gfx::MakeColor(249.0f / 255.0f, 213.0f / 255.0f, 152.0f / 255.0f, 1.0f)); // #f9d598
        } else if (tileIds[i] == SpriteId::Pattern_Noise02Alpha) {
            // [GameCSS] cdcommon.css:46 .common-decoline-noise：噪点乘 #f6f0f0，再由调用方按 5% 透明度铺放。
            // [GameCSS] cdcommon.css:46 .common-decoline-noise: multiply the noise by #f6f0f0 and let callers draw it at 5% opacity.
            m_tiles[i] = CreateTintedTileBitmap(dc, info.atlas, info.rect,
                                                gfx::MakeColor(246.0f / 255.0f, 240.0f / 255.0f, 240.0f / 255.0f, 1.0f)); // #f6f0f0
        } else if (tileIds[i] == SpriteId::Pattern_Diagonal06) {
            // [GameCSS] knowledgepanel2.css:174 #KnowledgeInfoDiscriptionText：斜纹 multiply 到 #413e3d 底色，得到不透明牌面。
            // [GameCSS] knowledgepanel2.css:174 #KnowledgeInfoDiscriptionText: multiply the diagonal into #413e3d for an opaque plaque.
            m_tiles[i] = CreateBaseTileBitmap(dc, info.atlas, info.rect,
                                              gfx::MakeColor(65.0f / 255.0f, 62.0f / 255.0f, 61.0f / 255.0f, 1.0f)); // #413e3d
        } else {
            // 其余平铺原样裁剪，不做染色
            // Other tiles are cropped as-is, without tinting
            m_tiles[i] = CreateTileBitmap(dc, info.atlas, info.rect);
        }
        if (m_tiles[i]) {
            m_tileBrushes[i] = nullptr;
            dc->CreateBitmapBrush(m_tiles[i], &m_tileBrushes[i]);
            if (m_tileBrushes[i]) {
                // 位图画刷在绘制目标里按平铺处理（等价于原来的 WRAP 环绕），插值固定为线性。
                // The bitmap brush tiles inside the drawing target (equivalent to the former WRAP extend mode) with linear sampling.
                // scale 不为 1 时，通过画刷变换实现 background-size 缩放
                // When scale != 1, apply the background-size scale through the brush transform
                if (i < std::size(tileScales) && tileScales[i] != 1.0f) {
                    m_tileBrushes[i]->SetTransform(gfx::Matrix::Scale(tileScales[i], tileScales[i]));
                }
            }
        }
    }

    // [GameCSS] knowledgepanel2.css:163,188、templatecommon.css:587-589：知识弹窗的水墨底、圆噪点与装饰线，按 CSS 的 mask 与 multiply 规则预合成。
    // [GameCSS] knowledgepanel2.css:163,188, templatecommon.css:587-589: ink plate, noise circle and deco lines of the knowledge popup, composed from the CSS mask and multiply rules.
    {
        const gfx::Color inkBase = gfx::MakeColor(212.0f / 255.0f, 212.0f / 255.0f, 212.0f / 255.0f, 1.0f); // #d4d4d4
        const gfx::Color lineTint = gfx::MakeColor(246.0f / 255.0f, 240.0f / 255.0f, 240.0f / 255.0f, 1.0f); // #f6f0f0
        const SpriteInfo characterBg = GetSpriteInfo(SpriteId::KnowledgeCharacterBg);
        const SpriteInfo inkMask = GetSpriteInfo(SpriteId::KnowledgeInkMask);
        const SpriteInfo decoline = GetSpriteInfo(SpriteId::TooltipDecolineMask);
        const SpriteInfo noise02 = GetSpriteInfo(SpriteId::Pattern_Noise02);
        const SpriteInfo noise02Alpha = GetSpriteInfo(SpriteId::Pattern_Noise02Alpha);
        m_knowledgeInkPlate = CreateMaskedMaterial(dc, characterBg, false, &inkMask, 1.0f, &inkBase,
                                                   0.0f, 0.0f, 330u, 330u);
        m_knowledgeNoiseCircle = CreateMaskedMaterial(dc, noise02, true, &decoline, 0.1f, nullptr,
                                                       0.0f, 0.0f, 318u, 318u);
        m_knowledgeDecoLineHorizontal = CreateMaskedMaterial(dc, noise02Alpha, true, nullptr, 0.05f, &lineTint,
                                                              100.0f, 0.0f, 350u, 1u);
        m_knowledgeDecoLineVertical = CreateMaskedMaterial(dc, noise02Alpha, true, nullptr, 0.05f, &lineTint,
                                                            0.0f, 50.0f, 1u, 300u);
        // [GameCSS] knowledgepanel2.css:192 无图变体的竖线只有 180px 高，渐隐宽度仍是 50px。
        // [GameCSS] knowledgepanel2.css:192 the image-less vertical line is 180px tall while the fade stays 50px.
        m_knowledgeDecoLineVerticalShort = CreateMaskedMaterial(dc, noise02Alpha, true, nullptr, 0.05f, &lineTint,
                                                                0.0f, 50.0f, 1u, 180u);
    }

    // [GameCSS] itemquickslotview2.css:474-477 .radial-cursor-line/center/tip.cpp-enter-slot：#c0a778 正片叠底的指针四件套。
    // [GameCSS] itemquickslotview2.css:474-477 .radial-cursor-line/center/tip.cpp-enter-slot: the four pointer parts multiplied by #c0a778.
    {
        const gfx::Color cursorTint = gfx::MakeColor(192.0f / 255.0f, 167.0f / 255.0f, 120.0f / 255.0f, 1.0f);
        m_radialCursorLine = CreateSpriteMultiplyBitmap(dc, SpriteId::Common00_QuickslotCursorLine, cursorTint);
        m_radialCursorPoint = CreateSpriteMultiplyBitmap(dc, SpriteId::Common00_QuickslotCursorPoint, cursorTint);
        m_radialCursorTip = CreateSpriteMultiplyBitmap(dc, SpriteId::Common00_QuickslotCursorTip, cursorTint);
        m_radialCursorArrow = CreateSpriteMultiplyBitmap(dc, SpriteId::Common00_QuickslotCursorArrow, cursorTint);
    }

    // 预生成页签激活半圆斜纹暖金平铺画刷（tabbar.css: diagonal_01_alpha × #ffe7c4, background-size 35px）
    // Pre-generate the warm-gold diagonal tiled brush for the active-tab half-circle glow ([GameCSS] tabbar.css: diagonal_01_alpha × #ffe7c4, background-size 35px)
    {
        const SpriteInfo dinfo = GetSpriteInfo(SpriteId::Pattern_Diagonal01Alpha);
        m_tabGlowTile = CreateTintedTileBitmap(dc, dinfo.atlas, dinfo.rect,
                                               gfx::MakeColor(1.0f, 231.0f / 255.0f, 196.0f / 255.0f, 1.0f));
        if (m_tabGlowTile) {
            dc->CreateBitmapBrush(m_tabGlowTile, &m_tabGlowBrush);
            if (m_tabGlowBrush) {
                // 平铺与线性插值由绘制目标固定，只保留 background-size 缩放。
                // Tiling and linear sampling are fixed by the drawing target, so only the background-size scale remains.
                // 按 CSS background-size 35px 计算画刷缩放
                // Compute the brush scale from the CSS background-size of 35px
                const float sc = 35.0f / std::max(1.0f, dinfo.rect.right - dinfo.rect.left);
                m_tabGlowBrush->SetTransform(gfx::Matrix::Scale(sc, sc));
            }
        }
    }

    // [GameCSS] gamecommon.css:949-960：专用 material_noise_common 纹理内嵌于模块，初始化四向金边缓存。
    // [GameCSS] gamecommon.css:949-960: embed the dedicated material_noise_common texture and initialize the four-way border cache.
    // 解码改为仓库内 libwebp 直读资源，不再需要图像工厂。
    // Decoding now reads the resource through the vendored libwebp, so no imaging factory is involved.
    if (!m_fourWayBorder.Initialize(mod, IDR_TEX_MATERIAL_NOISE_COMMON)) {
        LogWarn("Failed to initialize native four-way material noise");
    }

    // [GameCSS] cdcommon.css:75,78：滑块使用 noise_00 原始 100px 平铺及 #f6f0f0 multiply，不能用 noise_01 阈值替代。
    // [GameCSS] cdcommon.css:75,78: thumbs use native 100px noise_00 tiles multiplied by #f6f0f0, without a noise_01 threshold substitute.
    m_scrollThumbTile = CreateTintedTileBitmap(dc, AtlasId::Pattern00, GetSpriteInfo(SpriteId::Pattern_Noise00).rect,
        gfx::MakeColor(246.0f / 255.0f, 240.0f / 255.0f, 240.0f / 255.0f, 1.0f));
    // 平铺与线性插值由绘制目标固定，原尺寸 100px 平铺无需额外设置。
    // Tiling and linear sampling are fixed by the drawing target, so the native 100px tile needs no extra state.
    if (m_scrollThumbTile) dc->CreateBitmapBrush(m_scrollThumbTile, &m_scrollThumbBrush);

    // 保留现有背景颗粒资源；金边及滚动条不再从该经验映射生成。
    // Retain the existing backdrop grain resource; borders and scrollbars no longer use this empirical mapping.
    {
        const SpriteInfo ninfo = GetSpriteInfo(SpriteId::Pattern_Noise01);
        const int nw = static_cast<int>(ninfo.rect.right - ninfo.rect.left);
        const int nh = static_cast<int>(ninfo.rect.bottom - ninfo.rect.top);
        std::vector<std::uint8_t> noiseBg;
        // 直接从解码缓存裁剪噪点图集子图，取代原先经图像工厂的整块解码。
        // Crop the noise atlas straight out of the decode cache, replacing the former whole-image decode.
        ui::UiTexturePixels noisePixels;
        if (nw > 0 && nh > 0 && mod &&
            ReadAtlasCrop(mod, IDR_TEX_PATTERN_00,
                          {static_cast<int>(ninfo.rect.left), static_cast<int>(ninfo.rect.top), nw, nh},
                          noisePixels)) {
            noiseBg = std::move(noisePixels.bgra);
        }

        if (!noiseBg.empty()) {
            // 3) 真实噪点颗粒层：RGB 亮度转预乘 alpha 颗粒
            // 3) True noise grain pass: green-channel luminance mapped to premultiplied alpha grain
            std::vector<std::uint8_t> grainPx(noiseBg.size());

            for (std::size_t p = 0; p < noiseBg.size(); p += 4) {
                // 解码缓存是直通 alpha，这里按 alpha 预乘绿色通道，保持与原预乘读取一致的阈值行为。
                // The decode cache holds straight alpha, so green is premultiplied here to keep the former
                // premultiplied-read threshold behaviour.
                const float g = static_cast<float>(noiseBg[p + 1]) / 255.0f *
                                (static_cast<float>(noiseBg[p + 3]) / 255.0f);
                const float n = std::clamp((g - 0.62f) / 0.34f, 0.0f, 1.0f);

                const std::uint8_t gn = static_cast<std::uint8_t>(std::lround(255.0f * n));
                grainPx[p + 0] = gn;
                grainPx[p + 1] = gn;
                grainPx[p + 2] = gn;
                grainPx[p + 3] = gn;
            }

            if (RegisterBitmap(dc, grainPx, static_cast<unsigned>(nw), static_cast<unsigned>(nh), &m_noiseGrainTile) &&
                m_noiseGrainTile) {
                // 平铺与线性插值由绘制目标固定，颗粒图按原尺寸铺放。
                // Tiling and linear sampling are fixed by the drawing target, so the grain tiles at its native size.
                dc->CreateBitmapBrush(m_noiseGrainTile, &m_noiseGrainBrush);
            }
        }
    }

    // [GameXML] cd_common_bg_00.xml:18-19、cd_common_pattern_00.xml:9,18,20、cd_hud_itemquickslot_03.xml:11：只在初始化解码。
    // [GameXML] cd_common_bg_00.xml:18-19, cd_common_pattern_00.xml:9,18,20, cd_hud_itemquickslot_03.xml:11: decode only during initialization.
    const auto half = GetSpriteInfo(SpriteId::CommonBg_CircleHalf01).rect;
    const auto diagonal = GetSpriteInfo(SpriteId::Pattern_Diagonal01Alpha).rect;
    ReadAtlasCrop(mod, IDR_TEX_COMMON_BG_00, {513, 914, 128, 64}, m_nativeGlowPixels[0]);
    ReadAtlasCrop(mod, IDR_TEX_PATTERN_00, {756, 197, 64, 64}, m_nativeGlowPixels[1]);
    ReadAtlasCrop(mod, IDR_TEX_COMMON_BG_00,
        {int(half.left), int(half.top), int(half.right-half.left), int(half.bottom-half.top)}, m_nativeGlowPixels[2]);
    ReadAtlasCrop(mod, IDR_TEX_PATTERN_00, {756, 131, 64, 64}, m_nativeGlowPixels[3]);
    ReadAtlasCrop(mod, IDR_TEX_PATTERN_00,
        {int(diagonal.left), int(diagonal.top), int(diagonal.right-diagonal.left), int(diagonal.bottom-diagonal.top)}, m_nativeGlowPixels[4]);
    ReadAtlasCrop(mod, IDR_TEX_ITEMQUICKSLOT_03, {815, 693, 200, 200}, m_nativeGlowPixels[5]);
    // [GameCSS] cdcommon.css:46 common-decoline-noise；[GameXML] cd_common_pattern_00.xml:40：noise_02_alpha 按原始 128px 平铺。
    // [GameCSS] cdcommon.css:46 common-decoline-noise; [GameXML] cd_common_pattern_00.xml:40: tile noise_02_alpha at its native 128px size.
    ReadAtlasCrop(mod, IDR_TEX_PATTERN_00, {756, 1, 128, 128}, m_nativeGlowPixels[6]);
    // [GameXML] cd_common_pattern_00.xml:5,38；[GameCSS] templatecommon.css:2856、cdcommon.css:54：原始噪声与圆点纹理。
    // [GameXML] cd_common_pattern_00.xml:5,38; [GameCSS] templatecommon.css:2856, cdcommon.css:54: original noise and circle-dot textures.
    ReadAtlasCrop(mod,IDR_TEX_PATTERN_00,{1,1,256,256},m_nativeGlowPixels[7]);
    ReadAtlasCrop(mod,IDR_TEX_PATTERN_00,{105,1016,36,6},m_nativeGlowPixels[8]);
    // [GameHTML] settingsview.html:55,59,66,69；[GameCSS] templatecommon.css:1535：三层共用真实墨纹，斜纹保留源 RGB。
    // [GameHTML] settingsview.html:55,59,66,69; [GameCSS] templatecommon.css:1535: all three layers use the real ink texture, retaining diagonal source RGB.
    // [GameTexture] texture/cd_itemslot_00.xml:2 为 1,162,1000,102；texture/cd_common_pattern_00.xml:17 为 818,379,60,60。
    // [GameTexture] texture/cd_itemslot_00.xml:2 is 1,162,1000,102; texture/cd_common_pattern_00.xml:17 is 818,379,60,60.
    ReadAtlasCrop(mod,IDR_TEX_ITEMSLOT_00,{1,162,1000,102},m_nativeGlowPixels[9]);
    ReadAtlasCrop(mod,IDR_TEX_PATTERN_00,{818,379,60,60},m_nativeGlowPixels[10]);
    // [GameXML] cd_common_pattern_00.xml:6,8 与 cd_common_00.xml:42：短 Toast 的两层斜纹和拉伸遮罩。
    // [GameXML] cd_common_pattern_00.xml:6,8 and cd_common_00.xml:42: two short Toast patterns and stretched mask.
    ReadAtlasCrop(mod,IDR_TEX_PATTERN_00,{822,131,60,60},m_nativeGlowPixels[11]);
    ReadAtlasCrop(mod,IDR_TEX_PATTERN_00,{886,103,64,64},m_nativeGlowPixels[12]);
    ReadAtlasCrop(mod,IDR_TEX_COMMON_00,{1,204,430,60},m_nativeGlowPixels[13]);
    // [GameXML] cd_ink_bg_03.xml:2：保留标签原始 RGBA，在绘制时乘 #1c1c1c。
    // [GameXML] cd_ink_bg_03.xml:2: retain the label's original RGBA and multiply by #1c1c1c when drawing.
    ReadAtlasCrop(mod,IDR_TEX_TOAST_INK_LABEL,{0,0,500,106},m_nativeGlowPixels[14]);
    // [GameXML] cd_common_bg_00.xml:17：事件半圆渐隐底；Toast 不提供图标，不加载图标素材。
    // [GameXML] cd_common_bg_00.xml:17: event half-circle backdrop; Toasts offer no icon, so no icon asset is loaded.
    ReadAtlasCrop(mod,IDR_TEX_COMMON_BG_00,{257,257,254,254},m_nativeGlowPixels[15]);
    // [GameXML] cd_common_pattern_00.xml:26,27,34,35：事件横竖装饰线，保留原始 RGBA。
    // [GameXML] cd_common_pattern_00.xml:26,27,34,35: event horizontal and vertical rules, retaining original RGBA.
    ReadAtlasCrop(mod,IDR_TEX_PATTERN_00,{53,1020,50,1},m_nativeGlowPixels[16]);
    ReadAtlasCrop(mod,IDR_TEX_PATTERN_00,{1,1016,100,2},m_nativeGlowPixels[17]);
    ReadAtlasCrop(mod,IDR_TEX_PATTERN_00,{1018,1,1,50},m_nativeGlowPixels[18]);
    ReadAtlasCrop(mod,IDR_TEX_PATTERN_00,{1010,1,2,100},m_nativeGlowPixels[19]);
    // [GameXML] cd_image_common.xml:115、cd_common_bg_00.xml:4、cd_common_pattern_00.xml:4,39：轮盘暗角与标题的原始遮罩和噪点。
    // [GameXML] cd_image_common.xml:115, cd_common_bg_00.xml:4, cd_common_pattern_00.xml:4,39: original masks and noise for the wheel vignette and header.
    ReadAtlasCrop(mod,IDR_TEX_MAINMENU_DIMMED,{0,0,256,256},m_nativeGlowPixels[20]);
    ReadAtlasCrop(mod,IDR_TEX_COMMON_BG_00,{1,769,254,254},m_nativeGlowPixels[21]);
    ReadAtlasCrop(mod,IDR_TEX_PATTERN_00,{1,775,500,87},m_nativeGlowPixels[22]);
    ReadAtlasCrop(mod,IDR_TEX_PATTERN_00,{435,864,128,128},m_nativeGlowPixels[23]);
    // [GameXML] texture/cd_uitexture_interaction_00.xml:1-6：读取普通与按下态的原始底板。
    // [GameXML] texture/cd_uitexture_interaction_00.xml:1-6: read the original normal and pressed plates.
    ReadAtlasCrop(mod, IDR_TEX_INTERACTION_00, {150, 863, 63, 77}, m_interactionBubbleSides[0]);
    ReadAtlasCrop(mod, IDR_TEX_INTERACTION_00, {150, 942, 63, 77}, m_interactionBubbleSides[1]);
    ReadAtlasCrop(mod, IDR_TEX_INTERACTION_00, {1, 863, 147, 77}, m_interactionBubbleCenter);
    // [GameXML] texture/cd_uitexture_interaction_00.xml:4,6：按下状态两侧使用独立的 04 与 06 原始底板。
    // [GameXML] texture/cd_uitexture_interaction_00.xml:4,6: pressed state uses the separate original 04 and 06 side layers.
    ReadAtlasCrop(mod, IDR_TEX_INTERACTION_00, {215, 863, 63, 77}, m_interactionBubbleTriggerSides[0]);
    ReadAtlasCrop(mod, IDR_TEX_INTERACTION_00, {215, 942, 63, 77}, m_interactionBubbleTriggerSides[1]);
    // [GameCSS] templatecommon.css:355-356,358,360：普通、聚焦与触发底板分别使用 #1f1f1f、#e3e3e3、#f4f4f4，中央底板透明度为 0.5。
    // [GameCSS] templatecommon.css:355-356,358,360: normal, focused and triggered plates use #1f1f1f, #e3e3e3 and #f4f4f4; the center plate has opacity 0.5.
    const gfx::Color bubbleColors[3] = {
        gfx::MakeColor(31.0f / 255.0f, 31.0f / 255.0f, 31.0f / 255.0f, 1.0f),
        gfx::MakeColor(227.0f / 255.0f, 227.0f / 255.0f, 227.0f / 255.0f, 1.0f),
        gfx::MakeColor(244.0f / 255.0f, 244.0f / 255.0f, 244.0f / 255.0f, 1.0f),
    };
    // [GameCSS] templatecommon.css:360-364：中央为 46×27，两侧各为 35px 宽，图标为 27×27。
    // [GameCSS] templatecommon.css:360-364: the center is 46×27, both sides are 35px wide and icons are 27×27.
    ui::UiTexturePixels fitted[3];
    ui::UiTexturePixels triggerFitted[2];
    // [GameHTML] keyguide.thtml:585-593：触发效果中央层 opacity: 0，只保留另一对两端底板。
    // [GameHTML] keyguide.thtml:585-593: the trigger center has opacity 0 and retains only its separate side pair.
    for (int layer = 0; layer < 2; ++layer) {
        const auto& source = m_interactionBubbleSides[layer];
        if (source.bgra.empty()) continue;
        StretchBilinear(source, 35u, 27u, fitted[layer]);
    }
    if (!m_interactionBubbleCenter.bgra.empty())
        StretchBilinear(m_interactionBubbleCenter, 46u, 27u, fitted[2]);
    for (int layer = 0; layer < 2; ++layer)
        StretchBilinear(m_interactionBubbleTriggerSides[layer], 35u, 27u, triggerFitted[layer]);
    // 普通与聚焦态使用中央及 01、03，触发效果只使用 04、06 两侧底板。
    // Normal and focus use the center plus sides 01 and 03; the trigger effect alone uses the 04 and 06 side plates.
    for (int state = 0; state < 2; ++state) for (int layer = 0; layer < 3; ++layer) {
        const auto& selected = fitted[layer];
        if (selected.bgra.empty()) continue;
        gfx::Color color = bubbleColors[state];
        if (layer == 2) color.a = .5f;
        std::vector<std::uint8_t> pixels;
        MultiplyStraight(selected, color, pixels);
        RegisterBitmap(dc, pixels, selected.width, selected.height, &m_interactionBubble[state][layer]);
    }
    // [GameCSS] templatecommon.css:356,361-363；[GameHTML] keyguide.thtml:593-595：触发效果中央透明度为 0，只绘制真实的两侧按下底板。
    // [GameCSS] templatecommon.css:356,361-363; [GameHTML] keyguide.thtml:593-595: triggered centers have opacity 0 and only the real pressed side plates are drawn.
    for (int layer = 0; layer < 2; ++layer) {
        const auto& selected = triggerFitted[layer];
        if (selected.bgra.empty()) continue;
        std::vector<std::uint8_t> pixels;
        MultiplyStraight(selected, bubbleColors[2], pixels);
        RegisterBitmap(dc, pixels, selected.width, selected.height, &m_interactionBubbleTrigger[layer]);
    }

    // 键盘图标图集与普通图集共用解码缓存（已在上方循环解码）；[GameCSS] keyguide.css:336 的染色乘
    // 移到裁剪登记时按需应用，不再整图驻留。
    // Key icon atlases share the decode cache with regular atlases (decoded in the loop above); the
    // [GameCSS] keyguide.css:336 tint multiply moves to crop registration, applied on demand, so no
    // whole-atlas residency.

    m_nativeGlowScratch.reserve(1024 * 160 * 4);
    // [GameHTML] keyguide.thtml:54 fillmode=clockwise：扇区改为按度数懒缓存的 CPU 覆盖率位图，帧内不再分配任何资源。
    // [GameHTML] keyguide.thtml:54 fillmode=clockwise: sectors become lazily cached CPU coverage bitmaps, so frames allocate nothing.

    // 任一图集解码失败都不标记为已初始化并返回 false：开头的快路径（m_initialized && m_resourceModule == mod）
    // 会直接返回 true，暂时性资源失败因此永远不会重试。已成功的部分资源保留供绘制使用，
    // 下一次 LoadResources 调用会先 ReleaseResources 再完整重试。
    // Any atlas decode failure leaves the load uninitialized and returns false: the fast path at the top
    // (m_initialized && m_resourceModule == mod) would return true immediately, so a transient resource failure would
    // never be retried. Successfully loaded parts stay available for drawing, and the next LoadResources call
    // releases them and retries in full.
    if (atlasFailures != 0) return false;
    m_initialized = true;
    return true;
}

// [GameCSS] templatecommon.css:1538,4398 background-blend-mode:multiply：保留斜纹 RGB，不再只读 alpha。
// [GameCSS] templatecommon.css:1538,4398 background-blend-mode:multiply: preserve diagonal RGB rather than using alpha alone.
gfx::Bitmap* OverlayAssets::CreateTintedTileBitmap(gfx::Surface* dc, AtlasId atlas, const gfx::Rect& src, gfx::Color tint) {
    if (!dc || atlas != AtlasId::Pattern00) return nullptr;
    ui::UiTexturePixels source;
    const AtlasCrop crop{static_cast<INT>(src.left), static_cast<INT>(src.top),
                       static_cast<INT>(src.right - src.left), static_cast<INT>(src.bottom - src.top)};
    if (!ReadAtlasCrop(m_resourceModule, IDR_TEX_PATTERN_00, crop, source)) return nullptr;
    std::vector<std::uint8_t> pixels;
    MultiplyStraight(source, tint, pixels);
    gfx::Bitmap* tile = nullptr;
    if (!RegisterBitmap(dc, pixels, source.width, source.height, &tile)) return nullptr;
    return tile;
}

// [GameCSS] knowledgepanel2.css:174 #KnowledgeInfoDiscriptionText：底图 multiply 到底色后整块不透明，可按整块平铺。
// [GameCSS] knowledgepanel2.css:174 #KnowledgeInfoDiscriptionText: multiply the tile into the base color so the opaque block tiles as a whole.
gfx::Bitmap* OverlayAssets::CreateBaseTileBitmap(gfx::Surface* dc, AtlasId atlas, const gfx::Rect& src, gfx::Color base) {
    if (!dc || atlas != AtlasId::Pattern00) return nullptr;
    ui::UiTexturePixels source;
    const AtlasCrop crop{static_cast<INT>(src.left), static_cast<INT>(src.top),
                       static_cast<INT>(src.right - src.left), static_cast<INT>(src.bottom - src.top)};
    if (!ReadAtlasCrop(m_resourceModule, IDR_TEX_PATTERN_00, crop, source)) return nullptr;
    std::vector<std::uint8_t> pixels;
    MultiplyOverBase(source, base, pixels);
    gfx::Bitmap* tile = nullptr;
    if (!RegisterBitmap(dc, pixels, source.width, source.height, &tile)) return nullptr;
    return tile;
}

// [GameCSS] itemquickslotview2.css:474-477：把图集精灵按 multiply 染色写成独立预乘位图，保留原 alpha。
// [GameCSS] itemquickslotview2.css:474-477: write an atlas sprite into a standalone premultiplied bitmap multiplied by the tint, keeping its alpha.
gfx::Bitmap* OverlayAssets::CreateSpriteMultiplyBitmap(gfx::Surface* dc, SpriteId sprite, gfx::Color tint) {
    if (!dc) return nullptr;
    const SpriteInfo info = GetSpriteInfo(sprite);
    const int resourceId = AtlasResourceId(info.atlas);
    if (!resourceId) return nullptr;
    ui::UiTexturePixels source;
    const AtlasCrop crop{static_cast<INT>(info.rect.left), static_cast<INT>(info.rect.top),
                       static_cast<INT>(info.rect.right - info.rect.left),
                       static_cast<INT>(info.rect.bottom - info.rect.top)};
    if (!ReadAtlasCrop(m_resourceModule, resourceId, crop, source)) return nullptr;
    std::vector<std::uint8_t> pixels;
    MultiplyStraight(source, tint, pixels);
    gfx::Bitmap* bitmap = nullptr;
    if (!RegisterBitmap(dc, pixels, source.width, source.height, &bitmap)) return nullptr;
    return bitmap;
}

// [GameCSS] knowledgepanel2.css:163,188、templatecommon.css:587-589：按遮罩 alpha、不透明度、multiply 底色与边缘渐隐合成预乘材质位图。
// [GameCSS] knowledgepanel2.css:163,188, templatecommon.css:587-589: compose a premultiplied material bitmap from mask alpha, opacity, a multiply tint and edge fades.
gfx::Bitmap* OverlayAssets::CreateMaskedMaterial(gfx::Surface* dc, const SpriteInfo& source, bool tile,
                                                 const SpriteInfo* mask, float opacity, const gfx::Color* tint,
                                                 float fadeX, float fadeY, UINT width, UINT height) {
    if (!dc || !width || !height) return nullptr;
    const auto readLayer = [&](const SpriteInfo& info, ui::UiTexturePixels& pixels) {
        const AtlasCrop crop{static_cast<INT>(info.rect.left), static_cast<INT>(info.rect.top),
                           static_cast<INT>(info.rect.right - info.rect.left),
                           static_cast<INT>(info.rect.bottom - info.rect.top)};
        return ReadAtlasCrop(m_resourceModule, AtlasResourceId(info.atlas), crop, pixels);
    };
    ui::UiTexturePixels sourcePixels;
    if (!readLayer(source, sourcePixels)) return nullptr;
    ui::UiTexturePixels maskPixels;
    if (mask && !readLayer(*mask, maskPixels)) return nullptr;
    ui::UiTexturePixels composed;
    if (!ComposeMasked(sourcePixels, tile, mask ? &maskPixels : nullptr, opacity, tint,
                                fadeX, fadeY, width, height, composed)) return nullptr;
    gfx::Bitmap* material = nullptr;
    if (!RegisterBitmap(dc, composed.bgra, width, height, &material)) return nullptr;
    return material;
}

// 从图集中裁剪子图，生成可平铺小图块（不染色）
// Crop a sub-rect from the atlas into a tileable bitmap (no tint)
gfx::Bitmap* OverlayAssets::CreateTileBitmap(gfx::Surface* dc, AtlasId atlas, const gfx::Rect& src) {
    const auto idx = static_cast<std::size_t>(atlas);
    if (!dc || idx >= m_atlasLoaded.size() || !m_atlasLoaded[idx]) return nullptr;
    const int left = static_cast<int>(src.left);
    const int top = static_cast<int>(src.top);
    const int width = static_cast<int>(src.right - src.left);
    const int height = static_cast<int>(src.bottom - src.top);
    if (width < 1 || height < 1) return nullptr;

    // 从解码缓存取直通 alpha 子块再预乘，与原先读取已登记整图位图像素逐字节一致。
    // Read the straight-alpha sub-block from the decode cache and premultiply; byte-identical to reading the
    // former registered whole-atlas bitmap's pixels.
    ui::UiTexturePixels crop;
    if (!ReadAtlasCrop(m_resourceModule, kAtlasResourceIds[idx], {left, top, width, height}, crop)) return nullptr;
    std::vector<std::uint8_t> tilePixels = crop.bgra;
    ui::PremultiplyBgra(tilePixels);
    gfx::Bitmap* tile = nullptr;
    if (!RegisterBitmap(dc, tilePixels, static_cast<unsigned>(width), static_cast<unsigned>(height), &tile)) {
        return nullptr;
    }
    return tile;
}

// 释放全部图集位图与平铺画刷，并复位初始化标志
// Release all atlas bitmaps and tile brushes, and reset the initialized flag
void OverlayAssets::ReleaseResources() {
    for (auto& cache : m_nativeGlowCache) { SafeRelease(&cache.bitmap); cache = {}; }
    m_nativeSurfaceBuilds = m_nextGlowCache = 0;
    for (auto& pixels : m_nativeGlowPixels) pixels = {};
    for (auto& variant : m_progressWedges) for (auto*& wedge : variant) SafeRelease(&wedge);
    for (auto& variant : m_progressWedgeRevisions) variant.fill(0);
    // [GameCSS] knowledgepanel2.css:163,188、templatecommon.css:587-589：知识弹窗合成材质随图集一起释放。
    // [GameCSS] knowledgepanel2.css:163,188, templatecommon.css:587-589: release the composed knowledge popup materials with the atlases.
    SafeRelease(&m_knowledgeInkPlate);
    SafeRelease(&m_knowledgeNoiseCircle);
    SafeRelease(&m_knowledgeDecoLineHorizontal);
    SafeRelease(&m_knowledgeDecoLineVertical);
    SafeRelease(&m_knowledgeDecoLineVerticalShort);
    SafeRelease(&m_radialCursorLine);
    SafeRelease(&m_radialCursorPoint);
    SafeRelease(&m_radialCursorTip);
    SafeRelease(&m_radialCursorArrow);
    for (auto& state : m_interactionBubble) for (auto& layer : state) SafeRelease(&layer);
    for (auto& layer : m_interactionBubbleTrigger) SafeRelease(&layer);
    // 先释放裁剪缓存的图集位图
    // Release the cached atlas crop bitmaps first
    for (auto& entry : m_atlasCrops) SafeRelease(&entry.second);
    m_atlasCrops.clear();
    m_atlasLoaded = {};
    SafeRelease(&m_noiseGrainBrush);
    SafeRelease(&m_noiseGrainTile);
    SafeRelease(&m_backdropNoiseBrush);
    SafeRelease(&m_backdropNoiseTile);
    SafeRelease(&m_scrollThumbBrush);
    SafeRelease(&m_scrollThumbTile);
    m_fourWayBorder.Reset();
    SafeRelease(&m_tabGlowBrush);
    SafeRelease(&m_tabGlowTile);
    for (gfx::Brush*& b : m_tileBrushes) {
        SafeRelease(&b);
    }
    for (gfx::Bitmap*& bmp : m_tiles) {
        SafeRelease(&bmp);
    }
    m_resourceModule = nullptr;
    m_initialized = false;
}

// 按需把图集子区域裁剪成常驻位图。裁剪矩形外扩 1px（钳制在图集边界内），线性采样在子区域边缘读到的
// 仍是原图集的相邻纹素，像素与整图驻留时一致；返回的源矩形已平移到裁剪位图空间。裁剪位图缓存保持
// 存活，因此批次内的图集标识稳定，跨帧只登记一次。
// Crop one atlas sub-rect into a resident bitmap on demand. The crop rect is inflated by 1px (clamped to the
// atlas bounds), so linear sampling at the sub-rect edge still reads the original neighbouring texels and the
// pixels match whole-atlas residency; the returned source rect is translated into the crop's space. Cached
// crop bitmaps stay alive, so the batch's atlas identity is stable and registers once across frames.
gfx::Bitmap* OverlayAssets::AtlasCropBitmap(gfx::Surface* dc, std::size_t atlasIdx, bool keyTint,
                                            const gfx::Rect& src, gfx::Rect* adjustedSrc) {
    if (!dc || atlasIdx >= m_atlasLoaded.size() || !m_atlasLoaded[atlasIdx]) return nullptr;
    const int resId = kAtlasResourceIds[atlasIdx];
    const auto* atlas = DecodeAndCacheAtlas(m_resourceModule, resId);
    if (!atlas || !atlas->width || !atlas->height) return nullptr;
    // 先在浮点域验证有限性并钳制到图集范围，再转换整数：NaN/Inf 或超出整型范围的有限值直接
    // static_cast<int> 是未定义行为，r == INT_MAX 时 r + 1 还会发生有符号溢出。
    // Validate finiteness and clamp to the atlas range in the floating domain before converting to int: a direct
    // static_cast<int> of NaN/Inf or an out-of-int-range finite value is undefined behavior, and r + 1 would
    // overflow signed when r == INT_MAX.
    if (!std::isfinite(src.left) || !std::isfinite(src.top) ||
        !std::isfinite(src.right) || !std::isfinite(src.bottom)) return nullptr;
    const float maxX = static_cast<float>(atlas->width);
    const float maxY = static_cast<float>(atlas->height);
    const int x = static_cast<int>(std::floor(std::clamp(src.left, 0.0f, maxX)));
    const int y = static_cast<int>(std::floor(std::clamp(src.top, 0.0f, maxY)));
    const int r = static_cast<int>(std::ceil(std::clamp(src.right, 0.0f, maxX)));
    const int b = static_cast<int>(std::ceil(std::clamp(src.bottom, 0.0f, maxY)));
    if (r <= x || b <= y) return nullptr;
    const int cx = (std::max)(0, x - 1);
    const int cy = (std::max)(0, y - 1);
    // r/b 已钳制在 [0, 图集尺寸] 内，r + 1 不会溢出。
    // r/b are clamped into [0, atlas size], so r + 1 cannot overflow.
    const int cw = (std::min)(static_cast<int>(atlas->width), r + 1) - cx;
    const int ch = (std::min)(static_cast<int>(atlas->height), b + 1) - cy;
    if (cw <= 0 || ch <= 0) return nullptr;
    const AtlasCropKey key{static_cast<int>(atlasIdx), keyTint ? 1 : 0, cx, cy, cw, ch};
    if (const auto it = m_atlasCrops.find(key); it != m_atlasCrops.end()) {
        if (adjustedSrc) *adjustedSrc = {src.left - cx, src.top - cy, src.right - cx, src.bottom - cy};
        return it->second;
    }
    ui::UiTexturePixels crop;
    if (!ReadAtlasCrop(m_resourceModule, resId, {cx, cy, cw, ch}, crop)) return nullptr;
    std::vector<std::uint8_t> pixels;
    if (keyTint) {
        // 与原整图登记相同的染色乘（keyguide.css:336）
        // Same tint multiply as the former whole-atlas registration (keyguide.css:336)
        MultiplyStraight(crop, gfx::MakeColor(246.0f / 255, 240.0f / 255, 240.0f / 255, 1), pixels);
    } else {
        // 解码缓存保存直通 alpha，登记前预乘；与原整图登记逐字节一致
        // The decode cache holds straight alpha; premultiply before registration, byte-identical to the
        // former whole-atlas registration
        pixels = crop.bgra;
        ui::PremultiplyBgra(pixels);
    }
    gfx::Bitmap* bitmap = nullptr;
    if (!RegisterBitmap(dc, pixels, static_cast<unsigned>(cw), static_cast<unsigned>(ch), &bitmap) || !bitmap)
        return nullptr;
    m_atlasCrops[key] = bitmap;
    if (adjustedSrc) *adjustedSrc = {src.left - cx, src.top - cy, src.right - cx, src.bottom - cy};
    return bitmap;
}

gfx::Bitmap* OverlayAssets::GetAtlasCrop(gfx::Surface* dc, AtlasId atlas, const gfx::Rect& src, gfx::Rect* adjustedSrc) {
    return AtlasCropBitmap(dc, static_cast<std::size_t>(atlas), false, src, adjustedSrc);
}

// 把图集的指定子区域绘制到目标矩形
// Draw a sub-rect of an atlas into the dest rect
void OverlayAssets::DrawAtlasRegion(gfx::Surface* dc, AtlasId atlas, const gfx::Rect& src, const gfx::Rect& dest, float opacity) {
    if (!dc) return;
    gfx::Rect adjusted;
    gfx::Bitmap* crop = AtlasCropBitmap(dc, static_cast<std::size_t>(atlas), false, src, &adjusted);
    if (!crop) return;
    dc->DrawBitmap(crop, dest, adjusted, opacity);
}

void OverlayAssets::DrawKeyIconRegion(gfx::Surface* dc, AtlasId atlas, const gfx::Rect& src, const gfx::Rect& dest, float opacity) {
    const bool keyTint = atlas == AtlasId::Keyguide00 || atlas == AtlasId::Keyguide01;
    if (dc && keyTint) {
        gfx::Rect adjusted;
        if (gfx::Bitmap* crop = AtlasCropBitmap(dc, static_cast<std::size_t>(atlas), true, src, &adjusted)) {
            dc->DrawBitmap(crop, dest, adjusted, opacity);
            return;
        }
    }
    DrawAtlasRegion(dc, atlas, src, dest, opacity);
}

void OverlayAssets::DrawKeyProgress(gfx::Surface* dc, const gfx::Rect& icon, bool pad, float progress) {
    if (!dc) return;
    // [GameCSS] keyguide.css:360-375：居中放大到图标的 120%，背景和进度使用各输入设备的原图。
    // [GameCSS] keyguide.css:360-375: center at 120% of the icon and use each input device's original background and fill.
    const float dx = (icon.right-icon.left) * .1f, dy = (icon.bottom-icon.top) * .1f;
    const gfx::Rect r{icon.left-dx, icon.top-dy, icon.right+dx, icon.bottom+dy};
    DrawSprite(dc, pad ? SpriteId::PadProgressBg : SpriteId::KeyProgressBg, r);
    if (progress <= 0) return;
    const auto bar = pad ? SpriteId::PadProgressBar : SpriteId::KeyProgressBar;
    if (progress >= 1) { DrawSprite(dc, bar, r); return; }
    const auto degree = std::clamp(static_cast<unsigned>(progress * 360), 1u, 359u);
    // 环体已按度数在 CPU 上裁好，直接拉伸到目标矩形；不再压入几何遮罩图层。
    // The ring is already clipped per angle on the CPU and is stretched onto the destination; no geometry-masked layer is pushed.
    gfx::Bitmap* wedge = ProgressWedge(dc, pad, degree);
    if (!wedge) return;
    // 源矩形内缩 1px 跳过环（见 ProgressWedge），与未加环时的 80×80 内容映射完全一致。
    // Source rect insets by 1px to skip the ring (see ProgressWedge); identical mapping to the previous
    // 80x80 content.
    dc->DrawBitmap(wedge, r, gfx::Rect{1.0f, 1.0f, float(wedge->GetWidth() - 1), float(wedge->GetHeight() - 1)});
}

// [GameHTML] keyguide.thtml:54 fillmode=clockwise：按度数返回被单位圆扇区裁掉的进度环。
// [GameHTML] keyguide.thtml:54 fillmode=clockwise: return the progress ring clipped to the unit-circle sector for one angle.
// 覆盖率以 4×4 超采样累积到本地预乘 BGRA 缓冲，再注册成位图；结果按 kProgressWedgeStep 缓存。
// Coverage accumulates into a local premultiplied BGRA buffer with 4×4 supersampling before being registered as a
// bitmap; results are cached per kProgressWedgeStep.
gfx::Bitmap* OverlayAssets::ProgressWedge(gfx::Surface* dc, bool pad, unsigned degree) {
    if (!dc) return nullptr;
    const SpriteInfo bar = GetSpriteInfo(pad ? SpriteId::PadProgressBar : SpriteId::KeyProgressBar);
    const auto atlasIdx = static_cast<std::size_t>(bar.atlas);
    if (atlasIdx >= m_atlasLoaded.size() || !m_atlasLoaded[atlasIdx]) return nullptr;
    const int left = static_cast<int>(bar.rect.left);
    const int top = static_cast<int>(bar.rect.top);
    const unsigned width = static_cast<unsigned>(bar.rect.right - bar.rect.left);
    const unsigned height = static_cast<unsigned>(bar.rect.bottom - bar.rect.top);
    if (!width || !height) return nullptr;
    // 从解码缓存取直通 alpha 子块再预乘，与原先读取已登记整图位图像素逐字节一致。
    // Read the straight-alpha sub-block from the decode cache and premultiply; byte-identical to reading the
    // former registered whole-atlas bitmap's pixels.
    ui::UiTexturePixels barCrop;
    if (!ReadAtlasCrop(m_resourceModule, kAtlasResourceIds[atlasIdx],
                       {left, top, static_cast<int>(width), static_cast<int>(height)}, barCrop)) return nullptr;
    std::vector<std::uint8_t> barPixels = barCrop.bgra;
    ui::PremultiplyBgra(barPixels);
    const unsigned step = std::clamp((degree + kProgressWedgeStep - 1) / kProgressWedgeStep, 1u,
                                     kProgressWedgeCount - 1);
    const std::size_t variant = pad ? 1u : 0u;
    auto& cached = m_progressWedges[variant][step];
    // 缓存键带图集版本：图集重解码后版本推进，旧楔形失配时先释放再重建，陈旧像素不会继续留用。
    // The cache key carries the atlas revision: once a redecode advances the revision, a stale wedge is
    // released and rebuilt on the mismatch instead of keep serving old pixels.
    if (cached && m_progressWedgeRevisions[variant][step] == m_atlasRevision) return cached;
    if (cached) SafeRelease(&cached);
    const float sweep = static_cast<float>(step * kProgressWedgeStep) / 360.0f;
    const auto& pixels = barPixels;
    const unsigned stride = width * 4u;
    std::vector<std::uint8_t> masked(std::size_t(width) * height * 4);
    // 4×4 超采样：每个像素累积 16 个采样点的覆盖率，等效于原来的路径几何填充规则。
    // 4x4 supersampling: each pixel accumulates coverage over 16 samples, matching the former path-geometry fill rule.
    constexpr unsigned kSamples = 4;
    for (unsigned y = 0; y < height; ++y) {
        for (unsigned x = 0; x < width; ++x) {
            unsigned inside = 0;
            for (unsigned sy = 0; sy < kSamples; ++sy) {
                for (unsigned sx = 0; sx < kSamples; ++sx) {
                    const float u = (static_cast<float>(x) + (sx + 0.5f) / kSamples) / width;
                    const float v = (static_cast<float>(y) + (sy + 0.5f) / kSamples) / height;
                    if (InsideSector(u, v, sweep)) ++inside;
                }
            }
            const std::size_t destination = (std::size_t(y) * width + x) * 4;
            if (!inside) continue;
            const float coverage = static_cast<float>(inside) / (kSamples * kSamples);
            const std::size_t sourceIndex = (std::size_t(y) * width + x) * 4;
            for (int channel = 0; channel < 4; ++channel) {
                masked[destination + channel] = static_cast<std::uint8_t>(
                    std::lround(pixels[sourceIndex + channel] * coverage));
            }
        }
    }
    gfx::Bitmap* bitmap = nullptr;
    // 与 AtlasCropBitmap / DrawNativeGlow 相同的 1px 环：楔形位图按完整矩形绘制时，放大采样的边缘
    // 像素会越过位图区域读到图集里相邻登记的内容（D3D 半纹素坐标 fx=u*size-0.5，放大时最左像素
    // 中心落在 region.x-0.08），把背景裁剪不透明的右环列以 8% 权重混进楔形左缘（x=r.left），
    // 造成「相同输入的背景在两帧间变化」。环内复制边缘像素、绘制时源矩形内缩 1px，边缘采样变为
    // 钳制等价，与相邻登记无关。
    // Same 1px ring as AtlasCropBitmap / DrawNativeGlow: when the wedge bitmap is drawn with its full rect,
    // magnified edge pixels reach one texel outside the region (D3D half-texel coordinate fx=u*size-0.5;
    // at 1.2x magnification the leftmost pixel centre lands at region.x-0.08), blending the neighbouring
    // registration's opaque edge column into the wedge's left edge (x=r.left) at 8% weight — making a
    // background drawn with identical inputs change between frames. The ring duplicates edge pixels and
    // the source rect insets by 1px, so edge sampling becomes clamp-equivalent and independent of
    // neighbouring registrations.
    const unsigned paddedWidth = width + 2, paddedHeight = height + 2;
    std::vector<std::uint8_t> padded(std::size_t(paddedWidth) * paddedHeight * 4, 0);
    for (unsigned y = 0; y < height; ++y)
        std::memcpy(&padded[(std::size_t(y + 1) * paddedWidth + 1) * 4],
                    &masked[std::size_t(y) * width * 4], std::size_t(width) * 4);
    for (unsigned y = 1; y <= height; ++y) {
        std::memcpy(&padded[(std::size_t(y) * paddedWidth) * 4],
                    &padded[(std::size_t(y) * paddedWidth + 1) * 4], 4);
        std::memcpy(&padded[(std::size_t(y) * paddedWidth + paddedWidth - 1) * 4],
                    &padded[(std::size_t(y) * paddedWidth + width) * 4], 4);
    }
    std::memcpy(&padded[0], &padded[std::size_t(paddedWidth) * 4], std::size_t(paddedWidth) * 4);
    std::memcpy(&padded[std::size_t(paddedHeight - 1) * paddedWidth * 4],
                &padded[std::size_t(height) * paddedWidth * 4], std::size_t(paddedWidth) * 4);
    if (!RegisterBitmap(dc, padded, paddedWidth, paddedHeight, &bitmap)) return nullptr;
    cached = bitmap;
    m_progressWedgeRevisions[variant][step] = m_atlasRevision;
    return cached;
}

void OverlayAssets::DrawNativeGlow(gfx::Surface* dc, NativeGlow kind, const gfx::Rect& bounds, float opacity, float maskOffsetX, const gfx::Rect* composeBounds) {
    if (!dc || opacity <= 0 || bounds.right <= bounds.left || bounds.bottom <= bounds.top) return;
    // 边框必须有限：NaN 在比较中恒为 false 会溜过上面的守卫，后面的 ceil→UINT 转换就是未定义行为。
    // The bounds must be finite: NaN compares false in every guard above and would slip through, making the
    // later ceil-to-UINT conversions undefined behavior.
    if (!std::isfinite(bounds.left) || !std::isfinite(bounds.top) ||
        !std::isfinite(bounds.right) || !std::isfinite(bounds.bottom)) return;
    // composeBounds 非空时按该矩形尺寸合成并缓存（调用方保证它在动画中稳定），绘制只取 bounds 对应窗口；
    // 合成尺寸构成缓存键，因此稳定的 composeBounds 得到稳定标识，动画不再逐帧铸造新位图。
    // When composeBounds is non-null the composition is baked at that rect's size and cached (callers guarantee
    // it stays stable across the animation) and only the bounds window is drawn; the composition size forms the
    // cache key, so a stable composeBounds yields a stable identity and the animation mints no fresh bitmaps.
    gfx::Rect compose = composeBounds ? *composeBounds : bounds;
    // 合成矩形同样必须有限；不有限时按超出上限的同一条规则回退到窗口尺寸。
    // The composition rect must be finite too; a non-finite one falls back to the window size under the same
    // rule as an oversized rect.
    if (composeBounds && (!std::isfinite(compose.left) || !std::isfinite(compose.top) ||
                          !std::isfinite(compose.right) || !std::isfinite(compose.bottom))) {
        compose = bounds;
        composeBounds = nullptr;
    }
    // 全屏暗色底纹走平铺画刷：像素与一次性合成相同，尺寸不再受界面图集上限约束。
    // The full-screen dark backdrop goes through the tiled brush: same pixels as a one-shot composition, no atlas cap.
    if (kind == NativeGlow::SettingsBackdrop && DrawTiledNoiseBackdrop(dc, bounds, opacity)) return;
    // 界面图集是这套后端的硬上限：更宽的合成材质无法驻留，按图集尺寸收边。
    // The UI atlas is this backend's hard limit: wider composed materials cannot stay resident, so they clamp to it.
    const UINT maxSize = rendering::GpuDrawBatch::UiAtlasWidth - 2;
    const UINT maxHeight = rendering::GpuDrawBatch::UiAtlasHeight - 2;
    // 尺寸比较与钳制都在浮点域完成，之后的整数转换看到的必定是有限且在范围内的值。
    // Size comparisons and clamps happen in the floating domain, so the integer conversions below only ever see
    // finite, in-range values.
    if (composeBounds && (!(compose.right > compose.left) || !(compose.bottom > compose.top) ||
                          compose.right - compose.left > static_cast<float>(maxSize) ||
                          compose.bottom - compose.top > static_cast<float>(maxHeight))) {
        // 合成矩形超出图集上限时回退到按窗口尺寸合成，窗口映射不再成立。
        // Fall back to composing at the window size when the composition rect exceeds the atlas cap; the window
        // mapping no longer holds.
        compose = bounds;
        composeBounds = nullptr;
    }
    const UINT width = static_cast<UINT>(std::clamp(std::ceil(compose.right - compose.left),
                                                    1.0f, static_cast<float>(maxSize)));
    const UINT height = static_cast<UINT>(std::clamp(std::ceil(compose.bottom - compose.top),
                                                     1.0f, static_cast<float>(maxHeight)));
    const UINT uploadWidth = width+2, uploadHeight = height+2;
    GlowCache* cache = nullptr;
    for (auto& c : m_nativeGlowCache) if (c.width == width && c.height == height && c.kind == kind && c.maskOffsetX == maskOffsetX) { cache = &c; break; }
    if (!cache) {
        // 动画仅改变自身缓存；LRU 保留本帧仍在使用的静态材质，避免 8 槽轮换造成全帧反复合成。
        // Animation replaces only cold entries; LRU retains static materials used this frame instead of thrashing an eight-slot ring.
        cache = &*std::min_element(m_nativeGlowCache.begin(),m_nativeGlowCache.end(),
            [](const auto& a,const auto& b) { return a.used<b.used; });
        // 绘制目标的位图是不可变像素：槽位复用前先释放旧位图，重新注册一张内容正确的。
        // Drawing-target bitmaps have immutable pixels, so an evicted slot releases its bitmap and registers a new one.
        SafeRelease(&cache->bitmap);
        cache->capacityWidth=uploadWidth;cache->capacityHeight=uploadHeight;
        ++m_nativeSurfaceBuilds;
        // [GameCSS] keyguide.css:319、tabbar.css:68,77,80：线性采样预乘 RGBA，遮罩只乘覆盖率，颜色仅做指定的 multiply。
        // [GameCSS] keyguide.css:319, tabbar.css:68,77,80: sample premultiplied RGBA linearly, multiply coverage by masks and color only by the specified tint.
        auto sample = [](const ui::UiTexturePixels& p, float u, float v, bool wrap) {
            std::array<float, 4> out{};
            if (p.bgra.empty() || (!wrap && (u < 0 || v < 0 || u >= 1 || v >= 1))) return out;
            const float x = u*p.width-.5f, y = v*p.height-.5f;
            const int ix = int(std::floor(x)), iy = int(std::floor(y));
            for (int j=0; j<2; ++j) for (int i=0; i<2; ++i) {
                const auto coord = [wrap](int a, int n) { return wrap ? (a%n+n)%n : std::clamp(a,0,n-1); };
                const auto offset = (std::size_t(coord(iy+j,p.height))*p.width+coord(ix+i,p.width))*4;
                const float weight = (i ? x-ix : 1-(x-ix))*(j ? y-iy : 1-(y-iy));
                const float alpha = p.bgra[offset+3]/255.0f;
                for (int c=0; c<3; ++c) out[c] += p.bgra[offset+c]/255.0f*alpha*weight;
                out[3] += alpha*weight;
            }
            return out;
        };
        m_nativeGlowScratch.resize(std::size_t(uploadWidth)*uploadHeight*4);
        // [GameCSS] templatecommon.css:2856,2962-2967：弹窗背景 100px、顶点线 250px，其余装饰线 200px 渐隐；itemquickslotview2.css:59 轮盘中心线为 100px。
        // [GameCSS] templatecommon.css:2856,2962-2967: modal edges fade over 100px, top dots over 250px and other rules over 200px; itemquickslotview2.css:59 gives the wheel center rule 100px.
        const float fadeWidth = kind==NativeGlow::RadialRune ? 10.0f : kind==NativeGlow::ItemTooltipLine ? 100.0f :
            kind==NativeGlow::ModalBackground ? 100.0f : kind==NativeGlow::ModalDotsTop ? 250.0f :
            kind>=NativeGlow::ModalLine ? 200.0f : kind==NativeGlow::TabLine ? 20.0f : kind==NativeGlow::TabFocusLine ? 30.0f : 60.0f;
        auto gradient = ui::shader::QuantizeMaskGradient(ui::shader::MaskGradientDirection::Vertical,
            float(width), float(height), 1.0f, fadeWidth);
        // [GameHTML] settingsview.html:66,68；[GameCSS] templatecommon.css:1535：按节点自身宽度量化渐变，不复用全局坐标画刷。
        // [GameHTML] settingsview.html:66,68; [GameCSS] templatecommon.css:1535: quantize gradients against each node's width instead of a global-coordinate brush.
        if (kind==NativeGlow::RowBase)
            gradient=ui::shader::QuantizeMaskGradient(ui::shader::MaskGradientDirection::Left,float(width),float(height),1,{}, {},1,.6f);
        else if (kind==NativeGlow::RowDiagonal)
            gradient=ui::shader::QuantizeMaskGradient(ui::shader::MaskGradientDirection::Right,float(width),float(height),1.0f,600.0f,100.0f,1.0f,.3f);
        else if (kind==NativeGlow::RowFocus)
            gradient=ui::shader::QuantizeMaskGradient(ui::shader::MaskGradientDirection::Right,float(width),float(height),1.0f,635.625366f,1.0f,.5f,.1f);
        // [GameCSS] alertsystemview.css:41,46,109-113：事件底板与装饰线沿各自节点坐标计算遮罩。
        // [GameCSS] alertsystemview.css:41,46,109-113: event background and rules compute masks in their own node coordinates.
        if (kind==NativeGlow::EventGradation)
            gradient=ui::shader::QuantizeMaskGradient(ui::shader::MaskGradientDirection::Left,float(width),float(height),1.0f,100.0f);
        else if (kind==NativeGlow::EventTextLine)
            gradient=ui::shader::QuantizeMaskGradient(ui::shader::MaskGradientDirection::Right,200.0f,float(height),1.0f,60.0f);
        else if (kind>=NativeGlow::EventLine1) {
            const bool vertical=kind==NativeGlow::EventLine4 || kind==NativeGlow::EventLine5;
            gradient=ui::shader::QuantizeMaskGradient(kind==NativeGlow::EventLine4 ? ui::shader::MaskGradientDirection::None :
                vertical ? ui::shader::MaskGradientDirection::Horizontal : ui::shader::MaskGradientDirection::Vertical,
                float(width),float(height),1,kind==NativeGlow::EventLine2 ? 30.0f : 20.0f);
        }
        // [GameHTML] settingsview.html:35 的原生行宽为 1000；窄虚拟键是项目扩展，复用该模板归一化渐变。
        // [GameHTML] settingsview.html:35 sets native rows to 1000; compact virtual keys are a project extension reusing that template's normalized gradient.
        // 原生有符号宽度打包的溢出行为未确认；不得把不支持的宽度变成全透明按钮。
        // Native signed-width packing overflow is unverified; unsupported widths must not turn buttons fully transparent.
        if (!gradient && kind==NativeGlow::RowDiagonal)
            gradient=ui::shader::QuantizeMaskGradient(ui::shader::MaskGradientDirection::Right,1000,float(height),1.0f,600.0f,100.0f,1.0f,.3f);
        else if (!gradient && kind==NativeGlow::RowFocus)
            gradient=ui::shader::QuantizeMaskGradient(ui::shader::MaskGradientDirection::Right,1000,float(height),1.0f,635.625366f,1.0f,.5f,.1f);
        for (UINT y=0; y<height; ++y) for (UINT x=0; x<width; ++x) {
            const float px=x+.5f, py=y+.5f;
            std::array<float,4> color{};
            float mask=1;
            if (kind == NativeGlow::Keyguide || kind == NativeGlow::TabHover) {
                const bool key = kind == NativeGlow::Keyguide;
                color = sample(m_nativeGlowPixels[key ? 0 : 2],px/width,py/height,false);
                const float size = key ? 40.0f : 35.0f;
                mask = key && py>=40 ? 0 : sample(m_nativeGlowPixels[key ? 1 : 3],(px+maskOffsetX)/size,py/size,true)[3];
            } else if (kind == NativeGlow::TabFocus) {
                color = sample(m_nativeGlowPixels[4],px/35,py/35,true);
                color[0] *= 196.0f/255; color[1] *= 231.0f/255;
                mask = sample(m_nativeGlowPixels[2],(px-10)/180,py/40,false)[3];
            } else if (kind == NativeGlow::TabLight) {
                color = sample(m_nativeGlowPixels[5],px/240,(py-80)/160,false);
                color[0] *= 175.0f/255; color[1] *= 229.0f/255;
            } else if (kind>=NativeGlow::EventGradation) {
                // [GameCSS] alertsystemview.css:41：黑色半圆渐隐底。
                // [GameCSS] alertsystemview.css:41: black half-circle backdrop.
                if (kind==NativeGlow::EventGradation) {
                    color=sample(m_nativeGlowPixels[15],px/width,py/height,false);
                    color[0]=color[1]=color[2]=0;
                    mask=gradient ? ui::shader::SampleMaskGradient(*gradient,px/width,py/height) : 0;
                } else {
                    // [GameCSS] cdcommon.css:48-51,109；alertsystemview.css:46,109-113：文字线白色，背景装饰线 #222325，原生尺寸平铺。
                    // [GameCSS] cdcommon.css:48-51,109; alertsystemview.css:46,109-113: white text rule, #222325 background rules and native-size tiling.
                    const unsigned index=kind==NativeGlow::EventLine1 ? 16 : kind==NativeGlow::EventLine4 ? 18 : kind==NativeGlow::EventLine5 ? 19 : 17;
                    const auto& pixels=m_nativeGlowPixels[index];
                    color=sample(pixels,px/pixels.width,py/pixels.height,true);
                    const bool textLine=kind==NativeGlow::EventTextLine;
                    color[0]*=(textLine ? 240.0f : 37.0f)/255;
                    color[1]*=(textLine ? 240.0f : 35.0f)/255;
                    color[2]*=(textLine ? 246.0f : 34.0f)/255;
                    mask=gradient ? ui::shader::SampleMaskGradient(*gradient,px/width,py/height) : 0;
                }
            } else if (kind>=NativeGlow::ToastShort0) {
                // [GameHTML] alertsystemoverview.html:15-16：20×30 与 28×38 平铺，multiply #181818，title_bg_07 遮罩。
                // [GameHTML] alertsystemoverview.html:15-16: 20x30 and 28x38 tiling, multiply #181818, title_bg_07 mask.
                // [GameCSS] alertsystemview.css:889：面板标签 multiply #1c1c1c；水墨着色器未重现，只使用原始标签。
                // [GameCSS] alertsystemview.css:889: panel label multiply #1c1c1c; the ink shader is not reproduced, only the original label is used.
                const bool panel=kind==NativeGlow::ToastPanel, second=kind==NativeGlow::ToastShort1;
                color=panel ? sample(m_nativeGlowPixels[14],px/width,py/height,false) :
                    sample(m_nativeGlowPixels[second ? 12 : 11],px/(second ? 28 : 20),py/(second ? 38 : 30),true);
                for (int c=0;c<3;++c) color[c]*=(panel ? 28.0f : 24.0f)/255;
                mask=panel ? 1.0f : sample(m_nativeGlowPixels[13],px/width,py/height,false)[3];
            } else if (kind==NativeGlow::SettingsBackdrop) {
                // [GameCSS] settingsview.css:57 #MainMenuDimmed.setting-mask-image：无遮罩，原尺寸 256px 噪点正片叠底 #171717。
                // [GameCSS] settingsview.css:57 #MainMenuDimmed.setting-mask-image: no mask, native 256px noise multiplied by #171717.
                color=sample(m_nativeGlowPixels[7],px/256.0f,py/256.0f,true);
                for (int c=0;c<3;++c) color[c]*=23.0f/255;
            } else if (kind==NativeGlow::RadialBackdrop || kind==NativeGlow::RadialHeader) {
                // [GameHTML] itemquickslotview2.html:57；[GameCSS] cdcommon.css:9,109、templatecommon.css:1907：原噪点平铺，乘指定底色，再应用独立 alpha 遮罩。
                // [GameHTML] itemquickslotview2.html:57; [GameCSS] cdcommon.css:9,109, templatecommon.css:1907: tile native noise, multiply by the specified base color, then apply the separate alpha mask.
                const bool backdrop=kind==NativeGlow::RadialBackdrop;
                const float tileSize=backdrop ? 256.0f : 88.0f;
                color=sample(m_nativeGlowPixels[7],px/tileSize,py/tileSize,true);
                color[0]*=(backdrop ? 37.0f : 58.0f)/255;
                color[1]*=(backdrop ? 35.0f : 58.0f)/255;
                color[2]*=(backdrop ? 34.0f : 58.0f)/255;
                mask=sample(m_nativeGlowPixels[backdrop ? 20 : 21],px/width,py/height,false)[3];
            } else if (kind==NativeGlow::RadialRune) {
                // [GameCSS] cdcommon.css:56、templatecommon.css:1918：noise_02 按 35px 平铺，符文遮罩保持原宽高比，两端渐隐 10px。
                // [GameCSS] cdcommon.css:56, templatecommon.css:1918: tile noise_02 at 35px, preserve the rune mask aspect ratio and fade its ends over 10px.
                color=sample(m_nativeGlowPixels[23],px/35.0f,py/35.0f,true);
                color[0]*=240.0f/255; color[1]*=240.0f/255; color[2]*=246.0f/255;
                mask=sample(m_nativeGlowPixels[22],px/(35.0f*500.0f/87.0f),py/35.0f,true)[3];
                mask*=gradient ? ui::shader::SampleMaskGradient(*gradient,px/width,py/height) : 0;
            } else if (kind>=NativeGlow::RowBase) {
                // [GameHTML] settingsview.html:66,69；[GameCSS] templatecommon.css:1535：背景使用墨纹 RGBA，斜纹使用墨纹 alpha 作遮罩。
                // [GameHTML] settingsview.html:66,69; [GameCSS] templatecommon.css:1535: backgrounds use ink RGBA, while the diagonal uses ink alpha as its mask.
                const auto ink=sample(m_nativeGlowPixels[9],px/width,py/height,false);
                const bool diagonal=kind==NativeGlow::RowDiagonal, focus=kind==NativeGlow::RowFocus;
                color=diagonal ? sample(m_nativeGlowPixels[10],px/60,py/60,true) : ink;
                color[0]*=(diagonal ? 54.0f : focus ? 166.0f : 35.0f)/255;
                color[1]*=(diagonal ? 59.0f : focus ? 214.0f : 36.0f)/255;
                color[2]*=(diagonal ? 63.0f : focus ? 238.0f : 37.0f)/255;
                mask=(diagonal ? ink[3] : 1.0f)*(gradient ? ui::shader::SampleMaskGradient(*gradient,px/width,py/height) : 0);
            } else if (kind == NativeGlow::ItemTooltipLine) {
                // [GameCSS] cdcommon.css:46 .common-decoline-noise：noise_02_alpha 按 128px 平铺、background-color #f6f0f0 正片叠底。
                // [GameCSS] cdcommon.css:46 .common-decoline-noise: noise_02_alpha tiled at 128px with the #f6f0f0 multiply.
                color = sample(m_nativeGlowPixels[6], px/128.0f, py/128.0f, true);
                color[0] *= 246.0f/255; color[1] *= 240.0f/255; color[2] *= 240.0f/255;
                mask = gradient ? ui::shader::SampleMaskGradient(*gradient,px/width,py/height) : 0;
            } else if (kind>=NativeGlow::ModalBackground) {
                // [GameCSS] cdcommon.css:46,54,116：噪声 256px、装饰噪声 128px、圆点 18×3px；保留 multiply。
                // [GameCSS] cdcommon.css:46,54,116: 256px noise, 128px rule noise and 18x3px dots, preserving multiply.
                const bool background=kind==NativeGlow::ModalBackground;
                const bool dots=kind==NativeGlow::ModalDotsTop || kind==NativeGlow::ModalDotsBottom;
                color=sample(m_nativeGlowPixels[background ? 7 : dots ? 8 : 6],px/(background ? 256 : dots ? 18 : 128),py/(dots ? 3 : background ? 256 : 128),true);
                color[0]*=(background ? 44.0f : 240.0f)/255;
                color[1]*=(background ? 42.0f : 240.0f)/255;
                color[2]*=(background ? 41.0f : 246.0f)/255;
                mask=gradient ? ui::shader::SampleMaskGradient(*gradient,px/width,py/height) : 0;
            } else {
                // [GameCSS] tabbar.css:66,73：装饰线沿两端分别以 60px、20px 渐隐。
                // [GameCSS] tabbar.css:66,73: fade decoration-line ends over 60px and 20px respectively.
                color = kind == NativeGlow::TabFocusLine ? std::array<float,4>{1,1,1,1} : sample(m_nativeGlowPixels[6],px/128,py/128,true);
                const bool gold = kind == NativeGlow::TabLine;
                if (gold) { color[0] *= 113.0f/255; color[1] *= 216.0f/255; }
                mask = gradient ? ui::shader::SampleMaskGradient(*gradient,px/width,py/height) : 0;
            }
            for (int c=0; c<4; ++c) m_nativeGlowScratch[(std::size_t(y+1)*uploadWidth+x+1)*4+c] =
                std::uint8_t(std::lround(std::clamp(color[c]*mask,0.0f,1.0f)*255));
        }
        // 把内容最外圈像素复制进 1px 边环。线性采样在四边形边缘可能读到环内纹素（目标缩放或小数偏移时，
        // D3D 与无头光栅器都会），环因此必须是钳制等效的有效像素，而不是上次合成留下的残留——否则边缘
        // 像素取决于合成历史。先填内容行的左右环列，再整行复制顶底环（含四角）。
        // Duplicate the outermost content pixels into the 1px ring. Linear sampling at the quad edge can read
        // ring texels (when the destination is scaled or fractionally offset, in both the D3D sampler and the
        // headless rasterizer), so the ring must hold clamp-equivalent valid pixels instead of residue from
        // the previous composition — otherwise edge pixels depend on composition history. Fill the left/right
        // ring columns of the content rows first, then copy the top/bottom ring rows whole (corners included).
        for (UINT y = 1; y <= height; ++y) {
            std::memcpy(&m_nativeGlowScratch[(std::size_t(y) * uploadWidth) * 4],
                        &m_nativeGlowScratch[(std::size_t(y) * uploadWidth + 1) * 4], 4);
            std::memcpy(&m_nativeGlowScratch[(std::size_t(y) * uploadWidth + uploadWidth - 1) * 4],
                        &m_nativeGlowScratch[(std::size_t(y) * uploadWidth + width) * 4], 4);
        }
        std::memcpy(&m_nativeGlowScratch[0], &m_nativeGlowScratch[std::size_t(uploadWidth) * 4],
                    std::size_t(uploadWidth) * 4);
        std::memcpy(&m_nativeGlowScratch[std::size_t(uploadHeight - 1) * uploadWidth * 4],
                    &m_nativeGlowScratch[std::size_t(height) * uploadWidth * 4],
                    std::size_t(uploadWidth) * 4);
        // 位图比内容多一圈环，环内是复制的边缘像素：任何读到环的采样都等同于边缘钳制，与合成历史无关。
        // The bitmap carries one ring around its content, and the ring holds duplicated edge pixels: any
        // sample that reads the ring sees exactly edge clamping, independent of composition history.
        if (!RegisterBitmap(dc, m_nativeGlowScratch, uploadWidth, uploadHeight, &cache->bitmap) || !cache->bitmap) {
            cache->width=0;
            return;
        }
        cache->kind=kind; cache->width=width; cache->height=height; cache->maskOffsetX=maskOffsetX;
    }
    cache->used=++m_nextGlowCache;
    // 环内偏移 1px；composeBounds 时源窗口平移到合成空间（调用方保证窗口落在合成矩形内且同高）。
    // +1px for the ring; with composeBounds the source window is translated into composition space (callers
    // guarantee the window lies inside the composition rect at the same height).
    gfx::Rect source{1,1,float(width+1),float(height+1)};
    if (composeBounds) {
        source = {1.0f + bounds.left - compose.left, 1.0f + bounds.top - compose.top,
                  1.0f + bounds.right - compose.left, 1.0f + bounds.bottom - compose.top};
    }
    dc->DrawBitmap(cache->bitmap,bounds,source,std::clamp(opacity,0.0f,1.0f));
}

// [GameCSS] settingsview.css:57 #MainMenuDimmed.setting-mask-image：无遮罩，原尺寸 256px 噪点正片叠底 #171717。
// [GameCSS] settingsview.css:57 #MainMenuDimmed.setting-mask-image: no mask, native 256px noise multiplied by #171717.
// 全屏节点远超界面图集尺寸，改用平铺画刷逐块铺放；像素结果与一次性合成相同。
// The full-screen node far exceeds the UI atlas, so a tiled brush lays it out block by block with the same pixels.
bool OverlayAssets::DrawTiledNoiseBackdrop(gfx::Surface* dc, const gfx::Rect& bounds, float opacity) {
    if (!dc || opacity <= 0.0f) return false;
    const auto& noise = m_nativeGlowPixels[7];
    if (noise.bgra.empty() || !noise.width || !noise.height) return false;
    if (!m_backdropNoiseTile) {
        // 平铺位图要求预乘 alpha：解缓存保存直通 alpha，注册前只预乘这一份副本。
        // Tile bitmaps need premultiplied alpha, while the decode cache holds straight alpha, so this copy is premultiplied.
        std::vector<std::uint8_t> premultiplied = noise.bgra;
        ui::PremultiplyBgra(premultiplied);
        if (!RegisterBitmap(dc, premultiplied, noise.width, noise.height, &m_backdropNoiseTile)) return false;
    }
    if (!m_backdropNoiseBrush) {
        if (!dc->CreateBitmapBrush(m_backdropNoiseTile, &m_backdropNoiseBrush)) return false;
        // #171717 正片叠底由画刷颜色承担，平铺尺寸保持原始 256px。
        // The #171717 multiply rides on the brush colour while the tile keeps its native 256px size.
        m_backdropNoiseBrush->SetColor(gfx::MakeColor(23.0f / 255.0f, 23.0f / 255.0f, 23.0f / 255.0f, 1.0f));
    }
    // 不透明度叠加到图层上：位图填充只读取画刷颜色，不读取画刷不透明度。
    // The opacity rides on the layer: a bitmap fill reads the brush colour, not the brush opacity.
    dc->PushLayer(std::clamp(opacity, 0.0f, 1.0f));
    dc->FillRectangle(bounds, m_backdropNoiseBrush);
    dc->PopLayer();
    return true;
}

void OverlayAssets::DrawRadialBackdrop(gfx::Surface* dc, const gfx::Rect& bounds, float opacity) {
    // [GameCSS] cdcommon.css:9 #MainMenuDimmed opacity 0.9；itemquickslotview2.css:6 仅覆盖渐变起始透明度，不改变纹理遮罩。
    // [GameCSS] cdcommon.css:9 #MainMenuDimmed opacity 0.9; itemquickslotview2.css:6 only overrides gradient start opacity, retaining the texture mask.
    DrawNativeGlow(dc,NativeGlow::RadialBackdrop,bounds,ui::shader::NativeTextureOpacity(0.9f)*opacity);
}

void OverlayAssets::DrawRadialHeaderChrome(gfx::Surface* dc, gfx::Point center, float opacity, float runeOpacity) {
    // [GameCSS] templatecommon.css:1882,1911：顶部横幅与符文位于轮盘暗盘（半径 325px）上方安全区，中心在环心上方 380px。
    // [GameCSS] templatecommon.css:1882,1911: the top banner and rune sit in the safe zone above the 325px wheel wash, centered 380px above wheel center.
    const float headerY=center.y-380.0f;
    // [GameCSS] templatecommon.css:1907 #QuickSlotItemBg：独立节点宽 1280px，高 100px，opacity 0.75，按 left:50% 与 top:-48px 相对其父节点定位。
    // [GameCSS] templatecommon.css:1907 #QuickSlotItemBg: an independent 1280x100px node with opacity 0.75, positioned by left:50% and top:-48px within its parent.
    // 父节点的完整尺寸与原点未在提取样式中直接给出，当前横幅位置沿用已审计的游戏视觉参照。
    // The extracted styles do not directly establish the parent size & origin; retain the audited game-visual placement for the banner.
    DrawNativeGlow(dc,NativeGlow::RadialHeader,{center.x-640,headerY-48,center.x+640,headerY+52},
        ui::shader::NativeTextureOpacity(0.75f)*opacity);
    // [GameCSS] templatecommon.css:1912 #QuickSlotItemListSection：独立 900×100px 节点，top:-80px，left:50%。
    // [GameCSS] templatecommon.css:1912 #QuickSlotItemListSection: an independent 900x100px node at top:-80px and left:50%.
    const float sectionY=center.y-380.0f;
    // [GameCSS] templatecommon.css:1918 #QuickSlotItemDecoBigRune：该 section 内的 720×35px 节点，top:-16px，left:50%，opacity 0.002。
    // [GameCSS] templatecommon.css:1918 #QuickSlotItemDecoBigRune: a 720x35px node within the section, at top:-16px and left:50%, opacity 0.002.
    DrawNativeGlow(dc,NativeGlow::RadialRune,{center.x-360,sectionY-16,center.x+360,sectionY+19},
        ui::shader::NativeTextureOpacity(0.002f)*runeOpacity*opacity);
}

void OverlayAssets::DrawRadialHeaderFocus(gfx::Surface* dc, float centerX, float textBottom, ULONGLONG elapsed) {
    if (!dc) return;
    // [GameCSS] itemquickslotview2.css:154 .quickslot-tabbar-header-focus-light：光晕宽 170px，高 170px，bottom:-83px，left:5px；
    // [GameCSS] itemquickslotview2.css:154 .quickslot-tabbar-header-focus-light: 170x170px glow at bottom:-83px and left:5px;
    // [GameCSS] itemquickslotview2.css:155-156 父节点宽 180px，高 54px，左边缘在标题中心向左 90px。
    // [GameCSS] itemquickslotview2.css:155-156 the 180x54px parent starts 90px left of the header center.
    const float textLeft = centerX - 90.0f;
    static constexpr float kLightKeys[][2] = {
        {0.00f, .20f}, {0.10f, .15f}, {0.22f, .25f}, {0.34f, .22f}, {0.42f, .30f}, {0.50f, .24f},
        {0.62f, .27f}, {0.74f, .18f}, {0.85f, .22f}, {0.92f, .15f}, {1.00f, .20f}};
    const float lightPhase = static_cast<float>(elapsed % 1500ull) / 1500.0f;
    float lightWeight = kLightKeys[0][1];
    for (std::size_t i = 1; i < std::size(kLightKeys); ++i) {
        if (lightPhase > kLightKeys[i][0]) continue;
        const float span = kLightKeys[i][0] - kLightKeys[i - 1][0];
        const float t = span > 0.0f ? (lightPhase - kLightKeys[i - 1][0]) / span : 1.0f;
        lightWeight = kLightKeys[i - 1][1] + (kLightKeys[i][1] - kLightKeys[i - 1][1]) * t;
        break;
    }
    DrawSprite(dc, SpriteId::Quickslot_TabLight,
        {textLeft + 5.0f, textBottom + 83.0f - 170.0f,
         textLeft + 5.0f + 170.0f, textBottom + 83.0f},
        ui::shader::NativeTextureOpacity(lightWeight));
    // [GameCSS] gamecommon.css:2593-2602 @keyframes header-focus-ring：0.4s，重量关键帧的缩放 & 透明度线性插值。
    // [GameCSS] gamecommon.css:2593-2602 @keyframes header-focus-ring: 0.4s, linear interpolation of weighted scale & opacity keyframes.
    static constexpr float kRingKeys[][4] = {
        {0.00f, 1.00f, 1.00f, .40f}, {0.12f, 1.00f, 1.00f, .70f},
        {0.20f, 1.05f, 1.01f, .30f}, {0.37f, 1.05f, 1.01f, .60f},
        {0.50f, .98f, .99f, .40f}, {0.62f, .98f, .99f, .70f},
        {0.73f, 1.06f, 1.02f, .50f}, {0.83f, 1.06f, 1.02f, .80f},
        {1.00f, 1.00f, 1.00f, .40f}};
    const float ringPhase = static_cast<float>(elapsed % 400ull) / 400.0f;
    float ringScaleX = 1, ringScaleY = 1, ringWeight = .4f;
    for (std::size_t i = 1; i < std::size(kRingKeys); ++i) {
        if (ringPhase > kRingKeys[i][0]) continue;
        const float span = kRingKeys[i][0] - kRingKeys[i - 1][0];
        const float t = span > 0.0f ? (ringPhase - kRingKeys[i - 1][0]) / span : 1.0f;
        ringScaleX = kRingKeys[i - 1][1] + (kRingKeys[i][1] - kRingKeys[i - 1][1]) * t;
        ringScaleY = kRingKeys[i - 1][2] + (kRingKeys[i][2] - kRingKeys[i - 1][2]) * t;
        ringWeight = kRingKeys[i - 1][3] + (kRingKeys[i][3] - kRingKeys[i - 1][3]) * t;
        break;
    }
    // [GameCSS] itemquickslotview2.css:153-156 圆环 left:63px、自身宽 55px；在同一 180×54px 相对定位区内水平居中。
    // [GameCSS] itemquickslotview2.css:153-156 ring left:63px, width 55px; its center aligns with the 180x54px relative header box.
    const float rimCenterX = centerX;
    const float rimCenterY = textBottom + 22.0f - 27.5f;
    // 按当前变换叠加焦点圆环缩放，绘制结束后恢复原变换。
    // Compose ring scaling onto the current transform, then restore the original transform.
    const gfx::Matrix previous = dc->GetTransform();
    // 记录式绘制目标只提供绕原点缩放，按目标点手工合成三段变换。
    // The recording target only scales around the origin, so the three steps are composed by hand.
    const gfx::Matrix ringScale = gfx::Matrix::Translation(rimCenterX, rimCenterY) *
        gfx::Matrix::Scale(ringScaleX, ringScaleY) *
        gfx::Matrix::Translation(-rimCenterX, -rimCenterY);
    dc->SetTransform(ringScale * previous);
    DrawSprite(dc, SpriteId::Quickslot_TabRim,
        {rimCenterX - 27.5f, rimCenterY - 27.5f, rimCenterX + 27.5f, rimCenterY + 27.5f},
        ui::shader::NativeTextureOpacity(ringWeight));
    dc->SetTransform(previous);
    // [GameCSS] itemquickslotview2.css:152 .quickslot-tabbar-header-focus：90x30，bottom:-10px，水平居中。
    // [GameCSS] itemquickslotview2.css:152 .quickslot-tabbar-header-focus: 90x30, bottom:-10px, centered.
    DrawSprite(dc, SpriteId::Quickslot_TabCheck,
        {centerX - 45.0f, textBottom + 10.0f - 30.0f, centerX + 45.0f, textBottom + 10.0f});
}

// 用预生成的平铺画刷填充目标矩形
// Fill the dest rect with the pre-generated tile brush
void OverlayAssets::DrawTiled(gfx::Surface* dc, SpriteId tile, const gfx::Rect& dest, float opacity) {
    if (!dc) return;
    int slot = -1;
    // SpriteId 到平铺槽位的映射
    // Map the SpriteId to its tile slot
    switch (tile) {
        case SpriteId::Pattern_Noise01:         slot = 0; break;
        case SpriteId::Pattern_Diagonal01Alpha: slot = 1; break;
        case SpriteId::Pattern_Diagonal02:      slot = 2; break;
        case SpriteId::Tile_Noise_Dark:         slot = 3; break;
        case SpriteId::Tile_Noise_GaugeBack:    slot = 4; break;
        case SpriteId::Tile_Band_Diag:          slot = 5; break;
        // [GameCSS] knowledgepanel2.css:174 描述牌斜纹与 cdcommon.css:46 装饰线噪点各占一个槽位。
        // [GameCSS] knowledgepanel2.css:174 description diagonal and cdcommon.css:46 deco-line noise each own a slot.
        case SpriteId::Pattern_Diagonal06:      slot = 6; break;
        case SpriteId::Pattern_Noise02Alpha:    slot = 7; break;
        default: return;
    }
    if (slot < 0 || static_cast<std::size_t>(slot) >= kTileSlotCount) return;
    gfx::Brush* brush = m_tileBrushes[slot];
    if (!brush) return;
    // 临时把透明度叠加到画刷上，绘制后恢复，避免污染画刷状态
    // Temporarily multiply the opacity into the brush, then restore it so the brush state is untouched
    const float old = brush->GetOpacity();
    brush->SetOpacity(old * opacity);
    dc->FillRectangle(dest, brush);
    brush->SetOpacity(old);
}

// 获取预创建平铺画刷（如 Pattern_Diagonal01Alpha 等）
// Get pre-created tile brush (e.g. Pattern_Diagonal01Alpha)
gfx::Brush* OverlayAssets::GetTileBrush(SpriteId tile) const {
    int slot = -1;
    switch (tile) {
        case SpriteId::Pattern_Noise01:         slot = 0; break;
        case SpriteId::Pattern_Diagonal01Alpha: slot = 1; break;
        case SpriteId::Pattern_Diagonal02:      slot = 2; break;
        case SpriteId::Tile_Noise_Dark:         slot = 3; break;
        case SpriteId::Tile_Noise_GaugeBack:    slot = 4; break;
        case SpriteId::Tile_Band_Diag:          slot = 5; break;
        case SpriteId::Pattern_Diagonal06:      slot = 6; break;
        case SpriteId::Pattern_Noise02Alpha:    slot = 7; break;
        default: return nullptr;
    }
    return (slot >= 0 && static_cast<std::size_t>(slot) < kTileSlotCount) ? m_tileBrushes[slot] : nullptr;
}

// 把图集中的单个精灵绘制到目标矩形
// Draw a single sprite from an atlas into the dest rect
void OverlayAssets::DrawSprite(gfx::Surface* dc, SpriteId id, const gfx::Rect& dest, float opacity) {
    if (!dc || id == SpriteId::None) return;
    const SpriteInfo info = GetSpriteInfo(id);
    gfx::Rect adjusted;
    gfx::Bitmap* crop = AtlasCropBitmap(dc, static_cast<std::size_t>(info.atlas), false, info.rect, &adjusted);
    if (!crop) return;

    dc->DrawBitmap(crop, dest, adjusted, opacity);
}

// [GameHTML] keyguide.thtml:571-573,593-595：普通与按下态分别读取独立两侧原图；中央层仅随普通或聚焦态变色。
// [GameHTML] keyguide.thtml:571-573,593-595: normal and pressed stages use separate side sources; only the center follows normal or focus color.
// [GameCSS] templatecommon.css:355-363：中央 02 与两侧 01、03 按状态着色，按下态中央隐藏，左右改用 04、06。
// [GameCSS] templatecommon.css:355-363: center 02 and sides 01 & 03 follow state colors; pressed hides center and uses sides 04 & 06.
void OverlayAssets::DrawInteractionBubble(gfx::Surface* dc, const gfx::Rect& centerPlate,
                                          const gfx::Rect& leftPlate, const gfx::Rect& rightPlate,
                                          bool trigger, bool focus) {
    if (!dc) return;
    const int state = focus ? 1 : 0;
    // [GameCSS] templatecommon.css:361：按下态中央层 opacity: 0；templatecommon.css:356：独立两侧使用 #f4f4f4。
    // [GameCSS] templatecommon.css:361 sets pressed center opacity to 0; templatecommon.css:356 colors separate sides #f4f4f4.
    for (int layer = 0; layer < 2; ++layer) {
        gfx::Bitmap* bitmap = trigger ? m_interactionBubbleTrigger[layer] : m_interactionBubble[state][layer];
        if (bitmap) {
            dc->DrawBitmap(bitmap, layer == 0 ? leftPlate : rightPlate);
        }
    }
    if (!trigger && m_interactionBubble[state][2]) {
        // [GameCSS] templatecommon.css:360：中央板随标签增长；原图共 147×77px，按目标矩形拉伸。
        // [GameCSS] templatecommon.css:360: the center follows label width; its 147x77px source stretches to the target rectangle.
        // 纹理已在创建位图时预乘，绘制不做逐帧运算。
        // The bitmap is premultiplied once during creation, with no per-frame pixel work.
        dc->DrawBitmap(m_interactionBubble[state][2], centerPlate);
    }
}

// 用 tint 画刷以精灵 alpha 遮罩染色绘制
// Draw a sprite tinted with the given brush through its alpha mask
void OverlayAssets::DrawSpriteTinted(gfx::Surface* dc, SpriteId id, const gfx::Rect& dest, gfx::Brush* tint) {
    if (!dc || !tint || id == SpriteId::None) return;
    const SpriteInfo info = GetSpriteInfo(id);
    gfx::Rect adjusted;
    gfx::Bitmap* crop = AtlasCropBitmap(dc, static_cast<std::size_t>(info.atlas), false, info.rect, &adjusted);
    if (!crop) return;
    const bool prev = dc->GetAntialiasMode();
    // 遮罩按位图 alpha 着色；内容类别参数在记录式绘制目标里被忽略，绘制后恢复原抗锯齿模式。
    // The mask tints by the bitmap alpha; the content-kind argument is ignored by the recording target, and the
    // previous antialias mode is restored afterwards.
    dc->SetAntialiasMode(true);
    dc->FillOpacityMask(crop, tint, 0, dest, adjusted);
    dc->SetAntialiasMode(prev);
}

// [GameCSS] itemquickslotview2.css:474 .radial-cursor-line background-repeat repeat-x、background-size 270px 9px：
// 按 naturalWidth 换算源裁切宽度，只画平铺贴图的首段，保持 2x 纹理的等比细线。
// [GameCSS] itemquickslotview2.css:474 .radial-cursor-line repeats along x at 270px x 9px:
// convert naturalWidth to a source crop width and draw only the head of the tile, keeping the 2x texture's aspect.
void OverlayAssets::DrawBitmapHead(gfx::Surface* dc, gfx::Bitmap* bitmap, const gfx::Rect& dest,
                                   float naturalWidth, float opacity) {
    if (!dc || !bitmap) return;
    const unsigned width = bitmap->GetWidth();
    const unsigned height = bitmap->GetHeight();
    if (!width || !height) return;
    const float destWidth = dest.right - dest.left;
    if (destWidth <= 0.0f) return;
    gfx::Rect src{0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height)};
    if (naturalWidth > 0.0f) {
        const float scale = static_cast<float>(width) / naturalWidth;
        src.right = std::min(static_cast<float>(width), std::max(1.0f, destWidth * scale));
    }
    dc->DrawBitmap(bitmap, dest, src, opacity);
}

// 绘制 5px 高的进度条：边框、噪点底、填充条与游标，严格对齐 gauge.css
// Draw the 5px-high gauge: border, noise back, fill bar and cursor, strictly aligned with gauge.css
void OverlayAssets::DrawGauge(
    gfx::Surface* dc,
    const gfx::Rect& dest,
    float progress,
    gfx::Brush* fillBrush,
    gfx::Brush* borderBrush,
    gfx::Brush* backBrush,
    float rangeStart,
    bool dualThumb
) {
    if (!dc) return;
    (void)fillBrush;
    (void)backBrush;
    // 进度收敛到 [0,1]
    // Clamp progress into [0, 1]
    progress = std::clamp(progress, 0.0f, 1.0f);
    rangeStart = std::clamp(rangeStart, 0.0f, progress);

    const float w = dest.right - dest.left;
    if (w <= 0.0f) return;

    // 严格对齐 gauge.css：.common-gauge-bar-wrap height:5px; .common-gauge-bar-back border:1px solid #6c6c6c (border-box)
    // [GameCSS] gauge.css: strictly align .common-gauge-bar-wrap height:5px; .common-gauge-bar-back border:1px solid #6c6c6c (border-box)
    // 像素对齐避免半像素模糊
    // Pixel-align to avoid half-pixel blur
    const float left   = std::floor(dest.left);
    const float right  = std::floor(dest.right);
    const float top    = std::floor(dest.top);
    const float bottom = top + 5.0f;
    const gfx::Rect outer = gfx::MakeRect(left, top, right, bottom);
    const gfx::Rect inner = gfx::MakeRect(left + 1.0f, top + 1.0f, right - 1.0f, bottom - 1.0f);
    if (borderBrush) dc->FillRectangle(outer, borderBrush);
    DrawTiled(dc, SpriteId::Tile_Noise_GaugeBack, inner, 1.0f);

    // .common-gauge-bar-front：#f3f0e1 噪点填充
    // [GameCSS] gauge.css: .common-gauge-bar-front fill #f3f0e1 with noise overlay
    if (progress > rangeStart) {
        // 填充宽度按进度取整，避免半像素边缘
        // Floor the fill width by progress to avoid half-pixel edges
        // [GameCSS] gauge.css:15-17：区间端点复用普通滑块填充规则，零宽区间保持为空。
        // [GameCSS] gauge.css:15-17: range endpoints share the single-slider fill rule; an empty interval stays empty.
        const float fillStart = std::floor((inner.right - inner.left) * rangeStart);
        const float fillEnd = std::floor((inner.right - inner.left) * progress);
        if (fillEnd > fillStart) {
            const gfx::Rect front = gfx::MakeRect(inner.left + fillStart, inner.top, inner.left + fillEnd, inner.bottom);
            if (fillBrush) dc->FillRectangle(front, fillBrush);
            DrawTiled(dc, SpriteId::Pattern_Noise01, front, 0.16f);
        }
    }

    // .common-slider-gauge-bar-sub-tip：cd_common_slider_cursor00 11x19，垂直居中于 5px 轨
    // [GameCSS] gauge.css: .common-slider-gauge-bar-sub-tip uses cd_common_slider_cursor00 11x19, vertically centered on the 5px track
    // 游标水平位置跟随进度，垂直方向向上偏移 7px 以居中于 5px 轨道
    // Cursor x follows progress; shifted up 7px to center on the 5px track
    const float cx = std::floor(left + (right - left) * progress);
    const float cursorTop = std::floor(top - 7.0f);
    // [GameCSS] selection.css:42 .common-slider-gauge-bar-sub-tip：两个端点均以 11×19 原尺寸、全不透明绘制。
    // [GameCSS] selection.css:42 .common-slider-gauge-bar-sub-tip: draw both endpoints at the native 11x19 size and full opacity.
    const float startX = std::floor(left + (right - left) * rangeStart);
    if (dualThumb && startX != cx)
        DrawSprite(dc, SpriteId::Common00_SliderCursor, gfx::MakeRect(startX - 5.0f, cursorTop, startX + 6.0f, cursorTop + 19.0f), 1.0f);
    DrawSprite(dc, SpriteId::Common00_SliderCursor, gfx::MakeRect(cx - 5.0f, cursorTop, cx + 6.0f, cursorTop + 19.0f), 1.0f);
}

HCURSOR OverlayAssets::GetSystemMenuCursor(HMODULE module) {
    static std::mutex cursorMutex;
    static HCURSOR cachedCursor = nullptr;
    static bool attempted = false;
    std::lock_guard<std::mutex> lock(cursorMutex);
    if (attempted) return cachedCursor;
    attempted = true;

    if (!module) {
        if (m_resourceModule) {
            module = m_resourceModule;
        } else {
            GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               reinterpret_cast<LPCWSTR>(&OverlayAssets::Instance), &module);
        }
    }
    if (!module) return nullptr;
    const ui::UiTexturePixels* pixels = DecodeAndCacheAtlas(module, IDR_TEX_CURSOR_DEFAULT);
    if (!pixels || pixels->width == 0 || pixels->height == 0 ||
        pixels->bgra.size() < static_cast<std::size_t>(pixels->width) * pixels->height * 4u) {
        return nullptr;
    }

    // 用原始光标像素构造 RT_CURSOR 资源，保留左上角热点和透明通道。
    // Encode the original pixels as RT_CURSOR with the same top-left hotspot and alpha.
    if (pixels->width > 4096 || pixels->height > 4096) return nullptr;
    const std::size_t stride = pixels->width * 4u;
    const std::size_t maskStride = ((pixels->width + 31u) / 32u) * 4u;
    BITMAPINFOHEADER header{};
    header.biSize = sizeof(header);
    header.biWidth = static_cast<LONG>(pixels->width);
    header.biHeight = static_cast<LONG>(pixels->height * 2u);
    header.biPlanes = 1;
    header.biBitCount = 32;
    header.biCompression = BI_RGB;
    constexpr std::size_t hotspotBytes = 2 * sizeof(WORD);
    std::vector<BYTE> resource(hotspotBytes + sizeof(header) + (stride + maskStride) * pixels->height);
    std::memcpy(resource.data() + hotspotBytes, &header, sizeof(header));
    BYTE* rows = resource.data() + hotspotBytes + sizeof(header);
    for (std::size_t y = 0; y < pixels->height; ++y) {
        std::memcpy(rows + y * stride, pixels->bgra.data() + (pixels->height - 1 - y) * stride, stride);
    }
    cachedCursor = reinterpret_cast<HCURSOR>(CreateIconFromResourceEx(
        resource.data(), static_cast<DWORD>(resource.size()), FALSE, 0x00030000,
        static_cast<int>(pixels->width), static_cast<int>(pixels->height), LR_DEFAULTCOLOR));
    return cachedCursor;
}

} // namespace cmm
