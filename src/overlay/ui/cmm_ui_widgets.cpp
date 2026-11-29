#include "../cmm_font_loader.h"
// Crimson Mod Menu 覆盖层 UI 控件渲染实现：暗色背景、页签栏、设置列表/详情面板、键位提示条、鼠标光标等控件的 Direct2D 绘制
// Crimson Mod Menu overlay UI widget rendering: Direct2D drawing of the dark backdrop, tab bar, setting list / details panel, keyguide bar, mouse cursor and other widgets
#include "cmm_ui_widgets.h"
#include "cmm_ui_shader.h"
#include "cmm_ui_native_opacity.h"
#include "../cmm_key_icons.h"
#include "../cmm_overlay_assets.h"
#include "../../bridge/cmm_i18n.h"
#include "crimson_mod_menu.hpp"
#include "crimson_mod_menu_version.h"

#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

// cmm::ui 命名空间：覆盖层 UI 的模型、布局与控件渲染
// cmm::ui namespace: overlay UI model, layout and widget rendering
namespace cmm::ui {
namespace {

// 匿名命名空间：内部绘制辅助函数（不对外暴露）
// Anonymous namespace: internal drawing helpers (not exported)

// [GameCSS] selection.css:47 .slider-disabled-action-layer-grid 仅表示不可操作的输入控件；只读信息展示保留正常外观。
// [GameCSS] selection.css:47 .slider-disabled-action-layer-grid marks unavailable inputs; read-only information retains its normal appearance.
bool UsesDisabledAppearance(const DisplayRow& row) noexcept {
    return row.item.read_only && row.kind != RowKind::ModHeader &&
           row.kind != RowKind::ProgressBar && row.kind != RowKind::StatusBadge;
}

// 绘制左右箭头图标：禁用态用禁用色，聚焦/悬停用金色，否则用白色
// Draws a left/right arrow icon: disabled color when disabled, gold when focused/hovered, white otherwise
void DrawArrow(const RenderContext& ctx, SpriteId id, const D2D1_RECT_F& r,
               bool focused, bool hovered, bool disabled) {
    ID2D1Brush* tint = disabled
                           ? static_cast<ID2D1Brush*>(ctx.theme->Disabled())
                           : ((focused || hovered) ? static_cast<ID2D1Brush*>(ctx.theme->Gold())
                                                   : static_cast<ID2D1Brush*>(ctx.theme->White()));
    OverlayAssets::Instance().DrawSpriteTinted(ctx.dc, id, r, tint);
}

// [GameCSS] cdcommon_font.css:10 .font-text-main 的 2px #181818 阴影，文件图标与模组图标共用线性采样和绘制顺序。
// [GameCSS] cdcommon_font.css:10 .font-text-main supplies the 2px #181818 shadow; file and mod icons share linear sampling and draw order.
void DrawIconBitmap(const RenderContext& ctx, ID2D1Bitmap* bitmap, const D2D1_RECT_F& source,
                    const D2D1_RECT_F& shadow, const D2D1_RECT_F& destination) {
    if (!bitmap) return;
    const D2D1_RECT_F offset{destination.left + 2.0f, destination.top + 2.0f,
        destination.right + 2.0f, destination.bottom + 2.0f};
    ctx.dc->DrawBitmap(bitmap, offset, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR, &shadow);
    ctx.dc->DrawBitmap(bitmap, destination, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR, &source);
}

// 原创功能贴图；[GameCSS] keyguide.css:96 参考 27px 尺度，settingsview.css:40-45 参考米白、暖金与禁用色。
// Original function textures; [GameCSS] keyguide.css:96 references 27px sizing, settingsview.css:40-45 references ivory, gold and disabled colors.
// [GameCSS] cdcommon_font.css:6-45 参考 2px #181818 阴影；settingsview.css:40-45 的 multiply 着色预烘焙到 RGB，保留颗粒和连续 alpha。
// [GameCSS] cdcommon_font.css:6-45 references 2px #181818 shadows; settingsview.css:40-45 multiply tint is baked into RGB to preserve grain and continuous alpha.
void DrawFunctionIcon(const RenderContext& ctx, SpriteId id, const D2D1_RECT_F& bounds,
                      bool highlighted, bool disabled = false, float size = 27.0f) {
    const float x = std::floor((bounds.left + bounds.right - size) * 0.5f);
    const float y = std::floor((bounds.top + bounds.bottom - size) * 0.5f);
    auto& assets = OverlayAssets::Instance();
    auto info = GetSpriteInfo(id);
    auto shadow = info.rect;
    shadow.left += 1536.0f;
    shadow.right += 1536.0f;
    const float variant = disabled ? 1024.0f : highlighted ? 512.0f : 0.0f;
    info.rect.left += variant;
    info.rect.right += variant;
    DrawIconBitmap(ctx, assets.GetAtlas(info.atlas), info.rect, shadow, {x, y, x + size, y + size});
}

// [GameCSS] settingsview.css:64 .setting-button-item-name 与 keyguide.css:96：两种列表使用同一图标框，模组图片等比居中且保留原色。
// [GameCSS] settingsview.css:64 .setting-button-item-name and keyguide.css:96: both lists share one icon slot, fitting mod images centrally with their original colors.
void DrawLeadingIcon(const RenderContext& ctx, const D2D1_RECT_F& rowBounds, SpriteId sprite,
                     ID2D1Bitmap* bitmap = nullptr, const ItemIcon* image = nullptr) {
    const D2D1_RECT_F bounds{rowBounds.left + RowIconLayout::kInset, rowBounds.top,
        rowBounds.left + RowIconLayout::kInset + RowIconLayout::kSize, rowBounds.bottom};
    if (!image) {
        DrawFunctionIcon(ctx, sprite, bounds, false, false, RowIconLayout::kSize);
        return;
    }
    if (!bitmap) return;
    const float scale = RowIconLayout::kSize / static_cast<float>(std::max(image->width, image->height));
    const float width = image->width * scale, height = image->height * scale;
    const float x = std::floor((bounds.left + bounds.right - width) * 0.5f);
    const float y = std::floor((bounds.top + bounds.bottom - height) * 0.5f);
    const float sourceWidth = static_cast<float>(image->width), sourceHeight = static_cast<float>(image->height);
    DrawIconBitmap(ctx, bitmap, {0.0f, 0.0f, sourceWidth, sourceHeight},
        {sourceWidth, 0.0f, sourceWidth * 2.0f, sourceHeight}, {x, y, x + width, y + height});
}

ID2D1Bitmap* AcquireRowIconBitmap(const RenderContext& ctx, const DisplayRow& row) {
    if (!row.item.icon) return nullptr;
    if (row.icon_target != ctx.dc || row.icon_bitmap_source != row.item.icon) {
        row.icon_bitmap.Reset();
        row.icon_target = ctx.dc;
        row.icon_bitmap_source = row.item.icon;
        const auto& image = *row.item.icon;
        const auto properties = D2D1::BitmapProperties(
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
        ctx.dc->CreateBitmap(D2D1::SizeU(image.width * 2u, image.height), image.bgra_with_shadow.data(),
            image.width * 8u, &properties, row.icon_bitmap.ReleaseAndGetAddressOf());
    }
    return row.icon_bitmap.Get();
}

// 绘制分页圆点（Toggle 开关 / Dropdown 选项）：激活点放大且为白色，其余为灰色
// Draws pagination dots (toggle / dropdown): the active dot is larger and white, the rest are gray
void DrawPaginationDots(const RenderContext& ctx, float centerX, float dotY,
                        std::size_t count, int activeIndex) {
    if (count < 2u || !ctx.theme->White() || !ctx.theme->DotGray()) return;
    const float span = 9.0f; // selection.css: 3px/5px 圆点间距 + margin 0 2px
    // selection.css: 3px/5px dot pitch + margin 0 2px
    const float totalW = static_cast<float>(count - 1) * span;
    const float startX = centerX - totalW * 0.5f;
    for (std::size_t i = 0; i < count; ++i) {
        const bool active = (static_cast<int>(i) == activeIndex);
        const float r = active ? 2.5f : 1.5f; // selection.css: 5px active / 3px inactive 圆点 + 1px #000 描边
        // selection.css: 5px active / 3px inactive dots with a 1px #000 border
        const D2D1_POINT_2F pt = D2D1::Point2F(startX + static_cast<float>(i) * span, dotY);
        if (ctx.theme->PureBlack()) {
            ctx.dc->FillEllipse(D2D1::Ellipse(pt, r + 1.0f, r + 1.0f), ctx.theme->PureBlack());
        }
        ctx.dc->FillEllipse(D2D1::Ellipse(pt, r, r), active ? ctx.theme->White() : ctx.theme->DotGray());
    }
}

// 按目标高度等比缩放绘制图集中的按键图标，可选通过 outWidth 返回实际绘制宽度
// Draws a key icon from an atlas scaled to the target height (aspect preserved), optionally returning the drawn width via outWidth
void DrawKeyIconFitted(ID2D1RenderTarget* dc, AtlasId atlas, const D2D1_RECT_F& src,
                       float left, float centerY, float targetH, float opacity, float* outWidth) {
    const float srcW = std::max(1.0f, src.right - src.left);
    const float srcH = std::max(1.0f, src.bottom - src.top);
    const float drawW = targetH * (srcW / srcH);
    const float top = std::floor(centerY - targetH * 0.5f);
    OverlayAssets::Instance().DrawKeyIconRegion(
        dc, atlas, src, D2D1::RectF(std::floor(left), top, std::floor(left + drawW), top + targetH), opacity);
    if (outWidth) *outWidth = drawW;
}

// 绘制键位绑定图标组（键盘修饰键+主键 或 手柄位掩码）；录制中显示"请按下…"提示，未绑定时显示 Unbound
// Draws the keybind icon group (keyboard modifiers + main key, or gamepad bitmask); shows a "listening" hint while capturing, "Unbound" when empty
void DrawKeybindIcons(const RenderContext& ctx, const std::string& rawBinding,
                      const D2D1_RECT_F& area, bool capturing, bool gamepad) {
    if (capturing) {
        const std::wstring ks = Utf8ToWide(I18nManager::Instance().GetText("cmm_keybind_listening", "Listening..."));
        ctx.theme->DrawTextShadowed(ctx.dc, ks, ctx.theme->FormatValue(), area, ctx.theme->Gold());
        return;
    }

    std::vector<std::pair<AtlasId, D2D1_RECT_F>> icons;
    crimson::Binding b{};
    if (crimson::ParseBinding(rawBinding, b, gamepad)) {
        auto rectOf = [](const KeyIconRect& r) { return D2D1::RectF(r.x, r.y, r.x + r.w, r.y + r.h); };
        if (b.gamepad) {
            for (unsigned bit = 0; bit < 18; ++bit) {
                if (b.code & (1u << bit)) {
                    const KeyIconRect r = PadIconRectForBit(bit);
                    if (r.valid) icons.push_back({ AtlasId::Keyguide00, rectOf(r) });
                }
            }
        } else {
            if (b.modifiers & 1) { const KeyIconRect r = KeyIconRectForVK(VK_CONTROL); if (r.valid) icons.push_back({ AtlasId::Keyguide01, rectOf(r) }); }
            if (b.modifiers & 2) { const KeyIconRect r = KeyIconRectForVK(VK_MENU);    if (r.valid) icons.push_back({ AtlasId::Keyguide01, rectOf(r) }); }
            if (b.modifiers & 4) { const KeyIconRect r = KeyIconRectForVK(VK_SHIFT);   if (r.valid) icons.push_back({ AtlasId::Keyguide01, rectOf(r) }); }
            const KeyIconRect r = KeyIconRectForVK(b.code);
            if (r.valid) icons.push_back({ AtlasId::Keyguide01, rectOf(r) });
        }
    }

    if (icons.empty()) {
        const std::wstring ks = Utf8ToWide(I18nManager::Instance().GetText("cmm_val_unbound", "Unbound"));
        ctx.theme->DrawTextShadowed(ctx.dc, ks, ctx.theme->FormatValue(), area, ctx.theme->TextDim());
        return;
    }

    // [GameCSS] cdcommon.css:303,369,371 方键 40px、宽键 30px；按源比例分别度量，避免修饰键被放大。
    // [GameCSS] cdcommon.css:303,369,371 square keys are 40px, wide keys 30px; measure each source ratio to avoid oversized modifiers.
    constexpr float kPlusH = 22.0f;
    const SpriteInfo plusInfo = GetSpriteInfo(SpriteId::Pad_Plus);
    const float plusW = kPlusH * (plusInfo.rect.right - plusInfo.rect.left) / std::max(1.0f, plusInfo.rect.bottom - plusInfo.rect.top);
    float totalW = 0.0f;
    for (std::size_t i = 0; i < icons.size(); ++i) {
        const auto& ic = icons[i];
        float w, h;
        Layout::ComputeKeyguideIconSize(ic.second.right - ic.second.left, ic.second.bottom - ic.second.top, w, h);
        totalW += w;
        if (i + 1 < icons.size()) totalW += 2.0f + plusW + 2.0f;
    }

    float x = area.left + (area.right - area.left - totalW) * 0.5f;
    const float cy = (area.top + area.bottom) * 0.5f;
    for (std::size_t i = 0; i < icons.size(); ++i) {
        const auto& ic = icons[i];
        float w, h;
        Layout::ComputeKeyguideIconSize(ic.second.right - ic.second.left, ic.second.bottom - ic.second.top, w, h);
        DrawKeyIconFitted(ctx.dc, ic.first, ic.second, x, cy, h, 1.0f, &w);
        x += w;
        if (i + 1 < icons.size()) {
            x += 2.0f;
            float pw = 0.0f;
            DrawKeyIconFitted(ctx.dc, plusInfo.atlas, plusInfo.rect, x, cy, kPlusH, 0.95f, &pw);
            x += pw + 2.0f;
        }
    }
}

// 绘制设置行背景：水墨底纹、斜纹材质带、悬停动画、聚焦金框与不可操作输入控件的禁用遮罩。
// Draw the setting-row background: ink, diagonal material, hover animation, focus frame and disabled overlays for unavailable inputs.
void RenderRowBackground(const RenderContext& ctx, const DisplayRow& row, bool focused, bool hovered) {
    // 完全自绘项不绘制默认背景与边框，由 Mod 自身逻辑完全接管
    // Custom row items do not draw default background or border; completely taken over by mod logic
    if (row.kind == RowKind::CustomRow) {
        return;
    }

    auto& assets = OverlayAssets::Instance();

    // [GameHTML] settingsview.html:55,59,66,68-69,277-281,318-322：按钮与设置行使用同一真实墨纹和被墨纹遮罩的 60px 斜纹。
    // [GameHTML] settingsview.html:55,59,66,68-69,277-281,318-322: buttons and settings rows share real ink and ink-masked 60px diagonal tiles.
    // [GameEXE] detail-opacity-compose-body.txt:209-240：父 opacity=.6 与子 opacity=1 先相乘，再编码；不添加矩形提亮层。
    // [GameEXE] detail-opacity-compose-body.txt:209-240: multiply parent opacity=.6 and child opacity=1 before encoding; do not add a rectangular lift.
    const float rowOpacity=shader::NativeTextureOpacity(.6f);
    assets.DrawNativeGlow(ctx.dc,OverlayAssets::NativeGlow::RowBase,row.bounds,rowOpacity);
    assets.DrawNativeGlow(ctx.dc,OverlayAssets::NativeGlow::RowDiagonal,row.bounds,rowOpacity);

    // 3. 悬停态斜纹叠加（itemlist.css @keyframes hover-list-item-bg 0.15s:
    // 3. Hover-state diagonal overlay (itemlist.css @keyframes hover-list-item-bg 0.15s:
    //    0%{opacity:0;scale-y:0.95;bg-pos:0 10px} -> 50%{scale-y:0.985} -> 75%{scale-y:0.995} -> 100%{opacity:1;scale-y:1;bg-pos:0 0}）
    //    0%{opacity:0;scale-y:0.95;bg-pos:0 10px} -> 50%{scale-y:0.985} -> 75%{scale-y:0.995} -> 100%{opacity:1;scale-y:1;bg-pos:0 0})
    if (hovered) {
        const float t = ctx.hoverAlpha;
        float scaleY = 1.0f;
        if (t <= 0.50f) {
            scaleY = 0.95f + (0.985f - 0.95f) * (t / 0.50f);
        } else if (t <= 0.75f) {
            scaleY = 0.985f + (0.995f - 0.985f) * ((t - 0.50f) / 0.25f);
        } else {
            scaleY = 0.995f + (1.00f - 0.995f) * ((t - 0.75f) / 0.25f);
        }
        const float bgOffsetY = 10.0f * (1.0f - t);
        const float hAlpha = (focused ? 0.05f : 0.10f) * t;
        const float cy = (row.bounds.top + row.bounds.bottom) * 0.5f;
        const float halfH = (row.bounds.bottom - row.bounds.top) * 0.5f * scaleY;
        const D2D1_RECT_F hRect = D2D1::RectF(row.bounds.left, cy - halfH, row.bounds.right, cy + halfH);

        // [GameCSS] itemlist.css:57 .list-item-hover-bg.slot-bg-setting-list-hover { mask-image: textureid(cd_slot_bg_text_list_mask); }
        // [GameCSS] itemlist.css:57 .list-item-hover-bg.slot-bg-setting-list-hover { mask-image: textureid(cd_slot_bg_text_list_mask); }
        // 使用 cd_slot_bg_text_list_mask 水墨边缘遮罩 + 30px x 30px #f1e9da 斜纹（正片叠底 multiply 着色）
        // Use cd_slot_bg_text_list_mask ink edge mask + 30px x 30px #f1e9da diagonal pattern (multiply-blended tint)
        const SpriteInfo maskInfo = GetSpriteInfo(SpriteId::CommonBg_SlotListMask);
        ID2D1Bitmap* maskAtlas = assets.GetAtlas(maskInfo.atlas);
        ID2D1BitmapBrush* hoverBrush = assets.GetTileBrush(SpriteId::Pattern_Diagonal01Alpha);
        if (maskAtlas && hoverBrush) {
            const float prevOp = hoverBrush->GetOpacity();
            D2D1_MATRIX_3X2_F prevTransform{};
            hoverBrush->GetTransform(&prevTransform);
            hoverBrush->SetOpacity(hAlpha);
            // [GameCSS] templatecommon.css:1538 + gamecommon.css:913-918：30px 平铺缩放必须保留，动画仅叠加背景 Y 偏移。
            // [GameCSS] templatecommon.css:1538 + gamecommon.css:913-918: preserve the 30px tile scale; the animation adds only the background Y offset.
            hoverBrush->SetTransform(prevTransform * D2D1::Matrix3x2F::Translation(0.0f, bgOffsetY));
            const D2D1_ANTIALIAS_MODE prevAA = ctx.dc->GetAntialiasMode();
            ctx.dc->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);
            ctx.dc->FillOpacityMask(maskAtlas, hoverBrush, D2D1_OPACITY_MASK_CONTENT_GRAPHICS, &hRect, &maskInfo.rect);
            ctx.dc->SetAntialiasMode(prevAA);
            hoverBrush->SetOpacity(prevOp);
            hoverBrush->SetTransform(prevTransform);
        } else {
            const D2D1_RECT_F tiledRect = D2D1::RectF(hRect.left, hRect.top + bgOffsetY, hRect.right, hRect.bottom + bgOffsetY);
            ctx.dc->PushAxisAlignedClip(hRect, D2D1_ANTIALIAS_MODE_ALIASED);
            assets.DrawTiled(ctx.dc, SpriteId::Pattern_Diagonal01Alpha, tiledRect, hAlpha);
            ctx.dc->PopAxisAlignedClip();
        }
    }

    // [GameHTML] itemlist.thtml:4-8；[GameCSS] templatecommon.css:1514,1535：聚焦墨纹与四向边框是独立节点，内部不叠加噪声矩形。
    // [GameHTML] itemlist.thtml:4-8; [GameCSS] templatecommon.css:1514,1535: focus ink and the four-way border are separate nodes, without an extra noise rectangle inside.
    if (focused) {
        const float borderIn = std::max(0.45f, ctx.focusLineAlpha);
        // [GameCSS] templatecommon.css:1535 opacity:.1、#eed6a6 与墨纹渐变；进入进度暂沿用现有调度，完整 sequencer 另行核对。
        // [GameCSS] templatecommon.css:1535 opacity:.1, #eed6a6 and ink gradient; retain the current entry scheduler pending full sequencer verification.
        assets.DrawNativeGlow(ctx.dc,OverlayAssets::NativeGlow::RowFocus,row.bounds,
                              shader::NativeTextureOpacity(.1f)*borderIn);

        // [GameCSS] templatecommon.css:1514,1685；gamecommon.css:949-960：保留 4px/圆角 3px，先算原生边界覆盖率再扣四向噪声。
        // [GameCSS] templatecommon.css:1514,1685; gamecommon.css:949-960: retain 4px/radius 3px, compute native boundary coverage, then subtract four-way noise.
        shader::FourWayMaskParams borderParams{};
        borderParams.originalMaskRatio = 1.0f;
        borderParams.fourWayMaskRatio = 0.5f;
        borderParams.intensity = 1.0f;
        borderParams.uvTilingX = 3.0f;
        borderParams.uvTilingY = 3.0f;
        shader::DrawFocusedBorder4Way(ctx.dc, ctx.theme, assets, row.bounds, borderIn, borderParams);
    }

    // [GameCSS] selection.css:47 .slider-disabled-action-layer-grid (opacity: 0.3, #464646, diagonal_01) 轻柔禁用斜纹（不用厚黑遮罩压死控件）
    // [GameCSS] selection.css:47 .slider-disabled-action-layer-grid (subtle diagonal overlay instead of heavy black slab over read-only rows)
    if (UsesDisabledAppearance(row)) {
        assets.DrawTiled(ctx.dc, SpriteId::Pattern_Diagonal01Alpha, row.bounds, 0.08f);
    }
}

// 统一输入框渲染框架：全局复用（单行设置框 / 多行弹窗 / 搜索弹窗 / 文件名框），一致提供选区高亮、IME 组合下划线、闪烁光标与候选窗锚点
// Unified text-field renderer: shared globally (inline edit / multiline modal / search modal / filename box) with consistent selection highlight, IME underline, blinking caret and candidate anchor
void DrawUnifiedTextField(const RenderContext& ctx,
                          const D2D1_RECT_F& textRect,
                          const std::string& buffer,
                          std::size_t caretByteRaw,
                          std::size_t selAnchorRaw,
                          bool multiline,
                          float* inOutScrollY,
                          const std::wstring& placeholder = L"",
                          float* outContentH = nullptr,
                          float* outMaxScroll = nullptr) {
    IDWriteTextFormat* editFmt = ctx.editFormat ? ctx.editFormat : (multiline ? ctx.theme->FormatEditMultiline() : ctx.theme->FormatValueLeft());
    if (!editFmt) return;
    auto colorBrush = [&](CrimsonColorRGBA c) { return ctx.theme->BrushByColor(D2D1::ColorF(c.r / 255.0f, c.g / 255.0f, c.b / 255.0f, c.a / 255.0f)); };

    ctx.dc->PushAxisAlignedClip(textRect, D2D1_ANTIALIAS_MODE_ALIASED);

    const std::size_t caretByte = std::min(caretByteRaw, buffer.size());
    const std::size_t selAnchor = std::min(selAnchorRaw, buffer.size());
    const std::wstring wComp = Utf8ToWide(ctx.model->imeComposition);
    const auto visualStart = wComp.empty() ? caretByte : std::min(caretByte, selAnchor);
    const auto visualEnd = wComp.empty() ? caretByte : std::max(caretByte, selAnchor);
    const std::wstring wBefore = Utf8ToWide(buffer.substr(0, visualStart));
    const std::wstring wAfter = Utf8ToWide(buffer.substr(visualEnd));
    const std::wstring wAll = wBefore + wComp + wAfter;

    const float layoutW = std::max(10.0f, textRect.right - textRect.left);
    const float layoutH = multiline ? 20000.0f : std::max(16.0f, textRect.bottom - textRect.top);

    IDWriteTextLayout* layout = ctx.theme->AcquireTextLayout(wAll, editFmt, layoutW, layoutH);
    auto& scroll = ctx.model->EditScroll();
    const bool followCaret = scroll.lastCaret != caretByte || scroll.lastAnchor != selAnchor ||
                             scroll.lastText != buffer || scroll.lastComposition != ctx.model->imeComposition;
    if (followCaret) scroll.caretChangedTick = ctx.frameTick;
    scroll.lastCaret = caretByte;
    scroll.lastAnchor = selAnchor;
    scroll.lastText = buffer;
    scroll.lastComposition = ctx.model->imeComposition;
    scroll.viewport = textRect;
    scroll.vertical = multiline;

    float caretX = textRect.left;
    float caretTop = textRect.top + (multiline ? 2.0f : std::max(2.0f, ((textRect.bottom - textRect.top) - 22.0f) * 0.5f));
    float caretH = 22.0f;
    float scrollY = 0.0f;

    if (layout) {
        const auto compStartU = static_cast<UINT32>(wBefore.size());
        const auto compLenU = static_cast<UINT32>(wComp.size());
        const UINT32 visualCaretU = compStartU +
            ((ctx.model->imeActive && ctx.model->imeCursorPos >= 0)
                 ? std::min<UINT32>(static_cast<UINT32>(ctx.model->imeCursorPos), compLenU)
                 : compLenU);
        float px = 0.0f, py = 0.0f;
        DWRITE_HIT_TEST_METRICS cm{};
        if (SUCCEEDED(layout->HitTestTextPosition(visualCaretU, FALSE, &px, &py, &cm))) {
            caretX = textRect.left + px;
            caretTop = textRect.top + py;
            if (cm.height > 4.0f) caretH = cm.height;
        }

        // [GameCSS] cdcommon.css:72-78 .builtin-scroll-container：滚轮保留用户视区，仅编辑或光标变化触发跟随。
        // [GameCSS] cdcommon.css:72-78 .builtin-scroll-container: preserve the user's viewport; follow only edits or caret changes.
        DWRITE_TEXT_METRICS tm{};
        if (SUCCEEDED(layout->GetMetrics(&tm))) {
            const float boxH = textRect.bottom - textRect.top;
            scroll.maxX = multiline ? 0.0f : std::max(0.0f, tm.widthIncludingTrailingWhitespace - layoutW + 2.0f);
            scroll.maxY = multiline ? std::max(0.0f, tm.height - boxH) : 0.0f;
            if (outContentH) *outContentH = tm.height;
            if (outMaxScroll) *outMaxScroll = scroll.maxY;
            if (followCaret) {
                const float cx = caretX - textRect.left, cy = caretTop - textRect.top;
                if (cx < scroll.x) scroll.x = cx;
                else if (cx > scroll.x + layoutW - 2.0f) scroll.x = cx - layoutW + 2.0f;
                if (cy < scroll.y) scroll.y = cy;
                else if (cy + caretH > scroll.y + boxH) scroll.y = cy + caretH - boxH;
            }
            scroll.Clamp();
            scroll.UpdateBar();
            scrollY = scroll.y;
            caretX -= scroll.x;
        }

        if (selAnchor != caretByte && wComp.empty() && ctx.theme->EditSelection()) {
            const std::size_t s0 = std::min(selAnchor, caretByte);
            const std::size_t s1 = std::max(selAnchor, caretByte);
            const auto u0 = static_cast<UINT32>(Utf8ToWide(buffer.substr(0, s0)).size());
            const auto u1 = static_cast<UINT32>(Utf8ToWide(buffer.substr(0, s1)).size());
            UINT32 hitCount = 0;
            layout->HitTestTextRange(u0, u1 - u0, textRect.left - scroll.x, textRect.top - scrollY, nullptr, 0, &hitCount);
            if (hitCount > 0) {
                std::vector<DWRITE_HIT_TEST_METRICS> hits(hitCount);
                if (SUCCEEDED(layout->HitTestTextRange(u0, u1 - u0, textRect.left - scroll.x, textRect.top - scrollY, hits.data(), hitCount, &hitCount))) {
                    for (UINT32 k = 0; k < hitCount; ++k) {
                        ctx.dc->FillRectangle(D2D1::RectF(hits[k].left, hits[k].top, hits[k].left + hits[k].width, hits[k].top + hits[k].height),
                                              ctx.editStyle ? colorBrush(ctx.editStyle->selection_color) : ctx.theme->EditSelection());
                    }
                }
            }
        }

        if (wAll.empty() && !placeholder.empty()) {
            ctx.theme->DrawTextShadowed(ctx.dc, placeholder, editFmt, textRect, ctx.theme->TextDim());
        } else {
            // [GameHTML] modalmessage.thtml:1745 输入框引用 font-text-minor-white；[GameCSS] cdcommon_font.css:26 阴影为 2px 2px 1px #181818。
            // [GameHTML] modalmessage.thtml:1745 inputs use font-text-minor-white; [GameCSS] cdcommon_font.css:26 specifies a 2px 2px 1px #181818 shadow.
            ctx.theme->DrawTextShadowOnly(ctx.dc, wAll, editFmt,
                D2D1::RectF(textRect.left - scroll.x, textRect.top - scrollY, textRect.left - scroll.x + layoutW, textRect.top - scrollY + layoutH), layout);
            ctx.dc->DrawTextLayout(D2D1::Point2F(textRect.left - scroll.x, textRect.top - scrollY), layout,
                                   ctx.editStyle ? colorBrush(ctx.editStyle->text_color) : ctx.theme->PureWhite());
        }

        if (ctx.model->imeActive && compLenU > 0 && ctx.theme->Gold()) {
            UINT32 hitCount = 0;
            layout->HitTestTextRange(compStartU, compLenU, textRect.left - scroll.x, textRect.top - scrollY, nullptr, 0, &hitCount);
            if (hitCount > 0) {
                std::vector<DWRITE_HIT_TEST_METRICS> hits(hitCount);
                if (SUCCEEDED(layout->HitTestTextRange(compStartU, compLenU, textRect.left - scroll.x, textRect.top - scrollY, hits.data(), hitCount, &hitCount))) {
                    for (UINT32 k = 0; k < hitCount; ++k) {
                        const float uy = std::floor(hits[k].top + hits[k].height) - 0.5f;
                        ctx.dc->DrawLine(D2D1::Point2F(hits[k].left, uy), D2D1::Point2F(hits[k].left + hits[k].width, uy), ctx.theme->Gold(), 1.2f);
                    }
                }
            }
        }
        layout->Release();
    }

    const float visualCaretTop = caretTop - scrollY;
    const bool blockedByTopModal = !ctx.model->isEditingText || ctx.model->savePrompt.active || ctx.model->confirmModal.active;
    if (!blockedByTopModal && !ctx.frozen) {
        ctx.model->imeCaretDesignX = caretX;
        ctx.model->imeCaretDesignY = visualCaretTop;
        ctx.model->imeCaretDesignH = caretH;
        OverlayInput::Instance().SetImeCaretClientPos(
            ctx.viewport.VirtualToClientX(caretX),
            ctx.viewport.VirtualToClientY(visualCaretTop),
            ctx.viewport.VirtualToClientY(visualCaretTop + caretH) - ctx.viewport.VirtualToClientY(visualCaretTop));
    }

    // 输入法组合期间保持插入符常亮，避免输入过程中闪烁
    // Keep caret steady while IME composition is active to avoid flicker during typing
    const UINT blinkTime = GetCaretBlinkTime();
    const bool caretVisible = ctx.model->imeActive || blinkTime == INFINITE || blinkTime == 0 ||
                              ((ctx.frameTick - scroll.caretChangedTick) / blinkTime) % 2 == 0;
    if (!blockedByTopModal && caretVisible && ctx.theme->Orange()) {
        const float cx = std::floor(std::clamp(caretX, textRect.left, textRect.right - 2.0f)) + 0.5f;
        ctx.dc->DrawLine(D2D1::Point2F(cx, visualCaretTop), D2D1::Point2F(cx, visualCaretTop + caretH), ctx.editStyle ? colorBrush(ctx.editStyle->caret_color) : ctx.theme->Orange(), 1.5f);
    }

    ctx.dc->PopAxisAlignedClip();
    // [GameCSS] cdcommon.css:73-78：统一横纵滚动条的 1px 轨道与 5px 滑块，保留 multiply 纹理着色。
    // [GameCSS] cdcommon.css:73-78: shared 1px tracks and 5px thumbs with multiply-tinted textures.
    if (scroll.maxX > 0 || scroll.maxY > 0) {
        auto track = scroll.track;
        if (multiline) { track.left = scroll.thumb.left + 2; track.right = track.left + 1; }
        else { track.top = scroll.thumb.top + 2; track.bottom = track.top + 1; }
        auto& assets = OverlayAssets::Instance();
        ctx.dc->FillRectangle(track, ctx.theme->ScrollTrack());
        if (auto* brush = assets.GetScrollThumbBrush()) ctx.dc->FillRectangle(scroll.thumb, brush);
    }
}

// 绘制游戏原生水墨斜纹输入槽底板（无生硬四边线框，采用暗炭底+斜纹+颗粒+顶底渐隐细线）
// Draw game-native ink & diagonal input well (no harsh rectangular wireframe box: dark charcoal + diagonal + noise + top/bottom fade hairlines)
void DrawNativeInputWell(const RenderContext& ctx, const D2D1_RECT_F& rect, bool active) {
    auto& assets = OverlayAssets::Instance();
    if (auto* bg = ctx.theme->BrushByColor(D2D1::ColorF(0x16 / 255.0f, 0x15 / 255.0f, 0x13 / 255.0f, active ? 0.86f : 0.72f))) {
        ctx.dc->FillRoundedRectangle(D2D1::RoundedRect(rect, 3.0f, 3.0f), bg);
    }
    assets.DrawTiled(ctx.dc, SpriteId::Tile_Band_Diag, rect, active ? 0.44f : 0.30f);
    assets.DrawTiled(ctx.dc, SpriteId::Pattern_Noise01, rect, 0.045f);
    const float w = rect.right - rect.left;
    ctx.theme->DrawHorizontalFadeLine(ctx.dc, rect.left + 4.0f, rect.top, w - 8.0f, 1.0f,
                                      D2D1::ColorF(246.0f / 255.0f, 240.0f / 255.0f, 240.0f / 255.0f, active ? 0.18f : 0.10f));
    ctx.theme->DrawHorizontalFadeLine(ctx.dc, rect.left + 4.0f, rect.bottom - 1.5f, w - 8.0f, 1.5f,
                                      active ? D2D1::ColorF(249.0f / 255.0f, 213.0f / 255.0f, 152.0f / 255.0f, 0.86f)
                                             : D2D1::ColorF(246.0f / 255.0f, 240.0f / 255.0f, 240.0f / 255.0f, 0.22f));
}

// 渲染文本/数值编辑框：非编辑态显示值文本；编辑态绘制选区高亮、IME 组合串下划线、精确光标与闪烁插入符
// Renders a text/number edit box: shows the value text when not editing; while editing draws selection highlight, IME composition underline, exact caret and blinking insert cursor
void RenderEditBox(const RenderContext& ctx, std::size_t index, const DisplayRow& row, bool focused) {
    // 多行文本在列表中始终显示为单行 "..." 预览，点击/激活后在专属多行弹窗中编辑
    // Multiline text always renders as a single-line "..." preview in the list; activating opens the multiline editor modal
    const bool editing = ctx.model->isEditingText && !ctx.model->multilineModal.active &&
                         !ctx.model->search.editing && (ctx.model->editingRowIndex == index);
    const bool multilinePreview = row.is_multiline_text;

    // [GameCSS] templatecommon.css:2994 .builtin_editbox.modal-message-input-text：透明背景与零边框，按用户要求复用设置行底板。
    // [GameCSS] templatecommon.css:2994 .builtin_editbox.modal-message-input-text: transparent background and zero borders, reusing the setting row surface as requested.
    const float ebLeft = std::floor(row.controlBounds.left + 20.0f);
    const float ebRight = std::floor(row.controlBounds.right - 24.0f);
    const float ebTop = std::floor(row.bounds.top + 4.0f);
    const float ebBottom = std::floor(row.bounds.bottom - 4.0f);
    const D2D1_RECT_F tr = D2D1::RectF(ebLeft, ebTop, ebRight, ebBottom);
    IDWriteTextFormat* fmt = ctx.theme->FormatValue();
    if (!fmt) return;

    ctx.dc->PushAxisAlignedClip(D2D1::RectF(ebLeft - 2.0f, ebTop, ebRight + 2.0f, ebBottom),
                                D2D1_ANTIALIAS_MODE_ALIASED);

    if (!editing || multilinePreview) {
        std::string valUtf8 = FormatItemValueText(row.item);
        if (multilinePreview && !valUtf8.empty()) {
            // 将多行文本压平为单行预览，并在末尾追加 "..." 提示可弹窗编辑
            // Flatten multiline text into a single-line preview with trailing "..." hinting modal editing
            std::string flat;
            flat.reserve(std::min<std::size_t>(valUtf8.size(), 96u) + 4u);
            bool truncated = false;
            std::size_t chars = 0;
            for (std::size_t i = 0; i < valUtf8.size(); ++i) {
                char c = valUtf8[i];
                if (c == '\r') continue;
                if (c == '\n') {
                    flat.push_back(' ');
                    truncated = true;
                    continue;
                }
                if ((static_cast<unsigned char>(c) & 0xC0u) != 0x80u) {
                    if (chars >= 28u) {
                        truncated = true;
                        break;
                    }
                    ++chars;
                }
                flat.push_back(c);
            }
            if (truncated) {
                while (!flat.empty() && flat.back() == ' ') flat.pop_back();
                flat += "...";
            } else {
                flat += " ...";
            }
            valUtf8 = std::move(flat);
        }
        const std::wstring ws = valUtf8.empty()
                                    ? (multilinePreview
                                           ? (Utf8ToWide(I18nManager::Instance().GetText("cmm_val_empty", "(Empty)")) + L" ...")
                                           : Utf8ToWide(I18nManager::Instance().GetText("cmm_val_empty", "(Empty)")))
                                    : Utf8ToWide(valUtf8);
        ID2D1Brush* fg = row.item.read_only
                             ? static_cast<ID2D1Brush*>(ctx.theme->Disabled())
                             : (valUtf8.empty()
                                    ? static_cast<ID2D1Brush*>(ctx.theme->TextDim())
                                    : (focused ? static_cast<ID2D1Brush*>(ctx.theme->Gold())
                                               : static_cast<ID2D1Brush*>(ctx.theme->White())));
        ctx.theme->DrawTextShadowed(ctx.dc, ws, fmt, tr, fg);
        ctx.dc->PopAxisAlignedClip();
        return;
    }

    // [GameCSS] templatecommon.css:2994、cdcommon.css:95：编辑态仅叠加文字、选区和光标，避免重复输入槽。
    // [GameCSS] templatecommon.css:2994, cdcommon.css:95: editing adds only text, selection and caret, avoiding a duplicate input well.
    ctx.dc->PopAxisAlignedClip();
    DrawUnifiedTextField(ctx, tr, ctx.model->Editor().text, ctx.model->Editor().caret,
                         ctx.model->Editor().anchor, false, nullptr);
}

// 渲染单个设置行：分节标题 / 长文本说明块 / 普通控件行（开关、数值、滑条、下拉、按钮、键位、颜色等）
// Renders a single setting row: section header / long-text block / regular control row (toggle, number, slider, dropdown, button, keybind, color, ...)
void RenderSettingRow(const RenderContext& ctx, std::size_t index, const DisplayRow& row) {
    auto& assets = OverlayAssets::Instance();

    // 分组标题行（对齐 settingsview.css:84-88 .setting-subcategory-item-wrap：左上角细雅 L 形装饰线 + 标题；可折叠分组支持聚焦与折叠箭头）
    // Section header row (aligned with settingsview.css:84-88 .setting-subcategory-item-wrap: subtle top-left L-shaped deco lines + title; collapsible sections support focus & chevron)
    if (row.kind == RowKind::Section) {
        const bool secFocused = row.collapsible && (index == ctx.model->selectedRowIndex);
        const bool secHovered = row.collapsible && PointInRect(ctx.mouseX, ctx.mouseY, row.bounds);
        if (row.collapsible) {
            RenderRowBackground(ctx, row, secFocused, secHovered);
        } else {
            // [GameCSS] settingsview.css:85-87 #SubCategoryDecoHorLine0 (50x1) & #SubCategoryDecoVerLine0 (1x24)
            // [GameCSS] settingsview.css:85-87 #SubCategoryDecoHorLine0 (50x1) & #SubCategoryDecoVerLine0 (1x24)
            const D2D1_COLOR_F decoCol = D2D1::ColorF(246.0f / 255.0f, 240.0f / 255.0f, 240.0f / 255.0f, 0.24f);
            ctx.theme->DrawHorizontalFadeLine(ctx.dc, row.bounds.left + 4.0f, row.bounds.top + 10.0f, 54.0f, 1.0f, decoCol);
            ctx.theme->DrawVerticalFadeLine(ctx.dc, row.bounds.left + 8.0f, row.bounds.top + 6.0f, 1.0f, 26.0f, decoCol);
        }
        const std::wstring title = Utf8ToWide(row.title_utf8);
        const float leftPad = row.collapsible ? 46.0f : 25.0f;
        const D2D1_RECT_F tr = D2D1::RectF(row.bounds.left + leftPad, row.bounds.top, row.bounds.right - 20.0f, row.bounds.bottom);
        if (row.collapsible) {
            // 原创折叠符号；[GameCSS] keyguide.css:96 的 27px 框仅作为尺度参考，替换字体三角形。
            // Original fold symbols; [GameCSS] keyguide.css:96 supplies only the 27px sizing reference, replacing font triangles.
            const D2D1_RECT_F cr = D2D1::RectF(row.bounds.left + 16.0f, row.bounds.top, row.bounds.left + 44.0f, row.bounds.bottom);
            // 用户指定折叠符号为 16×16；保留整行命中区域。
            // The user requests a 16x16 fold symbol; retain the full-row hit area.
            DrawFunctionIcon(ctx, row.expanded ? SpriteId::Function_Expand : SpriteId::Function_Forward, cr, secFocused || secHovered, false, 16.0f);
        }
        ctx.theme->DrawTextShadowed(ctx.dc, title, ctx.theme->FormatItem(), tr,
                                    (row.collapsible && secFocused) ? static_cast<ID2D1Brush*>(ctx.theme->Gold())
                                                                    : static_cast<ID2D1Brush*>(ctx.theme->Beige()));
        return;
    }

    // [GameCSS] settingsview.css:33,60,64 .setting-container 与设置行：表格适配为全宽内容，直接使用行高与文字边距，不嵌套卡片。
    // [GameCSS] settingsview.css:33,60,64 .setting-container and setting rows: adapt the table to full-width content with native row height and text margins, without a nested card.
    if (row.kind == RowKind::Table) {
        const bool tblFocused = (index == ctx.model->selectedRowIndex);
        const D2D1_RECT_F& tb = row.bounds;
        // [GameCSS] cdcommon_font.css:26,29：保留正文和列标题颜色；按用户要求不绘制独立表格标题。
        // [GameCSS] cdcommon_font.css:26,29: retain body and column-header colors; omit the separate table title as requested.
        if (row.table_offsets.empty()) return;
        const std::uint32_t cols = std::max<std::uint32_t>(1u, row.item.table_column_count);
        const float colW = (tb.right - tb.left) / static_cast<float>(cols);
        const bool headers = !row.item.table_headers.empty();
        // [GameCSS] settingsview.css:33 overflow-y:scroll：二分定位可见行，使用与度量相同的换行格式及累计高度。
        // [GameCSS] settingsview.css:33 overflow-y:scroll: find visible rows by binary search, using the same wrapping format and measured offsets.
        const auto at = std::upper_bound(row.table_offsets.begin(), row.table_offsets.end(), ctx.viewport.ListTop() - tb.top);
        const std::size_t first = at == row.table_offsets.begin() ? 0 : static_cast<std::size_t>(at - row.table_offsets.begin() - 1);
        for (std::size_t line = first; line < row.table_heights.size(); ++line) {
            const float top = tb.top + row.table_offsets[line];
            if (top >= ctx.viewport.ListBottom()) break;
            if (!row.table_measured[line]) continue;
            const bool header = headers && !line;
            for (std::uint32_t c = 0; c < cols; ++c) {
                const auto cell = (headers && line ? line - 1 : line) * cols + c;
                const std::string* text = header ? (c < row.item.table_headers.size() ? &row.item.table_headers[c] : nullptr)
                    : (cell < row.item.table_cells.size() ? &row.item.table_cells[cell] : nullptr);
                if (!text) continue;
                const auto rect = D2D1::RectF(tb.left + c * colW + Layout::kTableCellLeft, top,
                    tb.left + (c + 1) * colW - Layout::kTableCellRight, tb.top + row.table_offsets[line + 1]);
                auto* brush = header ? (tblFocused ? ctx.theme->Gold() : ctx.theme->Beige()) : ctx.theme->White();
                // [GameCSS] cdcommon_font.css:26,29 保留默认正文和表头；显式单元格颜色由模组提供，复用画刷且保留阴影。
                // [GameCSS] cdcommon_font.css:26,29 retain default body and headers; mod-supplied cell colors reuse a brush and preserve the shadow.
                auto* custom = ctx.theme->Swatch();
                const bool colored = !header && cell < row.item.table_text_colors.size() &&
                    row.item.table_text_colors[cell].a && custom;
                D2D1_COLOR_F previous{};
                if (colored) {
                    previous = custom->GetColor();
                    const auto color = row.item.table_text_colors[cell];
                    custom->SetColor(D2D1::ColorF(color.r / 255.0f, color.g / 255.0f, color.b / 255.0f, color.a / 255.0f));
                    brush = custom;
                }
                ctx.theme->DrawTextShadowed(ctx.dc, Utf8ToWide(*text), ctx.theme->FormatTable(), rect, brush);
                if (colored) custom->SetColor(previous);
            }
        }
        return;
    }

    // 只读长文本说明块（无背景、无边框，采用与详情正文一致的字号与排版规范）不要修改，也不能改成游戏风格
    // Read-only long-text description block (no background, no border, using typography matching description body)
    if (row.kind == RowKind::LongText) {
        std::wstring combined = Utf8ToWide(row.title_utf8);
        const std::wstring body = Utf8ToWide(row.desc_utf8);
        if (!body.empty()) {
            if (!combined.empty()) combined += L"\n\n";
            combined += body;
        }
        const D2D1_RECT_F tr = D2D1::RectF(row.bounds.left + 24.0f, row.bounds.top + 14.0f, row.bounds.right - 24.0f, row.bounds.bottom - 14.0f);
        ctx.theme->DrawTextShadowed(ctx.dc, combined, ctx.theme->FormatDescBody(), tr, ctx.theme->White());
        return;
    }

    // 自绘配置行：由 Mod 完全自绘行内内容，高度可动态改变；不绘制任何宿主背景或边框
    // Custom row: content is fully custom-rendered by the mod, with dynamically adjustable height; does not draw any host background or border
    if (row.kind == RowKind::CustomRow) {
        const std::string curTabKey = (ctx.model->activeTabIndex < ctx.model->tabs.size())
            ? ctx.model->tabs[ctx.model->activeTabIndex].tab_key : "";
        CrimsonCustomRenderContext crCtx{};
        crCtx.d2d1_render_target = ctx.dc;
        crCtx.dwrite_factory = ctx.theme->GetDWriteFactory();
        crCtx.left = row.bounds.left;
        crCtx.top = row.bounds.top;
        crCtx.right = row.bounds.right;
        crCtx.bottom = row.bounds.bottom;
        crCtx.mouse_x = ctx.mouseX;
        crCtx.mouse_y = ctx.mouseY;
        crCtx.focused = row.IsFocusable() && (index == ctx.model->selectedRowIndex) ? 1 : 0;
        crCtx.hovered = row.IsFocusable() && PointInRect(ctx.mouseX, ctx.mouseY, row.bounds) ? 1 : 0;
        crCtx.input_device = (ctx.device == InputDevice::Gamepad ? 1 : 0);
        crCtx.lang_code = ctx.langCode.c_str();

        ModRegistry::Instance().RenderCustomRow(row.mod_id, curTabKey, row.item.key, crCtx);
        return;
    }

    const bool focused = (index == ctx.model->selectedRowIndex);
    const bool hovered = PointInRect(ctx.mouseX, ctx.mouseY, row.bounds);
    RenderRowBackground(ctx, row, focused, hovered);



    if (row.is_modified && ctx.theme->Gold()) {
        const float cy = (row.bounds.top + row.bounds.bottom) * 0.5f;
        ctx.dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(row.bounds.left + 12.0f, cy), 3.0f, 3.0f), ctx.theme->Gold());
    }

    // [GameHTML] selection.thtml:22,49,70,97,101 (#ButtonItemName / #SliderItemName / #EnumSliderBar -> font-text-minor-white) 条目名称字体
    // [GameHTML] selection.thtml:22,49,70,97,101 (#ButtonItemName / #SliderItemName / #EnumSliderBar -> font-text-minor-white) — item name uses minor white font
    // [GameCSS] settingsview.css:36-45：聚焦态仅外框(#f9d598)、暖金底纹(#eed6a6)与左右箭头(#f9d598)变金，标题与选项值保持 #f6f0f0 白色
    // [GameCSS] settingsview.css:36-45: when focused only the outer frame (#f9d598), warm-gold wash (#eed6a6) and left/right arrows (#f9d598) turn gold; title and value stay #f6f0f0 white
    const std::wstring title = Utf8ToWide(row.title_utf8);
    // [GameCSS] settingsview.css:60,64：独立操作行铺满可用宽度，保留原生行背景与文字边距。
    // [GameCSS] settingsview.css:60,64: standalone action rows use the available width with native row backgrounds and text insets.
    const bool actionRow = row.kind == RowKind::Button && (row.item.presentation & CRIMSON_PRESENTATION_ACTION_ROW);
    const bool below = (row.item.presentation & CRIMSON_PRESENTATION_DESCRIPTION_BELOW) != 0;
    const float titleRight = actionRow ? row.bounds.right - 15.0f : row.controlBounds.left - 16.0f;
    const bool hasIcon = row.HasLeadingIcon();
    if (hasIcon) DrawLeadingIcon(ctx, row.bounds, row.item.control_type == CRIMSON_CONTROL_FONT ? SpriteId::Function_Font : SpriteId::None,
        AcquireRowIconBitmap(ctx, row), row.item.icon.get());
    const D2D1_RECT_F titleRect = D2D1::RectF(row.bounds.left + row.TitleTextInset(), row.bounds.top + (below ? 10.0f : 0.0f),
        titleRight, below ? row.bounds.top + 10.0f + row.presentation_title_height : row.bounds.bottom);
    // [GameCSS] cdcommon_font.css:26 .font-text-minor-white：进度条与状态标题使用正常白色，只读属性仍由输入逻辑处理。
    // [GameCSS] cdcommon_font.css:26 .font-text-minor-white: progress and status titles retain normal white; input handling still enforces read-only state.
    ID2D1Brush* tfg = UsesDisabledAppearance(row)
                          ? static_cast<ID2D1Brush*>(ctx.theme->Disabled())
                          : static_cast<ID2D1Brush*>(ctx.theme->White());
    ctx.theme->DrawTextShadowed(ctx.dc, title, (row.item.presentation || hasIcon) ? ctx.theme->FormatTable() : ctx.theme->FormatItem(), titleRect, tfg);
    if (below) ctx.theme->DrawTextShadowed(ctx.dc, Utf8ToWide(row.desc_utf8), ctx.theme->FormatDescBody(),
        {titleRect.left, titleRect.bottom, titleRight, row.bounds.bottom - 10.0f}, ctx.theme->TextDim());
    if (actionRow) return;

    auto pickValueBrush = [&](bool isReadOnly) -> ID2D1Brush* {
        if (isReadOnly) return ctx.theme->Disabled();
        return ctx.theme->White();
    };

    // 右侧控件区（width: 400px）
    // Right-side control area (width: 400px)
    switch (row.kind) {
        case RowKind::ModHeader: {
            const std::wstring sub = Utf8ToWide(row.subtitle_utf8);
            const D2D1_RECT_F vr = D2D1::RectF(row.controlBounds.left + 16.0f, row.bounds.top, row.rightArrowBounds.left - 12.0f, row.bounds.bottom);
            ctx.theme->DrawTextShadowed(ctx.dc, sub, ctx.theme->FormatValue(), vr, focused ? ctx.theme->Gold() : ctx.theme->TextDim());
            DrawArrow(ctx, SpriteId::OptionButton_Right, row.rightArrowBounds, focused,
                      PointInRect(ctx.mouseX, ctx.mouseY, row.rightArrowBounds), false);
            break;
        }

        case RowKind::Toggle: {
            const bool lh = PointInRect(ctx.mouseX, ctx.mouseY, row.leftArrowBounds);
            const bool rh = PointInRect(ctx.mouseX, ctx.mouseY, row.rightArrowBounds);
            DrawArrow(ctx, SpriteId::OptionButton_Left, row.leftArrowBounds, focused, lh, row.item.read_only);
            DrawArrow(ctx, SpriteId::OptionButton_Right, row.rightArrowBounds, focused, rh, row.item.read_only);

            const std::wstring val = Utf8ToWide(FormatItemValueText(row.item));
            const float cy = (row.bounds.top + row.bounds.bottom) * 0.5f;
            // [GameCSS] settingsview.css:47,68,82 align-items:center：开关与枚举值共用整行中心，圆点不改变文字基线。
            // [GameCSS] settingsview.css:47,68,82 align-items:center: toggles and enums share the row center; dots do not shift the text baseline.
            const D2D1_RECT_F vr = D2D1::RectF(row.leftArrowBounds.right + 8.0f, row.bounds.top,
                                               row.rightArrowBounds.left - 8.0f, row.bounds.bottom);
            ctx.theme->DrawTextShadowed(ctx.dc, val, ctx.theme->FormatValue(), vr, pickValueBrush(row.item.read_only));
            const float cx = (row.leftArrowBounds.right + row.rightArrowBounds.left) * 0.5f;
            DrawPaginationDots(ctx, cx, cy + 15.0f, 2u, row.item.current_value.bool_val ? 1 : 0);
            break;
        }

        case RowKind::ReorderItem: {
            // [GameCSS] settingsview.css:39-44 & selection.css:23-28 原生排序项控件：游戏原生左右箭头 + 层级序号 + 原生开关文本与分页圆点
            // [GameCSS] settingsview.css:39-44 & selection.css:23-28 native reorder item: native left/right arrows + rank index + native toggle text and pagination dots
            const float cy = (row.bounds.top + row.bounds.bottom) * 0.5f;
            const int rank = row.order_index + 1;
            const int total = std::max(1, row.order_total);

            // 1. 左侧排序区：游戏原生左/右箭头（24x33）与居中的层级序号（#1）
            // 1. Left ordering group: game-native left/right arrows (24x33) with centered rank index (#1)
            const bool upDisabled = (row.order_index <= 0) || row.item.read_only;
            const bool downDisabled = (row.order_index >= total - 1) || row.item.read_only;
            const bool upHovered = PointInRect(ctx.mouseX, ctx.mouseY, row.upArrowBounds);
            const bool downHovered = PointInRect(ctx.mouseX, ctx.mouseY, row.downArrowBounds);

            DrawArrow(ctx, SpriteId::OptionButton_Left, row.upArrowBounds, focused, upHovered, upDisabled);
            DrawArrow(ctx, SpriteId::OptionButton_Right, row.downArrowBounds, focused, downHovered, downDisabled);

            char badgeBuf[32]{};
            std::snprintf(badgeBuf, sizeof(badgeBuf), "#%d", rank);
            const std::wstring badgeText = Utf8ToWide(badgeBuf);
            const D2D1_RECT_F badgeRect = D2D1::RectF(row.upArrowBounds.right + 4.0f, row.bounds.top,
                                                     row.downArrowBounds.left - 4.0f, row.bounds.bottom);
            ctx.theme->DrawTextShadowed(ctx.dc, badgeText, ctx.theme->FormatValue(), badgeRect,
                                       pickValueBrush(row.item.read_only));

            // 2. 右侧开关区：复用原生 Toggle 的文本与 2 点分页指示器（无违和自造胶囊）
            // 2. Right toggle group: reuses native Toggle text and 2-dot pagination indicator (no custom pill)
            const bool toggleHovered = PointInRect(ctx.mouseX, ctx.mouseY, row.toggleBounds);
            const bool isEnabled = (row.item.current_value.bool_val != 0);
            const std::wstring statusText = isEnabled
                ? Utf8ToWide(I18nManager::Instance().GetText("cmm_val_on", "ON"))
                : Utf8ToWide(I18nManager::Instance().GetText("cmm_val_off", "OFF"));
            // [GameCSS] settingsview.css:47,68 align-items:center：分组排序开关与普通开关保持同一基线。
            // [GameCSS] settingsview.css:47,68 align-items:center: grouped ordering toggles share the ordinary toggle baseline.
            const D2D1_RECT_F statusRect = D2D1::RectF(row.toggleBounds.left, row.bounds.top,
                                                       row.toggleBounds.right, row.bounds.bottom);
            ID2D1Brush* statusBrush = row.item.read_only
                ? static_cast<ID2D1Brush*>(ctx.theme->Disabled())
                : (toggleHovered ? static_cast<ID2D1Brush*>(ctx.theme->Gold())
                                 : static_cast<ID2D1Brush*>(ctx.theme->White()));
            ctx.theme->DrawTextShadowed(ctx.dc, statusText, ctx.theme->FormatValue(), statusRect, statusBrush);
            const float toggleCx = (row.toggleBounds.left + row.toggleBounds.right) * 0.5f;
            DrawPaginationDots(ctx, toggleCx, cy + 15.0f, 2u, isEnabled ? 1 : 0);
            break;
        }

        case RowKind::Number: {
            const bool editing = ctx.model->isEditingText && (ctx.model->editingRowIndex == index);
            if (editing) {
                RenderEditBox(ctx, index, row, focused);
                break;
            }
            const bool lh = PointInRect(ctx.mouseX, ctx.mouseY, row.leftArrowBounds);
            const bool rh = PointInRect(ctx.mouseX, ctx.mouseY, row.rightArrowBounds);
            DrawArrow(ctx, SpriteId::OptionButton_Left, row.leftArrowBounds, focused, lh, row.item.read_only);
            DrawArrow(ctx, SpriteId::OptionButton_Right, row.rightArrowBounds, focused, rh, row.item.read_only);

            // 对齐 cdcommon.css .builtin_editbox.noborder-editbox：无背景框、无边框，直接渲染带阴影数值文本
            // Aligned with cdcommon.css .builtin_editbox.noborder-editbox: no background box, no border; renders the value text directly with shadow
            const float boxLeft = std::floor(row.leftArrowBounds.right + 8.0f);
            const float boxRight = std::floor(row.rightArrowBounds.left - 8.0f);
            const D2D1_RECT_F eb = D2D1::RectF(boxLeft, row.bounds.top, boxRight, row.bounds.bottom);
            const std::wstring val = Utf8ToWide(FormatItemValueText(row.item));
            ctx.theme->DrawTextShadowed(ctx.dc, val, ctx.theme->FormatValue(), eb, pickValueBrush(row.item.read_only));
            break;
        }

        case RowKind::Date:
        case RowKind::Time: {
            // [GameHTML] selection.thtml:70-75 原生步进式分段选择器（支持手柄左右与A键分段切换，非文本输入框；不显示 <> 箭头）
            // [GameHTML] selection.thtml:70-75 Native stepped segmented selector (supports gamepad L/R and A button segment cycling, not an editbox; no <> arrows)
            const float boxLeft = row.controlBounds.left;
            const float boxRight = row.controlBounds.right;
            const bool isDate = (row.kind == RowKind::Date);

            // 分解三段数值与分隔符
            // Parse three segments and separator
            std::wstring s0, s1, s2;
            const std::wstring sep = isDate ? L"-" : L":";
            if (isDate) {
                int y = 2026, m = 1, d = 1;
                std::sscanf(row.item.current_value.str_val.c_str(), "%d-%d-%d", &y, &m, &d);
                wchar_t b0[16]{}, b1[16]{}, b2[16]{};
                std::swprintf(b0, std::size(b0), L"%04d", y);
                std::swprintf(b1, std::size(b1), L"%02d", m);
                std::swprintf(b2, std::size(b2), L"%02d", d);
                s0 = b0; s1 = b1; s2 = b2;
            } else {
                int hh = 12, mm = 0, ss = 0;
                std::sscanf(row.item.current_value.str_val.c_str(), "%d:%d:%d", &hh, &mm, &ss);
                wchar_t b0[16]{}, b1[16]{}, b2[16]{};
                std::swprintf(b0, std::size(b0), L"%02d", hh);
                std::swprintf(b1, std::size(b1), L"%02d", mm);
                std::swprintf(b2, std::size(b2), L"%02d", ss);
                s0 = b0; s1 = b1; s2 = b2;
            }

            IDWriteTextFormat* fmt = ctx.theme->FormatValue();
            const float w0 = ctx.theme->MeasureTextWidth(s0, fmt, 200.0f);
            const float wSep = ctx.theme->MeasureTextWidth(sep, fmt, 50.0f);
            const float w1 = ctx.theme->MeasureTextWidth(s1, fmt, 100.0f);
            const float w2 = ctx.theme->MeasureTextWidth(s2, fmt, 100.0f);
            const float totalW = w0 + wSep + w1 + wSep + w2;

            const float startX = std::floor(boxLeft + (boxRight - boxLeft - totalW) * 0.5f);
            const float y0 = row.bounds.top;
            const float y1 = row.bounds.bottom;
            const std::uint8_t activeSeg = ctx.model->activeSegment % 3u;

            auto pickSegBrush = [&](std::uint8_t seg) -> ID2D1Brush* {
                if (row.item.read_only) return ctx.theme->Disabled();
                if (focused && seg == activeSeg) return ctx.theme->Gold();
                return ctx.theme->White();
            };

            // 绘制第 0 段（年或时）
            // Draw segment 0 (year or hour)
            const float cx0 = startX;
            const D2D1_RECT_F r0 = D2D1::RectF(cx0, y0, cx0 + w0, y1);
            ctx.theme->DrawTextShadowed(ctx.dc, s0, fmt, r0, pickSegBrush(0));

            // 绘制第 1 分隔符
            // Draw separator 1
            const float cxSep1 = cx0 + w0;
            const D2D1_RECT_F rSep1 = D2D1::RectF(cxSep1, y0, cxSep1 + wSep, y1);
            ctx.theme->DrawTextShadowed(ctx.dc, sep, fmt, rSep1, row.item.read_only ? ctx.theme->Disabled() : ctx.theme->WhiteSoft());

            // 绘制第 1 段（月或分）
            // Draw segment 1 (month or minute)
            const float cx1 = cxSep1 + wSep;
            const D2D1_RECT_F r1 = D2D1::RectF(cx1, y0, cx1 + w1, y1);
            ctx.theme->DrawTextShadowed(ctx.dc, s1, fmt, r1, pickSegBrush(1));

            // 绘制第 2 分隔符
            // Draw separator 2
            const float cxSep2 = cx1 + w1;
            const D2D1_RECT_F rSep2 = D2D1::RectF(cxSep2, y0, cxSep2 + wSep, y1);
            ctx.theme->DrawTextShadowed(ctx.dc, sep, fmt, rSep2, row.item.read_only ? ctx.theme->Disabled() : ctx.theme->WhiteSoft());

            // 绘制第 2 段（日或秒）
            // Draw segment 2 (day or second)
            const float cx2 = cxSep2 + wSep;
            const D2D1_RECT_F r2 = D2D1::RectF(cx2, y0, cx2 + w2, y1);
            ctx.theme->DrawTextShadowed(ctx.dc, s2, fmt, r2, pickSegBrush(2));

            // 聚焦态时，为当前激活的分段下方绘制 2px 亮金色下划线指示当前步进目标
            // In focused state, draw a 2px bright-gold underline beneath the active segment indicating the stepping target
            if (focused && !row.item.read_only && ctx.theme->TabUnderline()) {
                const float lineX = (activeSeg == 0) ? cx0 : (activeSeg == 1 ? cx1 : cx2);
                const float lineW = (activeSeg == 0) ? w0 : (activeSeg == 1 ? w1 : w2);
                const float uy = std::floor(row.bounds.bottom - 10.0f);
                ctx.dc->FillRectangle(D2D1::RectF(lineX, uy, lineX + lineW, uy + 2.0f), ctx.theme->TabUnderline());
            }
            break;
        }

        case RowKind::Slider:
        case RowKind::ColorChannel: {
            const bool lh = PointInRect(ctx.mouseX, ctx.mouseY, row.leftArrowBounds);
            const bool rh = PointInRect(ctx.mouseX, ctx.mouseY, row.rightArrowBounds);
            DrawArrow(ctx, SpriteId::OptionButton_Left, row.leftArrowBounds, focused, lh, row.item.read_only);
            DrawArrow(ctx, SpriteId::OptionButton_Right, row.rightArrowBounds, focused, rh, row.item.read_only);

            float progress = 0.0f;
            std::wstring valStr;
            if (row.kind == RowKind::ColorChannel) {
                const auto& c = row.item.current_value.color_val;
                const int chVal = (row.sub_index == 0) ? c.r : (row.sub_index == 1) ? c.g : (row.sub_index == 2) ? c.b : c.a;
                progress = static_cast<float>(chVal) / 255.0f;
                valStr = std::to_wstring(chVal);
            } else {
                const float cur = (row.item.is_integer || row.item.current_value.type == CRIMSON_VALUE_INT)
                                      ? static_cast<float>(row.item.current_value.int_val)
                                      : row.item.current_value.float_val;
                const float range = std::max(0.0001f, row.item.max_value - row.item.min_value);
                progress = std::clamp((cur - row.item.min_value) / range, 0.0f, 1.0f);
                valStr = Utf8ToWide(FormatItemValueText(row.item));
            }

            // 严格对齐 gauge.css：5px 高轨道 + 1px #6c6c6c 边框 + 11x19 游标
            // Strictly aligned with gauge.css: 5px-high track + 1px #6c6c6c border + 11x19 thumb cursor
            const float trackTop = std::floor(row.bounds.top + (row.row_height - Layout::kGaugeHeight) * 0.5f);
            const D2D1_RECT_F track = D2D1::RectF(row.sliderTrackBounds.left, trackTop,
                                                  row.sliderTrackBounds.right, trackTop + Layout::kGaugeHeight);
            assets.DrawGauge(ctx.dc, track, progress, ctx.theme->GaugeFill(), ctx.theme->GaugeBorder(), ctx.theme->GaugeBack());

            const D2D1_RECT_F vr = D2D1::RectF(row.sliderTrackBounds.right + 10.0f, row.bounds.top,
                                               row.rightArrowBounds.left - 6.0f, row.bounds.bottom);
            ctx.theme->DrawTextShadowed(ctx.dc, valStr, ctx.theme->FormatValueLeft(), vr,
                                        pickValueBrush(row.item.read_only));
            break;
        }

        case RowKind::Dropdown: {
            const bool lh = PointInRect(ctx.mouseX, ctx.mouseY, row.leftArrowBounds);
            const bool rh = PointInRect(ctx.mouseX, ctx.mouseY, row.rightArrowBounds);
            DrawArrow(ctx, SpriteId::OptionButton_Left, row.leftArrowBounds, focused, lh, row.item.read_only);
            DrawArrow(ctx, SpriteId::OptionButton_Right, row.rightArrowBounds, focused, rh, row.item.read_only);

            const std::wstring opt = Utf8ToWide(FormatItemValueText(row.item));
            const bool showDots = row.item.options.size() >= 2u && row.item.options.size() <= 12u;
            const float cy = (row.bounds.top + row.bounds.bottom) * 0.5f;
            // [GameCSS] settingsview.css:47,82 align-items:center：枚举滑块与分组中的同类控件均按整行居中文字。
            // [GameCSS] settingsview.css:47,82 align-items:center: enum sliders, including grouped rows, center text within the full row.
            const D2D1_RECT_F vr = D2D1::RectF(row.leftArrowBounds.right + 8.0f, row.bounds.top,
                                               row.rightArrowBounds.left - 8.0f, row.bounds.bottom);
            ctx.theme->DrawTextShadowed(ctx.dc, opt, ctx.theme->FormatValue(), vr, pickValueBrush(row.item.read_only));
            if (showDots) {
                const float cx = (row.leftArrowBounds.right + row.rightArrowBounds.left) * 0.5f;
                DrawPaginationDots(ctx, cx, cy + 15.0f, row.item.options.size(), row.item.current_value.int_val);
            }
            break;
        }

        case RowKind::Button: {
            // [GameHTML] settingsview.html:179-192 & settingsview.css:47-48 (#SettingControlNameWrap width:400px right:0 center + .setting-button-widget right:23px)
            // 游戏原生设置行按钮不画额外内框，右侧 400px 栏居中显示干净标签文本，聚焦时在最右侧显示原生确认键图标（与实机“Brightness Adjustment | Settings”一致）
            // [GameHTML] settingsview.html:179-192 & settingsview.css:47-48: native setting button rows have no inner box; centered label in right 400px column + focused action key icon at right:23px
            const std::wstring bl = Utf8ToWide(FormatItemValueText(row.item));
            const D2D1_RECT_F textRect = D2D1::RectF(row.controlBounds.left + 20.0f, row.bounds.top,
                                                     row.controlBounds.right - 20.0f, row.bounds.bottom);
            ctx.theme->DrawTextShadowed(ctx.dc, bl, ctx.theme->FormatValue(), textRect,
                                        pickValueBrush(row.item.read_only));

            if (focused && !row.item.read_only) {
                const bool pad = (ctx.device == InputDevice::Gamepad);
                const KeyIconRect kr = pad ? PadIconRectForBit(14) : KeyIconRectForVK('F');
                if (kr.valid) {
                    // [GameCSS] cdcommon.css:431 .small-keyguide (32x32)
                    // [GameCSS] cdcommon.css:431 .small-keyguide (32x32)
                    constexpr float kInlineIconH = 32.0f;
                    const float iconW = kInlineIconH * (kr.w / std::max(1.0f, kr.h));
                    const float cy = (row.bounds.top + row.bounds.bottom) * 0.5f;
                    DrawKeyIconFitted(ctx.dc, pad ? AtlasId::Keyguide00 : AtlasId::Keyguide01,
                                      D2D1::RectF(kr.x, kr.y, kr.x + kr.w, kr.y + kr.h),
                                      row.bounds.right - 23.0f - iconW, cy, kInlineIconH, 0.94f, nullptr);
                }
            }
            break;
        }

        case RowKind::EmptyRow: {
            break;
        }

        case RowKind::Keybind:
        case RowKind::GamepadBind: {
            const bool capturing = (ctx.model->capturingRowIndex == index);
            DrawKeybindIcons(ctx, capturing ? std::string() : row.item.current_value.str_val, row.controlBounds, capturing,
                             row.item.control_type == CRIMSON_CONTROL_GAMEPAD_BIND);
            break;
        }

        case RowKind::ColorHeader: {
            // [GameHTML] selection.thtml:97-101 颜色选择项行：左侧为正方形颜色预览图，右侧紧随十六进制色值文本，在右侧控件区整体水平居中
            // [GameHTML] selection.thtml:97-101 Color item row: square preview swatch followed by hex value text, centered horizontally in control area
            const auto& c = row.item.current_value.color_val;
            const float swatchSize = 26.0f;
            const float swatchGap = 12.0f;
            const std::wstring hex = Utf8ToWide(FormatItemValueText(row.item));
            const float hexW = ctx.theme->MeasureTextWidth(hex, ctx.theme->FormatValueLeft(), 200.0f);
            const float totalGroupW = swatchSize + swatchGap + hexW;

            const float groupLeft = std::floor(row.controlBounds.left + (row.controlBounds.right - row.controlBounds.left - totalGroupW) * 0.5f);
            const float cy = (row.bounds.top + row.bounds.bottom) * 0.5f;
            const float swatchTop = std::floor(cy - swatchSize * 0.5f);
            const D2D1_RECT_F sw = D2D1::RectF(groupLeft, swatchTop, groupLeft + swatchSize, swatchTop + swatchSize);
            if (ctx.theme->Swatch()) {
                ctx.theme->Swatch()->SetColor(D2D1::ColorF(c.r / 255.0f, c.g / 255.0f, c.b / 255.0f, std::max(0.15f, c.a / 255.0f)));
                ctx.dc->FillRectangle(sw, ctx.theme->Swatch());
            }
            if (ctx.theme->GoldDim()) {
                ctx.dc->DrawRectangle(D2D1::RectF(sw.left + 0.5f, sw.top + 0.5f, sw.right - 0.5f, sw.bottom - 0.5f),
                                      ctx.theme->GoldDim(), 1.0f);
            }
            const D2D1_RECT_F vr = D2D1::RectF(sw.right + swatchGap, row.bounds.top, sw.right + swatchGap + hexW + 10.0f, row.bounds.bottom);
            ctx.theme->DrawTextShadowed(ctx.dc, hex, ctx.theme->FormatValueLeft(), vr, ctx.theme->White());
            break;
        }

        case RowKind::Text:
        case RowKind::ColorHex:
            RenderEditBox(ctx, index, row, focused);
            break;

        case RowKind::MultiSelectHeader: {
            // [GameCSS] settingsview.css:46-47 #EnumItemWrap 与 #SettingControlNameWrap：摘要在 400px 控件区居中。
            // [GameCSS] settingsview.css:46-47 #EnumItemWrap and #SettingControlNameWrap: center the summary in the 400px control area.
            // [GameCSS] cdcommon_font.css:26 .font-text-minor-white：聚焦时仍保持原生白色正文。
            // [GameCSS] cdcommon_font.css:26 .font-text-minor-white: keep native white value text while focused.
            const std::wstring summary = Utf8ToWide(FormatItemValueText(row.item));
            ctx.theme->DrawTextShadowed(ctx.dc, summary, ctx.theme->FormatValue(), row.controlBounds,
                                        pickValueBrush(row.item.read_only));
            // [GameCSS] settingsview.css:40-45 控件箭头靠右；keyguide.css:96 为现有折叠图标的尺寸参考。
            // [GameCSS] settingsview.css:40-45 align the control arrow to the right; keyguide.css:96 references the existing fold icon size.
            const D2D1_RECT_F ar = D2D1::RectF(row.controlBounds.right - 44.0f, row.bounds.top,
                                               row.controlBounds.right - 14.0f, row.bounds.bottom);
            // 原创多选折叠贴图；[GameCSS] keyguide.css:96、settingsview.css:40-45 为尺度和着色参考。
            // Original multiselect fold texture; [GameCSS] keyguide.css:96 and settingsview.css:40-45 reference size and tint.
            DrawFunctionIcon(ctx, row.expanded ? SpriteId::Function_Expand : SpriteId::Function_Forward, ar,
                             focused || hovered, row.item.read_only, 16.0f);
            break;
        }

        case RowKind::MultiSelectOption: {
            // [GameCSS] selection.css:15 #CheckboxSelectedBox：25px 方框、1px 白色边框与圆角，透明底，位于距右端 200px 的中心线。
            // [GameCSS] selection.css:15 #CheckboxSelectedBox: 25px box, 1px white border and radius, transparent fill, centered 200px from the right edge.
            const std::uint32_t mask = static_cast<std::uint32_t>(row.item.current_value.int_val);
            const bool checked = (row.sub_index < 32u) && ((mask & (1u << row.sub_index)) != 0u);
            const float boxS = 25.0f;
            const float cx = (row.controlBounds.left + row.controlBounds.right) * 0.5f;
            const float cy = (row.bounds.top + row.bounds.bottom) * 0.5f;
            const float boxLeft = std::floor(cx - boxS * 0.5f);
            const float boxTop = std::floor(cy - boxS * 0.5f);
            const auto cb = D2D1::RectF(boxLeft + 0.5f, boxTop + 0.5f, boxLeft + boxS - 0.5f, boxTop + boxS - 0.5f);
            // [GameCSS] settingsview.css:44-45 .cpp-uneditable：禁用时沿用 #515151，普通边框保持 #ffff。
            // [GameCSS] settingsview.css:44-45 .cpp-uneditable: use #515151 when disabled and #ffff for the normal border.
            auto* border = row.item.read_only ? ctx.theme->Disabled() : ctx.theme->BrushByColor(D2D1::ColorF(D2D1::ColorF::White));
            if (border) ctx.dc->DrawRoundedRectangle(D2D1::RoundedRect(cb, 1.0f, 1.0f), border, 1.0f);
            if (checked) {
                // [GameCSS] settingsview.css:70 .setting-checkbox-selected-icon：20px 任务完成勾选，右距 3px，垂直居中。
                // [GameCSS] settingsview.css:70 .setting-checkbox-selected-icon: 20px quest-complete check, 3px right inset, vertically centered.
                // [GameCSS] cd_icon_common_00.xml:46 cd_icon_common_category_quest_complete：使用独立勾选纹理，避免叠入圆形图标。
                // [GameCSS] cd_icon_common_00.xml:46 cd_icon_common_category_quest_complete: use the standalone check texture without a circular icon.
                const auto inner = D2D1::RectF(boxLeft + boxS - 23.0f, cy - 10.0f, boxLeft + boxS - 3.0f, cy + 10.0f);
                // [GameCSS] cdcommon_font.css:27 .font-text-minor-white-alpha：只读勾选沿用 0.5 透明度。
                // [GameCSS] cdcommon_font.css:27 .font-text-minor-white-alpha: use 0.5 opacity for read-only checks.
                assets.DrawSprite(ctx.dc, SpriteId::Quest_Complete, inner, row.item.read_only ? 0.5f : 1.0f);
            }
            break;
        }

        case RowKind::RangeSlider: {
            // [GameCSS] gauge.css:15-17 (5px 高 #101010 槽 + 1px #6c6c6c 边 + #f3f0e1 象牙白填充) + selection.css:42 (11x19 原比例双游标，去掉违和黄圈)
            // [GameCSS] gauge.css:15-17 (5px #101010 trough + 1px #6c6c6c border + #f3f0e1 ivory fill) + selection.css:42 (true-aspect 11x19 dual cursors, no yellow blob)
            float lo = row.item.min_value;
            float hi = row.item.max_value;
            crimson::ParseRangeValue(row.item.current_value.str_val, lo, hi);
            const float span = std::max(0.0001f, row.item.max_value - row.item.min_value);
            const float r0 = std::clamp((lo - row.item.min_value) / span, 0.0f, 1.0f);
            const float r1 = std::clamp((hi - row.item.min_value) / span, r0, 1.0f);

            const D2D1_RECT_F& tr = row.sliderTrackBounds;
            // [GameCSS] gauge.css:15-17、selection.css:42：复用普通滑块的轨道、材质和整数游标定位。
            // [GameCSS] gauge.css:15-17, selection.css:42: share the single slider's track, material and integer thumb positioning.
            const float trackTop = std::floor(row.bounds.top + (row.row_height - Layout::kGaugeHeight) * 0.5f);
            const D2D1_RECT_F bgTrack = D2D1::RectF(tr.left, trackTop, tr.right, trackTop + Layout::kGaugeHeight);
            assets.DrawGauge(ctx.dc, bgTrack, r1, ctx.theme->GaugeFill(), ctx.theme->GaugeBorder(), ctx.theme->GaugeBack(), r0, true);

            const float x0 = std::floor(tr.left + (tr.right - tr.left) * r0);
            const float x1 = std::floor(tr.left + (tr.right - tr.left) * r1);
            // 用户指定双游标保持全不透明，仅保留活动端提示点；[GameCSS] selection.css:42 游标 11×19，cdcommon_font.css:11 暖金色。
            // User-requested fully opaque thumbs with only the existing active-end dot; [GameCSS] selection.css:42 specifies 11x19 thumbs, cdcommon_font.css:11 the warm gold.
            if (focused && ctx.theme->Gold()) {
                const float activeX = ctx.model->activeRangeThumb == 0 ? x0 : x1;
                ctx.dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(activeX, trackTop + 16.0f), 2.2f, 2.2f), ctx.theme->Gold());
            }

            const std::wstring valW = Utf8ToWide(FormatItemValueText(row.item));
            const D2D1_RECT_F vr = D2D1::RectF(tr.right + 10.0f, row.bounds.top, row.controlBounds.right - 12.0f, row.bounds.bottom);
            ctx.theme->DrawTextShadowed(ctx.dc, valW, ctx.theme->FormatValueLeft(), vr, pickValueBrush(row.item.read_only));
            break;
        }

        case RowKind::ProgressBar: {
            // [GameCSS] gauge.css:15-17 + cdcommon.css:210-218 游戏原生细长量规进度条（6px #101010 槽 + 1px #6c6c6c 边 + 语义色填充 + 上方紧凑文案）
            // [GameCSS] gauge.css:15-17 + cdcommon.css:210-218 native slim gauge progress bar (6px #101010 trough + 1px #6c6c6c border + semantic fill + clean label above)
            const float span = std::max(0.0001f, row.item.max_value - row.item.min_value);
            const float ratio = std::clamp((row.item.current_value.float_val - row.item.min_value) / span, 0.0f, 1.0f);
            const float barLeft = row.controlBounds.left + 24.0f;
            const float barRight = row.controlBounds.right - 24.0f;
            const float cy = (row.bounds.top + row.bounds.bottom) * 0.5f;

            const std::wstring label = Utf8ToWide(FormatItemValueText(row.item));
            const D2D1_RECT_F lblR = D2D1::RectF(barLeft, row.bounds.top + 4.0f, barRight, cy + 4.0f);
            ctx.theme->DrawTextShadowed(ctx.dc, label, ctx.theme->FormatSmall(), lblR, ctx.theme->White());

            const float barTop = std::floor(cy + 10.0f);
            const D2D1_RECT_F bar = D2D1::RectF(barLeft, barTop, barRight, barTop + 6.0f);
            if (ctx.theme->GaugeBack()) ctx.dc->FillRectangle(bar, ctx.theme->GaugeBack());

            D2D1_COLOR_F fillCol = D2D1::ColorF(0xf3 / 255.0f, 0xf0 / 255.0f, 0xe1 / 255.0f, 0.92f);
            if (row.item.status_tone == CRIMSON_STATUS_OK) fillCol = D2D1::ColorF(0x31 / 255.0f, 0xba / 255.0f, 0x7e / 255.0f, 0.92f);
            else if (row.item.status_tone == CRIMSON_STATUS_WARNING) fillCol = D2D1::ColorF(0xf9 / 255.0f, 0xd5 / 255.0f, 0x98 / 255.0f, 0.92f);
            else if (row.item.status_tone == CRIMSON_STATUS_ERROR) fillCol = D2D1::ColorF(0xd1 / 255.0f, 0x4d / 255.0f, 0x45 / 255.0f, 0.92f);

            if (ratio > 0.001f) {
                const float fillW = (bar.right - bar.left) * ratio;
                const D2D1_RECT_F fillR = D2D1::RectF(bar.left, bar.top, bar.left + fillW, bar.bottom);
                if (auto* fb = ctx.theme->BrushByColor(fillCol)) {
                    ctx.dc->FillRectangle(fillR, fb);
                }
            }
            if (ctx.theme->GaugeBorder()) ctx.dc->DrawRectangle(bar, ctx.theme->GaugeBorder(), 1.0f);
            break;
        }

        case RowKind::StatusBadge: {
            // [GameCSS] cdcommon_font.css:43-45 & selection.css:23 无胶囊纯语义文字 + 5px 带黑边状态圆点（对齐游戏原生克制风格）
            // [GameCSS] cdcommon_font.css:43-45 & selection.css:23 boxless semantic text + 5px black-rimmed status dot (aligned with restrained native style)
            D2D1_COLOR_F toneCol = D2D1::ColorF(0xac / 255.0f, 0xac / 255.0f, 0xac / 255.0f, 1.0f);
            if (row.item.status_tone == CRIMSON_STATUS_OK) toneCol = D2D1::ColorF(0x31 / 255.0f, 0xba / 255.0f, 0x7e / 255.0f, 1.0f);
            else if (row.item.status_tone == CRIMSON_STATUS_WARNING) toneCol = D2D1::ColorF(0xff / 255.0f, 0xd2 / 255.0f, 0x92 / 255.0f, 1.0f);
            else if (row.item.status_tone == CRIMSON_STATUS_ERROR) toneCol = D2D1::ColorF(0xd1 / 255.0f, 0x4d / 255.0f, 0x45 / 255.0f, 1.0f);

            const std::wstring text = Utf8ToWide(FormatItemValueText(row.item));
            const float textW = std::min(320.0f, ctx.theme->MeasureTextWidth(text, ctx.theme->FormatValueLeft(), 320.0f));
            const float cy = (row.bounds.top + row.bounds.bottom) * 0.5f;
            const float groupW = 16.0f + textW;
            const float startX = std::floor((row.controlBounds.left + row.controlBounds.right - groupW) * 0.5f);
            const D2D1_POINT_2F dotPt = D2D1::Point2F(startX + 4.0f, cy);
            if (ctx.theme->PureBlack()) {
                ctx.dc->FillEllipse(D2D1::Ellipse(dotPt, 4.5f, 4.5f), ctx.theme->PureBlack());
            }
            ID2D1SolidColorBrush* dotB = ctx.theme->BrushByColor(toneCol);
            if (dotB) ctx.dc->FillEllipse(D2D1::Ellipse(dotPt, 3.5f, 3.5f), dotB);
            const D2D1_RECT_F tr = D2D1::RectF(startX + 16.0f, row.bounds.top, row.controlBounds.right - 12.0f, row.bounds.bottom);
            ctx.theme->DrawTextShadowed(ctx.dc, text, ctx.theme->FormatValueLeft(), tr,
                                        dotB ? static_cast<ID2D1Brush*>(dotB) : static_cast<ID2D1Brush*>(ctx.theme->White()));
            break;
        }

        case RowKind::FilePath: {
            // 对齐游戏原生 SettingButton：右侧 400px 栏显示干净截断路径（无违和内嵌 "..." 按钮框），聚焦时在最右侧显示原生确认键图标
            // Aligned with native SettingButton: clean truncated path in right 400px column (no boxy "..." button), focused action key icon at right:23px
            std::string p = FormatItemValueText(row.item);
            if (row.item.control_type != CRIMSON_CONTROL_FONT && p.size() > 30u) {
                p = "..." + p.substr(p.size() - 27u);
            }
            const std::wstring ws = p.empty()
                ? Utf8ToWide(I18nManager::Instance().GetText("cmm_val_empty", "(Empty)"))
                : Utf8ToWide(p);
            // [GameCSS] settingsview.css:47 #SettingControlNameWrap text-align:center：两侧对称预留确认键空间，字体和路径值保持控件栏中心。
            // [GameCSS] settingsview.css:47 #SettingControlNameWrap text-align:center: reserve symmetric action-key insets to keep font and path values centered in the control column.
            const D2D1_RECT_F vr = D2D1::RectF(row.controlBounds.left + 56.0f, row.bounds.top,
                                               row.controlBounds.right - 56.0f, row.bounds.bottom);
            ctx.theme->DrawTextShadowed(ctx.dc, ws, ctx.theme->FormatValue(), vr,
                                        p.empty() ? static_cast<ID2D1Brush*>(ctx.theme->TextDim())
                                                  : pickValueBrush(row.item.read_only));
            if (focused && !row.item.read_only) {
                const bool pad = (ctx.device == InputDevice::Gamepad);
                const KeyIconRect kr = pad ? PadIconRectForBit(14) : KeyIconRectForVK('F');
                if (kr.valid) {
                    // [GameCSS] cdcommon.css:431 .small-keyguide (32x32)
                    // [GameCSS] cdcommon.css:431 .small-keyguide (32x32)
                    constexpr float kInlineIconH = 32.0f;
                    const float iconW = kInlineIconH * (kr.w / std::max(1.0f, kr.h));
                    const float cy = (row.bounds.top + row.bounds.bottom) * 0.5f;
                    DrawKeyIconFitted(ctx.dc, pad ? AtlasId::Keyguide00 : AtlasId::Keyguide01,
                                      D2D1::RectF(kr.x, kr.y, kr.x + kr.w, kr.y + kr.h),
                                      row.bounds.right - 23.0f - iconW, cy, kInlineIconH, 0.94f, nullptr);
                }
            }
            break;
        }

        default:
            break;
    }
}

} // namespace 匿名命名空间结束
// end of anonymous namespace

namespace Widgets {

// 对外暴露的控件渲染接口
// Exported widget rendering interface

// 渲染全屏暗色遮罩背景（对齐游戏双层结构：MainMenuDimmedView.html #222325 噪点层 + SettingsView.html #171717 0.8 叠加，保留细腻羊皮纸颗粒与底层微透感）
// Renders the full-screen dark backdrop (aligned with game two-layer stack: MainMenuDimmedView #222325 noise + SettingsView #171717 veil, preserving fine grain & subtle bleed-through)
void RenderBackdrop(const RenderContext& ctx, float screenW, float screenH) {
    const D2D1_RECT_F full = D2D1::RectF(0.0f, 0.0f, screenW, screenH);
    auto& assets = OverlayAssets::Instance();

    shader::InkSpreadParams ink{};
    ink.progress = ctx.openAlpha;
    shader::DrawInkSpreadBackdrop(ctx.dc, ctx.theme, assets, full, ctx.openAlpha, ink);
}

// 渲染外框与页签栏：右上角版本号、装饰线、手柄 LT/RT 切换提示、各页签的激活/悬停高亮与标题文本
// Renders the chrome and tab bar: top-right version label, deco lines, gamepad LT/RT hints, per-tab active/hover highlight and title text
// [GameHTML] tabbar.thtml:224-234：悬停、装饰线、聚焦线、斜纹、独立光晕与文字六层共用页签组件。
// [GameHTML] tabbar.thtml:224-234: the shared tab component draws hover, decoration, focus line, diagonal rim, separate light and text layers.
void DrawScaledNativeGlow(const RenderContext& ctx, OverlayAssets::NativeGlow kind,
                         const D2D1_RECT_F& bounds, float sx, float sy, float opacity) {
    if (sx <= 0 || sy <= 0 || opacity <= 0) return;
    // [GameSeq] cd_seq_ui_mainmenu_maintab_header_hover.paseq _scale-x/y：缩放整个纹理与遮罩，不重排纹理平铺。
    // [GameSeq] cd_seq_ui_mainmenu_maintab_header_hover.paseq _scale-x/y: scale both texture and mask without reflowing tiles.
    D2D1_MATRIX_3X2_F saved{};
    ctx.dc->GetTransform(&saved);
    const auto center = D2D1::Point2F((bounds.left+bounds.right)*.5f,(bounds.top+bounds.bottom)*.5f);
    ctx.dc->SetTransform(D2D1::Matrix3x2F::Scale(sx,sy,center)*saved);
    OverlayAssets::Instance().DrawNativeGlow(ctx.dc,kind,bounds,opacity);
    ctx.dc->SetTransform(saved);
}

void RenderTabHeader(const RenderContext& ctx, const TabItem& tab, std::size_t index) {
    if (tab.bounds.right <= tab.bounds.left) return;
    auto& assets = OverlayAssets::Instance();
    using Glow = OverlayAssets::NativeGlow;
    const bool active = index == ctx.model->activeTabIndex;
    const bool exiting = index == ctx.model->tabExitingIndex && ctx.tabInProgress < 1.0f / 3;
    const bool hover = ctx.mouseValid && PointInRect(ctx.mouseX, ctx.mouseY, tab.bounds);
    const float cx = (tab.bounds.left + tab.bounds.right) * .5f;
    const float bottom = tab.bounds.bottom;
    const float t = ctx.tabInProgress;
    const float out = std::clamp(t * 3, 0.0f, 1.0f);
    // [GameCSS] tabbar.css:64-68；[GameSeq] cd_seq_ui_mainmenu_maintab_header_hover.paseq #MenuListItemHoverGlow：scale 0→1，translate-y -15→-30，540 pieces。
    // [GameCSS] tabbar.css:64-68; [GameSeq] cd_seq_ui_mainmenu_maintab_header_hover.paseq #MenuListItemHoverGlow: scale 0→1, translate-y -15→-30 over 540 pieces.
    if (hover) {
        const float h = ctx.tabHoverAlpha;
        // [GameCSS] gamecommon.css:13 self-center 的 translate-y=-50% 与 tabbar.css:64 bottom=-30px 同时生效。
        // [GameCSS] gamecommon.css:13 self-center translate-y=-50% combines with tabbar.css:64 bottom=-30px.
        const float y = bottom - 5 - 15*h;
        DrawScaledNativeGlow(ctx, Glow::TabHover, {cx-90, y, cx+90, y+30}, h, h, shader::NativeTextureOpacity(h*h,.05f));
        DrawScaledNativeGlow(ctx, Glow::TabHoverLine, {cx-90, bottom+10, cx+90, bottom+11}, h, 1, shader::NativeTextureOpacity(h*h));
    }
    if (active || exiting) {
        // [GameCSS] tabbar.css:73-80；[GameSeq] cd_seq_ui_mainmenu_subtab_header_checked.paseq #QuickSlotHeaderFocusRim opacity 0→0.1，#QuickSlotHeaderFocuslight 0→0.3→0.2。
        // [GameCSS] tabbar.css:73-80; [GameSeq] cd_seq_ui_mainmenu_subtab_header_checked.paseq #QuickSlotHeaderFocusRim opacity 0→0.1, #QuickSlotHeaderFocuslight 0→0.3→0.2.
        const float rim = active ? .1f*t : .02f*(1-out);
        // [GameCSS] tabbar.css:77,80：分别编码序列 opacity，再乘斜纹 .5 或光晕动画 weight。
        // [GameCSS] tabbar.css:77,80: encode sequence opacity before multiplying by the rim's .5 or the light animation weight.
        assets.DrawNativeGlow(ctx.dc, Glow::TabFocus, {cx-100,bottom-30,cx+100,bottom+20}, shader::NativeTextureOpacity(rim,.5f));
        constexpr float peak = 300.0f/540;
        const float light = active ? (t < peak ? .3f*t/peak : .3f-.1f*(t-peak)/(1-peak)) : .2f*(1-out);
        assets.DrawNativeGlow(ctx.dc, Glow::TabLight, {cx-120,bottom-140,cx+120,bottom+10}, shader::NativeTextureOpacity(light,ctx.tabLightPulse));
        // [GameSeq] checked #SubtabDecoLineHor1 scale 0→1、opacity .02→1；unchecked width 200→0、opacity 1→0。
        // [GameSeq] checked #SubtabDecoLineHor1 scale 0→1, opacity .02→1; unchecked width 200→0, opacity 1→0.
        if (active) DrawScaledNativeGlow(ctx,Glow::TabLine,{cx-85,bottom+9,cx+85,bottom+11},t,t,shader::NativeTextureOpacity(.02f+.98f*t));
        else assets.DrawNativeGlow(ctx.dc, Glow::TabLine, {cx-100*(1-out),bottom+9,cx+100*(1-out),bottom+11}, shader::NativeTextureOpacity(1-out));
        if (active) {
            const float op = 1-std::cos(std::min(1.0f,t/peak)*1.5707963268f);
            // [GameCSS] tabbar.css:75：80×1 白线，双侧 30px 原生遮罩渐隐。
            // [GameCSS] tabbar.css:75: 80×1 white line with the native 30px mask gradient at both ends.
            DrawScaledNativeGlow(ctx,Glow::TabFocusLine,{cx-40,bottom+9,cx+40,bottom+10},t,t,shader::NativeTextureOpacity(op));
        }
    }
    // [GameSeq] cd_seq_ui_mainmenu_subtab_header_checked.paseq #QuickSlotHeaderText _translate-y 0→-5→-3、opacity .7→1、color #f6f0f0→#ffd292；unchecked 在 180 pieces 内回到初始值。
    // [GameSeq] cd_seq_ui_mainmenu_subtab_header_checked.paseq #QuickSlotHeaderText _translate-y 0→-5→-3, opacity .7→1, color #f6f0f0→#ffd292; unchecked returns over 180 pieces.
    const float focus = active ? t : exiting ? 1-out : 0;
    const float lift = active ? NativeTabLift(t) : exiting ? -3*(1-out) : 0;
    // [GameCSS] tabbar.css:85 opacity=.7；[DXIL] font.dxil.txt:2266 对 opacity×weight 编码，此处文字 weight=1。
    // [GameCSS] tabbar.css:85 opacity=.7; [DXIL] font.dxil.txt:2266 encodes opacity×weight, with text weight=1 here.
    const auto color = D2D1::ColorF((246+9*focus)/255,(240-30*focus)/255,(240-94*focus)/255,shader::EncodeNativeOpacity(.7f+.3f*focus));
    ctx.theme->DrawTextShadowed(ctx.dc,Utf8ToWide(tab.display_title),ctx.theme->FormatTab(),
        {tab.bounds.left,tab.bounds.top+lift,tab.bounds.right,tab.bounds.bottom+lift},ctx.theme->BrushByColor(color));
}

// [GameCSS] settingsview.html:47 #VersionWrap：top:0 + margin-top:50px、right:100px、width:500px；高度由文字内容确定。
// [GameCSS] settingsview.html:47 #VersionWrap: top:0 + margin-top:50px, right:100px and width:500px; text content determines the height.
void DrawVersionLabel(const RenderContext& ctx) {
    const std::wstring ver = L"Crimson Mod Menu v" + Utf8ToWide(CRIMSON_MOD_MENU_VERSION_STRING);
    auto* format = ctx.theme->FormatVersion();
    if (!format) return;
    float contentHeight = format->GetFontSize();
    if (auto* layout = ctx.theme->AcquireTextLayout(ver, format, 500.0f, ctx.viewport.viewH)) {
        DWRITE_TEXT_METRICS metrics{};
        if (SUCCEEDED(layout->GetMetrics(&metrics))) contentHeight = metrics.height;
        layout->Release();
    }
    // [GameCSS] settingsview.html:47 未指定 line-height；使用当前字体实测行高，原生 FreeType 基线差异仍待验证。
    // [GameCSS] settingsview.html:47 does not specify line-height; measure the current font line height while native FreeType baseline differences remain unverified.
    ctx.theme->DrawTextShadowed(ctx.dc, ver, format,
                                D2D1::RectF(ctx.viewport.viewW - 600.0f, 50.0f,
                                            ctx.viewport.viewW - 100.0f, 50.0f + contentHeight),
                                ctx.theme->TextDim());
}

void RenderChromeAndTabbar(const RenderContext& ctx) {
    auto& assets = OverlayAssets::Instance();
    const auto& vp = ctx.viewport;

    DrawVersionLabel(ctx);

    // [GameHTML] settingsview.html:149,163 #SettingsView_SettingDecoLineVer (1px×780px) 与 #TitleLineHor02 (说明区顶部渐隐横线)
    // [GameCSS] cdcommon.css:46 .common-decoline-noise (opacity: 0.05) — 柔和低对比装饰线，避免右上角过亮生硬 L 线
    ctx.theme->DrawVerticalFadeLine(ctx.dc, vp.DecoVerX(), Layout::kDecoVerTop, 1.0f,
                                    vp.DecoVerH(), D2D1::ColorF(246.0f / 255.0f, 240.0f / 255.0f, 240.0f / 255.0f, 0.075f));
    ctx.theme->DrawHorizontalFadeLine(ctx.dc, vp.DescLeft() - 35.0f, Layout::kDecoVerTop,
                                      std::min(570.0f, vp.DecoVerX() - (vp.DescLeft() - 35.0f) + 25.0f), 1.0f,
                                      D2D1::ColorF(246.0f / 255.0f, 240.0f / 255.0f, 240.0f / 255.0f, 0.085f));

    // tabbar.thtml:152 active-only-from-input-source="GamePad"：仅手柄模式显示 LT/RT，键鼠不显示 Q/E
    // tabbar.thtml:152 active-only-from-input-source="GamePad": LT/RT shown only in gamepad mode; Q/E not shown for keyboard/mouse
    if (ctx.device == InputDevice::Gamepad && ctx.model->inDetail && ctx.model->tabs.size() > 1u) {
        const KeyIconRect lbRect = PadIconRectForBit(16);
        const KeyIconRect rbRect = PadIconRectForBit(17);
        if (lbRect.valid) {
            const bool hov = PointInRect(ctx.mouseX, ctx.mouseY, ctx.model->prevTabGuideBounds);
            assets.DrawAtlasRegion(ctx.dc, AtlasId::Keyguide00, D2D1::RectF(lbRect.x, lbRect.y, lbRect.x + lbRect.w, lbRect.y + lbRect.h),
                                   ctx.model->prevTabGuideBounds, hov ? 1.0f : 0.85f);
        }
        if (rbRect.valid) {
            const bool hov = PointInRect(ctx.mouseX, ctx.mouseY, ctx.model->nextTabGuideBounds);
            assets.DrawAtlasRegion(ctx.dc, AtlasId::Keyguide00, D2D1::RectF(rbRect.x, rbRect.y, rbRect.x + rbRect.w, rbRect.y + rbRect.h),
                                   ctx.model->nextTabGuideBounds, hov ? 1.0f : 0.85f);
        }
    }

    for (std::size_t i = 0; i < ctx.model->tabs.size(); ++i) RenderTabHeader(ctx, ctx.model->tabs[i], i);

}

// 渲染设置列表：裁剪到列表区域后逐行绘制，内容超出时绘制滚动条轨道与滑块
// Renders the setting list: draws each row clipped to the list area, plus scrollbar track/thumb when content overflows
void RenderSettingList(const RenderContext& ctx) {
    const auto& vp = ctx.viewport;
    const D2D1_RECT_F clip = D2D1::RectF(Layout::kListLeft - 8.0f, vp.ListTop(),
                                         Layout::kListLeft + Layout::kListWidth + 20.0f, vp.ListTop() + ctx.model->visibleListHeight);
    ctx.dc->PushAxisAlignedClip(clip, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);

    for (std::size_t i = 0; i < ctx.model->rows.size(); ++i) {
        const auto& row = ctx.model->rows[i];
        if (row.bounds.right <= row.bounds.left) continue;
        RenderSettingRow(ctx, i, row);
    }

    // [GameHTML] settingsview.html:261 使用自动轨道；[GameCSS] widgets/builtincontroller.css:6 为内置13px轨道，cdcommon.css:75 为5px noise_00滑块。
    // [GameHTML] settingsview.html:261 uses the automatic track; [GameCSS] widgets/builtincontroller.css:6 defines its 13px track and cdcommon.css:75 its 5px noise_00 thumb.
    if (ctx.model->totalContentHeight > ctx.model->visibleListHeight) {
        const auto track = Layout::SettingsScrollTrack(D2D1::RectF(
            Layout::kListLeft, vp.ListTop(), Layout::kListLeft + Layout::kListWidth, vp.ListTop() + ctx.model->visibleListHeight));
        if (auto* brush = ctx.theme->BrushByColor(D2D1::ColorF(0, 0, 0, 0.03f))) {
            ctx.dc->FillRectangle(track, brush);
        }
        const bool thumbHov = ctx.model->isDraggingScrollbar ||
                              PointInRect(ctx.mouseX, ctx.mouseY, ctx.model->scrollbarThumbBounds);
        if (auto* thumbTex = OverlayAssets::Instance().GetScrollThumbBrush()) {
            const float prevOp = thumbTex->GetOpacity();
            thumbTex->SetOpacity(thumbHov ? 0.92f : 0.62f);
            ctx.dc->FillRectangle(ctx.model->scrollbarThumbBounds, thumbTex);
            thumbTex->SetOpacity(prevOp);
        } else if (auto* fallback = ctx.theme->BrushByColor(D2D1::ColorF(246.0f / 255.0f, 240.0f / 255.0f, 240.0f / 255.0f, thumbHov ? 0.90f : 0.58f))) {
            ctx.dc->FillRectangle(ctx.model->scrollbarThumbBounds, fallback);
        }
    }

    ctx.dc->PopAxisAlignedClip();
}

// 渲染右侧详情面板：选中项标题、描述文本、默认值与状态提示横幅
// Renders the right-side details panel: selected item title, description text, default value and status banner
void RenderDetailsPanel(const RenderContext& ctx) {
    if (ctx.model->selectedRowIndex >= ctx.model->rows.size()) return;
    const auto& row = ctx.model->rows[ctx.model->selectedRowIndex];
    // 多行文本/只读长文本自身已完整显示文本内容，不在右侧详情面板重复渲染
    // Multi-line text and read-only long-text already display full content in the row; do not redundantly render them in details panel
    if (row.kind == RowKind::LongText || row.is_multiline_text) {
        return;
    }
    const float descLeft = ctx.viewport.DescLeft();

    // [GameHTML] settingsview.html:168-176 + 实机截图：右侧说明区以干净 17px #f6f0f0 正文为主，不再在设置详情页绘制突兀的 24px 大黄标题与硬分割线
    // [GameHTML] settingsview.html:168-176 + live screenshot: right description panel shows clean 17px #f6f0f0 body copy without an oversized 24px yellow title or heavy divider on settings pages
    float curY = Layout::kDescTop;
    if (!ctx.model->inDetail || row.kind == RowKind::ModHeader) {
        const std::wstring title = Utf8ToWide(row.title_utf8);
        ctx.theme->DrawTextShadowed(ctx.dc, title, ctx.theme->FormatDescTitle(),
                                    D2D1::RectF(descLeft, curY, descLeft + Layout::kDescWidth, curY + 56.0f),
                                    ctx.theme->Yellow());
        curY += 38.0f;
        if (!row.subtitle_utf8.empty()) {
            const std::wstring sub = Utf8ToWide(row.subtitle_utf8);
            ctx.theme->DrawTextShadowed(ctx.dc, sub, ctx.theme->FormatSmall(),
                                        D2D1::RectF(descLeft, curY, descLeft + Layout::kDescWidth, curY + 26.0f),
                                        ctx.theme->TextDim());
            curY += 30.0f;
        }
        curY += 10.0f;
    }

    const std::string& desc = row.desc_utf8;
    if (!desc.empty()) {
        ctx.theme->DrawTextShadowed(ctx.dc, Utf8ToWide(desc), ctx.theme->FormatDescBody(),
                                    D2D1::RectF(descLeft, curY, descLeft + Layout::kDescWidth, ctx.viewport.ListBottom() - 80.0f),
                                    ctx.theme->White());
    }

    const float footerY = ctx.viewport.ListBottom() - 60.0f;
    // [GameHTML] settingsview.html:264-271 #SettingDescWrap 说明区；按产品规则，仅可编辑设置项显示默认值。
    // [GameHTML] settingsview.html:264-271 #SettingDescWrap description area; product rules show defaults only for editable settings.
    if (ctx.model->inDetail && !row.item.read_only &&
        row.kind != RowKind::ModHeader && row.kind != RowKind::Section && row.kind != RowKind::LongText &&
        row.kind != RowKind::Button && row.kind != RowKind::EmptyRow && row.kind != RowKind::CustomRow &&
        row.kind != RowKind::ProgressBar && row.kind != RowKind::StatusBadge && row.kind != RowKind::Table &&
        row.item.default_value.type != CRIMSON_VALUE_NONE) {
        RegisteredItem defCopy = row.item;
        defCopy.current_value = row.item.default_value;
        const std::string defVal = FormatItemValueText(defCopy);
        if (!defVal.empty()) {
            const std::wstring defLine = Utf8ToWide(I18nManager::Instance().GetText("cmm_label_default", "Default: ") + defVal);
            ctx.theme->DrawTextShadowed(ctx.dc, defLine, ctx.theme->FormatSmall(),
                                        D2D1::RectF(descLeft, footerY, descLeft + Layout::kDescWidth, footerY + 28.0f),
                                        ctx.theme->TextDim());
        }
    }

    if (!ctx.model->statusBanner.empty() && GetTickCount64() < ctx.model->statusBannerExpireTick) {
        ctx.theme->DrawTextShadowed(ctx.dc, Utf8ToWide(ctx.model->statusBanner), ctx.theme->FormatDescBody(),
                                    D2D1::RectF(descLeft, footerY + 32.0f, descLeft + Layout::kDescWidth, footerY + 68.0f),
                                    ctx.theme->Gold());
    }
}

// 渲染底部键位提示条：录制/编辑状态显示操作提示，否则逐个绘制图标+标签的 keyguide（含悬停辉光）
// Renders the bottom keyguide bar: shows capture/edit hints while recording or editing, otherwise draws each keyguide icon+label (with hover glow)
// [GameCSS] keyguide.css:316-329：底栏和弹窗共用白色下划线纹理、40px 遮罩和 0.8 权重，150ms 从中心展开。
// [GameCSS] keyguide.css:316-329: footer and modal share the white underline texture, 40px mask and 0.8 weight, expanding from the center over 150ms.
void DrawKeyguideHighlight(const RenderContext& ctx, const D2D1_RECT_F& bounds, float anim) {
    anim = std::clamp(anim, 0.0f, 1.0f);
    const float cx = (bounds.left + bounds.right) * .5f;
    const float halfWidth = (bounds.right - bounds.left) * anim * .5f;
    // [GameCSS] templatecommon.css:2975、keyguide.css:319：按键与遮罩均为 40px 高，较高操作区不能拉伸并截掉下划线。
    // [GameCSS] templatecommon.css:2975, keyguide.css:319: keys and masks are 40px high; taller action areas must not stretch and crop the underline.
    const float height = Layout::kKeyguideBarH;
    const float top = (bounds.top + bounds.bottom - height) * .5f;
    OverlayAssets::Instance().DrawNativeGlow(ctx.dc, OverlayAssets::NativeGlow::Keyguide,
        // [GameCSS] gamecommon.css:13 self-center：40% 锚点还需减去自身高度的 50%。
        // [GameCSS] gamecommon.css:13 self-center: subtract 50% of the element height from the 40% anchor.
        {cx-halfWidth, top-height*.1f, cx+halfWidth, top+height*.9f}, shader::NativeTextureOpacity(anim,.8f),
        cx-halfWidth-bounds.left);
}

void RenderKeyguideBar(const RenderContext& ctx) {
    const auto& vp = ctx.viewport;
    const float fullLeft = -vp.originX / vp.scale;
    const float fullTop = -vp.originY / vp.scale;
    const float fullRight = vp.viewW + vp.originX / vp.scale;
    const float fullBottom = vp.viewH + vp.originY / vp.scale;
    const float fadeTop = vp.BottomFadeTop();
    if (auto* fade = ctx.theme->BottomFadeBrush(fadeTop, fullBottom)) {
        // 横向与纵向覆盖全屏（适配 21:9 左右与 16:10 上下留白）
        // Spans full width and height (accommodates 21:9 pillarbox and 16:10 letterbox)
        ctx.dc->FillRectangle(D2D1::RectF(fullLeft, fadeTop, fullRight, fullBottom), fade);
    }



    for (const auto& kg : ctx.model->keyguides) RenderKeyguideButton(ctx, kg);
}

// [GameHTML] keyguide.thtml:40-57、modalmessage.thtml:207：底栏和弹窗共用输入来源、按住状态及按下才显现的进度。
// [GameHTML] keyguide.thtml:40-57, modalmessage.thtml:207: footer and modals share sources, hold state and press-only progress visibility.
KeyguideInputState ReadKeyguideInput(const UiModel& model, const KeyguideButton& key,
    const std::vector<OverlayAction>& actions, const MouseState& mouse, bool selected, bool saveAlias) {
    KeyguideInputState result;
    result.hovered=mouse.valid && HitTestKeyguide(key,mouse.x,mouse.y);
    for (auto action:actions) result.pressed=result.pressed ||
        (action==key.action && action!=OverlayAction::Activate) ||
        (selected && (action==OverlayAction::Activate || (saveAlias && action==OverlayAction::SaveSettings)));
    result.pressed=result.pressed || (result.hovered && mouse.leftClicked);
    auto& input=OverlayInput::Instance();
    result.down=key.action==OverlayAction::Activate ? 0 : input.HeldActionSources(key.action);
    if (selected) result.down|=input.HeldActionSources(OverlayAction::Activate)<<4;
    if (selected && saveAlias) result.down|=input.HeldActionSources(OverlayAction::SaveSettings);
    if (result.hovered && mouse.leftDown) result.down|=4;
    if (model.virtualGamepad.active && mouse.valid && mouse.leftDown) for (const auto& button:model.virtualGamepad.buttons) {
        // [GameHTML] settingsview.html:217-224：虚拟手柄同步 A 应用与 X 选择，保存提示中的 A 不得续接放弃计时。
        // [GameHTML] settingsview.html:217-224: virtual A applies and X selects; A must not sustain a discard hold in the save prompt.
        const bool activates=button.id==(input.IsTextEditing() ? VirtualPadButtonId::A : VirtualPadButtonId::X);
        const bool saves=button.id==VirtualPadButtonId::Start || (!input.IsTextEditing() && button.id==VirtualPadButtonId::A);
        const bool matches=(selected && activates) ||
            ((key.action==OverlayAction::SaveSettings || (selected && saveAlias)) && saves) ||
            (key.action==OverlayAction::ResetDefault && button.id==VirtualPadButtonId::Y);
        if (matches && PointInRect(mouse.x,mouse.y,button.bounds)) result.down|=8;
    }
    return result;
}

bool UpdateKeyguideHold(KeyguideButton& key, HoldGesture& hold, const KeyguideInputState& input, bool interrupted, ULONGLONG now) {
    if (interrupted) hold.Cancel();
    const bool completed=key.holdMs ? hold.Update(input.down,input.pressed,now,key.holdMs) : input.pressed;
    key.holding=hold.running;key.holdProgress=hold.progress;
    return completed;
}

float MeasureKeyguideButton(const UiTheme& theme, const KeyguideButton& kg) {
    const auto icon = Layout::ComputeBottomKeyguideIconMetrics(kg.iconAtlas == AtlasId::Keyguide01, kg.iconSrc);
    return icon.width + 2*icon.margin + theme.MeasureTextWidth(kg.label, theme.FormatKeyguide(), 400) +
        2*Layout::kKeyguideLabelMargin + Layout::kKeyguideGroupRightMargin;
}

// [GameCSS] templatecommon.css:2971-2977 .modal-message-keyguide-section：按内容宽度在操作区居中。
// [GameCSS] templatecommon.css:2971-2977 .modal-message-keyguide-section: center the content-sized button in its action area.
void LayoutKeyguideButton(const UiTheme& theme, KeyguideButton& key, const D2D1_RECT_F& area) {
    const float width=MeasureKeyguideButton(theme,key);
    const float left=(area.left+area.right-width)*.5f;
    // [GameCSS] templatecommon.css:2972,2975：40px 按键在操作区垂直居中，保留原生遮罩的完整底边。
    // [GameCSS] templatecommon.css:2972,2975: vertically center 40px keys in the action area to retain the complete native mask underline.
    const float top=(area.top+area.bottom-Layout::kKeyguideBarH)*.5f;
    key.bounds={left,top,left+width,top+Layout::kKeyguideBarH};
}

// [GameHTML] keyguide.thtml:49-50；[GameCSS] templatecommon.css:519：外边距不属于可见按钮或拾取区域。
// [GameHTML] keyguide.thtml:49-50; [GameCSS] templatecommon.css:519: outer margins belong to neither visible buttons nor their pick regions.
D2D1_RECT_F KeyguideContentBounds(const KeyguideButton& key) {
    auto bounds=key.bounds;
    bounds.right=std::max(bounds.left,bounds.right-Layout::kKeyguideGroupRightMargin);
    return bounds;
}

bool HitTestKeyguide(const KeyguideButton& key, float x, float y) {
    const auto bounds=KeyguideContentBounds(key);
    return bounds.right>bounds.left && bounds.bottom>bounds.top && PointInRect(x,y,bounds);
}

// [GameCSS] templatecommon.css:2972,2975,2978：双按键按内容宽度居中排列，首项无左外边距，次项间隔 25px。
// [GameCSS] templatecommon.css:2972,2975,2978: center content-sized pairs with no first-item left margin and a 25px gap before the second.
void LayoutKeyguidePair(const UiTheme& theme, KeyguideButton& first, KeyguideButton& second, const D2D1_RECT_F& area) {
    const float firstWidth=MeasureKeyguideButton(theme,first), secondWidth=MeasureKeyguideButton(theme,second);
    const float left=(area.left+area.right-firstWidth-secondWidth-25)*.5f;
    LayoutKeyguideButton(theme,first,{left,area.top,left+firstWidth,area.bottom});
    LayoutKeyguideButton(theme,second,{left+firstWidth+25,area.top,left+firstWidth+25+secondWidth,area.bottom});
}

// [GameHTML] keyguide.thtml:50 .keyguide-hover：鼠标移动退出方向键焦点，导航或激活操作恢复方向键焦点。
// [GameHTML] keyguide.thtml:50 .keyguide-hover: pointer motion leaves navigation focus; navigation or activation restores it.
void UpdateModalKeyguideFocus(ModalActionBar& bar, const std::vector<OverlayAction>& actions, const MouseState& mouse) {
    if (mouse.valid && (mouse.moved || mouse.leftClicked)) bar.keyboardFocus=false;
    for (auto action:actions) if (action==OverlayAction::NavLeft || action==OverlayAction::NavRight ||
        action==OverlayAction::Activate || action==OverlayAction::SaveSettings || action==OverlayAction::ResetDefault)
        bar.keyboardFocus=true;
}

int ModalKeyguideHighlightIndex(const ModalActionBar& bar, const MouseState& mouse) {
    if (!bar.keyboardFocus && mouse.valid) for (std::size_t i=0;i<bar.keyguides.size();++i)
        if (HitTestKeyguide(bar.keyguides[i],mouse.x,mouse.y)) return static_cast<int>(i);
    return bar.keyboardFocus ? bar.selectedButton : -1;
}

// [GameCSS] keyguide.css:317,327-329：目标改变时重新开始 150ms 线性展开，移出立即隐藏。
// [GameCSS] keyguide.css:317,327-329: target changes restart the 150ms linear reveal; leaving hides it immediately.
float UpdateKeyguideHighlight(int target, ULONGLONG now, int& previous, ULONGLONG& started) {
    if (target!=previous) { previous=target;started=now; }
    return target<0 ? 0.0f : std::clamp(static_cast<float>(now>=started ? now-started : 0)/150.0f,0.0f,1.0f);
}

void LayoutModalKeyguides(const UiTheme& theme, ModalActionBar& actions, const D2D1_RECT_F& panel) {
    // [GameCSS] templatecommon.css:2974,2977：60px 操作栏、40px 图标、相邻组 margin-left:25px。
    // [GameCSS] templatecommon.css:2974,2977: a 60px action strip, 40px icons and 25px between groups.
    float width = 0;
    for (const auto& key : actions.keyguides) width += MeasureKeyguideButton(theme,key);
    if (!actions.keyguides.empty()) width += 25.0f*(actions.keyguides.size()-1);
    float left = (panel.left+panel.right-width)*.5f;
    for (std::size_t i=0;i<actions.keyguides.size();++i) {
        auto& key=actions.keyguides[i];
        key.bounds={left,panel.bottom-50,left+MeasureKeyguideButton(theme,key),panel.bottom-10};
        actions.buttonBounds[i]=KeyguideContentBounds(key);
        key.holding=actions.holds[i].running;
        key.holdProgress=actions.holds[i].progress;
        left=key.bounds.right+25;
    }
}

void RenderKeyguideButton(const RenderContext& ctx, const KeyguideButton& kg, bool focused) {
    const bool hover = ctx.keyguidesInteractive && ctx.mouseValid && HitTestKeyguide(kg,ctx.mouseX,ctx.mouseY);
    focused=focused && ctx.keyguidesInteractive;
    const float cy = (kg.bounds.top + kg.bounds.bottom) * 0.5f;
    const auto icon = Layout::ComputeBottomKeyguideIconMetrics(kg.iconAtlas == AtlasId::Keyguide01, kg.iconSrc);
    // [GameCSS] cdcommon.css:369,371 宽键四边 margin:2px；templatecommon.css:519 的组右 margin:10px 不属于可见内容。
    // [GameCSS] cdcommon.css:369,371 give wide keys 2px margins; the group right margin of 10px in templatecommon.css:519 is outside visual content.
    const float iconLeft = kg.bounds.left + icon.margin;
    const D2D1_RECT_F iconRect = D2D1::RectF(iconLeft, cy - icon.height * 0.5f,
                                          iconLeft + icon.width, cy + icon.height * 0.5f);
    if (ctx.keyguidesInteractive && (hover || focused || kg.holding)) {
        // [GameHTML] keyguide.thtml:40-50：长按计时与悬停层独立，按下不能令已展开的高光消失后重播。
        // [GameHTML] keyguide.thtml:40-50: hold timing and hover layers are independent; pressing must not erase and restart an established highlight.
        const float holdAlpha=kg.holding ? std::min(1.0f,kg.holdProgress*kg.holdMs/150.0f) : 0.0f;
        const float anim=std::max(holdAlpha,(hover || focused) ? ctx.keyguideHoverAlpha : 0.0f);
        // [GameHTML] keyguide.thtml:49-50 高亮位于组内容内；templatecommon.css:519 外边距不参与高亮宽度。
        // [GameHTML] keyguide.thtml:49-50 places the highlight inside group content; templatecommon.css:519 excludes the margin from its width.
        DrawKeyguideHighlight(ctx, KeyguideContentBounds(kg), anim);
    }
    // [GameHTML] keyguide.thtml:40-46 Set/ResetProgressElementVisible 同时切换进度和底图；仅按住时显示。
    // [GameHTML] keyguide.thtml:40-46 Set/ResetProgressElementVisible toggles both fill and background; show them only while held.
    if (ctx.keyguidesInteractive && kg.holdMs && kg.holding) {
        OverlayAssets::Instance().DrawKeyProgress(ctx.dc,
            iconRect,
            kg.iconAtlas == AtlasId::Keyguide00, kg.holdProgress);
    }
    // [GameCSS] cdcommon.css:303,369,371：使用明确的 40×40 或 50×30 目标盒，不按图集比例重算或提前取整。
    // [GameCSS] cdcommon.css:303,369,371: draw the explicit 40x40 or 50x30 target box without recomputing the atlas aspect ratio or rounding before scaling.
    OverlayAssets::Instance().DrawKeyIconRegion(ctx.dc, kg.iconAtlas, kg.iconSrc, iconRect, 1.0f);
    // [GameCSS] templatecommon.css:556 .keyguide-label 左右 margin 各 5px；纵向仍沿用当前文字居中，基线不作猜测。
    // [GameCSS] templatecommon.css:556 .keyguide-label has 5px side margins; retain current vertical text centering without guessing a baseline.
    const D2D1_RECT_F textRect = D2D1::RectF(iconRect.right + icon.margin + Layout::kKeyguideLabelMargin, kg.bounds.top,
        kg.bounds.right - Layout::kKeyguideGroupRightMargin - Layout::kKeyguideLabelMargin, kg.bounds.bottom);
    // [GameHTML] keyguide.thtml:63；[GameCSS] cdcommon_font.css:19：标签保持 #f6f0f0 和 2px 阴影。
    // [GameHTML] keyguide.thtml:63; [GameCSS] cdcommon_font.css:19: labels retain #f6f0f0 and the 2px shadow.
    ctx.theme->DrawTextShadowed(ctx.dc, kg.label, ctx.theme->FormatKeyguide(), textRect, ctx.theme->White());
}

// 渲染第三层完全自绘页面（由 Mod 完全绘制画布，底部常驻显示返回按键提示）
// Renders the third-level custom page (canvas fully drawn by the mod, with persistent Back keyguide at the bottom)
void RenderCustomPage(const RenderContext& ctx) {
    const auto cp = ModRegistry::Instance().GetActiveCustomPage();
    if (!cp.active) return;

    // [GameCSS] settingsview.css 页面背景微光遮罩
    // [GameCSS] settingsview.css page background vignette overlay
    OverlayAssets::Instance().DrawSprite(
        ctx.dc, SpriteId::InkRow_Sheet,
        D2D1::RectF(Layout::kListLeft, Layout::kTabbarTop + Layout::kTabbarHeight + 10.0f,
                    ctx.viewport.DecoVerX() - 10.0f, ctx.viewport.KeyguideY() - 16.0f),
        0.95f);

    CrimsonCustomRenderContext crCtx{};
    crCtx.d2d1_render_target = ctx.dc;
    crCtx.dwrite_factory = ctx.theme->GetDWriteFactory();
    crCtx.left = Layout::kListLeft + 20.0f;
    crCtx.top = Layout::kTabbarTop + Layout::kTabbarHeight + 20.0f;
    crCtx.right = ctx.viewport.DecoVerX() - 20.0f;
    crCtx.bottom = ctx.viewport.KeyguideY() - 26.0f;
    crCtx.mouse_x = ctx.mouseX;
    crCtx.mouse_y = ctx.mouseY;
    crCtx.focused = 1;
    crCtx.hovered = 1;
    crCtx.input_device = (ctx.device == InputDevice::Gamepad ? 1 : 0);
    crCtx.lang_code = ctx.langCode.c_str();

    ModRegistry::Instance().RenderCustomPage(crCtx);
}

// 绘制游戏原生 ModalMessageView 宽幅横带模态底板（对齐 modalmessage.thtml + templatecommon.css:2849-2968，零逐帧 COM 分配）
// Draws the native ModalMessageView wide horizontal ribbon modal chrome (aligned with modalmessage.thtml + templatecommon.css:2849-2968, zero per-frame COM allocation)
// [GameCSS] cdcommon.css:28 .npc-menu-modal-dimmed：模态栈共用一层遮罩，避免每层淡入导致亮度反复变化。
// [GameCSS] cdcommon.css:28 .npc-menu-modal-dimmed: one backdrop per modal stack avoids brightness changes from repeated dimming.
void RenderModalBackdrop(const RenderContext& ctx, float alpha) {
    const auto& vp = ctx.viewport;
    const D2D1_RECT_F bounds{-vp.originX / vp.scale, -vp.originY / vp.scale,
                            (vp.screenW - vp.originX) / vp.scale, vp.ContentHeight()};
    ctx.dc->FillRectangle(bounds, ctx.theme->BrushByColor(D2D1::ColorF(25.0f/255, 32.0f/255, 33.0f/255, 0.9f * alpha)));
}

void DrawNativeModalRibbon(const RenderContext& ctx, const D2D1_RECT_F& pb, bool drawMiddleDivider, float actionBarH = 60.0f) {
    // [GameHTML] modalmessage.thtml:18-26；[GameCSS] templatecommon.css:2856,2962-2967：原纹理、multiply 着色及两端遮罩。
    // [GameHTML] modalmessage.thtml:18-26; [GameCSS] templatecommon.css:2856,2962-2967: original textures, multiply tints and edge masks.
    auto& assets = OverlayAssets::Instance();
    using Surface = OverlayAssets::NativeGlow;
    const float cx = (pb.left + pb.right) * .5f;
    assets.DrawNativeGlow(ctx.dc, Surface::ModalBackground, pb, shader::NativeTextureOpacity(.9f,1));
    const float opacity = shader::NativeTextureOpacity(.05f,1);
    assets.DrawNativeGlow(ctx.dc, Surface::ModalDotsTop, {cx-350,pb.top+3,cx+350,pb.top+5}, opacity);
    const float dotRight = pb.right-110-225;
    assets.DrawNativeGlow(ctx.dc, Surface::ModalDotsBottom, {dotRight-450,pb.bottom-5,dotRight,pb.bottom-3}, opacity);
    assets.DrawNativeGlow(ctx.dc, Surface::ModalLine, {cx-550,pb.top,cx+550,pb.top+1}, opacity);
    if (drawMiddleDivider) assets.DrawNativeGlow(ctx.dc, Surface::ModalLine,
        {cx-525,pb.bottom-actionBarH+1,cx+525,pb.bottom-actionBarH+2}, opacity);
    assets.DrawNativeGlow(ctx.dc, Surface::ModalLine, {cx-550,pb.bottom-1,cx+550,pb.bottom}, opacity);
}

// [GameHTML] modalmessage.thtml:28-60；[GameCSS] templatecommon.css:2857,2865,3167：标题、正文和操作栏共用结构。
// [GameHTML] modalmessage.thtml:28-60; [GameCSS] templatecommon.css:2857,2865,3167: share title, message and action-strip structure.
// [GameHTML] modalmessage.thtml:28-60；[GameCSS] templatecommon.css:2849,2857,2865,2974：菜单与独立模组弹窗共享布局。
// [GameHTML] modalmessage.thtml:28-60; [GameCSS] templatecommon.css:2849,2857,2865,2974: share layout between menu and standalone mod dialogs.
void LayoutMessageModal(UiTheme& theme, const ViewportMetrics& vp, InputDevice dev,
    ModalActionBar& bar, D2D1_RECT_F& panel, const std::string& message,
    const std::vector<std::string>& labels, bool savePrompt) {
        float messageH = 30;
        if (auto* layout=theme.AcquireTextLayout(Utf8ToWide(message),theme.FormatModalBody(),600,vp.ContentHeight()-180)) {
            DWRITE_TEXT_METRICS metrics{};
            if (SUCCEEDED(layout->GetMetrics(&metrics))) messageH=std::max(30.0f,30.0f*metrics.lineCount);
            layout->Release();
        }
        const float height=20+30+15+messageH+15+60;
        const float cx=vp.viewW*.5f, top=(vp.ContentHeight()-height)*.5f;
        panel={cx-550,top,cx+550,top+height};
        bar.keyguides.clear();
        for (std::size_t i=0;i<labels.size();++i) {
            const bool pad=dev==InputDevice::Gamepad;
            // [GameHTML] settingsview.html:222-224 #OptionPresetKeyguideApplySet：保存提示显示与实际应用动作一致的 A 图标。
            // [GameHTML] settingsview.html:222-224 #OptionPresetKeyguideApplySet: show A for the save prompt to match its apply action.
            const auto icon=pad ? PadIconRectForBit(i==labels.size()-1 ? 13 : savePrompt ? (i==0 ? 12 : 15) : 12)
                : KeyIconRectForVK(i==labels.size()-1 ? VK_ESCAPE : savePrompt ? (i==0 ? VK_SPACE : 'R') : VK_RETURN);
            KeyguideButton key;
            key.iconAtlas=pad ? AtlasId::Keyguide00 : AtlasId::Keyguide01;
            key.iconSrc={icon.x,icon.y,icon.x+icon.w,icon.y+icon.h};
            key.label=Utf8ToWide(labels[i]);
            key.action=i==labels.size()-1 ? OverlayAction::BackOrClose : savePrompt ? (i==0 ? OverlayAction::SaveSettings : OverlayAction::ResetDefault) : OverlayAction::Activate;
            // [GameHTML] modalmessage.thtml:126,207：破坏性确认用 1 秒；保存沿用 keyguide.thtml:530 的半秒档位。
            // [GameHTML] modalmessage.thtml:126,207: destructive confirmation uses one second; saving reuses keyguide.thtml:530's half-second duration.
            key.holdMs=i==labels.size()-1 ? 0 : savePrompt && i==0 ? kSaveHoldMs : kResetHoldMs;
            bar.keyguides.push_back(std::move(key));
        }
        Widgets::LayoutModalKeyguides(theme,bar,panel);
}

void RenderMessageModal(const RenderContext& ctx, const ModalActionBar& actions, const D2D1_RECT_F& panel,
                        const std::wstring& title, const std::wstring& message) {
    DrawNativeModalRibbon(ctx,panel,true);
    const float cx=(panel.left+panel.right)*.5f;
    ctx.theme->DrawTextShadowed(ctx.dc,title,ctx.theme->FormatModalTitle(),
        {cx-550,panel.top+20,cx+550,panel.top+50},ctx.theme->Yellow());
    ctx.theme->DrawTextShadowed(ctx.dc,message,ctx.theme->FormatModalBody(),
        {cx-300,panel.top+65,cx+300,panel.bottom-75},ctx.theme->White());
    auto actionContext=ctx;
    actionContext.keyguideHoverAlpha=ctx.modalBtnAlpha;
    // [GameHTML] keyguide.thtml:50 .keyguide-hover：只绘制当前输入方式对应的一个目标，避免鼠标与旧焦点同时高亮。
    // [GameHTML] keyguide.thtml:50 .keyguide-hover: draw one target for the current input mode, avoiding simultaneous pointer and stale focus highlights.
    MouseState mouse{};mouse.valid=ctx.mouseValid;mouse.x=ctx.mouseX;mouse.y=ctx.mouseY;
    const int highlighted=ModalKeyguideHighlightIndex(actions,mouse);
    actionContext.mouseValid=false;
    for (std::size_t i=0;i<actions.keyguides.size();++i)
        RenderKeyguideButton(actionContext,actions.keyguides[i],highlighted==static_cast<int>(i));
}

void RenderSavePromptModal(const RenderContext& ctx) {
    const auto& modal=ctx.model->savePrompt;
    if (!modal.active) return;
    RenderMessageModal(ctx,modal,modal.panelBounds,
        Utf8ToWide(I18nManager::Instance().GetText("cmm_prompt_unsaved_title","Unsaved Changes")),
        Utf8ToWide(I18nManager::Instance().GetText("cmm_prompt_unsaved_body","You have unsaved changes. Do you want to save them before leaving?")));
}

// 渲染手柄虚拟键盘：对齐游戏原生深色面板、实时输入预览框与原版金框按键网格
// Renders the gamepad virtual keyboard: aligned with game-native dark panel, live input preview bar and native gold-framed key grid
// [GameCSS] cdcommon.css:86-92 .builtin_editbox；外部自定义外观只覆盖绘制参数，输入与滚动仍走统一引擎。
// [GameCSS] cdcommon.css:86-92 .builtin_editbox; custom appearance overrides rendering parameters while input and scrolling use the shared engine.
void RenderExternalTextEditor(const RenderContext& ctx, const ExternalTextEditor& editor) {
    auto brush = [&](CrimsonColorRGBA c) { return ctx.theme->BrushByColor(D2D1::ColorF(c.r / 255.0f, c.g / 255.0f, c.b / 255.0f, c.a / 255.0f)); };
    ctx.dc->FillRectangle(editor.bounds, brush(editor.style.background_color));
    if (editor.style.border_width > 0) ctx.dc->DrawRectangle(editor.bounds, brush(editor.style.border_color), editor.style.border_width);
    DrawUnifiedTextField(ctx, editor.textBounds, editor.editor.text, editor.editor.caret, editor.editor.anchor,
                         editor.multiline, &ctx.model->EditScroll().y);
}

void RenderVirtualKeyboard(const RenderContext& ctx) {
    const auto& vk = ctx.model->virtualKeyboard;
    if (!vk.active || !ctx.model->isEditingText) return;
    const auto inputMethods = TsfImeManager::Instance().GetInputMethods();
    // [GameCSS] cdcommon.css:86-92 .builtin_editbox：深灰底、边线与聚焦橙色；几何遵循用户要求的全宽贴底键盘。
    // [GameCSS] cdcommon.css:86-92 .builtin_editbox: dark gray fill, border and orange focus; geometry follows the requested full-width dock.
    ctx.dc->FillRectangle(vk.panelBounds, ctx.theme->Backdrop());
    ctx.dc->DrawLine({vk.panelBounds.left, vk.panelBounds.top}, {vk.panelBounds.right, vk.panelBounds.top}, ctx.theme->EditBorder(), 1.0f);
    int row = -1, col = 0;
    for (const auto& key : vk.keys) {
        if (row != key.row) { row = key.row; col = 0; }
        const bool focused = ctx.device == InputDevice::Gamepad && row == vk.selectedRow && col == vk.selectedCol;
        ++col;
        const bool hover = ctx.mouseValid && PointInRect(ctx.mouseX, ctx.mouseY, key.bounds);
        const bool active = (key.kind == VirtualKeyKind::Shift && vk.shiftOn) || (key.kind == VirtualKeyKind::Control && vk.controlOn) ||
            (key.kind == VirtualKeyKind::ToggleIme && vk.choosingInputMethod) ||
            (key.kind == VirtualKeyKind::InputMethod && std::any_of(inputMethods.begin(), inputMethods.end(),
                [&](const auto& method) { return method.id == key.candidateIndex && method.active; })) ||
            (key.kind == VirtualKeyKind::Candidate && key.candidateIndex == ctx.model->imeCandidates.pageStart + ctx.model->imeCandidates.selectedInPage);
        // [GameCSS] settingsview.css:64-67 独立按键采用水墨按钮底与金色焦点框；功能符号为用户要求的原创贴图。
        // [GameCSS] settingsview.css:64-67 individual keys use ink button backgrounds and gold focus borders; function symbols are original requested textures.
        DisplayRow keyRow{};
        keyRow.bounds = key.bounds;
        RenderRowBackground(ctx, keyRow, focused || active, hover);
        // [GameCSS] cdcommon_font.css:40 .font-text-caption-white；用户参考中的数字副标签放在字母键左上角。
        // [GameCSS] cdcommon_font.css:40 .font-text-caption-white; place user-reference digit legends in each letter key's top-left corner.
        if (!key.alternateText.empty() && key.alternateText != " ") {
            const D2D1_RECT_F label{key.bounds.left + 8, key.bounds.top + 2, key.bounds.left + 32, key.bounds.top + 24};
            ctx.theme->DrawTextShadowed(ctx.dc, Utf8ToWide(key.alternateText), ctx.theme->FormatVersion(), label,
                focused || active || hover ? ctx.theme->Gold() : ctx.theme->TextDim());
        }
        // [GameCSS] settingsview.css:40-45：聚焦与悬停文字使用与功能图标相同的金色。
        // [GameCSS] settingsview.css:40-45: focused and hovered labels use the same gold as function icons.
        ID2D1Brush* keyText = focused || active || hover ? ctx.theme->Gold() : ctx.theme->White();
        SpriteId icon = SpriteId::None;
        switch (key.kind) {
            case VirtualKeyKind::Shift: icon = SpriteId::Function_Shift; break;
            case VirtualKeyKind::Space: icon = SpriteId::Function_Space; break;
            case VirtualKeyKind::Backspace: icon = SpriteId::Function_Backspace; break;
            case VirtualKeyKind::Newline: icon = SpriteId::Function_Newline; break;
            case VirtualKeyKind::Clear: icon = SpriteId::Function_Clear; break;
            default: break;
        }
        if (key.kind == VirtualKeyKind::PreviousCandidatePage || key.kind == VirtualKeyKind::NextCandidatePage ||
            key.kind == VirtualKeyKind::PreviousInputMethodPage || key.kind == VirtualKeyKind::NextInputMethodPage) {
            // [GameHTML] keyguide.thtml:49-63；[GameCSS] keyguide.css:96：翻页提示使用真实设备图集，禁止用字符模拟按键。
            // [GameHTML] keyguide.thtml:49-63; [GameCSS] keyguide.css:96: paging hints use the active device's atlas rather than text imitating keys.
            const bool previous = key.kind == VirtualKeyKind::PreviousCandidatePage || key.kind == VirtualKeyKind::PreviousInputMethodPage;
            const bool gamepad = ctx.device == InputDevice::Gamepad;
            const auto source = gamepad ? PadIconRectForBit(previous ? 8 : 9) : KeyIconRectForVK(previous ? VK_PRIOR : VK_NEXT);
            const float height = 27.0f;
            const float width = height * source.w / source.h;
            DrawKeyIconFitted(ctx.dc, gamepad ? AtlasId::Keyguide00 : AtlasId::Keyguide01,
                {source.x, source.y, source.x + source.w, source.y + source.h},
                (key.bounds.left + key.bounds.right - width) * 0.5f, (key.bounds.top + key.bounds.bottom) * 0.5f,
                height, 1.0f, nullptr);
        } else if (key.kind == VirtualKeyKind::MoveLeft || key.kind == VirtualKeyKind::MoveRight) {
            // [GameCSS] keyguide.css:96 的 27px 图标尺度；用户要求用自绘线条替代字体箭头。
            // [GameCSS] keyguide.css:96 uses 27px icons; user-requested line drawing replaces font arrows.
            const float centerX = (key.bounds.left + key.bounds.right) * 0.5f;
            const float centerY = (key.bounds.top + key.bounds.bottom) * 0.5f;
            const float direction = key.kind == VirtualKeyKind::MoveLeft ? -1.0f : 1.0f;
            auto* brush = keyText;
            ctx.dc->DrawLine({centerX - direction * 11, centerY}, {centerX + direction * 11, centerY}, brush, 1.5f);
            ctx.dc->DrawLine({centerX + direction * 11, centerY}, {centerX + direction * 4, centerY - 7}, brush, 1.5f);
            ctx.dc->DrawLine({centerX + direction * 11, centerY}, {centerX + direction * 4, centerY + 7}, brush, 1.5f);
        } else if (key.kind == VirtualKeyKind::ToggleIme) {
            // [GameCSS] keyguide.css:96 的 27px 图标尺度；用户要求多语言入口，地球键展开系统输入法名称列表。
            // [GameCSS] keyguide.css:96 uses 27px icons; the requested multilingual globe key opens the list of system input method names.
            const auto center = D2D1::Point2F((key.bounds.left + key.bounds.right) * 0.5f, (key.bounds.top + key.bounds.bottom) * 0.5f);
            ctx.dc->DrawEllipse(D2D1::Ellipse(center, 12, 12), keyText, 1.5f);
            ctx.dc->DrawEllipse(D2D1::Ellipse(center, 5, 12), keyText, 1.5f);
            ctx.dc->DrawLine({center.x - 12, center.y}, {center.x + 12, center.y}, keyText, 1.5f);
        } else if (icon == SpriteId::None) {
            // [GameCSS] settingsview.css:68 .setting-button-item-name 保留文字留白；系统名称用原生按键提示字号，候选按用户要求左对齐且保留原候选条 8px 留白。
            // [GameCSS] settingsview.css:68 .setting-button-item-name retains label spacing; system names use native keyguide type, while requested candidates align left with the strip's existing 8px inset.
            auto textBounds = key.bounds;
            auto* format = ctx.theme->FormatValue();
            if (key.kind == VirtualKeyKind::InputMethod) { textBounds.left += 10; textBounds.right -= 10; }
            if (key.kind == VirtualKeyKind::InputMethod) format = ctx.theme->FormatKeyguide();
            if (key.kind == VirtualKeyKind::Candidate) { textBounds.left += 8; textBounds.right -= 8; format = ctx.theme->FormatValueLeft(); }
            ctx.dc->PushAxisAlignedClip(key.bounds, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
            ctx.theme->DrawTextShadowed(ctx.dc, key.label, format, textBounds, keyText);
            ctx.dc->PopAxisAlignedClip();
        } else {
            // [GameCSS] keyguide.css:96,393 参考 27px 图标及 5px 间距，功能名与图标整体居中。
            // [GameCSS] keyguide.css:96,393 references 27px icons and a 5px gap, centering symbol and function name together.
            const float width = key.bounds.right - key.bounds.left;
            const float labelW = ctx.theme->MeasureTextWidth(key.label, ctx.theme->FormatKeyguide(), std::max(1.0f, width - 52.0f));
            const float left = (key.bounds.left + key.bounds.right - labelW - 32.0f) * 0.5f;
            DrawFunctionIcon(ctx, icon, {left, key.bounds.top, left + 27.0f, key.bounds.bottom}, focused || hover || active);
            ctx.theme->DrawTextShadowed(ctx.dc, key.label, ctx.theme->FormatKeyguide(),
                {left + 32.0f, key.bounds.top, key.bounds.right - 10.0f, key.bounds.bottom}, keyText);
        }
    }
}

// [GameCSS] cdcommon_font.css:26 .font-text-minor-white；按用户要求以实际字宽排列，16px 留白沿用候选条，首项可独占可用宽度。
// [GameCSS] cdcommon_font.css:26 .font-text-minor-white; requested content sizing retains the strip's 16px spacing and lets the first item occupy all available width.
std::vector<ImeCandidateItem> LayoutImeCandidates(const UiTheme& theme, const ImeCandidateSnapshot& candidates,
                                                 float availableWidth, bool numbered, float gap) {
    std::vector<ImeCandidateItem> items;
    if (!candidates.visible || availableWidth <= 0) return items;
    items.reserve(candidates.candidates.size());
    for (std::size_t i = 0; i < candidates.candidates.size(); ++i) {
        auto label = Utf8ToWide(candidates.candidates[i]);
        if (numbered) label = std::to_wstring(i + 1) + L". " + label;
        const float width = std::ceil(theme.MeasureTextWidth(label, theme.FormatValueLeft(), availableWidth) + 16.0f);
        items.push_back({std::move(label), width, candidates.pageStart + static_cast<std::uint32_t>(i)});
    }
    // 仅在选中项超出可见范围时向后移动起点，不为后续候选压缩前面的长词。
    // Move the start only to reveal the selection; never shrink earlier long candidates to make room for later ones.
    std::size_t first = 0;
    float selectedWidth = 0;
    for (std::size_t i = 0; i < items.size() && i <= candidates.selectedInPage; ++i)
        selectedWidth += items[i].width + (i ? gap : 0);
    while (first < candidates.selectedInPage && first < items.size() && selectedWidth > availableWidth)
        selectedWidth -= items[first++].width + gap;
    items.erase(items.begin(), items.begin() + first);
    float usedWidth = 0;
    std::size_t count = 0;
    for (auto& item : items) {
        if (count && usedWidth + gap + item.width > availableWidth) break;
        item.width = std::min(item.width, availableWidth);
        usedWidth += (count ? gap : 0) + item.width;
        ++count;
    }
    items.resize(count);
    return items;
}

// 渲染光标附近的候选条，宽度随内容增长至视口边界。
// Render the candidate strip near the caret, growing with its contents up to the viewport edge.
void RenderImeCandidatePopup(const RenderContext& ctx) {
    ctx.model->imeCandidateHits.clear();
    if (!ctx.model->isEditingText || ctx.model->virtualKeyboard.active) return;
    const auto& cand = ctx.model->imeCandidates;
    const auto& vp = ctx.viewport;
    // [GameCSS] cdcommon.css:88-92 .builtin_editbox 颜色；按用户要求保持无外边框与零外层留白，去掉页码与固定宽度上限。
    // [GameCSS] cdcommon.css:88-92 .builtin_editbox colors; retain the requested borderless, unpadded strip and remove page counts and fixed width caps.
    // [GameCSS] gamecommon.css:9 .fit-all；保留现有视口边缘 24px 安全距离与 30px 候选行高，内容可使用其余全部宽度。
    // [GameCSS] gamecommon.css:9 .fit-all; retain the existing 24px viewport inset and 30px candidate height, allowing contents to use all remaining width.
    const float candH = 30.0f;
    const auto items = LayoutImeCandidates(*ctx.theme, cand, vp.viewW - 48.0f, true);
    if (items.empty()) return;
    float boxW = 0;
    for (const auto& item : items) boxW += item.width;
    // [GameCSS] cdcommon.css:95 .builtin_text_caret；沿用光标锚点与 8px 间距，底部空间不足时显示于光标上方。
    // [GameCSS] cdcommon.css:95 .builtin_text_caret; retain the caret anchor and 8px gap, placing the strip above the caret if it would overflow below.
    const float left = std::clamp(ctx.model->imeCaretDesignX - 10.0f, 24.0f, std::max(24.0f, vp.viewW - boxW - 24.0f));
    float top = ctx.model->imeCaretDesignY + ctx.model->imeCaretDesignH + 8.0f;
    if (top + candH > vp.ContentHeight() - 24.0f)
        top = std::max(24.0f, ctx.model->imeCaretDesignY - candH - 8.0f);
    const D2D1_RECT_F box{std::floor(left), std::floor(top), std::floor(left) + boxW, std::floor(top) + candH};
    ctx.dc->FillRectangle(box, ctx.theme->EditBg());
    ctx.dc->PushAxisAlignedClip(box, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    float x = box.left;
    for (const auto& item : items) {
        const D2D1_RECT_F bounds{x, box.top, x + item.width, box.bottom};
        ctx.model->imeCandidateHits.push_back({bounds, item.index});
        const bool selected = item.index == cand.pageStart + cand.selectedInPage;
        const bool hover = ctx.mouseValid && PointInRect(ctx.mouseX, ctx.mouseY, bounds);
        if (selected || hover) ctx.dc->FillRectangle(bounds, ctx.theme->EditSelection());
        // [GameCSS] cdcommon_font.css:26,28 正文与选中金色；保留候选条的 8px 左内边距，超长首项只在视口边缘裁切。
        // [GameCSS] cdcommon_font.css:26,28 normal and selected gold text; retain the strip's 8px left inset and clip an oversized first item only at the viewport edge.
        const D2D1_RECT_F textBounds{bounds.left + 8.0f, bounds.top, bounds.right - 8.0f, bounds.bottom};
        ctx.theme->DrawTextShadowed(ctx.dc, item.label, ctx.theme->FormatValueLeft(), textBounds,
                                   selected ? ctx.theme->Gold() : ctx.theme->White());
        x = bounds.right;
    }
    ctx.dc->PopAxisAlignedClip();
}

// [GameHTML] settingsview.html:270 #SettingOptionDesc 的 17px 说明字体；面板沿用弹窗遮罩底色与详情区金色渐隐线。
// [GameHTML] settingsview.html:270 #SettingOptionDesc 17px caption font; the panel reuses the modal backdrop tint and the details area's gold fade line.
namespace {
constexpr float kTooltipMaxTextWidth = 420.0f;
constexpr float kTooltipPadX = 16.0f;
constexpr float kTooltipPadY = 10.0f;
constexpr float kTooltipGap = 8.0f;
constexpr float kTooltipMargin = 16.0f;
}

D2D1_RECT_F LayoutRowTooltip(const RenderContext& ctx, float textWidth, float textHeight) {
    const auto& tip = ctx.model->tooltip;
    const auto& vp = ctx.viewport;
    // 可见区域换算到设计坐标：超宽或窄屏的居中留边也可放置提示。
    // Convert the visible area to design coordinates so centered letterbox margins can also hold the tooltip.
    const float left = -vp.originX / vp.scale + kTooltipMargin;
    const float top = -vp.originY / vp.scale + kTooltipMargin;
    const float right = (vp.screenW - vp.originX) / vp.scale - kTooltipMargin;
    const float bottom = std::min((vp.screenH - vp.originY) / vp.scale, vp.ContentHeight()) - kTooltipMargin;
    const float w = textWidth + kTooltipPadX * 2.0f, h = textHeight + kTooltipPadY * 2.0f;
    float x = 0, y = 0;
    if (tip.pointer) {
        // 光标精灵为 32px：默认放在光标右下方，越界时翻转到左侧或上方。
        // The cursor sprite is 32px: place below-right of it by default, flipping left or above when it would overflow.
        x = tip.anchorX + 16.0f;
        y = tip.anchorY + 32.0f + kTooltipGap * 0.5f;
        if (x + w > right) x = tip.anchorX - w - kTooltipGap;
        if (y + h > bottom) y = tip.anchorY - h - kTooltipGap;
    } else {
        const auto& row = ctx.model->rows[tip.rowIndex];
        x = row.bounds.left + row.TitleTextInset();
        y = row.bounds.bottom + kTooltipGap;
        if (y + h > bottom) y = row.bounds.top - h - kTooltipGap;
    }
    x = std::max(left, std::min(x, right - w));
    y = std::max(top, std::min(y, bottom - h));
    return D2D1::RectF(std::floor(x), std::floor(y), std::floor(x) + std::ceil(w), std::floor(y) + std::ceil(h));
}

void RenderRowTooltip(const RenderContext& ctx) {
    const auto& tip = ctx.model->tooltip;
    if (!tip.Visible() || tip.rowIndex >= ctx.model->rows.size()) return;
    const auto& row = ctx.model->rows[tip.rowIndex];
    const float opacity = tip.Opacity(ctx.frameTick);
    if (row.item.tooltip.empty() || opacity <= 0.0f) return;
    auto* format = ctx.theme->FormatDescBody();
    if (!format) return;
    const std::wstring text = Utf8ToWide(row.item.tooltip);
    // 按最大宽度换行后收缩到实际最长行，短提示不会撑出固定宽度的空白面板。
    // Wrap at the maximum width, then shrink to the longest line so short hints do not leave a fixed-width empty panel.
    float textW = kTooltipMaxTextWidth, textH = format->GetFontSize() * 1.4f;
    if (auto* layout = ctx.theme->AcquireTextLayout(text, format, kTooltipMaxTextWidth, ctx.viewport.viewH)) {
        DWRITE_TEXT_METRICS metrics{};
        if (SUCCEEDED(layout->GetMetrics(&metrics))) {
            textW = std::min(kTooltipMaxTextWidth, std::ceil(metrics.widthIncludingTrailingWhitespace) + 1.0f);
            textH = std::ceil(metrics.height);
        }
        layout->Release();
    }
    const D2D1_RECT_F box = LayoutRowTooltip(ctx, textW, textH);
    const bool fading = opacity < 0.999f;
    if (fading) {
        D2D1_LAYER_PARAMETERS lp{};
        lp.contentBounds = box;
        lp.maskAntialiasMode = D2D1_ANTIALIAS_MODE_PER_PRIMITIVE;
        lp.opacity = opacity;
        ctx.dc->PushLayer(lp, nullptr);
    }
    ctx.dc->FillRectangle(box, ctx.theme->BrushByColor(D2D1::ColorF(25.0f / 255, 32.0f / 255, 33.0f / 255, 0.94f)));
    ctx.dc->DrawRectangle(D2D1::RectF(box.left + 0.5f, box.top + 0.5f, box.right - 0.5f, box.bottom - 0.5f), ctx.theme->DecoLine(), 1.0f);
    ctx.theme->DrawHorizontalFadeLine(ctx.dc, box.left, box.top, box.right - box.left, 1.0f,
                                      D2D1::ColorF(249.0f / 255.0f, 213.0f / 255.0f, 152.0f / 255.0f, 0.42f));
    const D2D1_RECT_F textBounds{box.left + kTooltipPadX, box.top + kTooltipPadY,
                                 box.left + kTooltipPadX + textW, box.top + kTooltipPadY + textH + 2.0f};
    ctx.theme->DrawTextShadowed(ctx.dc, text, format, textBounds, ctx.theme->White());
    if (fading) ctx.dc->PopLayer();
}

// 渲染完整虚拟手柄面板：原生按钮图标、双摇杆方向和按下均可测试。
// Render the complete virtual controller: native button icons, both stick directions and stick presses can be tested.
void RenderVirtualGamepad(const RenderContext& ctx) {
    const auto& gp = ctx.model->virtualGamepad;
    if (!gp.active || gp.buttons.empty()) return;

    const D2D1_RECT_F& pb = gp.panelBounds;
    // [GameCSS] cdcommon.css:28 & settingsview.css:57 深炭黑半透明测试面板底板与细暗金框
    // [GameCSS] cdcommon.css:28 & settingsview.css:57 dark charcoal translucent panel backplate with subtle dark-gold border
    ID2D1SolidColorBrush* bg = ctx.theme->BrushByColor(D2D1::ColorF(0x16 / 255.0f, 0x16 / 255.0f, 0x15 / 255.0f, 0.90f));
    if (bg) {
        ctx.dc->FillRoundedRectangle(D2D1::RoundedRect(pb, 4.0f, 4.0f), bg);
    }
    if (ctx.theme->GoldDim()) {
        ctx.dc->DrawRoundedRectangle(D2D1::RoundedRect(pb, 4.0f, 4.0f), ctx.theme->GoldDim(), 1.2f);
    }

    for (const auto& btn : gp.buttons) {
        const bool hovered = PointInRect(ctx.mouseX, ctx.mouseY, btn.bounds);
        ID2D1SolidColorBrush* bbg = ctx.theme->BrushByColor(
            hovered
                ? D2D1::ColorF(0x3a / 255.0f, 0x33 / 255.0f, 0x26 / 255.0f, 0.95f)
                : D2D1::ColorF(0x25 / 255.0f, 0x24 / 255.0f, 0x23 / 255.0f, 0.88f));
        if (bbg) {
            ctx.dc->FillRoundedRectangle(D2D1::RoundedRect(btn.bounds, 4.0f, 4.0f), bbg);
        }
        ID2D1Brush* border = hovered ? static_cast<ID2D1Brush*>(ctx.theme->Gold())
                                     : static_cast<ID2D1Brush*>(ctx.theme->GoldDim());
        if (border) {
            ctx.dc->DrawRoundedRectangle(D2D1::RoundedRect(btn.bounds, 4.0f, 4.0f), border, hovered ? 2.0f : 1.0f);
        }

        const KeyIconRect kr = PadIconRectForBit(btn.padIconBit);
        if (kr.valid) {
            const float iconH = std::min(32.0f, (btn.bounds.bottom - btn.bounds.top) - 6.0f);
            const float iconW = iconH * (kr.w / std::max(1.0f, kr.h));
            const float cx = (btn.bounds.left + btn.bounds.right) * 0.5f;
            const float cy = (btn.bounds.top + btn.bounds.bottom) * 0.5f;
            DrawKeyIconFitted(ctx.dc, AtlasId::Keyguide00,
                              D2D1::RectF(kr.x, kr.y, kr.x + kr.w, kr.y + kr.h),
                              cx - iconW * 0.5f, cy, iconH, hovered ? 1.0f : 0.88f, nullptr);
            if (btn.leftX || btn.leftY || btn.rightX || btn.rightY) {
                // [GameCSS] keyguide.css:96 的原生图标尺度；用户要求的摇杆方向以自绘箭头标在图标右上方。
                // [GameCSS] keyguide.css:96 native icon sizing; mark the requested stick direction with a drawn arrow at the top-right.
                const float dx = (btn.leftX + btn.rightX) > 0 ? 1.0f : (btn.leftX + btn.rightX) < 0 ? -1.0f : 0.0f;
                const float dy = (btn.leftY + btn.rightY) > 0 ? -1.0f : (btn.leftY + btn.rightY) < 0 ? 1.0f : 0.0f;
                const D2D1_POINT_2F tip{btn.bounds.right-7+dx*4, btn.bounds.top+7+dy*4};
                auto* arrow = hovered ? ctx.theme->Gold() : ctx.theme->White();
                ctx.dc->DrawLine({tip.x-dx*8,tip.y-dy*8},tip,arrow,1.5f);
                ctx.dc->DrawLine({tip.x-dx*4-dy*3,tip.y-dy*4+dx*3},tip,arrow,1.5f);
                ctx.dc->DrawLine({tip.x-dx*4+dy*3,tip.y-dy*4-dx*3},tip,arrow,1.5f);
            }
        }
    }
}

// 渲染居中弹窗式设置搜索面板（对齐游戏原生 ModalMessageView 噪点横带与点状装饰线风格，复用统一输入框框架）
// Renders the centered settings search modal (aligned with native ModalMessageView noise ribbon & dotted rules, using unified text field)
void RenderSearchBar(const RenderContext& ctx) {
    const auto& sb = ctx.model->search;
    if (!sb.active) return;

    const D2D1_RECT_F& pb = sb.panelBounds;
    const float panelW = pb.right - pb.left;
    // [GameCSS] templatecommon.css:2971-2977 .modal-message-keyguide-section：搜索复用 60px 操作区及原生按键组。
    // [GameCSS] templatecommon.css:2971-2977 .modal-message-keyguide-section: search shares the 60px action area and native keyguide group.
    DrawNativeModalRibbon(ctx, pb, true);

    // 1. 顶部统一搜索输入槽（游戏原生水墨斜纹槽 + 金色底部渐隐线，无生硬四边线框）
    // 1. Top unified search input well (game-native ink/diagonal well + gold bottom fade rule, no harsh wireframe box)
    const D2D1_RECT_F& ib = sb.barBounds;
    DrawNativeInputWell(ctx, ib, sb.editing);

    const D2D1_RECT_F tr = sb.TextBounds();
    const std::wstring ph = Utf8ToWide(I18nManager::Instance().GetText("cmm_search_placeholder", "Search..."));
    DrawUnifiedTextField(ctx, tr, ctx.model->Editor().text, ctx.model->Editor().caret, ctx.model->Editor().anchor, false, nullptr, ph);

    ctx.theme->DrawHorizontalFadeLine(ctx.dc, pb.left + 20.0f, ib.bottom + 12.0f, panelW - 40.0f, 1.0f,
                                      D2D1::ColorF(246.0f / 255.0f, 240.0f / 255.0f, 240.0f / 255.0f, 0.16f));

    // 2. 搜索结果列表（上下键或鼠标选择，回车/点击直达跳转）
    // 2. Search results list (Up/Down or mouse select; Enter/click jumps straight to target)
    const D2D1_RECT_F& lb = sb.listBounds;
    ctx.dc->PushAxisAlignedClip(lb, D2D1_ANTIALIAS_MODE_ALIASED);
    if (sb.results.empty()) {
        const std::wstring emptyW = Utf8ToWide(I18nManager::Instance().GetText("cmm_val_empty", "(Empty)"));
        ctx.theme->DrawTextShadowed(ctx.dc, emptyW, ctx.theme->FormatValue(), lb, ctx.theme->TextDim());
    } else {
        for (std::size_t i = 0; i < sb.results.size(); ++i) {
            const auto& r = sb.results[i];
            if (r.bounds.bottom <= lb.top || r.bounds.top >= lb.bottom) continue;
            const bool sel = (i == sb.selectedResult);
            const bool hov = PointInRect(ctx.mouseX, ctx.mouseY, r.bounds);
            DisplayRow fakeRow{};
            fakeRow.bounds = r.bounds;
            RenderRowBackground(ctx, fakeRow, sel, hov);
            const D2D1_RECT_F titleR = D2D1::RectF(r.bounds.left + 20.0f, r.bounds.top, r.bounds.right - 200.0f, r.bounds.bottom);
            ctx.theme->DrawTextShadowed(ctx.dc, Utf8ToWide(r.title_utf8), ctx.theme->FormatItem(), titleR,
                                        sel ? static_cast<ID2D1Brush*>(ctx.theme->Gold())
                                            : static_cast<ID2D1Brush*>(ctx.theme->White()));
            const D2D1_RECT_F subR = D2D1::RectF(r.bounds.right - 190.0f, r.bounds.top, r.bounds.right - 18.0f, r.bounds.bottom);
            ctx.theme->DrawTextShadowed(ctx.dc, Utf8ToWide(r.subtitle_utf8), ctx.theme->FormatVersion(), subR, ctx.theme->TextDim());
        }
    }
    ctx.dc->PopAxisAlignedClip();
    auto actionContext=ctx;
    actionContext.keyguideHoverAlpha=ctx.modalBtnAlpha;
    for (const auto& key : sb.actions.keyguides) RenderKeyguideButton(actionContext,key);
}

// 渲染游戏原生风格的多行文本编辑模态框（对齐 ModalMessageView 宽幅横带 + 暖炭内框 + 底部无框键位提示操作栏）
// Renders the game-native multiline text editor modal (aligned with ModalMessageView wide ribbon + warm inner well + boxless keyguide action bar)
void RenderMultilineEditModal(const RenderContext& ctx) {
    const auto& mm = ctx.model->multilineModal;
    if (!mm.active) return;

    const D2D1_RECT_F& pb = mm.panelBounds;
    DrawNativeModalRibbon(ctx, pb, true, 60.0f);

    const float cx = (pb.left + pb.right) * 0.5f;
    const D2D1_RECT_F titleRect = D2D1::RectF(cx - 410.0f, pb.top + 18.0f, cx + 410.0f, pb.top + 54.0f);
    ctx.theme->DrawTextShadowed(ctx.dc, Utf8ToWide(mm.title_utf8), ctx.theme->FormatValue(), titleRect, ctx.theme->Gold());

    // [GameCSS] templatecommon.css:2907 游戏原生水墨斜纹多行输入槽
    // [GameCSS] templatecommon.css:2907 game-native ink & diagonal multiline input well
    const D2D1_RECT_F& eb = mm.editorBounds;
    DrawNativeInputWell(ctx, eb, true);

    // 复用全局统一输入框渲染框架，消除重复排版/选区/IME/光标逻辑
    // Delegate directly to DrawUnifiedTextField to eliminate duplicated layout/selection/IME/caret logic
    const D2D1_RECT_F tr = D2D1::RectF(eb.left + 14.0f, eb.top + 12.0f, eb.right - 18.0f, eb.bottom - 12.0f);
    float contentH = 0.0f;
    float maxScroll = 0.0f;
    DrawUnifiedTextField(ctx, tr, ctx.model->Editor().text, ctx.model->Editor().caret, ctx.model->Editor().anchor,
                         true, &ctx.model->EditScroll().y, L"", &contentH, &maxScroll);

    // [GameHTML] keyguide.thtml:49-63：绘制布局阶段保存的按键，悬停与点击共用同一个内容区域。
    // [GameHTML] keyguide.thtml:49-63: draw the laid-out keys so hover and clicks share the same content bounds.
    auto actionContext=ctx;
    actionContext.keyguideHoverAlpha=ctx.modalBtnAlpha;
    RenderKeyguideButton(actionContext,mm.confirmation.button);
    RenderKeyguideButton(actionContext,mm.cancelButton);
}

// 渲染通用游戏原生风格确认弹窗（对齐 ModalMessageView 宽幅横带 + 点状装饰线 + 无框键位提示操作栏）
// Renders the reusable game-native confirmation modal (aligned with ModalMessageView wide ribbon + dotted rules + boxless keyguide action bar)
void RenderConfirmModal(const RenderContext& ctx) {
    const auto& cm = ctx.model->confirmModal;
    if (!cm.active) return;

    RenderMessageModal(ctx,cm,cm.panelBounds,Utf8ToWide(cm.title_utf8),Utf8ToWide(cm.message_utf8));
}

// 渲染全屏文件浏览器：顶部路径、左侧原生列表、右侧详情与文件名输入框。
// Render the full-screen file browser: top path, native list on the left, details and filename input on the right.
void RenderFileBrowserModal(const RenderContext& ctx) {
    const auto& fb = ctx.model->fileBrowser;
    if (!fb.active) return;

    const auto& vp = ctx.viewport;
    auto& assets = OverlayAssets::Instance();

    // 1. 与主设置页一致的装饰线与右上角版本号
    // 1. Matching deco lines and top-right version label from the main settings view
    DrawVersionLabel(ctx);
    ctx.theme->DrawVerticalFadeLine(ctx.dc, vp.DecoVerX(), Layout::kDecoVerTop, 1.0f,
                                    vp.DecoVerH(), D2D1::ColorF(246.0f / 255.0f, 240.0f / 255.0f, 240.0f / 255.0f, 0.08f));
    ctx.theme->DrawHorizontalFadeLine(ctx.dc, vp.DecoHorRight() - Layout::kDecoHorWidth, vp.DecoHorY(),
                                      Layout::kDecoHorWidth, 1.0f, D2D1::ColorF(246.0f / 255.0f, 240.0f / 255.0f, 240.0f / 255.0f, 0.08f));

    // [GameCSS] settingsview.css:40-44 #SettingControlArrowLeft：返回图标保留原生颜色；按用户要求，盘符仅通过快捷键打开。
    // [GameCSS] settingsview.css:40-44 #SettingControlArrowLeft: retain native back-icon colors; drives open only by shortcut as requested.
    const bool upHover = ctx.mouseValid && PointInRect(ctx.mouseX, ctx.mouseY, fb.upBtnBounds);
    DrawFunctionIcon(ctx, SpriteId::Function_Back, fb.upBtnBounds, upHover, !fb.fontPicker && !fb.canGoParent);

    // [GameCSS] templatecommon.css:2994 .builtin_editbox.modal-message-input-text：透明背景、四边宽度为零；路径保留共用编辑与 IME。
    // [GameCSS] templatecommon.css:2994 .builtin_editbox.modal-message-input-text: transparent background and zero border widths; retain shared path editing and IME.
    if (fb.editingPath) {
        DrawUnifiedTextField(ctx, fb.pathTextBounds, ctx.model->Editor().text, ctx.model->Editor().caret, ctx.model->Editor().anchor, false, nullptr);
    } else {
        ctx.dc->PushAxisAlignedClip(fb.pathTextBounds, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        const auto searchLabel = Utf8ToWide(I18nManager::Instance().GetText("cmm_font_search"));
        ctx.theme->DrawTextShadowed(ctx.dc, fb.fontPicker && fb.currentDir.empty() ? searchLabel : Utf8ToWide(fb.currentDir), ctx.theme->FormatValueLeft(), fb.pathTextBounds, ctx.theme->White());
        ctx.dc->PopAxisAlignedClip();
    }
    ctx.theme->DrawHorizontalFadeLine(ctx.dc, Layout::kListLeft, fb.upBtnBounds.bottom + 10.0f, Layout::kListWidth, 1.0f,
                                      D2D1::ColorF(249.0f / 255.0f, 213.0f / 255.0f, 152.0f / 255.0f, 0.35f));

    // 3. 左栏主体：与主设置列表完全一致的 53px 原生行与可拖拽滚动条（y = 140..ListBottom）
    // 3. Left list body: identical 53px native rows and draggable scrollbar as main settings list (y = 140..ListBottom)
    const D2D1_RECT_F& lb = fb.listBounds;
    ctx.dc->PushAxisAlignedClip(D2D1::RectF(lb.left - 8.0f, lb.top, lb.right + 20.0f, lb.bottom),
                                D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    for (std::size_t i = 0; i < fb.entries.size(); ++i) {
        const auto& e = fb.entries[i];
        if (e.bounds.bottom <= lb.top || e.bounds.top >= lb.bottom) continue;
        const bool sel = (i == fb.selectedEntry);
        const bool hov = PointInRect(ctx.mouseX, ctx.mouseY, e.bounds);
        DisplayRow fakeRow{};
        fakeRow.bounds = e.bounds;
        RenderRowBackground(ctx, fakeRow, sel, hov);

        // [GameCSS] settingsview.css:64 的 25px 留白与 15px 间隔、keyguide.css:96 的 27px 图标与普通模组行完全共用。
        // [GameCSS] settingsview.css:64 provides 25px inset and 15px spacing; keyguide.css:96 supplies the same 27px icon used by ordinary mod rows.
        DrawLeadingIcon(ctx, e.bounds, fb.fontPicker ? SpriteId::Function_Font : e.is_dir ? SpriteId::Function_Folder : SpriteId::Function_File);
        const D2D1_RECT_F er = D2D1::RectF(e.bounds.left + RowIconLayout::kTextInset, e.bounds.top, e.bounds.right - 160.0f, e.bounds.bottom);
        // 用户要求文件夹与文件同色；[GameCSS] cdcommon_font.css:10 .font-text-main 的 #f6f0f0。
        // The user requests identical folder/file colors; [GameCSS] cdcommon_font.css:10 .font-text-main uses #f6f0f0.
        ctx.theme->DrawTextShadowed(ctx.dc, Utf8ToWide(e.name_utf8), ctx.theme->FormatItem(), er, ctx.theme->White());

        std::wstring metaTag;
        if (e.is_dir) {
            metaTag = Utf8ToWide(I18nManager::Instance().GetText("cmm_file_folder", "Folder"));
        } else {
            const auto dot = e.name_utf8.rfind('.');
            if (dot != std::string::npos && dot + 1 < e.name_utf8.size()) {
                std::string ext = e.name_utf8.substr(dot + 1);
                for (char& c : ext) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
                metaTag = Utf8ToWide(ext);
            }
        }
        const D2D1_RECT_F tagR = D2D1::RectF(e.bounds.right - 150.0f, e.bounds.top, e.bounds.right - 48.0f, e.bounds.bottom);
        ctx.theme->DrawTextShadowed(ctx.dc, metaTag, ctx.theme->FormatVersion(), tagR, ctx.theme->TextDim());
        if (e.is_dir) {
            const float cy = (e.bounds.top + e.bounds.bottom) * 0.5f;
            const D2D1_RECT_F arrR = D2D1::RectF(e.bounds.right - 36.0f, cy - 14.0f, e.bounds.right - 16.0f, cy + 14.0f);
            DrawFunctionIcon(ctx, SpriteId::Function_Forward, arrR, false);
        }
    }

    // [GameCSS] widgets/builtincontroller.css:6、cdcommon.css:75：文件列表沿用设置页的13px自动轨道与5px滑块。
    // [GameCSS] widgets/builtincontroller.css:6,cdcommon.css:75: the file list shares settings' 13px automatic track and 5px thumb.
    if (fb.scrollbarThumbBounds.bottom > fb.scrollbarThumbBounds.top) {
        if (auto* brush = ctx.theme->BrushByColor(D2D1::ColorF(0, 0, 0, 0.03f))) {
            ctx.dc->FillRectangle(Layout::SettingsScrollTrack(lb), brush);
        }
        const bool thumbHov = fb.isDraggingScrollbar || PointInRect(ctx.mouseX, ctx.mouseY, fb.scrollbarThumbBounds);
        if (auto* thumbTex = OverlayAssets::Instance().GetScrollThumbBrush()) {
            const float prevOp = thumbTex->GetOpacity();
            thumbTex->SetOpacity(thumbHov ? 0.92f : 0.62f);
            ctx.dc->FillRectangle(fb.scrollbarThumbBounds, thumbTex);
            thumbTex->SetOpacity(prevOp);
        } else if (auto* fallback = ctx.theme->BrushByColor(D2D1::ColorF(246.0f / 255.0f, 240.0f / 255.0f, 240.0f / 255.0f, thumbHov ? 0.90f : 0.58f))) {
            ctx.dc->FillRectangle(fb.scrollbarThumbBounds, fallback);
        }
    }
    ctx.dc->PopAxisAlignedClip();

    // 4. 右侧详情检查器（对齐 RenderDetailsPanel 风格）：标题、渐隐线、当前项与路径信息、统一文件名输入框、确认/取消按钮
    // 4. Right details inspector (aligned with RenderDetailsPanel): title, fade line, selected item/path info, unified filename box, Confirm/Cancel buttons
    const float dLeft = vp.DescLeft();
    const float dRight = dLeft + 455.0f;
    const float dTop = vp.ListTop();
    const D2D1_RECT_F titleR = D2D1::RectF(dLeft, dTop, dRight, dTop + 44.0f);
    ctx.theme->DrawTextShadowed(ctx.dc, Utf8ToWide(fb.title_utf8), ctx.theme->FormatDescTitle(), titleR, ctx.theme->Gold());
    ctx.theme->DrawHorizontalFadeLine(ctx.dc, dLeft, dTop + 52.0f, 455.0f, 1.0f,
                                      D2D1::ColorF(249.0f / 255.0f, 213.0f / 255.0f, 152.0f / 255.0f, 0.42f));

    std::string detailInfo = fb.currentDir;
    if (fb.selectedEntry < fb.entries.size()) {
        detailInfo += "\n\n" + fb.entries[fb.selectedEntry].name_utf8;
    }
    if (!fb.filter_utf8.empty() && fb.mode != CRIMSON_FILE_SELECT_FOLDER) {
        detailInfo += "\n\n" + I18nManager::Instance().GetText("cmm_file_filter", "File types") + ": " + fb.filter_utf8;
    }
    // [GameCSS] settingsview.css:35 详情宽 455px；按用户要求 top:auto，正文只占输入区上方可用空间。
    // [GameCSS] settingsview.css:35 uses 455px details; requested top:auto limits body text to available space above the input.
    const float infoBottom = fb.fileNameBounds.right > fb.fileNameBounds.left ? fb.fileNameBounds.top - 60.0f : fb.confirmBtnBounds.top - 30.0f;
    const D2D1_RECT_F infoR = D2D1::RectF(dLeft, dTop + 68.0f, dRight, infoBottom);
    if (fb.fontPicker && fb.selectedEntry < fb.entries.size()) {
        const auto& selected = fb.entries[fb.selectedEntry];
        FontPreviewRequest request;
        request.family = Utf8ToWide(selected.full_path_utf8);
        request.language = I18nManager::Instance().GetActiveLanguage();
        request.revision = FontLoader::Instance().GameFontRevision();
        request.allowGameFont = fb.allowGameFont;
        request.sample = Utf8ToWide(selected.name_utf8) + L"\n\nAa Bb Cc 0123456789\n" +
            Utf8ToWide(I18nManager::Instance().GetText("cmm_font_preview"));
        // [GameCSS] settingsview.css:35 .setting-desc-wrap、cdcommon_font.css:10 .font-text-main：保持原预览区域与文字样式。
        // [GameCSS] settingsview.css:35 .setting-desc-wrap and cdcommon_font.css:10 .font-text-main: retain the existing preview region and text style.
        request.width = infoR.right - infoR.left;
        request.height = infoR.bottom - infoR.top;
        DrawFontPreview(fb.fontPreview, ctx.dc, std::move(request), infoR, ctx.frozen);
    } else ctx.theme->DrawTextShadowed(ctx.dc, Utf8ToWide(detailInfo), ctx.theme->FormatDescBody(), infoR, ctx.theme->White());

    if (!fb.fontPicker && fb.fileNameBounds.right > fb.fileNameBounds.left) {
        const D2D1_RECT_F& fnR = fb.fileNameBounds;
        const std::wstring fnLabel = Utf8ToWide(I18nManager::Instance().GetText("cmm_file_name", "File Name"));
        DrawNativeInputWell(ctx, fnR, fb.editingFileName);

        // [GameHTML] modalmessage.thtml:1745 #ModalMessageInputText：统一输入框，绘制与点击使用完整文本区域。
        // [GameHTML] modalmessage.thtml:1745 #ModalMessageInputText: unified input field with the full text area shared by rendering and hit testing.
        // 按用户要求，文件名使用现有的空文本占位机制，不再绘制单独标签行。
        // As requested, the filename uses the existing empty-text placeholder instead of a separate label row.
        const D2D1_RECT_F& tr = fb.fileNameTextBounds;
        if (fb.editingFileName) {
            DrawUnifiedTextField(ctx, tr, ctx.model->Editor().text, ctx.model->Editor().caret, ctx.model->Editor().anchor, false, nullptr, fnLabel);
        } else {
            const bool empty=fb.fileNameBuffer.empty();
            ctx.theme->DrawTextShadowed(ctx.dc, empty ? fnLabel : Utf8ToWide(fb.fileNameBuffer), ctx.theme->FormatValueLeft(), tr,
                empty ? ctx.theme->TextDim() : ctx.theme->White());
        }
    }

    // [GameHTML] keyguide.thtml:49-63：文件与字体选择器使用相同的确认、取消组件及悬停区域。
    // [GameHTML] keyguide.thtml:49-63: file and font pickers share confirmation and cancellation components and hover regions.
    auto actionContext=ctx;
    actionContext.keyguideHoverAlpha=ctx.modalBtnAlpha;
    RenderKeyguideButton(actionContext,fb.confirmation.button);
    RenderKeyguideButton(actionContext,fb.cancelButton);
    if (!fb.error_utf8.empty()) {
        // [GameCSS] cdcommon_font.css:24 .font-text-sub-red-negative：文件错误在输入区上方显示。
        // [GameCSS] cdcommon_font.css:24 .font-text-sub-red-negative: file errors appear above the input region.
        const float y = fb.fileNameBounds.right > fb.fileNameBounds.left ? fb.fileNameBounds.top - 60.0f : fb.confirmBtnBounds.top - 60.0f;
        ctx.theme->DrawTextShadowed(ctx.dc, Utf8ToWide(fb.error_utf8), ctx.theme->FormatSmall(),
            {dLeft, y, dRight, y + 30.0f}, ctx.theme->BrushByColor(D2D1::ColorF(0xd14d45)));
    }
}

// [GameHTML] modalmessage.thtml:18-60；[GameCSS] templatecommon.css:2865,2972：盘符复用搜索弹窗底板、标题与操作区，不放输入框。
// [GameHTML] modalmessage.thtml:18-60; [GameCSS] templatecommon.css:2865,2972: drives share the search ribbon, title and actions without an input field.
void RenderDriveModal(const RenderContext& ctx) {
    const auto& fb = ctx.model->fileBrowser;
    if (!fb.driveMenuOpen) return;
    const auto& panel = fb.driveMenuBounds;
    DrawNativeModalRibbon(ctx, panel, true);
    ctx.theme->DrawTextShadowed(ctx.dc, Utf8ToWide(I18nManager::Instance().GetText("cmm_file_drives", "Drives")),
        ctx.theme->FormatValue(), {panel.left, panel.top + 15.0f, panel.right, panel.top + 45.0f}, ctx.theme->White());
    ctx.dc->PushAxisAlignedClip(fb.driveListBounds, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    for (std::size_t i = 0; i < fb.driveOptionBounds.size(); ++i) {
        const auto& r = fb.driveOptionBounds[i];
        if (r.bottom <= r.top) continue;
        DisplayRow option{};
        option.bounds = r;
        const bool highlighted = i == fb.highlightedDrive;
        RenderRowBackground(ctx, option, highlighted, false);
        // [GameCSS] settingsview.css:64、keyguide.css:96：盘符与文件列表共用 25px 留白、27px 图标和 15px 间距。
        // [GameCSS] settingsview.css:64, keyguide.css:96: drive and file lists share 25px inset, 27px icons and 15px spacing.
        DrawLeadingIcon(ctx, r, SpriteId::Function_Drive);
        ctx.theme->DrawTextShadowed(ctx.dc, Utf8ToWide(fb.drives[i] + "\\"), ctx.theme->FormatValueLeft(),
            {r.left + RowIconLayout::kTextInset, r.top, r.right - 42.0f, r.bottom}, ctx.theme->White());
        if (i == fb.currentDriveIndex) DrawFunctionIcon(ctx, SpriteId::Function_Confirm,
            {r.right - 42.0f, r.top, r.right - 15.0f, r.bottom}, true);
    }
    ctx.dc->PopAxisAlignedClip();
    auto actionContext = ctx;
    actionContext.keyguideHoverAlpha = ctx.modalBtnAlpha;
    for (const auto& key : fb.driveActions.keyguides) RenderKeyguideButton(actionContext, key);
}

// [GameCSS] clickeffectpanel.html:8-9,28-35 .mouse-click-effect2：抗锯齿白色圆环，复用画刷且不创建图层。
// [GameCSS] clickeffectpanel.html:8-9,28-35 .mouse-click-effect2: antialiased white ring, reusing a brush without creating layers.
void RenderMouseClickEffect(const RenderContext& ctx) {
    if (!ctx.dc || !ctx.theme || !ctx.clickEffect ||
        (!ctx.forceShowCursor && ctx.device != InputDevice::KeyboardMouse)) return;
    const auto frame = ctx.clickEffect->Sample(ctx.frameTick);
    if (frame.opacity <= 0) return;
    auto* brush = ctx.theme->PureWhite();
    if (!brush) return;
    const float previousOpacity = brush->GetOpacity();
    const auto previousAntialias = ctx.dc->GetAntialiasMode();
    brush->SetOpacity(frame.opacity);
    ctx.dc->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    // [GameCSS] gamecommon.css:78 .reference-size：沿用光标的视口变换，客户区点击位置只转换一次。
    // [GameCSS] gamecommon.css:78 .reference-size: reuse the cursor viewport transform and convert the client press position once.
    const auto center = D2D1::Point2F(ctx.viewport.ScreenToVirtualX(ctx.clickEffect->clientX) + frame.centerOffset,
                                    ctx.viewport.ScreenToVirtualY(ctx.clickEffect->clientY) + frame.centerOffset);
    ctx.dc->DrawEllipse(D2D1::Ellipse(center, frame.radius, frame.radius), brush, frame.strokeWidth);
    brush->SetOpacity(previousOpacity);
    ctx.dc->SetAntialiasMode(previousAntialias);
}

// 渲染鼠标光标（键鼠模式或强制显示光标时且鼠标位置有效），绘制 32x32 覆盖层光标图标
// Renders the mouse cursor (in keyboard/mouse mode or when forceShowCursor is set, with valid mouse pos), drawing the 32x32 overlay cursor icon
void RenderCursor(const RenderContext& ctx) {
    if ((!ctx.forceShowCursor && ctx.device != InputDevice::KeyboardMouse) || !ctx.mouseValid) return;
    const SpriteInfo cur = GetSpriteInfo(SpriteId::Cursor_Default);
    OverlayAssets::Instance().DrawAtlasRegion(
        ctx.dc, cur.atlas, cur.rect,
        D2D1::RectF(std::floor(ctx.mouseX), std::floor(ctx.mouseY),
                    std::floor(ctx.mouseX) + 32.0f, std::floor(ctx.mouseY) + 32.0f),
        1.0f);
}

} // namespace Widgets 命名空间结束
// end of namespace Widgets
} // namespace cmm::ui 命名空间结束
// end of namespace cmm::ui
