// Crimson Mod Menu 覆盖层 UI 控件渲染实现：暗色背景、页签栏、设置列表/详情面板、键位提示条、鼠标光标等控件的 Direct2D 绘制
// Crimson Mod Menu overlay UI widget rendering: Direct2D drawing of the dark backdrop, tab bar, setting list / details panel, keyguide bar, mouse cursor and other widgets
#include "cmm_ui_widgets.h"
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
    OverlayAssets::Instance().DrawAtlasRegion(
        dc, atlas, src, D2D1::RectF(std::floor(left), top, std::floor(left + drawW), top + targetH), opacity);
    if (outWidth) *outWidth = drawW;
}

// 绘制键位绑定图标组（键盘修饰键+主键 或 手柄位掩码）；录制中显示"请按下…"提示，未绑定时显示 Unbound
// Draws the keybind icon group (keyboard modifiers + main key, or gamepad bitmask); shows a "listening" hint while capturing, "Unbound" when empty
void DrawKeybindIcons(const RenderContext& ctx, const std::string& rawBinding,
                      const D2D1_RECT_F& area, bool capturing) {
    if (capturing) {
        const std::wstring ks = Utf8ToWide(I18nManager::Instance().GetText("cmm_keybind_listening", "Listening..."));
        ctx.theme->DrawTextShadowed(ctx.dc, ks, ctx.theme->FormatValue(), area, ctx.theme->Gold());
        return;
    }

    std::vector<std::pair<AtlasId, D2D1_RECT_F>> icons;
    crimson::Binding b{};
    if (crimson::ParseBinding(rawBinding, b)) {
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

    constexpr float kIconH = 28.0f;
    constexpr float kPlusH = 22.0f;
    const SpriteInfo plusInfo = GetSpriteInfo(SpriteId::Pad_Plus);
    const float plusW = kPlusH * (plusInfo.rect.right - plusInfo.rect.left) / std::max(1.0f, plusInfo.rect.bottom - plusInfo.rect.top);
    float totalW = 0.0f;
    for (std::size_t i = 0; i < icons.size(); ++i) {
        const auto& ic = icons[i];
        totalW += kIconH * (ic.second.right - ic.second.left) / std::max(1.0f, ic.second.bottom - ic.second.top);
        if (i + 1 < icons.size()) totalW += 2.0f + plusW + 2.0f;
    }

    float x = area.left + (area.right - area.left - totalW) * 0.5f;
    const float cy = (area.top + area.bottom) * 0.5f;
    for (std::size_t i = 0; i < icons.size(); ++i) {
        const auto& ic = icons[i];
        float w = 0.0f;
        DrawKeyIconFitted(ctx.dc, ic.first, ic.second, x, cy, kIconH, 1.0f, &w);
        x += w;
        if (i + 1 < icons.size()) {
            x += 2.0f;
            float pw = 0.0f;
            DrawKeyIconFitted(ctx.dc, plusInfo.atlas, plusInfo.rect, x, cy, kPlusH, 0.95f, &pw);
            x += pw + 2.0f;
        }
    }
}

// 绘制设置行背景：水墨底纹 + 斜纹材质带 + 悬停态动画叠加 + 聚焦态金色外框 + 只读行变暗
// Draws the setting-row background: ink base texture + diagonal tile band + hover animation overlay + focused gold frame + read-only dimming
void RenderRowBackground(const RenderContext& ctx, const DisplayRow& row, bool focused, bool hovered) {
    // 完全自绘项不绘制默认背景与边框，由 Mod 自身逻辑完全接管
    // Custom row items do not draw default background or border; completely taken over by mod logic
    if (row.kind == RowKind::CustomRow) {
        return;
    }

    auto& assets = OverlayAssets::Instance();

    // [GameCSS] settingsview.html:55,66,68,69：
    // 1) #SliderBackBg: cd_ink_bg_setting_list_mask × #252423 (opacity 0.6)
    // 2) .setting-slider-list-back-color-wrap: 60px diagonal_03_1 × #3f3b36，经 RowDiagMaskBrush (start:100px 1.0 -> width:600px 0.3) 向右渐隐
    // [GameCSS] settingsview.html:55,66,68,69:
    // 1) #SliderBackBg: cd_ink_bg_setting_list_mask x #252423 (opacity 0.6)
    // 2) .setting-slider-list-back-color-wrap: 60px diagonal_03_1 x #3f3b36 masked by RowDiagMaskBrush (start:100px 1.0 -> width:600px 0.3)
    assets.DrawSprite(ctx.dc, SpriteId::InkRow_Sheet, row.bounds, 0.62f);
    if (ctx.theme->RowDiagMaskBrush()) {
        D2D1_LAYER_PARAMETERS dlp{};
        dlp.contentBounds = row.bounds;
        dlp.maskAntialiasMode = D2D1_ANTIALIAS_MODE_ALIASED;
        dlp.opacity = 1.0f;
        dlp.opacityBrush = ctx.theme->RowDiagMaskBrush();
        ctx.dc->PushLayer(dlp, nullptr);
        assets.DrawTiled(ctx.dc, SpriteId::Tile_Band_Diag, row.bounds, 0.72f);
        ctx.dc->PopLayer();
    } else {
        assets.DrawTiled(ctx.dc, SpriteId::Tile_Band_Diag, row.bounds, 0.58f);
    }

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
            hoverBrush->SetOpacity(hAlpha);
            hoverBrush->SetTransform(D2D1::Matrix3x2F::Translation(0.0f, bgOffsetY));
            const D2D1_ANTIALIAS_MODE prevAA = ctx.dc->GetAntialiasMode();
            ctx.dc->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);
            ctx.dc->FillOpacityMask(maskAtlas, hoverBrush, D2D1_OPACITY_MASK_CONTENT_GRAPHICS, &hRect, &maskInfo.rect);
            ctx.dc->SetAntialiasMode(prevAA);
            hoverBrush->SetOpacity(prevOp);
            hoverBrush->SetTransform(D2D1::Matrix3x2F::Identity());
        } else {
            const D2D1_RECT_F tiledRect = D2D1::RectF(hRect.left, hRect.top + bgOffsetY, hRect.right, hRect.bottom + bgOffsetY);
            ctx.dc->PushAxisAlignedClip(hRect, D2D1_ANTIALIAS_MODE_ALIASED);
            assets.DrawTiled(ctx.dc, SpriteId::Pattern_Diagonal01Alpha, tiledRect, hAlpha);
            ctx.dc->PopAxisAlignedClip();
        }
    }

    // 4. 聚焦态（对齐 settingsview.html + itemlist.css:37 .color-long-bg：#eed6a6 向右 635.6px 渐隐 + settingsview.css:36-39 #f9d598 4px 实线圆角外框 + preset-list-item-focus-line 颗粒纹理）
    // 4. Focused state (aligned with settingsview.html + itemlist.css:37 .color-long-bg: #eed6a6 fading right over 635.6px + settingsview.css:36-39 #f9d598 4px frame + preset-list-item-focus-line grain)
    if (focused) {
        const float borderIn = std::max(0.45f, ctx.focusLineAlpha);
        const D2D1_RECT_F inner = D2D1::RectF(std::floor(row.bounds.left) + 2.0f, std::floor(row.bounds.top) + 2.0f,
                                              std::floor(row.bounds.right) - 2.0f, std::floor(row.bounds.bottom) - 2.0f);

        if (ctx.theme->FocusInkMaskBrush()) {
            const float prevOp = ctx.theme->FocusInkMaskBrush()->GetOpacity();
            ctx.theme->FocusInkMaskBrush()->SetOpacity(borderIn);
            ctx.dc->FillRectangle(inner, ctx.theme->FocusInkMaskBrush());
            ctx.theme->FocusInkMaskBrush()->SetOpacity(prevOp);
        } else if (ctx.theme->FocusWash()) {
            ctx.dc->FillRectangle(inner, ctx.theme->FocusWash());
        }
        // 聚焦行内部叠加细微噪点颗粒，还原游戏 UIMaterialCommon_CD 着色器的纸墨质感
        // Subtle noise grain inside the focused row, matching the game's UIMaterialCommon_CD ink-paper shader feel
        assets.DrawTiled(ctx.dc, SpriteId::Pattern_Noise01, inner, 0.045f * borderIn);

        // [GameCSS] settingsview.css:36-39 & itemlist.css:4,217,311 (.material-list-item-focus-line, _4wayMaskRatio:0.5)：
        // 使用预生成的颗粒金边画刷（Pattern_Noise01 × #f9d598）绘制聚焦边框，还原游戏材质边线质感
        // [GameCSS] settingsview.css:36-39 & itemlist.css:4,217,311 (.material-list-item-focus-line, _4wayMaskRatio:0.5):
        // Draw focused border using the pre-generated gold grain brush (Pattern_Noise01 x #f9d598) to match the game's textured border material
        const D2D1_RECT_F haloRect = D2D1::RectF(std::floor(row.bounds.left) + 2.0f, std::floor(row.bounds.top) + 2.0f,
                                                 std::floor(row.bounds.right) - 2.0f, std::floor(row.bounds.bottom) - 2.0f);
        const float haloAlpha = (0.22f + 0.05f * ctx.focusPulse) * borderIn;
        if (auto* haloBrush = ctx.theme->BrushByColor(D2D1::ColorF(249.0f / 255.0f, 213.0f / 255.0f, 152.0f / 255.0f, haloAlpha))) {
            ctx.dc->DrawRoundedRectangle(D2D1::RoundedRect(haloRect, 3.0f, 3.0f), haloBrush, 3.5f);
        }
        const D2D1_RECT_F borderRect = D2D1::RectF(std::floor(row.bounds.left) + 1.0f, std::floor(row.bounds.top) + 1.0f,
                                                   std::floor(row.bounds.right) - 1.0f, std::floor(row.bounds.bottom) - 1.0f);
        if (auto* goldTex = assets.GetGoldBorderBrush()) {
            const float prevOp = goldTex->GetOpacity();
            goldTex->SetOpacity(0.95f * borderIn);
            ctx.dc->DrawRoundedRectangle(D2D1::RoundedRect(borderRect, 3.0f, 3.0f), goldTex, 2.4f);
            goldTex->SetOpacity(prevOp);
        } else if (auto* crispGold = ctx.theme->BrushByColor(D2D1::ColorF(249.0f / 255.0f, 213.0f / 255.0f, 152.0f / 255.0f, 0.88f * borderIn))) {
            ctx.dc->DrawRoundedRectangle(D2D1::RoundedRect(borderRect, 3.0f, 3.0f), crispGold, 2.0f);
        }
    }

    // [GameCSS] selection.css:47 .slider-disabled-action-layer-grid (opacity: 0.3, #464646, diagonal_01) 轻柔禁用斜纹（不用厚黑遮罩压死控件）
    // [GameCSS] selection.css:47 .slider-disabled-action-layer-grid (subtle diagonal overlay instead of heavy black slab over read-only rows)
    if (row.item.read_only && row.kind != RowKind::ModHeader) {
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
    IDWriteTextFormat* editFmt = multiline ? ctx.theme->FormatEditMultiline() : ctx.theme->FormatValueLeft();
    if (!editFmt) return;

    ctx.dc->PushAxisAlignedClip(textRect, D2D1_ANTIALIAS_MODE_ALIASED);

    const std::size_t caretByte = std::min(caretByteRaw, buffer.size());
    const std::size_t selAnchor = std::min(selAnchorRaw, buffer.size());
    const std::wstring wBefore = Utf8ToWide(buffer.substr(0, caretByte));
    const std::wstring wComp = Utf8ToWide(ctx.model->imeComposition);
    const std::wstring wAfter = Utf8ToWide(buffer.substr(caretByte));
    const std::wstring wAll = wBefore + wComp + wAfter;

    const float layoutW = std::max(10.0f, textRect.right - textRect.left);
    const float layoutH = multiline ? 20000.0f : std::max(16.0f, textRect.bottom - textRect.top);

    IDWriteTextLayout* layout = nullptr;
    if (ctx.theme->DWriteFactory()) {
        ctx.theme->DWriteFactory()->CreateTextLayout(
            wAll.c_str(), static_cast<UINT32>(wAll.size()), editFmt, layoutW, layoutH, &layout);
    }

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

        if (multiline && inOutScrollY) {
            DWRITE_TEXT_METRICS tm{};
            if (SUCCEEDED(layout->GetMetrics(&tm))) {
                const float boxH = std::max(10.0f, textRect.bottom - textRect.top);
                const float maxScroll = std::max(0.0f, tm.height - boxH);
                if (outContentH) *outContentH = tm.height;
                if (outMaxScroll) *outMaxScroll = maxScroll;
                if (caretTop - textRect.top < *inOutScrollY) {
                    *inOutScrollY = std::max(0.0f, caretTop - textRect.top);
                } else if (caretTop + caretH - textRect.top > *inOutScrollY + boxH) {
                    *inOutScrollY = std::min(maxScroll, caretTop + caretH - textRect.top - boxH);
                }
                *inOutScrollY = std::clamp(*inOutScrollY, 0.0f, maxScroll);
                scrollY = *inOutScrollY;
            }
        }

        if (selAnchor != caretByte && wComp.empty() && ctx.theme->EditSelection()) {
            const std::size_t s0 = std::min(selAnchor, caretByte);
            const std::size_t s1 = std::max(selAnchor, caretByte);
            const auto u0 = static_cast<UINT32>(Utf8ToWide(buffer.substr(0, s0)).size());
            const auto u1 = static_cast<UINT32>(Utf8ToWide(buffer.substr(0, s1)).size());
            UINT32 hitCount = 0;
            layout->HitTestTextRange(u0, u1 - u0, textRect.left, textRect.top - scrollY, nullptr, 0, &hitCount);
            if (hitCount > 0) {
                std::vector<DWRITE_HIT_TEST_METRICS> hits(hitCount);
                if (SUCCEEDED(layout->HitTestTextRange(u0, u1 - u0, textRect.left, textRect.top - scrollY, hits.data(), hitCount, &hitCount))) {
                    for (UINT32 k = 0; k < hitCount; ++k) {
                        ctx.dc->FillRectangle(D2D1::RectF(hits[k].left, hits[k].top, hits[k].left + hits[k].width, hits[k].top + hits[k].height),
                                              ctx.theme->EditSelection());
                    }
                }
            }
        }

        if (wAll.empty() && !placeholder.empty()) {
            ctx.theme->DrawTextShadowed(ctx.dc, placeholder, editFmt, textRect, ctx.theme->TextDim());
        } else {
            if (ctx.theme->Shadow()) {
                ctx.dc->DrawTextLayout(D2D1::Point2F(textRect.left + 2.0f, textRect.top + 2.0f - scrollY), layout, ctx.theme->Shadow());
            }
            ctx.dc->DrawTextLayout(D2D1::Point2F(textRect.left, textRect.top - scrollY), layout,
                                   ctx.theme->PureWhite() ? ctx.theme->PureWhite() : ctx.theme->White());
        }

        if (ctx.model->imeActive && compLenU > 0 && ctx.theme->Gold()) {
            UINT32 hitCount = 0;
            layout->HitTestTextRange(compStartU, compLenU, textRect.left, textRect.top - scrollY, nullptr, 0, &hitCount);
            if (hitCount > 0) {
                std::vector<DWRITE_HIT_TEST_METRICS> hits(hitCount);
                if (SUCCEEDED(layout->HitTestTextRange(compStartU, compLenU, textRect.left, textRect.top - scrollY, hits.data(), hitCount, &hitCount))) {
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
    const bool blockedByTopModal = ctx.model->savePrompt.active || ctx.model->confirmModal.active;
    if (!blockedByTopModal) {
        ctx.model->imeCaretDesignX = caretX;
        ctx.model->imeCaretDesignY = visualCaretTop;
        ctx.model->imeCaretDesignH = caretH;
        OverlayInput::Instance().SetImeCaretClientPos(
            ctx.viewport.VirtualToClientX(caretX),
            ctx.viewport.VirtualToClientY(visualCaretTop),
            static_cast<int>(std::lround(caretH * ctx.viewport.scale)));
    }

    // 输入法组合期间保持插入符常亮，避免输入过程中闪烁
    // Keep caret steady while IME composition is active to avoid flicker during typing
    if (!blockedByTopModal && (ctx.model->imeActive || (GetTickCount64() / 450) % 2 == 0) && ctx.theme->Orange()) {
        const float cx = std::floor(std::clamp(caretX, textRect.left, textRect.right - 2.0f)) + 0.5f;
        ctx.dc->DrawLine(D2D1::Point2F(cx, visualCaretTop), D2D1::Point2F(cx, visualCaretTop + caretH), ctx.theme->Orange(), 1.5f);
    }

    ctx.dc->PopAxisAlignedClip();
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

    // 严格对齐 cdcommon.css .builtin_editbox.noborder-editbox：无背景框（#18181800）、无边框（#18181800）
    // Strictly aligned with cdcommon.css .builtin_editbox.noborder-editbox: transparent background (#18181800) and no border (#18181800)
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

    // 编辑态绘制细腻内嵌输入槽并复用全局统一输入框渲染框架
    // Active editing draws a sleek recessed input well and delegates to DrawUnifiedTextField
    ctx.dc->PopAxisAlignedClip();
    const D2D1_RECT_F wellRect = D2D1::RectF(ebLeft - 6.0f, ebTop + 2.0f, ebRight + 6.0f, ebBottom - 2.0f);
    DrawNativeInputWell(ctx, wellRect, true);
    DrawUnifiedTextField(ctx, tr, ctx.model->editingBuffer, ctx.model->editingCaret,
                         ctx.model->editingSelAnchor, false, nullptr);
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
            const std::wstring chevron = row.expanded ? L"▾" : L"▸";
            const D2D1_RECT_F cr = D2D1::RectF(row.bounds.left + 16.0f, row.bounds.top, row.bounds.left + 44.0f, row.bounds.bottom);
            ctx.theme->DrawTextShadowed(ctx.dc, chevron, ctx.theme->FormatValue(), cr,
                                        (secFocused || secHovered) ? static_cast<ID2D1Brush*>(ctx.theme->Gold())
                                                                   : static_cast<ID2D1Brush*>(ctx.theme->GoldDim()));
        }
        ctx.theme->DrawTextShadowed(ctx.dc, title, ctx.theme->FormatItem(), tr,
                                    (row.collapsible && secFocused) ? static_cast<ID2D1Brush*>(ctx.theme->Gold())
                                                                    : static_cast<ID2D1Brush*>(ctx.theme->Beige()));
        return;
    }

    // 结构化只读表格控件（游戏原生深炭黑噪点底板 + 细金外线 + 金色表头 + 交替行底纹）
    // Structured read-only table control (game-native dark charcoal noise base + crisp 1.5px gold frame + gold header + alternating row tint)
    if (row.kind == RowKind::Table) {
        const bool tblFocused = (index == ctx.model->selectedRowIndex);
        const D2D1_RECT_F& tb = row.bounds;
        ID2D1SolidColorBrush* bg = ctx.theme->BrushByColor(D2D1::ColorF(0x1b / 255.0f, 0x1a / 255.0f, 0x19 / 255.0f, 0.80f));
        if (bg) ctx.dc->FillRoundedRectangle(D2D1::RoundedRect(tb, 2.0f, 2.0f), bg);
        assets.DrawTiled(ctx.dc, SpriteId::Tile_Band_Diag, tb, 0.45f);
        if (tblFocused) {
            if (auto* halo = ctx.theme->BrushByColor(D2D1::ColorF(249.0f / 255.0f, 213.0f / 255.0f, 152.0f / 255.0f, 0.18f))) {
                ctx.dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(tb.left + 1.5f, tb.top + 1.5f, tb.right - 1.5f, tb.bottom - 1.5f), 2.0f, 2.0f), halo, 3.0f);
            }
            if (auto* crisp = ctx.theme->BrushByColor(D2D1::ColorF(232.0f / 255.0f, 204.0f / 255.0f, 152.0f / 255.0f, 0.90f))) {
                ctx.dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(tb.left + 0.75f, tb.top + 0.75f, tb.right - 0.75f, tb.bottom - 0.75f), 2.0f, 2.0f), crisp, 1.5f);
            }
        } else if (auto* defB = ctx.theme->BrushByColor(D2D1::ColorF(246.0f / 255.0f, 240.0f / 255.0f, 240.0f / 255.0f, 0.14f))) {
            ctx.dc->DrawRoundedRectangle(D2D1::RoundedRect(tb, 2.0f, 2.0f), defB, 1.0f);
        }

        float curY = tb.top + 8.0f;
        const float padX = 20.0f;
        const float innerW = std::max(40.0f, (tb.right - tb.left) - padX * 2.0f);
        if (!row.title_utf8.empty()) {
            const D2D1_RECT_F titleR = D2D1::RectF(tb.left + padX, curY, tb.right - padX, curY + 30.0f);
            ctx.theme->DrawTextShadowed(ctx.dc, Utf8ToWide(row.title_utf8), ctx.theme->FormatItem(), titleR, ctx.theme->White());
            curY += 34.0f;
        }
        const std::uint32_t cols = std::max<std::uint32_t>(1u, row.item.table_column_count);
        const float colW = innerW / static_cast<float>(cols);
        if (!row.item.table_headers.empty()) {
            ID2D1SolidColorBrush* hdrBg = ctx.theme->BrushByColor(D2D1::ColorF(0x28 / 255.0f, 0x25 / 255.0f, 0x20 / 255.0f, 0.85f));
            if (hdrBg) ctx.dc->FillRectangle(D2D1::RectF(tb.left + padX, curY, tb.right - padX, curY + 34.0f), hdrBg);
            for (std::uint32_t c = 0; c < cols && c < row.item.table_headers.size(); ++c) {
                const D2D1_RECT_F hr = D2D1::RectF(tb.left + padX + c * colW + 8.0f, curY,
                                                   tb.left + padX + (c + 1) * colW - 8.0f, curY + 34.0f);
                ctx.theme->DrawTextShadowed(ctx.dc, Utf8ToWide(row.item.table_headers[c]), ctx.theme->FormatValueLeft(), hr, ctx.theme->Gold());
            }
            curY += 34.0f;
            ctx.theme->DrawHorizontalFadeLine(ctx.dc, tb.left + padX, curY, innerW, 1.0f,
                                              D2D1::ColorF(249.0f / 255.0f, 213.0f / 255.0f, 152.0f / 255.0f, 0.45f));
            curY += 4.0f;
        }
        for (std::uint32_t r = 0; r < row.item.table_row_count; ++r) {
            if (curY + 34.0f > tb.bottom - 4.0f) break;
            if ((r % 2) == 1) {
                ID2D1SolidColorBrush* alt = ctx.theme->BrushByColor(D2D1::ColorF(0xff / 255.0f, 0xff / 255.0f, 0xff / 255.0f, 0.035f));
                if (alt) ctx.dc->FillRectangle(D2D1::RectF(tb.left + padX, curY, tb.right - padX, curY + 34.0f), alt);
            }
            for (std::uint32_t c = 0; c < cols; ++c) {
                const std::size_t idx = static_cast<std::size_t>(r) * cols + c;
                if (idx >= row.item.table_cells.size()) continue;
                const D2D1_RECT_F cr = D2D1::RectF(tb.left + padX + c * colW + 8.0f, curY,
                                                   tb.left + padX + (c + 1) * colW - 8.0f, curY + 34.0f);
                ctx.theme->DrawTextShadowed(ctx.dc, Utf8ToWide(row.item.table_cells[idx]), ctx.theme->FormatValueLeft(), cr, ctx.theme->White());
            }
            curY += 34.0f;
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
        crCtx.focused = (index == ctx.model->selectedRowIndex) ? 1 : 0;
        crCtx.hovered = PointInRect(ctx.mouseX, ctx.mouseY, row.bounds) ? 1 : 0;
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
    const float titleRight = row.controlBounds.left - 16.0f;
    const D2D1_RECT_F titleRect = D2D1::RectF(row.bounds.left + 25.0f, row.bounds.top, titleRight, row.bounds.bottom);
    ID2D1Brush* tfg = row.item.read_only
                          ? static_cast<ID2D1Brush*>(ctx.theme->Disabled())
                          : static_cast<ID2D1Brush*>(ctx.theme->White());
    ctx.theme->DrawTextShadowed(ctx.dc, title, ctx.theme->FormatItem(), titleRect, tfg);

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
            const D2D1_RECT_F vr = D2D1::RectF(row.leftArrowBounds.right + 8.0f, cy - 19.0f,
                                               row.rightArrowBounds.left - 8.0f, cy + 9.0f);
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
            const D2D1_RECT_F statusRect = D2D1::RectF(row.toggleBounds.left, cy - 19.0f,
                                                       row.toggleBounds.right, cy + 9.0f);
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
            const D2D1_RECT_F vr = showDots
                ? D2D1::RectF(row.leftArrowBounds.right + 8.0f, cy - 19.0f, row.rightArrowBounds.left - 8.0f, cy + 9.0f)
                : D2D1::RectF(row.leftArrowBounds.right + 8.0f, row.bounds.top, row.rightArrowBounds.left - 8.0f, row.bounds.bottom);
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
            DrawKeybindIcons(ctx, capturing ? std::string() : row.item.current_value.str_val, row.controlBounds, capturing);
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
            // 多选/复选组头部：右侧显示已选摘要与展开/收起箭头
            // Multi-select header: shows selected summary and expand/collapse chevron on the right
            const std::wstring summary = Utf8ToWide(FormatItemValueText(row.item));
            const D2D1_RECT_F vr = D2D1::RectF(row.controlBounds.left + 16.0f, row.bounds.top,
                                               row.controlBounds.right - 46.0f, row.bounds.bottom);
            ctx.theme->DrawTextShadowed(ctx.dc, summary, ctx.theme->FormatValue(), vr,
                                        focused ? static_cast<ID2D1Brush*>(ctx.theme->Gold())
                                                : pickValueBrush(row.item.read_only));
            const D2D1_RECT_F ar = D2D1::RectF(row.controlBounds.right - 44.0f, row.bounds.top,
                                               row.controlBounds.right - 14.0f, row.bounds.bottom);
            ctx.theme->DrawTextShadowed(ctx.dc, row.expanded ? L"▾" : L"▸", ctx.theme->FormatValue(), ar,
                                        focused ? static_cast<ID2D1Brush*>(ctx.theme->Gold())
                                                : static_cast<ID2D1Brush*>(ctx.theme->GoldDim()));
            break;
        }

        case RowKind::MultiSelectOption: {
            // [GameCSS] selection.css:15 #CheckboxSelectedBox (25x25, 1px solid #f6f0f0, border-radius: 1px) + Checkbox_Check 原生勾选
            // [GameCSS] selection.css:15 #CheckboxSelectedBox (25x25, 1px solid #f6f0f0, 1px radius) + native Checkbox_Check sprite
            const std::uint32_t mask = static_cast<std::uint32_t>(row.item.current_value.int_val);
            const bool checked = (row.sub_index < 32u) && ((mask & (1u << row.sub_index)) != 0u);
            const float boxS = 24.0f;
            const float cx = (row.controlBounds.left + row.controlBounds.right) * 0.5f;
            const float cy = (row.bounds.top + row.bounds.bottom) * 0.5f;
            const D2D1_RECT_F cb = D2D1::RectF(std::floor(cx - boxS * 0.5f) + 0.5f, std::floor(cy - boxS * 0.5f) + 0.5f,
                                               std::floor(cx + boxS * 0.5f) - 0.5f, std::floor(cy + boxS * 0.5f) - 0.5f);
            ID2D1SolidColorBrush* cbg = ctx.theme->BrushByColor(D2D1::ColorF(0x16 / 255.0f, 0x15 / 255.0f, 0x14 / 255.0f, 0.72f));
            if (cbg) ctx.dc->FillRectangle(cb, cbg);
            ID2D1Brush* cbr = focused ? static_cast<ID2D1Brush*>(ctx.theme->Gold())
                                      : static_cast<ID2D1Brush*>(ctx.theme->White());
            if (cbr) ctx.dc->DrawRectangle(cb, cbr, 1.0f);
            if (checked) {
                const D2D1_RECT_F inner = D2D1::RectF(cb.left + 2.0f, cb.top + 2.0f, cb.right - 2.0f, cb.bottom - 2.0f);
                assets.DrawSprite(ctx.dc, SpriteId::Checkbox_Check, inner, 1.0f);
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
            const float cy = std::floor((tr.top + tr.bottom) * 0.5f);
            const float trackTop = std::floor(cy - Layout::kGaugeHeight * 0.5f);
            const D2D1_RECT_F bgTrack = D2D1::RectF(tr.left, trackTop, tr.right, trackTop + Layout::kGaugeHeight);
            if (ctx.theme->GaugeBack()) ctx.dc->FillRectangle(bgTrack, ctx.theme->GaugeBack());
            if (ctx.theme->GaugeBorder()) ctx.dc->DrawRectangle(bgTrack, ctx.theme->GaugeBorder(), 1.0f);

            const float x0 = std::floor(tr.left + (tr.right - tr.left) * r0);
            const float x1 = std::floor(tr.left + (tr.right - tr.left) * r1);
            const D2D1_RECT_F fillTrack = D2D1::RectF(x0, trackTop, std::max(x0 + 2.0f, x1), trackTop + Layout::kGaugeHeight);
            if (ctx.theme->GaugeFill()) {
                ctx.dc->FillRectangle(fillTrack, ctx.theme->GaugeFill());
            }

            // 严格按 11x19 原比例绘制双 cd_common_slider_cursor00 游标；聚焦时仅在当前活动游标下方点亮一颗 4px 细腻金点
            // Draw dual cd_common_slider_cursor00 cursors at exact 11x19 aspect; when focused, show a subtle 4px gold dot beneath the active thumb only
            const float xs[2] = { x0, x1 };
            for (int t = 0; t < 2; ++t) {
                const bool activeThumb = focused && (ctx.model->activeRangeThumb == static_cast<std::uint8_t>(t));
                const float thumbOp = row.item.read_only ? 0.45f : (focused ? (activeThumb ? 1.0f : 0.68f) : 0.92f);
                const D2D1_RECT_F knob = D2D1::RectF(xs[t] - 5.5f, cy - 9.5f, xs[t] + 5.5f, cy + 9.5f);
                assets.DrawSprite(ctx.dc, SpriteId::Common00_SliderCursor, knob, thumbOp);
                if (activeThumb && ctx.theme->Gold()) {
                    ctx.dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(xs[t], cy + 14.0f), 2.2f, 2.2f), ctx.theme->Gold());
                }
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
            if (p.size() > 30u) {
                p = "..." + p.substr(p.size() - 27u);
            }
            const std::wstring ws = p.empty()
                ? Utf8ToWide(I18nManager::Instance().GetText("cmm_val_empty", "(Empty)"))
                : Utf8ToWide(p);
            const D2D1_RECT_F vr = D2D1::RectF(row.controlBounds.left + 16.0f, row.bounds.top,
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

    // 1. [GameCSS] MainMenuDimmedView.html:15 + settingsview.css:57 底层暗灰幕（#171717, opacity: 0.8）
    // 1. [GameCSS] MainMenuDimmedView.html:15 + settingsview.css:57 dark base veil (#171717, opacity: 0.8)
    if (auto* baseVeil = ctx.theme->BrushByColor(D2D1::ColorF(0x17 / 255.0f, 0x17 / 255.0f, 0x17 / 255.0f, 0.76f * ctx.openAlpha))) {
        ctx.dc->FillRectangle(full, baseVeil);
    }

    // 2. [GameCSS] cdcommon.css:9 cd_commonimage_mainmenu_dimmed 四周柔和暗角（置于颗粒之下避免遮蔽噪点）
    // 2. [GameCSS] cdcommon.css:9 cd_commonimage_mainmenu_dimmed soft peripheral vignette (placed under grain so it does not wash out the noise)
    assets.DrawSprite(ctx.dc, SpriteId::Dimmed_MainMenu, full, 0.42f * ctx.openAlpha);

    // 3. [GameCSS] cdcommon.css:9 #MainMenuDimmed: cd_common_pattern_noise_01 1:1 平铺细腻颗粒纹理（叠加轻量原图噪点还原实机纸墨颗粒感）
    // 3. [GameCSS] cdcommon.css:9 #MainMenuDimmed: cd_common_pattern_noise_01 1:1 tiled fine grain texture (subtle raw noise pass matches live game parchment grain)
    assets.DrawTiled(ctx.dc, SpriteId::Tile_Noise_Dark, full, 0.45f * ctx.openAlpha);
    assets.DrawTiled(ctx.dc, SpriteId::Pattern_Noise01, full, 0.065f * ctx.openAlpha);
}

// 渲染外框与页签栏：右上角版本号、装饰线、手柄 LT/RT 切换提示、各页签的激活/悬停高亮与标题文本
// Renders the chrome and tab bar: top-right version label, deco lines, gamepad LT/RT hints, per-tab active/hover highlight and title text
void RenderChromeAndTabbar(const RenderContext& ctx) {
    auto& assets = OverlayAssets::Instance();
    const auto& vp = ctx.viewport;

    // 右上角版本号（#VersionWrap: top:50px, right:100px, #acacac, 15px）
    // Top-right version label (#VersionWrap: top:50px, right:100px, #acacac, 15px)
    const std::wstring ver = L"Crimson Mod Menu v" + Utf8ToWide(CRIMSON_MOD_MENU_VERSION_STRING);
    ctx.theme->DrawTextShadowed(ctx.dc, ver, ctx.theme->FormatVersion(),
                                D2D1::RectF(vp.viewW - 560.0f, 44.0f, vp.viewW - 100.0f, 68.0f),
                                ctx.theme->TextDim());

    // [GameHTML] settingsview.html:149,163 #SettingsView_SettingDecoLineVer (1px×780px) 与 #TitleLineHor02 (说明区顶部渐隐横线)
    // [GameHTML] settingsview.html:149,163 #SettingsView_SettingDecoLineVer (1px×780px) and #TitleLineHor02 (top fade rule above description panel)
    ctx.theme->DrawVerticalFadeLine(ctx.dc, vp.DecoVerX(), Layout::kDecoVerTop, 1.0f,
                                    vp.DecoVerH(), D2D1::ColorF(246.0f / 255.0f, 240.0f / 255.0f, 240.0f / 255.0f, 0.16f));
    ctx.theme->DrawHorizontalFadeLine(ctx.dc, vp.DescLeft() - 35.0f, Layout::kDecoVerTop,
                                      std::min(570.0f, vp.DecoVerX() - (vp.DescLeft() - 35.0f) + 25.0f), 1.0f,
                                      D2D1::ColorF(246.0f / 255.0f, 240.0f / 255.0f, 240.0f / 255.0f, 0.18f));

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

    for (std::size_t i = 0; i < ctx.model->tabs.size(); ++i) {
        const auto& tab = ctx.model->tabs[i];
        if (tab.bounds.right <= tab.bounds.left) continue;
        const bool active = (i == ctx.model->activeTabIndex);
        const bool hover = PointInRect(ctx.mouseX, ctx.mouseY, tab.bounds);
        const float tabW = tab.bounds.right - tab.bounds.left;
        const float cx = (tab.bounds.left + tab.bounds.right) * 0.5f;
        const float tabEase = active ? (1.0f - (1.0f - ctx.tabInProgress) * (1.0f - ctx.tabInProgress)) : 0.0f;
        const float hovEase = (hover && !active) ? ctx.tabHoverAlpha : 0.0f;

        if (active) {
            // [GameCSS] tabbar.css:73-77 .sub-tabbar-header-focus-bg (200x50px, diagonal_01_alpha × #ffe7c4, 35px, opacity-weight:0.5) 激活页签辉光底
            // [GameCSS] tabbar.css:73-77 .sub-tabbar-header-focus-bg (200x50px, diagonal_01_alpha × #ffe7c4, 35px, opacity-weight:0.5) — active tab glow background
            // [GameCSS] tabbar.css:73 .sub-tabbar-deco-lihe-hor1 (170x2px, #ffd871), tabbar.css:75 .sub-tabbar-header-focus (80x1px, #ffffff) 激活页签装饰线
            // [GameCSS] tabbar.css:73 .sub-tabbar-deco-lihe-hor1 (170x2px, #ffd871), tabbar.css:75 .sub-tabbar-header-focus (80x1px, #ffffff) — active tab deco lines
            const float glowW = std::max(200.0f, tabW + 40.0f) * (0.85f + 0.15f * tabEase);
            const D2D1_RECT_F glowRect = D2D1::RectF(cx - glowW * 0.5f, Layout::kTabbarTop - 4.0f,
                                                     cx + glowW * 0.5f, Layout::kTabLineY);
            const SpriteInfo halfCircle = GetSpriteInfo(SpriteId::CommonBg_CircleHalf01);
            ID2D1Bitmap* commonBgAtlas = assets.GetAtlas(halfCircle.atlas);
            ID2D1BitmapBrush* tabGlow = assets.GetTabGlowBrush();
            if (commonBgAtlas && tabGlow) {
                const float prevOp = tabGlow->GetOpacity();
                // [GameCSS] tabbar.css:131-143 @keyframes header-focus-light 呼吸光晕脉动（柔和过渡，避免过亮生硬条纹）
                // [GameCSS] tabbar.css:131-143 @keyframes header-focus-light breathing glow pulse (softened to match live game)
                tabGlow->SetOpacity((0.22f + 0.45f * ctx.tabLightPulse) * tabEase);
                const D2D1_ANTIALIAS_MODE prevAA = ctx.dc->GetAntialiasMode();
                ctx.dc->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);
                ctx.dc->FillOpacityMask(commonBgAtlas, tabGlow, D2D1_OPACITY_MASK_CONTENT_GRAPHICS,
                                        &glowRect, &halfCircle.rect);
                ctx.dc->SetAntialiasMode(prevAA);
                tabGlow->SetOpacity(prevOp);
            }
            // [GameCSS] tabbar.css:73,75 .sub-tabbar-deco-lihe-hor1 (170x2px, #ffd871) + .sub-tabbar-header-focus (80x1px, #ffffff 中心高光)
            // [GameCSS] tabbar.css:73,75 .sub-tabbar-deco-lihe-hor1 (170x2px, #ffd871) + .sub-tabbar-header-focus (80x1px, #ffffff center highlight)
            const float lineW = std::min(170.0f, tabW + 24.0f) * (0.4f + 0.6f * tabEase);
            ctx.theme->DrawHorizontalFadeLine(ctx.dc, cx - lineW * 0.5f, Layout::kTabLineY - 1.0f,
                                              lineW, 2.0f, D2D1::ColorF(1.0f, 216.0f / 255.0f, 113.0f / 255.0f, 0.90f * tabEase));
            const float whiteW = std::min(80.0f, lineW * 0.55f);
            ctx.theme->DrawHorizontalFadeLine(ctx.dc, cx - whiteW * 0.5f, Layout::kTabLineY - 0.5f,
                                              whiteW, 1.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.72f * tabEase));
        } else if (hover) {
            // [GameCSS] tabbar.css:64-68 .sub-tabbar-Header-hover (180x40px), .sub-tabbar-header-hover-line (180x1px #ffffff), 悬停页签区与线
            // [GameCSS] tabbar.css:64-68 .sub-tabbar-Header-hover (180x40px), .sub-tabbar-header-hover-line (180x1px #ffffff) — hovered tab area/line
            // .sub-tabbar-header-hover-glow (180x30px, cd_common_bg_circle_half_01, mask diagonal_04 35px, opacity-weight:0.05) 悬停辉光
            // .sub-tabbar-header-hover-glow (180x30px, cd_common_bg_circle_half_01, mask diagonal_04 35px, opacity-weight:0.05) — hovered tab glow
            const float hw = std::min(180.0f, tabW + 24.0f) * (0.5f + 0.5f * hovEase);
            const D2D1_RECT_F hglowRect = D2D1::RectF(cx - hw * 0.5f, Layout::kTabLineY - 30.0f,
                                                      cx + hw * 0.5f, Layout::kTabLineY);
            const SpriteInfo halfCircle = GetSpriteInfo(SpriteId::CommonBg_CircleHalf01);
            ID2D1Bitmap* commonBgAtlas = assets.GetAtlas(halfCircle.atlas);
            ID2D1BitmapBrush* tabGlow = assets.GetTabGlowBrush();
            if (commonBgAtlas && tabGlow) {
                const float prevOp = tabGlow->GetOpacity();
                tabGlow->SetOpacity(0.18f * hovEase);
                const D2D1_ANTIALIAS_MODE prevAA = ctx.dc->GetAntialiasMode();
                ctx.dc->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);
                ctx.dc->FillOpacityMask(commonBgAtlas, tabGlow, D2D1_OPACITY_MASK_CONTENT_GRAPHICS,
                                        &hglowRect, &halfCircle.rect);
                ctx.dc->SetAntialiasMode(prevAA);
                tabGlow->SetOpacity(prevOp);
            }
            ctx.theme->DrawHorizontalFadeLine(ctx.dc, cx - hw * 0.5f, Layout::kTabLineY - 1.0f,
                                              hw, 1.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.65f * hovEase));
        }

        const std::wstring wt = Utf8ToWide(tab.display_title);
        // [GameSeq] cd_seq_ui_mainmenu_subtab_header_checked.paseq: 激活态文字轻微上抬 -3px 并过渡到 #ffd292
        // [GameSeq] cd_seq_ui_mainmenu_subtab_header_checked.paseq: active tab label lifts -3px and transitions to #ffd292
        const float liftY = active ? (-3.0f * tabEase) : 0.0f;
        const D2D1_RECT_F textRect = D2D1::RectF(tab.bounds.left, tab.bounds.top + liftY, tab.bounds.right, tab.bounds.bottom + liftY);
        ID2D1Brush* fg = active ? static_cast<ID2D1Brush*>(ctx.theme->Yellow())
                                : (hover ? static_cast<ID2D1Brush*>(ctx.theme->White())
                                         : static_cast<ID2D1Brush*>(ctx.theme->WhiteSoft()));
        ctx.theme->DrawTextShadowed(ctx.dc, wt, ctx.theme->FormatTab(), textRect, fg);
    }
}

// 渲染设置列表：裁剪到列表区域后逐行绘制，内容超出时绘制滚动条轨道与滑块
// Renders the setting list: draws each row clipped to the list area, plus scrollbar track/thumb when content overflows
void RenderSettingList(const RenderContext& ctx) {
    const auto& vp = ctx.viewport;
    const D2D1_RECT_F clip = D2D1::RectF(Layout::kListLeft - 8.0f, vp.ListTop(),
                                         Layout::kListLeft + Layout::kListWidth + 20.0f, vp.ListBottom());
    ctx.dc->PushAxisAlignedClip(clip, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);

    for (std::size_t i = 0; i < ctx.model->rows.size(); ++i) {
        const auto& row = ctx.model->rows[i];
        if (row.bounds.right <= row.bounds.left) continue;
        RenderSettingRow(ctx, i, row);
    }

    // 严格对齐 cdcommon.css：.builtin-vscroll-track (1px, right:-8px) + .builtin-vscroll-thumb (5px 直角, #f6f0f0 / hover #fff)
    // Strictly aligned with cdcommon.css: .builtin-vscroll-track (1px, right:-8px) + .builtin-vscroll-thumb (5px square, #f6f0f0 / hover #fff)
    if (ctx.model->totalContentHeight > vp.ListHeight()) {
        const float tx = std::floor(Layout::kListLeft + Layout::kListWidth + 8.0f);
        if (ctx.theme->ScrollTrack()) {
            ctx.dc->FillRectangle(D2D1::RectF(tx, vp.ListTop(), tx + 1.0f, vp.ListBottom()), ctx.theme->ScrollTrack());
        }
        const bool thumbHov = ctx.model->isDraggingScrollbar ||
                              PointInRect(ctx.mouseX, ctx.mouseY, ctx.model->scrollbarThumbBounds);
        if (ctx.theme->White() && ctx.theme->PureWhite()) {
            ctx.dc->FillRectangle(ctx.model->scrollbarThumbBounds,
                                  thumbHov ? ctx.theme->PureWhite() : ctx.theme->White());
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
    if (ctx.model->inDetail && row.kind != RowKind::Section && row.kind != RowKind::LongText &&
        row.kind != RowKind::Button && row.item.default_value.type != CRIMSON_VALUE_NONE) {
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



    for (const auto& kg : ctx.model->keyguides) {
        const bool hover = PointInRect(ctx.mouseX, ctx.mouseY, kg.bounds);
        const float cy = (kg.bounds.top + kg.bounds.bottom) * 0.5f;
        if (hover) {
            // keyguide.css:316-330 .keyguide-hover @keyframes hover-keyguide-glow 0.15s 悬停辉光动画
            // keyguide.css:316-330 .keyguide-hover @keyframes hover-keyguide-glow 0.15s: hover glow keyframes
            // cd_common_bg_circle_half_01_underline 叠加斜纹材质从中心 0% -> 100% 展开
            // cd_common_bg_circle_half_01_underline with diagonal texture expanding from center 0% -> 100%
            const float kw = kg.bounds.right - kg.bounds.left;
            const float kh = kg.bounds.bottom - kg.bounds.top;
            const float kcx = (kg.bounds.left + kg.bounds.right) * 0.5f;
            const float gw = kw * ctx.keyguideHoverAlpha;
            const D2D1_RECT_F glowRect = D2D1::RectF(kcx - gw * 0.5f, kg.bounds.top + kh * 0.35f,
                                                     kcx + gw * 0.5f, kg.bounds.bottom + 2.0f);
            const SpriteInfo underlineInfo = GetSpriteInfo(SpriteId::CommonBg_CircleHalfUnderline);
            ID2D1Bitmap* commonBgAtlas = OverlayAssets::Instance().GetAtlas(underlineInfo.atlas);
            // [GameCSS] keyguide.css:319 底部按键悬停高亮：柔和上扬纯白半圆高光（0.48）+ 斜纹微光 + 纯白渐隐下划线
            // [GameCSS] keyguide.css:319 bottom keyguide hover highlight: rich upward soft-white half-circle glow (0.48) + diagonal sheen + pure-white fade underline
            if (commonBgAtlas) {
                if (auto* mistBrush = ctx.theme->BrushByColor(D2D1::ColorF(1.0f, 248.0f / 255.0f, 236.0f / 255.0f, 0.48f * ctx.keyguideHoverAlpha))) {
                    const D2D1_ANTIALIAS_MODE prevAA = ctx.dc->GetAntialiasMode();
                    ctx.dc->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);
                    ctx.dc->FillOpacityMask(commonBgAtlas, mistBrush, D2D1_OPACITY_MASK_CONTENT_GRAPHICS,
                                            &glowRect, &underlineInfo.rect);
                    if (auto* tabGlow = OverlayAssets::Instance().GetTabGlowBrush()) {
                        const float prevOp = tabGlow->GetOpacity();
                        tabGlow->SetOpacity(0.28f * ctx.keyguideHoverAlpha);
                        ctx.dc->FillOpacityMask(commonBgAtlas, tabGlow, D2D1_OPACITY_MASK_CONTENT_GRAPHICS,
                                                &glowRect, &underlineInfo.rect);
                        tabGlow->SetOpacity(prevOp);
                    }
                    ctx.dc->SetAntialiasMode(prevAA);
                }
            }
            // [GameCSS] keyguide.css:319 悬停底部高亮白线（中间明亮纯白、两端渐隐，复刻游戏实机按键悬停效果）
            // [GameCSS] keyguide.css:319 hover bottom luminous white fade hairline (matches live game keyguide hover)
            ctx.theme->DrawHorizontalFadeLine(
                ctx.dc, kcx - gw * 0.5f, kg.bounds.bottom - 2.0f, gw, 1.5f,
                D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.92f * ctx.keyguideHoverAlpha));
        }
        float iconW = 0.0f;
        float iconH = Layout::kKeyguideIconH;
        Layout::ComputeKeyguideIconSize(kg.iconSrc.right - kg.iconSrc.left,
                                        kg.iconSrc.bottom - kg.iconSrc.top, iconW, iconH);
        DrawKeyIconFitted(ctx.dc, kg.iconAtlas, kg.iconSrc, kg.bounds.left + 12.0f, cy,
                          iconH, hover ? 1.0f : 0.92f, &iconW);
        const D2D1_RECT_F textRect = D2D1::RectF(kg.bounds.left + 12.0f + iconW + 8.0f, kg.bounds.top,
                                                 kg.bounds.right - 12.0f, kg.bounds.bottom);
        ctx.theme->DrawTextStroked(ctx.dc, kg.label, ctx.theme->FormatKeyguide(), textRect,
                                   hover ? ctx.theme->PureWhite() : ctx.theme->White(), true);
    }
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
void DrawNativeModalRibbon(const RenderContext& ctx, const D2D1_RECT_F& pb, bool drawMiddleDivider, float actionBarH = 60.0f) {
    const auto& vp = ctx.viewport;
    const float fullLeft = -vp.originX / vp.scale;
    const float fullTop = -vp.originY / vp.scale;
    const float fullRight = vp.viewW + vp.originX / vp.scale;
    const float fullBottom = vp.viewH + vp.originY / vp.scale;
    const D2D1_RECT_F fullScreen = D2D1::RectF(fullLeft, fullTop, fullRight, fullBottom);

    // 1. [GameCSS] modalmessageview.html:48 .npc-menu-modal-dimmed (#192021 + 噪点，保留底层微透)
    // 1. [GameCSS] modalmessageview.html:48 .npc-menu-modal-dimmed (#192021 + noise grain, letting underlying view subtly show through)
    if (auto* dimBrush = ctx.theme->BrushByColor(D2D1::ColorF(0x14 / 255.0f, 0x18 / 255.0f, 0x19 / 255.0f, 0.72f))) {
        ctx.dc->FillRectangle(fullScreen, dimBrush);
    }
    OverlayAssets::Instance().DrawTiled(ctx.dc, SpriteId::Tile_Noise_Dark, fullScreen, 0.36f);

    // 2. [GameCSS] templatecommon.css:2856 .modal-message-bg (预创建横向渐隐渐变画刷 + 噪点，零逐帧分配)
    // 2. [GameCSS] templatecommon.css:2856 .modal-message-bg (cached horizontal edge-fade gradient brush + noise grain, zero per-frame allocation)
    const float panelW = pb.right - pb.left;
    const float cx = (pb.left + pb.right) * 0.5f;
    const D2D1_RECT_F bandRect = D2D1::RectF(pb.left - 120.0f, pb.top, pb.right + 120.0f, pb.bottom);
    if (auto* bandBrush = ctx.theme->ModalRibbonBrush(bandRect.left, bandRect.right)) {
        ctx.dc->FillRectangle(bandRect, bandBrush);
    }
    OverlayAssets::Instance().DrawTiled(ctx.dc, SpriteId::Tile_Noise_Dark, pb, 0.42f);

    // 3. [GameCSS] templatecommon.css:2962-2967 顶/中/底渐隐细线 + 顶/底细腻点状装饰线
    // 3. [GameCSS] templatecommon.css:2962-2967 top/middle/bottom fade hairlines + top/bottom delicate dotted rules
    ctx.theme->DrawHorizontalFadeLine(ctx.dc, pb.left, pb.top, panelW, 1.0f,
                                      D2D1::ColorF(246.0f / 255.0f, 240.0f / 255.0f, 240.0f / 255.0f, 0.24f));
    ctx.theme->DrawHorizontalDottedRule(ctx.dc, cx, pb.top + 4.0f, std::min(700.0f, panelW * 0.72f), 0.28f);

    if (drawMiddleDivider) {
        ctx.theme->DrawHorizontalFadeLine(ctx.dc, pb.left + 25.0f, pb.bottom - actionBarH, panelW - 50.0f, 1.0f,
                                          D2D1::ColorF(246.0f / 255.0f, 240.0f / 255.0f, 240.0f / 255.0f, 0.20f));
    }

    ctx.theme->DrawHorizontalDottedRule(ctx.dc, cx, pb.bottom - 6.0f, std::min(480.0f, panelW * 0.50f), 0.24f);
    ctx.theme->DrawHorizontalFadeLine(ctx.dc, pb.left, pb.bottom - 1.0f, panelW, 1.0f,
                                      D2D1::ColorF(246.0f / 255.0f, 240.0f / 255.0f, 240.0f / 255.0f, 0.24f));
}

// 绘制游戏原生无框键位提示式弹窗按钮（对齐实机截图与 keyguide.css:319：图标+文字，聚焦/悬停呈底部纯白渐隐线+柔和上扬白晕平滑展开）
// Draws a native boxless keyguide-style modal action button (aligned with live game screenshots & keyguide.css:319: icon+label with smooth expanding luminous white underline + soft upward glow)
void DrawNativeModalKeyguideButton(const RenderContext& ctx,
                                   const D2D1_RECT_F& bb,
                                   const std::wstring& label,
                                   bool pad,
                                   const KeyIconRect& kr,
                                   bool highlighted) {
    const float bw = bb.right - bb.left;
    const float bh = bb.bottom - bb.top;
    const float cx = (bb.left + bb.right) * 0.5f;
    const float cy = (bb.top + bb.bottom) * 0.5f;

    if (highlighted) {
        // [GameCSS] keyguide.css:319 柔和上扬半圆白晕（0.46）+ 斜纹高光 + 底部明亮纯白渐隐细线（随 modalBtnAlpha 从中心向外平滑展开）
        // [GameCSS] keyguide.css:319 soft upward half-circle white glow (0.46) + diagonal sheen + crisp luminous white fade underline (expands smoothly from center via modalBtnAlpha)
        const float anim = ctx.modalBtnAlpha;
        const float gw = std::max(24.0f, (bw - 16.0f) * anim);
        const D2D1_RECT_F glowRect = D2D1::RectF(cx - gw * 0.5f, bb.top + bh * 0.10f, cx + gw * 0.5f, bb.bottom - 1.0f);
        const SpriteInfo underlineInfo = GetSpriteInfo(SpriteId::CommonBg_CircleHalfUnderline);
        ID2D1Bitmap* commonBgAtlas = OverlayAssets::Instance().GetAtlas(underlineInfo.atlas);
        if (auto* glowBrush = ctx.theme->BrushByColor(D2D1::ColorF(1.0f, 248.0f / 255.0f, 236.0f / 255.0f, 0.46f * anim))) {
            if (commonBgAtlas) {
                const D2D1_ANTIALIAS_MODE prevAA = ctx.dc->GetAntialiasMode();
                ctx.dc->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);
                ctx.dc->FillOpacityMask(commonBgAtlas, glowBrush, D2D1_OPACITY_MASK_CONTENT_GRAPHICS,
                                        &glowRect, &underlineInfo.rect);
                if (auto* tabGlow = OverlayAssets::Instance().GetTabGlowBrush()) {
                    const float prevOp = tabGlow->GetOpacity();
                    tabGlow->SetOpacity(0.26f * anim);
                    ctx.dc->FillOpacityMask(commonBgAtlas, tabGlow, D2D1_OPACITY_MASK_CONTENT_GRAPHICS,
                                            &glowRect, &underlineInfo.rect);
                    tabGlow->SetOpacity(prevOp);
                }
                ctx.dc->SetAntialiasMode(prevAA);
            }
        }
        const float lw = std::max(16.0f, (bw - 24.0f) * anim);
        ctx.theme->DrawHorizontalFadeLine(ctx.dc, cx - lw * 0.5f, bb.bottom - 2.0f, lw, 1.5f,
                                          D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.92f * anim));
    }

    constexpr float kBtnIconH = 26.0f;
    constexpr float kBtnGap = 9.0f;
    const float iconDrawW = kr.valid ? (kBtnIconH * (kr.w / std::max(1.0f, kr.h))) : 0.0f;
    const float maxTextW = std::max(40.0f, bw - 20.0f - (kr.valid ? (iconDrawW + kBtnGap) : 0.0f));
    const float labelW = std::min(maxTextW, ctx.theme->MeasureTextWidth(label, ctx.theme->FormatValueLeft(), maxTextW));
    const float groupW = (kr.valid ? (iconDrawW + kBtnGap) : 0.0f) + labelW;
    const float startX = std::floor(cx - groupW * 0.5f);

    float textLeft = startX;
    if (kr.valid) {
        DrawKeyIconFitted(ctx.dc, pad ? AtlasId::Keyguide00 : AtlasId::Keyguide01,
                          D2D1::RectF(kr.x, kr.y, kr.x + kr.w, kr.y + kr.h),
                          startX, cy, kBtnIconH, highlighted ? 1.0f : 0.85f, nullptr);
        textLeft = startX + iconDrawW + kBtnGap;
    }
    const D2D1_RECT_F textRect = D2D1::RectF(textLeft, bb.top, bb.right - 6.0f, bb.bottom);
    ctx.theme->DrawTextShadowed(ctx.dc, label, ctx.theme->FormatValueLeft(), textRect,
                                highlighted ? (ctx.theme->PureWhite() ? ctx.theme->PureWhite() : ctx.theme->White())
                                            : ctx.theme->White());
}

// 渲染保存询问模态弹窗（对齐游戏原生 ModalMessageView 宽幅横带 + 点状装饰线 + 无框键位提示操作栏）
// Renders the save-prompt modal (aligned with native ModalMessageView wide ribbon + dotted rules + boxless keyguide action strip)
void RenderSavePromptModal(const RenderContext& ctx) {
    if (!ctx.model->savePrompt.active) return;

    const D2D1_RECT_F& pb = ctx.model->savePrompt.panelBounds;
    DrawNativeModalRibbon(ctx, pb, true, 60.0f);

    const std::wstring title = Utf8ToWide(I18nManager::Instance().GetText("cmm_prompt_unsaved_title", "Unsaved Changes"));
    const std::wstring msg = Utf8ToWide(I18nManager::Instance().GetText("cmm_prompt_unsaved_body",
        "You have unsaved changes. Do you want to save them before leaving?"));

    const float cx = (pb.left + pb.right) * 0.5f;
    ctx.theme->DrawTextShadowed(ctx.dc, title, ctx.theme->FormatValue(),
                                D2D1::RectF(cx - 420.0f, pb.top + 26.0f, cx + 420.0f, pb.top + 62.0f),
                                ctx.theme->Gold());
    ctx.theme->DrawTextShadowed(ctx.dc, msg, ctx.theme->FormatValue(),
                                D2D1::RectF(cx - 440.0f, pb.top + 68.0f, cx + 440.0f, pb.bottom - 70.0f),
                                ctx.theme->White());

    const std::wstring btnLabels[3] = {
        Utf8ToWide(I18nManager::Instance().GetText("cmm_key_save", "Save")),
        Utf8ToWide(I18nManager::Instance().GetText("cmm_prompt_discard", "Discard")),
        Utf8ToWide(I18nManager::Instance().GetText("cmm_prompt_cancel", "Cancel"))
    };

    const bool pad = (ctx.device == InputDevice::Gamepad);
    for (int i = 0; i < 3; ++i) {
        const D2D1_RECT_F& bb = ctx.model->savePrompt.buttonBounds[i];
        const bool highlighted = (ctx.model->savePrompt.selectedButton == i) || PointInRect(ctx.mouseX, ctx.mouseY, bb);
        KeyIconRect kr{};
        if (pad) {
            if (i == 0) kr = PadIconRectForBit(4);       // Start
            else if (i == 1) kr = PadIconRectForBit(15); // Y
            else kr = PadIconRectForBit(13);             // B
        } else {
            if (i == 0) kr = KeyIconRectForVK(VK_SPACE);
            else if (i == 1) kr = KeyIconRectForVK('R');
            else kr = KeyIconRectForVK(VK_ESCAPE);
        }
        DrawNativeModalKeyguideButton(ctx, bb, btnLabels[i], pad, kr, highlighted);
    }
}

// 渲染手柄虚拟键盘：对齐游戏原生深色面板、实时输入预览框与原版金框按键网格
// Renders the gamepad virtual keyboard: aligned with game-native dark panel, live input preview bar and native gold-framed key grid
void RenderVirtualKeyboard(const RenderContext& ctx) {
    const auto& vk = ctx.model->virtualKeyboard;
    if (!vk.active || !ctx.model->isEditingText || vk.keys.empty()) return;

    const D2D1_RECT_F& pb = vk.panelBounds;
    const float panelW = pb.right - pb.left;

    // 哑光深炭黑玻璃面板 + 顶/底平滑金色渐隐装饰线（去掉厚重卡片纹理与杂乱外框）
    // Matte dark charcoal glass panel + smooth top/bottom gold fade accent rules (clean, uncluttered)
    ID2D1SolidColorBrush* panelBg = ctx.theme->BrushByColor(D2D1::ColorF(0x13 / 255.0f, 0x12 / 255.0f, 0x11 / 255.0f, 0.96f));
    if (panelBg) {
        ctx.dc->FillRoundedRectangle(D2D1::RoundedRect(pb, 6.0f, 6.0f), panelBg);
    }
    OverlayAssets::Instance().DrawTiled(ctx.dc, SpriteId::Tile_Noise_Dark, pb, 0.35f);
    ID2D1SolidColorBrush* outerHairline = ctx.theme->BrushByColor(D2D1::ColorF(0x52 / 255.0f, 0x47 / 255.0f, 0x38 / 255.0f, 0.72f));
    if (outerHairline) {
        ctx.dc->DrawRoundedRectangle(D2D1::RoundedRect(pb, 6.0f, 6.0f), outerHairline, 1.0f);
    }
    ctx.theme->DrawHorizontalFadeLine(ctx.dc, pb.left + 24.0f, pb.top + 1.0f, panelW - 48.0f, 1.5f,
                                      D2D1::ColorF(249.0f / 255.0f, 213.0f / 255.0f, 152.0f / 255.0f, 0.55f));
    ctx.theme->DrawHorizontalFadeLine(ctx.dc, pb.left + 24.0f, pb.bottom - 2.0f, panelW - 48.0f, 1.0f,
                                      D2D1::ColorF(249.0f / 255.0f, 213.0f / 255.0f, 152.0f / 255.0f, 0.25f));

    // 1. 顶部简洁内凹输入预览栏（含左侧模式徽章与闪烁橙色光标）
    // 1. Sleek recessed live input preview bar (with mode tag and blinking orange caret)
    const D2D1_RECT_F& pr = vk.previewBounds;
    ID2D1SolidColorBrush* previewBg = ctx.theme->BrushByColor(D2D1::ColorF(0x0b / 255.0f, 0x0b / 255.0f, 0x0a / 255.0f, 0.92f));
    if (previewBg) {
        ctx.dc->FillRoundedRectangle(D2D1::RoundedRect(pr, 4.0f, 4.0f), previewBg);
    }
    ctx.theme->DrawHorizontalFadeLine(ctx.dc, pr.left + 6.0f, pr.bottom - 1.0f, (pr.right - pr.left) - 12.0f, 1.5f,
                                      D2D1::ColorF(249.0f / 255.0f, 213.0f / 255.0f, 152.0f / 255.0f, 0.65f));

    const std::wstring modeBadge = ctx.model->editingIsHexColor ? L"HEX" : (ctx.model->editingNumeric ? L"NUM" : (vk.shiftOn ? L"ABC" : L"abc"));
    const D2D1_RECT_F badgeR = D2D1::RectF(pr.left + 8.0f, pr.top + 6.0f, pr.left + 62.0f, pr.bottom - 6.0f);
    ID2D1SolidColorBrush* badgeBg = ctx.theme->BrushByColor(D2D1::ColorF(0x28 / 255.0f, 0x24 / 255.0f, 0x1d / 255.0f, 0.90f));
    if (badgeBg) ctx.dc->FillRoundedRectangle(D2D1::RoundedRect(badgeR, 3.0f, 3.0f), badgeBg);
    ctx.theme->DrawTextShadowed(ctx.dc, modeBadge, ctx.theme->FormatVersion(), badgeR, ctx.theme->Gold());

    const std::size_t caretByte = std::min(ctx.model->editingCaret, ctx.model->editingBuffer.size());
    std::string previewUtf8 = ctx.model->editingBuffer;
    for (char& ch : previewUtf8) {
        if (ch == '\n' || ch == '\r') ch = ' ';
    }
    const std::wstring beforeW = Utf8ToWide(previewUtf8.substr(0, caretByte));
    const std::wstring fullW = Utf8ToWide(previewUtf8);
    const D2D1_RECT_F textRect = D2D1::RectF(badgeR.right + 12.0f, pr.top, pr.right - 14.0f, pr.bottom);
    ctx.dc->PushAxisAlignedClip(textRect, D2D1_ANTIALIAS_MODE_ALIASED);
    if (fullW.empty()) {
        const std::wstring ph = Utf8ToWide(I18nManager::Instance().GetText("cmm_val_empty", "(Empty)"));
        ctx.theme->DrawTextShadowed(ctx.dc, ph, ctx.theme->FormatValueLeft(), textRect, ctx.theme->TextDim());
    } else {
        ctx.theme->DrawTextShadowed(ctx.dc, fullW, ctx.theme->FormatValueLeft(), textRect, ctx.theme->White());
    }
    if ((GetTickCount64() / 450) % 2 == 0 && ctx.theme->Orange()) {
        const float beforeWpx = ctx.theme->MeasureTextWidth(beforeW, ctx.theme->FormatValueLeft(), std::max(10.0f, textRect.right - textRect.left));
        const float cx = std::floor(std::min(textRect.left + beforeWpx, textRect.right - 2.0f)) + 0.5f;
        ctx.dc->DrawLine(D2D1::Point2F(cx, pr.top + 8.0f), D2D1::Point2F(cx, pr.bottom - 8.0f), ctx.theme->Orange(), 1.5f);
    }
    ctx.dc->PopAxisAlignedClip();

    // 2. 极简哑光键帽网格（无杂乱贴图叠印，功能键与字符键层次分明）
    // 2. Crisp flat matte keycap grid (no noisy textures stamped on tiny keys; distinct visual hierarchy for action vs character keys)
    int curRow = -1;
    int colIdxInRow = 0;
    for (const auto& k : vk.keys) {
        if (k.row != curRow) {
            curRow = k.row;
            colIdxInRow = 0;
        }
        const bool selected = (k.row == vk.selectedRow && colIdxInRow == vk.selectedCol);
        ++colIdxInRow;
        const bool hovered = PointInRect(ctx.mouseX, ctx.mouseY, k.bounds);
        const bool highlighted = selected || hovered;
        const bool isActiveShift = (k.kind == VirtualKeyKind::Shift && vk.shiftOn);
        const bool isSpecial = (k.kind != VirtualKeyKind::Char);
        const bool isConfirm = (k.kind == VirtualKeyKind::Confirm);

        D2D1_COLOR_F fillCol = D2D1::ColorF(0x1f / 255.0f, 0x1e / 255.0f, 0x1c / 255.0f, 0.94f);
        if (highlighted) {
            fillCol = D2D1::ColorF(0x3a / 255.0f, 0x31 / 255.0f, 0x22 / 255.0f, 0.98f);
        } else if (isActiveShift || isConfirm) {
            fillCol = D2D1::ColorF(0x2d / 255.0f, 0x27 / 255.0f, 0x1d / 255.0f, 0.96f);
        } else if (isSpecial) {
            fillCol = D2D1::ColorF(0x26 / 255.0f, 0x24 / 255.0f, 0x22 / 255.0f, 0.94f);
        }

        ID2D1SolidColorBrush* kbg = ctx.theme->BrushByColor(fillCol);
        if (kbg) {
            ctx.dc->FillRoundedRectangle(D2D1::RoundedRect(k.bounds, 4.0f, 4.0f), kbg);
        }

        if (highlighted && ctx.theme->Gold()) {
            const D2D1_RECT_F br = D2D1::RectF(std::floor(k.bounds.left) + 1.0f, std::floor(k.bounds.top) + 1.0f,
                                               std::floor(k.bounds.right) - 1.0f, std::floor(k.bounds.bottom) - 1.0f);
            ctx.dc->DrawRoundedRectangle(D2D1::RoundedRect(br, 4.0f, 4.0f), ctx.theme->Gold(), 2.0f);
        } else if ((isActiveShift || isConfirm) && ctx.theme->GoldDim()) {
            ctx.dc->DrawRoundedRectangle(D2D1::RoundedRect(k.bounds, 4.0f, 4.0f), ctx.theme->GoldDim(), 1.2f);
        } else {
            ID2D1SolidColorBrush* nb = ctx.theme->BrushByColor(D2D1::ColorF(0x3a / 255.0f, 0x35 / 255.0f, 0x2e / 255.0f, 0.85f));
            if (nb) ctx.dc->DrawRoundedRectangle(D2D1::RoundedRect(k.bounds, 4.0f, 4.0f), nb, 1.0f);
        }

        ID2D1Brush* fg = (highlighted || isActiveShift || isConfirm)
            ? static_cast<ID2D1Brush*>(ctx.theme->Gold())
            : (isSpecial ? static_cast<ID2D1Brush*>(ctx.theme->TextDim())
                         : static_cast<ID2D1Brush*>(ctx.theme->White()));
        ctx.theme->DrawTextShadowed(ctx.dc, k.label, ctx.theme->FormatValue(), k.bounds, fg);
    }
}

// 渲染游戏原生风格的 TSF/IMM32 输入法候选词弹窗（锚定在文本插入光标正下方，自动防裁切）
// Renders the game-native TSF/IMM32 IME candidate popup (anchored below the active text caret, auto-clamped inside the viewport)
void RenderImeCandidatePopup(const RenderContext& ctx) {
    if (!ctx.model->isEditingText || ctx.model->virtualKeyboard.active) return;
    const auto& cand = ctx.model->imeCandidates;
    const bool hasCands = cand.visible && !cand.candidates.empty();
    // 严格兜底：仅当成功拿到非空候选词时才自绘候选弹窗，避免在 Wine / Steam Deck 下与 Fcitx5/IBus 冲突或出现空框
    // Strict fail-open: only render the self-drawn candidate popup when non-empty candidates exist, preventing empty boxes or conflicts under Wine / Steam Deck
    if (!hasCands) return;
    const std::string& comp = !ctx.model->imeComposition.empty() ? ctx.model->imeComposition : cand.readingUtf8;

    const auto& vp = ctx.viewport;
    const float padX = 14.0f;
    const float padY = 8.0f;
    const float compH = comp.empty() ? 0.0f : 26.0f;
    const float candH = hasCands ? 34.0f : 0.0f;
    const float gapH = (!comp.empty() && hasCands) ? 8.0f : 0.0f;

    // 测量每条候选词宽度（横向排列，带 1. ~ 9. 序号）
    // Measure each candidate width (horizontal strip with 1..9 index badges)
    std::vector<std::wstring> itemTexts;
    std::vector<float> itemWidths;
    float candRowW = 0.0f;
    if (hasCands) {
        itemTexts.reserve(cand.candidates.size());
        itemWidths.reserve(cand.candidates.size());
        for (std::size_t i = 0; i < cand.candidates.size(); ++i) {
            std::wstring label = std::to_wstring(i + 1) + L". " + Utf8ToWide(cand.candidates[i]);
            const float w = std::max(44.0f, ctx.theme->MeasureTextWidth(label, ctx.theme->FormatValueLeft(), 260.0f) + 16.0f);
            itemTexts.push_back(std::move(label));
            itemWidths.push_back(w);
            candRowW += w + 6.0f;
        }
        if (cand.pageCount > 1u) {
            candRowW += 52.0f;
        }
    }

    const std::wstring compW = Utf8ToWide(comp);
    const float compWpx = compW.empty() ? 0.0f : (ctx.theme->MeasureTextWidth(compW, ctx.theme->FormatValueLeft(), 420.0f) + 16.0f);
    const float boxW = std::clamp(std::max(compWpx, candRowW) + padX * 2.0f, 160.0f, 760.0f);
    const float boxH = padY * 2.0f + compH + gapH + candH;

    // 锚定到光标下方；若超出底边则自动翻转到光标上方
    // Anchor below the caret; automatically flip above the caret if it would overflow the bottom edge
    float left = std::clamp(ctx.model->imeCaretDesignX - 10.0f, 24.0f, std::max(24.0f, vp.viewW - boxW - 24.0f));
    float top = ctx.model->imeCaretDesignY + ctx.model->imeCaretDesignH + 8.0f;
    if (top + boxH > vp.viewH - 24.0f) {
        top = std::max(24.0f, ctx.model->imeCaretDesignY - boxH - 8.0f);
    }
    const D2D1_RECT_F box = D2D1::RectF(std::floor(left), std::floor(top), std::floor(left + boxW), std::floor(top + boxH));

    // [GameCSS] templatecommon.css:2856 游戏原生深色噪点浮条 + 顶/底渐隐细线（无厚重黄框）
    // [GameCSS] templatecommon.css:2856 game-native dark noise-textured floating strip + top/bottom fade hairlines (no chunky yellow box)
    ID2D1SolidColorBrush* bg = ctx.theme->BrushByColor(D2D1::ColorF(0x17 / 255.0f, 0x18 / 255.0f, 0x1a / 255.0f, 0.94f));
    if (bg) {
        ctx.dc->FillRectangle(box, bg);
    }
    OverlayAssets::Instance().DrawTiled(ctx.dc, SpriteId::Tile_Noise_Dark, box, 0.36f);
    ctx.theme->DrawHorizontalFadeLine(ctx.dc, box.left, box.top, boxW, 1.0f,
                                      D2D1::ColorF(246.0f / 255.0f, 240.0f / 255.0f, 240.0f / 255.0f, 0.28f));
    ctx.theme->DrawHorizontalFadeLine(ctx.dc, box.left, box.bottom - 1.0f, boxW, 1.0f,
                                      D2D1::ColorF(246.0f / 255.0f, 240.0f / 255.0f, 240.0f / 255.0f, 0.22f));

    float curY = box.top + padY;
    if (!compW.empty()) {
        const D2D1_RECT_F cr = D2D1::RectF(box.left + padX, curY, box.right - padX, curY + compH);
        ctx.theme->DrawTextShadowed(ctx.dc, compW, ctx.theme->FormatValueLeft(), cr, ctx.theme->Gold());
        curY += compH;
        if (hasCands) {
            ctx.theme->DrawHorizontalFadeLine(ctx.dc, box.left + padX, curY + 3.0f, boxW - padX * 2.0f, 1.0f,
                                              D2D1::ColorF(246.0f / 255.0f, 240.0f / 255.0f, 240.0f / 255.0f, 0.16f));
            curY += gapH;
        }
    }

    if (hasCands) {
        float x = box.left + padX;
        const float maxX = box.right - padX - (cand.pageCount > 1u ? 48.0f : 0.0f);
        for (std::size_t i = 0; i < itemTexts.size(); ++i) {
            const float w = itemWidths[i];
            if (x + w > maxX && i > 0) break;
            const D2D1_RECT_F ir = D2D1::RectF(x, curY, std::min(x + w, maxX), curY + candH);
            const bool selected = (i == cand.selectedInPage);
            if (selected) {
                // 对齐游戏原生按键提示悬停风格：微弱暖光底 + 底部明亮渐隐细线（无厚边框）
                // Aligned with native keyguide hover: subtle warm wash + crisp luminous fade underline (no boxy border)
                ID2D1SolidColorBrush* selBg = ctx.theme->BrushByColor(D2D1::ColorF(0xee / 255.0f, 0xd6 / 255.0f, 0xa6 / 255.0f, 0.14f));
                if (selBg) {
                    ctx.dc->FillRectangle(ir, selBg);
                }
                ctx.theme->DrawHorizontalFadeLine(ctx.dc, ir.left + 2.0f, ir.bottom - 1.5f, (ir.right - ir.left) - 4.0f, 1.5f,
                                                  D2D1::ColorF(249.0f / 255.0f, 213.0f / 255.0f, 152.0f / 255.0f, 0.90f));
            }
            const D2D1_RECT_F tr = D2D1::RectF(ir.left + 8.0f, ir.top, ir.right - 4.0f, ir.bottom);
            ctx.theme->DrawTextShadowed(ctx.dc, itemTexts[i], ctx.theme->FormatValueLeft(), tr,
                                        selected ? static_cast<ID2D1Brush*>(ctx.theme->Gold())
                                                 : static_cast<ID2D1Brush*>(ctx.theme->White()));
            x += w + 6.0f;
        }
        if (cand.pageCount > 1u) {
            const std::wstring pg = std::to_wstring(cand.pageIndex + 1) + L"/" + std::to_wstring(cand.pageCount);
            const D2D1_RECT_F pr = D2D1::RectF(box.right - padX - 46.0f, curY, box.right - padX, curY + candH);
            ctx.theme->DrawTextShadowed(ctx.dc, pg, ctx.theme->FormatVersion(), pr, ctx.theme->TextDim());
        }
    }
}

// 渲染可点击的虚拟手柄测试面板：展示游戏原生手柄图标（LT/Start/RT、十字键、A/B/X/Y），方便键鼠用户直接测试手柄交互
// Renders the clickable virtual gamepad test overlay: displays native gamepad icons (LT/Start/RT, D-pad, A/B/X/Y) for testing gamepad interaction with a mouse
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
    DrawNativeModalRibbon(ctx, pb, false, 0.0f);

    // 1. 顶部统一搜索输入槽（游戏原生水墨斜纹槽 + 金色底部渐隐线，无生硬四边线框）
    // 1. Top unified search input well (game-native ink/diagonal well + gold bottom fade rule, no harsh wireframe box)
    const D2D1_RECT_F& ib = sb.barBounds;
    DrawNativeInputWell(ctx, ib, sb.editing);

    const float clearW = !ctx.model->editingBuffer.empty() ? 38.0f : 12.0f;
    const D2D1_RECT_F tr = D2D1::RectF(ib.left + 14.0f, ib.top + 2.0f, ib.right - clearW, ib.bottom - 2.0f);
    const std::wstring ph = Utf8ToWide(I18nManager::Instance().GetText("cmm_search_placeholder", "Search..."));
    DrawUnifiedTextField(ctx, tr, ctx.model->editingBuffer, ctx.model->editingCaret, ctx.model->editingSelAnchor, false, nullptr, ph);

    if (!ctx.model->editingBuffer.empty()) {
        const bool clrHov = PointInRect(ctx.mouseX, ctx.mouseY, sb.clearBtnBounds);
        ctx.theme->DrawTextShadowed(ctx.dc, L"×", ctx.theme->FormatValue(), sb.clearBtnBounds,
                                    clrHov ? static_cast<ID2D1Brush*>(ctx.theme->Gold())
                                           : static_cast<ID2D1Brush*>(ctx.theme->TextDim()));
    }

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
    DrawUnifiedTextField(ctx, tr, ctx.model->editingBuffer, ctx.model->editingCaret, ctx.model->editingSelAnchor,
                         true, &ctx.model->multilineScrollY, L"", &contentH, &maxScroll);

    if (maxScroll > 0.0f && contentH > 1.0f && ctx.theme->GoldDim()) {
        const float boxH = eb.bottom - eb.top - 16.0f;
        const float thumbH = std::max(24.0f, boxH * std::clamp(boxH / contentH, 0.15f, 1.0f));
        const float thumbY = eb.top + 8.0f + (boxH - thumbH) * (ctx.model->multilineScrollY / maxScroll);
        ctx.dc->FillRectangle(D2D1::RectF(eb.right - 7.0f, thumbY, eb.right - 3.0f, thumbY + thumbH), ctx.theme->GoldDim());
    }

    // 底部原生无框键位提示操作按钮（确认 / 取消）
    // Bottom native boxless keyguide action buttons (Confirm / Cancel)
    const std::wstring btnLabels[2] = {
        Utf8ToWide(I18nManager::Instance().GetText("cmm_key_confirm", "Confirm")),
        Utf8ToWide(I18nManager::Instance().GetText("cmm_key_cancel", "Cancel"))
    };
    const D2D1_RECT_F btnRects[2] = { mm.confirmBtnBounds, mm.cancelBtnBounds };
    const bool pad = (ctx.device == InputDevice::Gamepad);
    const KeyIconRect icons[2] = {
        pad ? PadIconRectForBit(4) : KeyIconRectForVK(VK_RETURN),
        pad ? PadIconRectForBit(13) : KeyIconRectForVK(VK_ESCAPE)
    };
    for (int i = 0; i < 2; ++i) {
        const bool hov = PointInRect(ctx.mouseX, ctx.mouseY, btnRects[i]);
        DrawNativeModalKeyguideButton(ctx, btnRects[i], btnLabels[i], pad, icons[i], hov);
    }
}

// 渲染通用游戏原生风格确认弹窗（对齐 ModalMessageView 宽幅横带 + 点状装饰线 + 无框键位提示操作栏）
// Renders the reusable game-native confirmation modal (aligned with ModalMessageView wide ribbon + dotted rules + boxless keyguide action bar)
void RenderConfirmModal(const RenderContext& ctx) {
    const auto& cm = ctx.model->confirmModal;
    if (!cm.active) return;

    const D2D1_RECT_F& pb = cm.panelBounds;
    DrawNativeModalRibbon(ctx, pb, true, 60.0f);

    const float cx = (pb.left + pb.right) * 0.5f;
    const D2D1_RECT_F titleR = D2D1::RectF(cx - 420.0f, pb.top + 26.0f, cx + 420.0f, pb.top + 62.0f);
    ctx.theme->DrawTextShadowed(ctx.dc, Utf8ToWide(cm.title_utf8), ctx.theme->FormatValue(), titleR, ctx.theme->Gold());

    const D2D1_RECT_F msgR = D2D1::RectF(cx - 440.0f, pb.top + 68.0f, cx + 440.0f, pb.bottom - 70.0f);
    ctx.theme->DrawTextShadowed(ctx.dc, Utf8ToWide(cm.message_utf8), ctx.theme->FormatValue(), msgR, ctx.theme->White());

    const std::wstring labels[2] = {
        Utf8ToWide(cm.yes_text_utf8.empty() ? I18nManager::Instance().GetText("cmm_key_confirm", "Confirm") : cm.yes_text_utf8),
        Utf8ToWide(cm.no_text_utf8.empty() ? I18nManager::Instance().GetText("cmm_key_cancel", "Cancel") : cm.no_text_utf8)
    };
    const bool pad = (ctx.device == InputDevice::Gamepad);
    const KeyIconRect icons[2] = {
        pad ? PadIconRectForBit(12) : KeyIconRectForVK(VK_SPACE),
        pad ? PadIconRectForBit(13) : KeyIconRectForVK(VK_ESCAPE)
    };
    for (int i = 0; i < 2; ++i) {
        const D2D1_RECT_F& br = cm.buttonBounds[i];
        const bool sel = (cm.selectedButton == i) || PointInRect(ctx.mouseX, ctx.mouseY, br);
        DrawNativeModalKeyguideButton(ctx, br, labels[i], pad, icons[i], sel);
    }
}

// 渲染全屏游戏设置风格文件浏览器（去除无用页签栏，顶部紧凑驱动器枚举器 + 路径面包屑，左侧 53px 原生列表与可拖拽滚动条，右侧检查器与统一文件名输入框）
// Renders the full-screen game-settings-styled file browser (no redundant tabbar; compact top drive enum + breadcrumb, left 53px native list + draggable scrollbar, right inspector + unified filename box)
void RenderFileBrowserModal(const RenderContext& ctx) {
    const auto& fb = ctx.model->fileBrowser;
    if (!fb.active) return;

    const auto& vp = ctx.viewport;
    auto& assets = OverlayAssets::Instance();

    // 1. 与主设置页一致的装饰线与右上角版本号
    // 1. Matching deco lines and top-right version label from the main settings view
    const std::wstring ver = L"Crimson Mod Menu v" + Utf8ToWide(CRIMSON_MOD_MENU_VERSION_STRING);
    ctx.theme->DrawTextShadowed(ctx.dc, ver, ctx.theme->FormatVersion(),
                                D2D1::RectF(vp.viewW - 560.0f, 44.0f, vp.viewW - 100.0f, 68.0f),
                                ctx.theme->TextDim());
    ctx.theme->DrawVerticalFadeLine(ctx.dc, vp.DecoVerX(), Layout::kDecoVerTop, 1.0f,
                                    vp.DecoVerH(), D2D1::ColorF(246.0f / 255.0f, 240.0f / 255.0f, 240.0f / 255.0f, 0.08f));
    ctx.theme->DrawHorizontalFadeLine(ctx.dc, vp.DecoHorRight() - Layout::kDecoHorWidth, vp.DecoHorY(),
                                      Layout::kDecoHorWidth, 1.0f, D2D1::ColorF(246.0f / 255.0f, 240.0f / 255.0f, 240.0f / 255.0f, 0.08f));

    // 2. 顶部路径导航栏（y = 78..118，位于列表上方，取代无用页签栏）：原生左右箭头盘符选择器 + ↑ 上级目录 + 当前路径面包屑
    // 2. Top path navigation header (y = 78..118 above the list, replacing redundant tabbar): native L/R drive switcher + Up button + breadcrumb path
    if (!fb.drives.empty()) {
        const bool dlHov = PointInRect(ctx.mouseX, ctx.mouseY, fb.driveLeftBounds);
        const bool drHov = PointInRect(ctx.mouseX, ctx.mouseY, fb.driveRightBounds);
        DrawArrow(ctx, SpriteId::OptionButton_Left, fb.driveLeftBounds, false, dlHov, fb.drives.size() <= 1u);
        DrawArrow(ctx, SpriteId::OptionButton_Right, fb.driveRightBounds, false, drHov, fb.drives.size() <= 1u);
        const std::string curDrive = (fb.currentDriveIndex < fb.drives.size()) ? (fb.drives[fb.currentDriveIndex] + "\\") : "C:\\";
        ctx.theme->DrawTextShadowed(ctx.dc, Utf8ToWide(curDrive), ctx.theme->FormatValue(), fb.driveLabelBounds, ctx.theme->Gold());
    }

    const bool upHov = PointInRect(ctx.mouseX, ctx.mouseY, fb.upBtnBounds);
    ID2D1SolidColorBrush* ubg = ctx.theme->BrushByColor(
        upHov ? D2D1::ColorF(0x36 / 255.0f, 0x2f / 255.0f, 0x22 / 255.0f, 0.94f)
              : D2D1::ColorF(0x1e / 255.0f, 0x1d / 255.0f, 0x1b / 255.0f, 0.88f));
    if (ubg) ctx.dc->FillRoundedRectangle(D2D1::RoundedRect(fb.upBtnBounds, 3.0f, 3.0f), ubg);
    if (upHov && ctx.theme->Gold()) ctx.dc->DrawRoundedRectangle(D2D1::RoundedRect(fb.upBtnBounds, 3.0f, 3.0f), ctx.theme->Gold(), 1.5f);
    else if (ctx.theme->GoldDim()) ctx.dc->DrawRoundedRectangle(D2D1::RoundedRect(fb.upBtnBounds, 3.0f, 3.0f), ctx.theme->GoldDim(), 0.9f);
    ctx.theme->DrawTextShadowed(ctx.dc, L"↑", ctx.theme->FormatValue(), fb.upBtnBounds,
                                upHov ? static_cast<ID2D1Brush*>(ctx.theme->Gold()) : static_cast<ID2D1Brush*>(ctx.theme->White()));

    const D2D1_RECT_F pathR = D2D1::RectF(fb.upBtnBounds.right + 16.0f, fb.upBtnBounds.top,
                                          fb.listBounds.right, fb.upBtnBounds.bottom);
    ctx.theme->DrawTextShadowed(ctx.dc, Utf8ToWide(fb.currentDir), ctx.theme->FormatValueLeft(), pathR, ctx.theme->White());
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

        const D2D1_RECT_F er = D2D1::RectF(e.bounds.left + 26.0f, e.bounds.top, e.bounds.right - 160.0f, e.bounds.bottom);
        ctx.theme->DrawTextShadowed(ctx.dc, Utf8ToWide(e.name_utf8), ctx.theme->FormatItem(), er,
                                    e.is_dir ? static_cast<ID2D1Brush*>(ctx.theme->Gold())
                                             : static_cast<ID2D1Brush*>(ctx.theme->White()));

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
        ctx.theme->DrawTextShadowed(ctx.dc, metaTag, ctx.theme->FormatVersion(), tagR,
                                    (sel && e.is_dir) ? static_cast<ID2D1Brush*>(ctx.theme->Gold())
                                                      : static_cast<ID2D1Brush*>(ctx.theme->TextDim()));
        if (e.is_dir) {
            const float cy = (e.bounds.top + e.bounds.bottom) * 0.5f;
            const D2D1_RECT_F arrR = D2D1::RectF(e.bounds.right - 36.0f, cy - 14.0f, e.bounds.right - 16.0f, cy + 14.0f);
            DrawArrow(ctx, SpriteId::OptionButton_Right, arrR, sel, hov, false);
        }
    }

    // 原生可拖拽 1px 轨道 + 5px 滑块（与 RenderSettingList 完全一致）
    // Native draggable 1px track + 5px thumb (identical to RenderSettingList)
    if (fb.scrollbarThumbBounds.bottom > fb.scrollbarThumbBounds.top) {
        const float tx = std::floor(lb.right + 8.0f);
        if (ctx.theme->ScrollTrack()) {
            ctx.dc->FillRectangle(D2D1::RectF(tx, lb.top, tx + 1.0f, lb.bottom), ctx.theme->ScrollTrack());
        }
        const bool thumbHov = fb.isDraggingScrollbar || PointInRect(ctx.mouseX, ctx.mouseY, fb.scrollbarThumbBounds);
        if (ctx.theme->White() && ctx.theme->PureWhite()) {
            ctx.dc->FillRectangle(fb.scrollbarThumbBounds, thumbHov ? ctx.theme->PureWhite() : ctx.theme->White());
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
        detailInfo += "\n\nFilter: " + fb.filter_utf8;
    }
    const D2D1_RECT_F infoR = D2D1::RectF(dLeft, dTop + 68.0f, dRight, dTop + 210.0f);
    ctx.theme->DrawTextShadowed(ctx.dc, Utf8ToWide(detailInfo), ctx.theme->FormatDescBody(), infoR, ctx.theme->White());

    if (fb.fileNameBounds.right > fb.fileNameBounds.left) {
        const D2D1_RECT_F& fnR = fb.fileNameBounds;
        const D2D1_RECT_F lblR = D2D1::RectF(fnR.left, fnR.top - 26.0f, fnR.right, fnR.top - 4.0f);
        const std::wstring fnLabel = Utf8ToWide(I18nManager::Instance().GetText("cmm_file_name", "File Name"));
        ctx.theme->DrawTextShadowed(ctx.dc, fnLabel, ctx.theme->FormatVersion(), lblR, ctx.theme->TextDim());

        DrawNativeInputWell(ctx, fnR, fb.editingFileName);

        const D2D1_RECT_F tr = D2D1::RectF(fnR.left + 14.0f, fnR.top + 2.0f, fnR.right - 14.0f, fnR.bottom - 2.0f);
        if (fb.editingFileName) {
            DrawUnifiedTextField(ctx, tr, ctx.model->editingBuffer, ctx.model->editingCaret, ctx.model->editingSelAnchor, false, nullptr);
        } else {
            ctx.theme->DrawTextShadowed(ctx.dc, Utf8ToWide(fb.fileNameBuffer), ctx.theme->FormatValueLeft(), tr, ctx.theme->White());
        }
    }

    const std::wstring confirmLbl = (fb.mode == CRIMSON_FILE_SAVE)
        ? Utf8ToWide(I18nManager::Instance().GetText("cmm_key_save", "Save"))
        : Utf8ToWide(I18nManager::Instance().GetText("cmm_key_select", "Select"));
    const std::wstring cancelLbl = Utf8ToWide(I18nManager::Instance().GetText("cmm_key_cancel", "Cancel"));
    const std::wstring btnLabels[2] = { confirmLbl, cancelLbl };
    const D2D1_RECT_F btnRects[2] = { fb.confirmBtnBounds, fb.cancelBtnBounds };
    const bool pad = (ctx.device == InputDevice::Gamepad);
    const KeyIconRect btnIcons[2] = {
        pad ? PadIconRectForBit(4) : KeyIconRectForVK(VK_SPACE),
        pad ? PadIconRectForBit(13) : KeyIconRectForVK(VK_ESCAPE)
    };
    for (int i = 0; i < 2; ++i) {
        const bool hov = PointInRect(ctx.mouseX, ctx.mouseY, btnRects[i]);
        DrawNativeModalKeyguideButton(ctx, btnRects[i], btnLabels[i], pad, btnIcons[i], hov);
    }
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
