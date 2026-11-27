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

    // [GameCSS] settingsview.css:74-77 #SliderBackBg (opacity:0.6 #252423) + .setting-slider-list-back-color (opacity:1.0 diagonal_03_1 × #3f3b36) 行/滑条背景配色
    // [GameCSS] settingsview.css:74-77 #SliderBackBg (opacity:0.6 #252423) + .setting-slider-list-back-color (opacity:1.0 diagonal_03_1 × #3f3b36) — row/slider background colors
    // 1. 水墨底纹（tex_ink_row.png：#252423 底板）
    // 1. Ink row base texture (tex_ink_row.png: #252423 base plate)
    assets.DrawSprite(ctx.dc, SpriteId::InkRow_Sheet, row.bounds, 1.0f);

    // 2. 设置行斜纹材质带（settingsview.css:76-77：60px diagonal_03_1 × #3f3b36，左侧实色 0.85 -> 右侧淡出，形成清晰深炭灰行条）
    // 2. Diagonal texture band on the setting row (settingsview.css:76-77: 60px diagonal_03_1 × #3f3b36, solid 0.85 on the left fading out to the right, forming a clear dark-charcoal row strip)
    assets.DrawTiled(ctx.dc, SpriteId::Tile_Band_Diag, row.bounds, 0.85f);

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

    // 4. 聚焦态（对齐 settingsview.html + itemlist.css:37 .color-long-bg：#eed6a6 向右 635.6px 渐隐 + settingsview.css:36-39 #f9d598 4px 实线圆角外框）
    // 4. Focused state (aligned with settingsview.html + itemlist.css:37 .color-long-bg: #eed6a6 fading right over 635.6px + settingsview.css:36-39 #f9d598 4px solid rounded frame)
    if (focused) {
        const float borderIn = std::max(0.45f, ctx.focusLineAlpha);
        const D2D1_RECT_F inner = D2D1::RectF(std::floor(row.bounds.left) + 4.0f, std::floor(row.bounds.top) + 4.0f,
                                              std::floor(row.bounds.right) - 4.0f, std::floor(row.bounds.bottom) - 4.0f);

        if (ctx.theme->FocusInkMaskBrush()) {
            const float prevOp = ctx.theme->FocusInkMaskBrush()->GetOpacity();
            ctx.theme->FocusInkMaskBrush()->SetOpacity(borderIn);
            ctx.dc->FillRectangle(inner, ctx.theme->FocusInkMaskBrush());
            ctx.theme->FocusInkMaskBrush()->SetOpacity(prevOp);
        } else if (ctx.theme->FocusWash()) {
            ctx.dc->FillRectangle(inner, ctx.theme->FocusWash());
        }

        // [GameCSS] settingsview.css:36-39: border-width: 4px; border-style: solid; border-color: #f9d598; border-radius: 3px;
        // [GameCSS] settingsview.css:36-39: border-width: 4px; border-style: solid; border-color: #f9d598; border-radius: 3px;
        // [GameCSS] itemlist.css:4 .list-item-focus-line: border-width: 4px; border-style: solid; border-color: #f9d598; border-radius: 3px;
        // [GameCSS] itemlist.css:4 .list-item-focus-line: border-width: 4px; border-style: solid; border-color: #f9d598; border-radius: 3px;
        // #f9d598 原版实线外框（border-radius: 3px，4px 精确线宽，内缩 2px 使描边精准贴合外边缘）
        // #f9d598 native solid outer frame (border-radius: 3px, crisp 4px line width, inset by 2px to align stroke)
        const D2D1_RECT_F borderRect = D2D1::RectF(std::floor(row.bounds.left) + 2.0f, std::floor(row.bounds.top) + 2.0f,
                                                   std::floor(row.bounds.right) - 2.0f, std::floor(row.bounds.bottom) - 2.0f);
        const D2D1_ROUNDED_RECT rounded = D2D1::RoundedRect(borderRect, 3.0f, 3.0f);
        if (ctx.theme->Gold()) {
            const float prevOp = ctx.theme->Gold()->GetOpacity();
            ctx.theme->Gold()->SetOpacity(borderIn);
            ctx.dc->DrawRoundedRectangle(rounded, ctx.theme->Gold(), 4.0f);
            ctx.theme->Gold()->SetOpacity(prevOp);
        }
    }

    if (row.item.read_only && row.kind != RowKind::ModHeader && ctx.theme->DimOverlay()) {
        ctx.dc->FillRectangle(row.bounds, ctx.theme->DimOverlay());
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
                          const std::wstring& placeholder = L"") {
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
    ctx.model->imeCaretDesignX = caretX;
    ctx.model->imeCaretDesignY = visualCaretTop;
    ctx.model->imeCaretDesignH = caretH;
    OverlayInput::Instance().SetImeCaretClientPos(
        ctx.viewport.VirtualToClientX(caretX),
        ctx.viewport.VirtualToClientY(visualCaretTop),
        static_cast<int>(std::lround(caretH * ctx.viewport.scale)));

    if ((GetTickCount64() / 450) % 2 == 0 && ctx.theme->Orange()) {
        const float cx = std::floor(std::clamp(caretX, textRect.left, textRect.right - 2.0f)) + 0.5f;
        ctx.dc->DrawLine(D2D1::Point2F(cx, visualCaretTop), D2D1::Point2F(cx, visualCaretTop + caretH), ctx.theme->Orange(), 1.5f);
    }

    ctx.dc->PopAxisAlignedClip();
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

    const bool multiline = false;

    // 编辑态左对齐文本以便精确计算光标/选区位置
    // Left-align text while editing so caret/selection positions can be computed precisely
    IDWriteTextFormat* editFmt = multiline ? ctx.theme->FormatEditMultiline() : ctx.theme->FormatValueLeft();
    if (!editFmt) editFmt = fmt;

    const std::size_t caretByte = std::min(ctx.model->editingCaret, ctx.model->editingBuffer.size());
    const std::size_t selAnchor = std::min(ctx.model->editingSelAnchor, ctx.model->editingBuffer.size());
    const std::string beforeCaret = ctx.model->editingBuffer.substr(0, caretByte);
    const std::string afterCaret = ctx.model->editingBuffer.substr(caretByte);
    const std::wstring wBefore = Utf8ToWide(beforeCaret);
    const std::wstring wComp = Utf8ToWide(ctx.model->imeComposition);
    const std::wstring wAfter = Utf8ToWide(afterCaret);
    const std::wstring wAll = wBefore + wComp + wAfter;

    const float layoutW = std::max(10.0f, tr.right - tr.left);
    const float layoutH = multiline ? 20000.0f : std::max(16.0f, tr.bottom - tr.top);

    IDWriteTextLayout* layout = nullptr;
    if (ctx.theme->DWriteFactory()) {
        ctx.theme->DWriteFactory()->CreateTextLayout(
            wAll.c_str(), static_cast<UINT32>(wAll.size()), editFmt, layoutW, layoutH, &layout);
    }

    // 3. 计算文本总高度与光标在排版中的精确局部坐标，驱动多行自动滚动
    // 3. Compute total text height and caret layout position to drive automatic multiline scrolling
    float caretX = tr.left;
    float caretTop = tr.top + (multiline ? 2.0f : 10.0f);
    float caretH = multiline ? 22.0f : 22.0f;
    float multilineScrollY = 0.0f;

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
            caretX = tr.left + px;
            caretTop = tr.top + py;
            if (cm.height > 4.0f) caretH = cm.height;
        }

        if (multiline) {
            DWRITE_TEXT_METRICS tm{};
            if (SUCCEEDED(layout->GetMetrics(&tm))) {
                const float boxH = std::max(10.0f, tr.bottom - tr.top);
                const float maxScroll = std::max(0.0f, tm.height - boxH);
                if (caretTop - tr.top < ctx.model->multilineScrollY) {
                    ctx.model->multilineScrollY = std::max(0.0f, caretTop - tr.top);
                } else if (caretTop + caretH - tr.top > ctx.model->multilineScrollY + boxH) {
                    ctx.model->multilineScrollY = std::min(maxScroll, caretTop + caretH - tr.top - boxH);
                }
                ctx.model->multilineScrollY = std::clamp(ctx.model->multilineScrollY, 0.0f, maxScroll);
                multilineScrollY = ctx.model->multilineScrollY;
            }
        }
    }

    // 1. 选区高亮（Shift+方向键 / Ctrl+A）
    // 1. Selection highlight (Shift+arrows / Ctrl+A)
    if (layout && selAnchor != caretByte && wComp.empty() && ctx.theme->EditSelection()) {
        const std::size_t s0Byte = std::min(selAnchor, caretByte);
        const std::size_t s1Byte = std::max(selAnchor, caretByte);
        const auto u0 = static_cast<UINT32>(Utf8ToWide(ctx.model->editingBuffer.substr(0, s0Byte)).size());
        const auto u1 = static_cast<UINT32>(Utf8ToWide(ctx.model->editingBuffer.substr(0, s1Byte)).size());
        UINT32 hitCount = 0;
        layout->HitTestTextRange(u0, u1 - u0, tr.left, tr.top - multilineScrollY, nullptr, 0, &hitCount);
        if (hitCount > 0) {
            std::vector<DWRITE_HIT_TEST_METRICS> hits(hitCount);
            if (SUCCEEDED(layout->HitTestTextRange(u0, u1 - u0, tr.left, tr.top - multilineScrollY, hits.data(), hitCount, &hitCount))) {
                for (UINT32 k = 0; k < hitCount; ++k) {
                    const auto& h = hits[k];
                    ctx.dc->FillRectangle(D2D1::RectF(h.left, h.top, h.left + h.width, h.top + h.height),
                                          ctx.theme->EditSelection());
                }
            }
        }
    }

    // 2. 绘制文本正文（带游戏 2px 阴影）
    // 2. Draw the text body (with the game's 2px shadow)
    if (layout && ctx.theme->White()) {
        if (ctx.theme->Shadow()) {
            ctx.dc->DrawTextLayout(D2D1::Point2F(tr.left + 2.0f, tr.top + 2.0f - multilineScrollY), layout, ctx.theme->Shadow());
        }
        ctx.dc->DrawTextLayout(D2D1::Point2F(tr.left, tr.top - multilineScrollY), layout, ctx.theme->PureWhite() ? ctx.theme->PureWhite() : ctx.theme->White());
    } else {
        ctx.theme->DrawTextShadowed(ctx.dc, wAll, editFmt, tr, ctx.theme->White());
    }

    // 3. IME 组合串下划线
    // 3. IME composition string underline
    if (layout) {
        const auto compStartU = static_cast<UINT32>(wBefore.size());
        const auto compLenU = static_cast<UINT32>(wComp.size());
        if (ctx.model->imeActive && compLenU > 0 && ctx.theme->Gold()) {
            UINT32 hitCount = 0;
            layout->HitTestTextRange(compStartU, compLenU, tr.left, tr.top - multilineScrollY, nullptr, 0, &hitCount);
            if (hitCount > 0) {
                std::vector<DWRITE_HIT_TEST_METRICS> hits(hitCount);
                if (SUCCEEDED(layout->HitTestTextRange(compStartU, compLenU, tr.left, tr.top - multilineScrollY, hits.data(), hitCount, &hitCount))) {
                    for (UINT32 k = 0; k < hitCount; ++k) {
                        const auto& h = hits[k];
                        const float uy = std::floor(h.top + h.height) - 0.5f;
                        ctx.dc->DrawLine(D2D1::Point2F(h.left, uy), D2D1::Point2F(h.left + h.width, uy), ctx.theme->Gold(), 1.0f);
                    }
                }
            }
        }
        layout->Release();
    }

    // 滚动条指示器（多行文本溢出时在右缘绘制细滑动块）
    // Scrollbar indicator (draws a thin scroll thumb on the right edge when multiline text overflows)
    if (multiline && ctx.theme->GoldDim()) {
        const float boxH = std::max(10.0f, tr.bottom - tr.top);
        if (multilineScrollY > 0.0f || boxH < 200.0f) {
            const float thumbH = std::max(14.0f, boxH * 0.35f);
            const float thumbY = tr.top + (boxH - thumbH) * std::clamp(multilineScrollY / 200.0f, 0.0f, 1.0f);
            ctx.dc->FillRectangle(D2D1::RectF(tr.right - 3.0f, thumbY, tr.right, thumbY + thumbH), ctx.theme->GoldDim());
        }
    }

    // 4. 通知窗口线程更新系统 IME 候选窗到当前光标正下方，并记录设计坐标供自绘候选框定位
    // 4. Notifies the window thread to move the system IME candidate window right below the current caret, and records design coords for self-drawn popup
    const float visualCaretTop = caretTop - multilineScrollY;
    ctx.model->imeCaretDesignX = caretX;
    ctx.model->imeCaretDesignY = visualCaretTop;
    ctx.model->imeCaretDesignH = caretH;
    OverlayInput::Instance().SetImeCaretClientPos(
        ctx.viewport.VirtualToClientX(caretX),
        ctx.viewport.VirtualToClientY(visualCaretTop),
        static_cast<int>(std::lround(caretH * ctx.viewport.scale)));

    // 5. 闪烁光标（对齐 cdcommon.css .builtin_text_caret: #f19408）
    // 5. Blinking caret (aligned with cdcommon.css .builtin_text_caret: #f19408)
    if ((GetTickCount64() / 450) % 2 == 0) {
        ID2D1Brush* caretBrush = ctx.theme->Orange() ? static_cast<ID2D1Brush*>(ctx.theme->Orange())
                                                     : static_cast<ID2D1Brush*>(ctx.theme->White());
        if (caretBrush) {
            const float cx = std::floor(std::clamp(caretX, tr.left, tr.right - 2.0f)) + 0.5f;
            ctx.dc->DrawLine(D2D1::Point2F(cx, visualCaretTop), D2D1::Point2F(cx, visualCaretTop + caretH), caretBrush, 1.5f);
        }
    }

    ctx.dc->PopAxisAlignedClip();
}

// 渲染单个设置行：分节标题 / 长文本说明块 / 普通控件行（开关、数值、滑条、下拉、按钮、键位、颜色等）
// Renders a single setting row: section header / long-text block / regular control row (toggle, number, slider, dropdown, button, keybind, color, ...)
void RenderSettingRow(const RenderContext& ctx, std::size_t index, const DisplayRow& row) {
    auto& assets = OverlayAssets::Instance();

    // 分组标题行（普通分组不可聚焦；可折叠分组支持聚焦高亮与原生折叠指示箭头）
    // Section header row (non-collapsible sections are not focusable; collapsible sections support focus highlight and fold chevron)
    if (row.kind == RowKind::Section) {
        const bool secFocused = row.collapsible && (index == ctx.model->selectedRowIndex);
        const bool secHovered = row.collapsible && PointInRect(ctx.mouseX, ctx.mouseY, row.bounds);
        if (row.collapsible) {
            RenderRowBackground(ctx, row, secFocused, secHovered);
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
                                                                    : static_cast<ID2D1Brush*>(ctx.theme->White()));
        return;
    }

    // 结构化只读表格控件（游戏原生深炭黑容器 + 金色表头 + 细渐隐分割线 + 交替行底纹）
    // Structured read-only table control (game-native dark charcoal container + gold header + fade divider + alternating row tint)
    if (row.kind == RowKind::Table) {
        const bool tblFocused = (index == ctx.model->selectedRowIndex);
        const D2D1_RECT_F& tb = row.bounds;
        ID2D1SolidColorBrush* bg = ctx.theme->BrushByColor(D2D1::ColorF(0x18 / 255.0f, 0x17 / 255.0f, 0x16 / 255.0f, 0.78f));
        if (bg) ctx.dc->FillRoundedRectangle(D2D1::RoundedRect(tb, 3.0f, 3.0f), bg);
        ID2D1Brush* border = tblFocused ? static_cast<ID2D1Brush*>(ctx.theme->Gold())
                                        : static_cast<ID2D1Brush*>(ctx.theme->BrushByColor(D2D1::ColorF(0x4a / 255.0f, 0x43 / 255.0f, 0x38 / 255.0f, 0.75f)));
        if (border) ctx.dc->DrawRoundedRectangle(D2D1::RoundedRect(tb, 3.0f, 3.0f), border, tblFocused ? 2.5f : 1.0f);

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
            // [GameHTML] settingsview.html:179-192 <component name="SettingButton" css="setting-button-item-wrap">
            // [GameHTML] settingsview.html:179-192 <component name="SettingButton" css="setting-button-item-wrap">
            // [GameHTML] selection.thtml:7-25 <component name="CommonButtonWithText">
            // [GameHTML] selection.thtml:7-25 <component name="CommonButtonWithText">
            // [GameCSS] selection.css:1 #ButtonBackBg { background-image: textureid(cd_inventory_button_bg_00); background-color: #252423; background-blend-mode: multiply; }
            // [GameCSS] selection.css:1 #ButtonBackBg { background-image: textureid(cd_inventory_button_bg_00); background-color: #252423; background-blend-mode: multiply; }
            // [GameCSS] settingsview.css:59-64 .setting-button-item-wrap, .setting-button-widget
            // [GameCSS] settingsview.css:59-64 .setting-button-item-wrap, .setting-button-widget
            const D2D1_RECT_F btnRect = row.inlineBtnBounds;
            const bool btnHovered = PointInRect(ctx.mouseX, ctx.mouseY, btnRect) || PointInRect(ctx.mouseX, ctx.mouseY, row.bounds);
            const bool btnHighlighted = (focused || btnHovered) && !row.item.read_only;

            // 绘制按钮深色底板
            // Draw button dark backplate
            ID2D1SolidColorBrush* bgBrush = ctx.theme->BrushByColor(D2D1::ColorF(0x25 / 255.0f, 0x24 / 255.0f, 0x23 / 255.0f, row.item.read_only ? 0.45f : 0.88f));
            if (bgBrush) {
                ctx.dc->FillRoundedRectangle(D2D1::RoundedRect(btnRect, 3.0f, 3.0f), bgBrush);
            }

            // 绘制游戏原生按钮材质：cd_inventory_button_bg_00
            // Draw native game button texture: cd_inventory_button_bg_00
            OverlayAssets::Instance().DrawSprite(ctx.dc, SpriteId::ItemSlot_InventoryButtonBg00, btnRect, row.item.read_only ? 0.40f : 0.90f);

            // 悬停/聚焦态微光与斜纹洗边
            // Hover / focus glow and diagonal pattern wash
            if (btnHighlighted) {
                // [GameCSS] itemlist.css:40 .list-item-hover-bg: diagonal_01_alpha × #eed6a6
                // [GameCSS] itemlist.css:40 .list-item-hover-bg: diagonal_01_alpha × #eed6a6
                OverlayAssets::Instance().DrawTiled(ctx.dc, SpriteId::Pattern_Diagonal01Alpha, btnRect, 0.20f);
                ID2D1SolidColorBrush* goldWash = ctx.theme->BrushByColor(D2D1::ColorF(0xee / 255.0f, 0xd6 / 255.0f, 0xa6 / 255.0f, 0.18f));
                if (goldWash) {
                    ctx.dc->FillRoundedRectangle(D2D1::RoundedRect(btnRect, 3.0f, 3.0f), goldWash);
                }
            }

            // 绘制边框：聚焦金框(#f9d598)、悬停暖框(#cba872)或默认深金框(#4a4338)
            // Draw border: focus gold frame (#f9d598), hover warm frame (#cba872) or default dark frame (#4a4338)
            if (row.item.read_only) {
                if (ctx.theme->Disabled()) {
                    ctx.dc->DrawRoundedRectangle(D2D1::RoundedRect(btnRect, 3.0f, 3.0f), ctx.theme->Disabled(), 1.0f);
                }
            } else if (focused && ctx.theme->Gold()) {
                ctx.dc->DrawRoundedRectangle(D2D1::RoundedRect(btnRect, 3.0f, 3.0f), ctx.theme->Gold(), 1.8f);
            } else if (btnHovered && ctx.theme->GoldDim()) {
                ctx.dc->DrawRoundedRectangle(D2D1::RoundedRect(btnRect, 3.0f, 3.0f), ctx.theme->GoldDim(), 1.2f);
            } else {
                ID2D1SolidColorBrush* defBorder = ctx.theme->BrushByColor(D2D1::ColorF(0x4a / 255.0f, 0x43 / 255.0f, 0x38 / 255.0f, 0.90f));
                if (defBorder) {
                    ctx.dc->DrawRoundedRectangle(D2D1::RoundedRect(btnRect, 3.0f, 3.0f), defBorder, 1.0f);
                }
            }

            // 绘制按钮文本（居中，带阴影）
            // Draw button text (centered, with shadow)
            const std::wstring bl = Utf8ToWide(FormatItemValueText(row.item));
            const float rightPad = (focused && !row.item.read_only) ? 36.0f : 12.0f;
            const D2D1_RECT_F textRect = D2D1::RectF(btnRect.left + 12.0f, btnRect.top, btnRect.right - rightPad, btnRect.bottom);
            ID2D1Brush* textBrush = row.item.read_only
                ? static_cast<ID2D1Brush*>(ctx.theme->Disabled())
                : (btnHighlighted ? static_cast<ID2D1Brush*>(ctx.theme->Gold()) : static_cast<ID2D1Brush*>(ctx.theme->White()));
            ctx.theme->DrawTextShadowed(ctx.dc, bl, ctx.theme->FormatValue(), textRect, textBrush);

            // 聚焦时在按钮右侧绘制原生按键提示图标（键盘 F / 手柄 X）
            // When focused, draw native key prompt icon on the right side of the button (keyboard F / gamepad X)
            if (focused && !row.item.read_only) {
                const bool pad = (ctx.device == InputDevice::Gamepad);
                const KeyIconRect kr = pad ? PadIconRectForBit(14) : KeyIconRectForVK('F');
                if (kr.valid) {
                    const float cy = (btnRect.top + btnRect.bottom) * 0.5f;
                    DrawKeyIconFitted(ctx.dc, pad ? AtlasId::Keyguide00 : AtlasId::Keyguide01,
                                      D2D1::RectF(kr.x, kr.y, kr.x + kr.w, kr.y + kr.h),
                                      btnRect.right - 26.0f, cy, 24.0f, 0.95f, nullptr);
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
            // 多选子项：游戏原生风格深炭黑方框 + 金色勾选（使用游戏原版 Checkbox_Check 图标）
            // Multi-select option: game-native dark checkbox square + gold check (using native Checkbox_Check sprite)
            const std::uint32_t mask = static_cast<std::uint32_t>(row.item.current_value.int_val);
            const bool checked = (row.sub_index < 32u) && ((mask & (1u << row.sub_index)) != 0u);
            const float boxS = 24.0f;
            const float cx = (row.controlBounds.left + row.controlBounds.right) * 0.5f;
            const float cy = (row.bounds.top + row.bounds.bottom) * 0.5f;
            const D2D1_RECT_F cb = D2D1::RectF(std::floor(cx - boxS * 0.5f), std::floor(cy - boxS * 0.5f),
                                               std::floor(cx + boxS * 0.5f), std::floor(cy + boxS * 0.5f));
            ID2D1SolidColorBrush* cbg = ctx.theme->BrushByColor(
                checked ? D2D1::ColorF(0x3a / 255.0f, 0x33 / 255.0f, 0x24 / 255.0f, 0.94f)
                        : D2D1::ColorF(0x1f / 255.0f, 0x1e / 255.0f, 0x1d / 255.0f, 0.90f));
            if (cbg) ctx.dc->FillRoundedRectangle(D2D1::RoundedRect(cb, 3.0f, 3.0f), cbg);
            ID2D1Brush* cbr = (checked || focused) ? static_cast<ID2D1Brush*>(ctx.theme->Gold())
                                                   : static_cast<ID2D1Brush*>(ctx.theme->GoldDim());
            if (cbr) ctx.dc->DrawRoundedRectangle(D2D1::RoundedRect(cb, 3.0f, 3.0f), cbr, checked ? 1.8f : 1.2f);
            if (checked) {
                const D2D1_RECT_F inner = D2D1::RectF(cb.left + 3.0f, cb.top + 3.0f, cb.right - 3.0f, cb.bottom - 3.0f);
                assets.DrawSprite(ctx.dc, SpriteId::Checkbox_Check, inner, 1.0f);
            }
            break;
        }

        case RowKind::RangeSlider: {
            // [GameCSS] gauge.css + selection.css 范围双滑块：复用游戏原生轨道与双 cd_common_slider_cursor00 游标
            // [GameCSS] gauge.css + selection.css dual-thumb range slider: native gauge track + dual cd_common_slider_cursor00 cursors
            float lo = row.item.min_value;
            float hi = row.item.max_value;
            crimson::ParseRangeValue(row.item.current_value.str_val, lo, hi);
            const float span = std::max(0.0001f, row.item.max_value - row.item.min_value);
            const float r0 = std::clamp((lo - row.item.min_value) / span, 0.0f, 1.0f);
            const float r1 = std::clamp((hi - row.item.min_value) / span, r0, 1.0f);

            const D2D1_RECT_F& tr = row.sliderTrackBounds;
            const float cy = (tr.top + tr.bottom) * 0.5f;
            const float trackY = std::floor(cy - 3.0f);
            const D2D1_RECT_F bgTrack = D2D1::RectF(tr.left, trackY, tr.right, trackY + 6.0f);
            ID2D1SolidColorBrush* trackBg = ctx.theme->BrushByColor(D2D1::ColorF(0x3a / 255.0f, 0x38 / 255.0f, 0x36 / 255.0f, 0.92f));
            if (trackBg) ctx.dc->FillRoundedRectangle(D2D1::RoundedRect(bgTrack, 3.0f, 3.0f), trackBg);

            const float x0 = tr.left + (tr.right - tr.left) * r0;
            const float x1 = tr.left + (tr.right - tr.left) * r1;
            const D2D1_RECT_F fillTrack = D2D1::RectF(x0, trackY, std::max(x0 + 2.0f, x1), trackY + 6.0f);
            if (ctx.theme->Gold()) {
                ctx.dc->FillRoundedRectangle(D2D1::RoundedRect(fillTrack, 3.0f, 3.0f), ctx.theme->Gold());
            }

            // 绘制左右两个游戏原生滑块游标（聚焦时当前活动游标带高亮底圈）
            // Draw left and right native slider cursors (active thumb gets a subtle highlight halo when focused)
            const float xs[2] = { x0, x1 };
            for (int t = 0; t < 2; ++t) {
                const bool activeThumb = focused && (ctx.model->activeRangeThumb == static_cast<std::uint8_t>(t));
                if (activeThumb) {
                    ID2D1SolidColorBrush* halo = ctx.theme->BrushByColor(D2D1::ColorF(249.0f / 255.0f, 213.0f / 255.0f, 152.0f / 255.0f, 0.35f));
                    if (halo) ctx.dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(xs[t], cy), 12.0f, 12.0f), halo);
                }
                const D2D1_RECT_F knob = D2D1::RectF(xs[t] - 9.0f, cy - 9.0f, xs[t] + 9.0f, cy + 9.0f);
                assets.DrawSprite(ctx.dc, SpriteId::Common00_SliderCursor, knob, row.item.read_only ? 0.5f : 1.0f);
            }

            const std::wstring valW = Utf8ToWide(FormatItemValueText(row.item));
            const D2D1_RECT_F vr = D2D1::RectF(tr.right + 10.0f, row.bounds.top, row.controlBounds.right - 12.0f, row.bounds.bottom);
            ctx.theme->DrawTextShadowed(ctx.dc, valW, ctx.theme->FormatValueLeft(), vr, pickValueBrush(row.item.read_only));
            break;
        }

        case RowKind::ProgressBar: {
            // [GameCSS] cdcommon.css:210-218 语义色只读进度指示条（支持自定义填充文本）
            // [GameCSS] cdcommon.css:210-218 semantic-toned read-only progress bar (supports custom overlay text)
            const float span = std::max(0.0001f, row.item.max_value - row.item.min_value);
            const float ratio = std::clamp((row.item.current_value.float_val - row.item.min_value) / span, 0.0f, 1.0f);
            const D2D1_RECT_F bar = D2D1::RectF(row.controlBounds.left + 20.0f, row.bounds.top + 12.0f,
                                                row.controlBounds.right - 20.0f, row.bounds.bottom - 12.0f);
            ID2D1SolidColorBrush* bg = ctx.theme->BrushByColor(D2D1::ColorF(0x1f / 255.0f, 0x1e / 255.0f, 0x1d / 255.0f, 0.92f));
            if (bg) ctx.dc->FillRoundedRectangle(D2D1::RoundedRect(bar, 3.0f, 3.0f), bg);

            D2D1_COLOR_F fillCol = D2D1::ColorF(0xac / 255.0f, 0xac / 255.0f, 0xac / 255.0f, 0.75f);
            if (row.item.status_tone == CRIMSON_STATUS_OK) fillCol = D2D1::ColorF(0x31 / 255.0f, 0xba / 255.0f, 0x7e / 255.0f, 0.85f);
            else if (row.item.status_tone == CRIMSON_STATUS_WARNING) fillCol = D2D1::ColorF(0xf9 / 255.0f, 0xd5 / 255.0f, 0x98 / 255.0f, 0.85f);
            else if (row.item.status_tone == CRIMSON_STATUS_ERROR) fillCol = D2D1::ColorF(0xd1 / 255.0f, 0x4d / 255.0f, 0x45 / 255.0f, 0.85f);

            if (ratio > 0.001f) {
                const float fillW = (bar.right - bar.left) * ratio;
                const D2D1_RECT_F fillR = D2D1::RectF(bar.left, bar.top, bar.left + fillW, bar.bottom);
                ID2D1SolidColorBrush* fb = ctx.theme->BrushByColor(fillCol);
                if (fb) ctx.dc->FillRoundedRectangle(D2D1::RoundedRect(fillR, 3.0f, 3.0f), fb);
            }
            ID2D1SolidColorBrush* bdr = ctx.theme->BrushByColor(D2D1::ColorF(0x4a / 255.0f, 0x43 / 255.0f, 0x38 / 255.0f, 0.90f));
            if (bdr) ctx.dc->DrawRoundedRectangle(D2D1::RoundedRect(bar, 3.0f, 3.0f), bdr, 1.0f);

            const std::wstring label = Utf8ToWide(FormatItemValueText(row.item));
            ctx.theme->DrawTextShadowed(ctx.dc, label, ctx.theme->FormatValue(), bar, ctx.theme->White());
            break;
        }

        case RowKind::StatusBadge: {
            // [GameCSS] cdcommon.css:210-218 只读状态徽章（绿/黄/红/中性语义状态与自定义填充文本）
            // [GameCSS] cdcommon.css:210-218 read-only status badge (green/yellow/red/neutral tone with custom text)
            D2D1_COLOR_F toneCol = D2D1::ColorF(0xac / 255.0f, 0xac / 255.0f, 0xac / 255.0f, 1.0f);
            if (row.item.status_tone == CRIMSON_STATUS_OK) toneCol = D2D1::ColorF(0x31 / 255.0f, 0xba / 255.0f, 0x7e / 255.0f, 1.0f);
            else if (row.item.status_tone == CRIMSON_STATUS_WARNING) toneCol = D2D1::ColorF(0xf9 / 255.0f, 0xd5 / 255.0f, 0x98 / 255.0f, 1.0f);
            else if (row.item.status_tone == CRIMSON_STATUS_ERROR) toneCol = D2D1::ColorF(0xd1 / 255.0f, 0x4d / 255.0f, 0x45 / 255.0f, 1.0f);

            const std::wstring text = Utf8ToWide(FormatItemValueText(row.item));
            const float textW = ctx.theme->MeasureTextWidth(text, ctx.theme->FormatValueLeft(), 300.0f);
            const float pillW = std::clamp(textW + 46.0f, 110.0f, 340.0f);
            const float cy = (row.bounds.top + row.bounds.bottom) * 0.5f;
            const float pillRight = row.controlBounds.right - 20.0f;
            const D2D1_RECT_F pill = D2D1::RectF(pillRight - pillW, cy - 15.0f, pillRight, cy + 15.0f);

            ID2D1SolidColorBrush* pbg = ctx.theme->BrushByColor(D2D1::ColorF(toneCol.r, toneCol.g, toneCol.b, 0.14f));
            if (pbg) ctx.dc->FillRoundedRectangle(D2D1::RoundedRect(pill, 4.0f, 4.0f), pbg);
            ID2D1SolidColorBrush* pbr = ctx.theme->BrushByColor(D2D1::ColorF(toneCol.r, toneCol.g, toneCol.b, 0.72f));
            if (pbr) ctx.dc->DrawRoundedRectangle(D2D1::RoundedRect(pill, 4.0f, 4.0f), pbr, 1.2f);
            ID2D1SolidColorBrush* dotB = ctx.theme->BrushByColor(toneCol);
            if (dotB) ctx.dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(pill.left + 15.0f, cy), 4.5f, 4.5f), dotB);
            const D2D1_RECT_F tr = D2D1::RectF(pill.left + 28.0f, pill.top, pill.right - 10.0f, pill.bottom);
            ctx.theme->DrawTextShadowed(ctx.dc, text, ctx.theme->FormatValueLeft(), tr, dotB ? static_cast<ID2D1Brush*>(dotB) : static_cast<ID2D1Brush*>(ctx.theme->White()));
            break;
        }

        case RowKind::FilePath: {
            // 文件路径控件：左侧紧凑截断路径预览（保留末尾文件名）+ 右侧 "..." 浏览按钮提示
            // File path control: left-trimmed single-line path preview (preserving trailing filename) + right "..." browse button hint
            std::string p = FormatItemValueText(row.item);
            if (p.size() > 30u) {
                p = "..." + p.substr(p.size() - 27u);
            }
            const std::wstring ws = p.empty()
                ? Utf8ToWide(I18nManager::Instance().GetText("cmm_val_empty", "(Empty)"))
                : Utf8ToWide(p);
            const D2D1_RECT_F vr = D2D1::RectF(row.controlBounds.left + 16.0f, row.bounds.top,
                                               row.controlBounds.right - 68.0f, row.bounds.bottom);
            ctx.theme->DrawTextShadowed(ctx.dc, ws, ctx.theme->FormatValueLeft(), vr,
                                        p.empty() ? static_cast<ID2D1Brush*>(ctx.theme->TextDim())
                                                  : (focused ? static_cast<ID2D1Brush*>(ctx.theme->Gold())
                                                             : pickValueBrush(row.item.read_only)));
            const D2D1_RECT_F bR = D2D1::RectF(row.controlBounds.right - 60.0f, row.bounds.top + 10.0f,
                                               row.controlBounds.right - 20.0f, row.bounds.bottom - 10.0f);
            ID2D1SolidColorBrush* bbg = ctx.theme->BrushByColor(D2D1::ColorF(0x25 / 255.0f, 0x24 / 255.0f, 0x23 / 255.0f, 0.88f));
            if (bbg) ctx.dc->FillRoundedRectangle(D2D1::RoundedRect(bR, 3.0f, 3.0f), bbg);
            assets.DrawSprite(ctx.dc, SpriteId::ItemSlot_InventoryButtonBg00, bR, focused ? 0.92f : 0.68f);
            if (focused && ctx.theme->Gold()) ctx.dc->DrawRoundedRectangle(D2D1::RoundedRect(bR, 3.0f, 3.0f), ctx.theme->Gold(), 1.5f);
            else if (ctx.theme->GoldDim()) ctx.dc->DrawRoundedRectangle(D2D1::RoundedRect(bR, 3.0f, 3.0f), ctx.theme->GoldDim(), 1.0f);
            ctx.theme->DrawTextShadowed(ctx.dc, L"...", ctx.theme->FormatValue(), bR,
                                        focused ? static_cast<ID2D1Brush*>(ctx.theme->Gold()) : static_cast<ID2D1Brush*>(ctx.theme->White()));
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

// 渲染全屏暗色遮罩背景（对齐游戏设置页：底层 #171717 + cd_common_pattern_noise_01 平铺噪点 + cd_commonimage_mainmenu_dimmed 原生暗角）
// Renders the full-screen dark backdrop (aligned with game settings: base #171717 + cd_common_pattern_noise_01 noise tile + cd_commonimage_mainmenu_dimmed vignette)
void RenderBackdrop(const RenderContext& ctx, float screenW, float screenH) {
    const D2D1_RECT_F full = D2D1::RectF(0.0f, 0.0f, screenW, screenH);
    auto& assets = OverlayAssets::Instance();

    // 1. [GameCSS] settingsview.css:57 #MainMenuDimmed.setting-mask-image { opacity: 0.8; background-color: #171717; }
    // 1. [GameCSS] settingsview.css:57 #MainMenuDimmed.setting-mask-image { opacity: 0.8; background-color: #171717; }
    // 填充底层暗色背景（#171717）
    // Fill the underlying dark background (#171717)
    if (ctx.theme->Backdrop()) {
        const float old = ctx.theme->Backdrop()->GetOpacity();
        ctx.theme->Backdrop()->SetOpacity(old * ctx.openAlpha);
        ctx.dc->FillRectangle(full, ctx.theme->Backdrop());
        ctx.theme->Backdrop()->SetOpacity(old);
    }

    // 2. [GameCSS] cdcommon.css:9 #MainMenuDimmed: background-image: textureid(cd_common_pattern_noise_01); background-repeat: repeat;
    // 2. [GameCSS] cdcommon.css:9 #MainMenuDimmed: background-image: textureid(cd_common_pattern_noise_01); background-repeat: repeat;
    // [GameCSS] settingsview.css:57: background-color: #171717; background-blend-mode: multiply; opacity: 0.8;
    // [GameCSS] settingsview.css:57: background-color: #171717; background-blend-mode: multiply; opacity: 0.8;
    // 硬件 D2D 包装平铺噪点层（Tile_Noise_Dark = cd_common_pattern_noise_01 × #171717 预乘）
    // Hardware D2D wrapped tiled noise layer (Tile_Noise_Dark = cd_common_pattern_noise_01 x #171717 premultiplied)
    assets.DrawTiled(ctx.dc, SpriteId::Tile_Noise_Dark, full, 0.80f * ctx.openAlpha);

    // 3. [GameCSS] cdcommon.css:9 #MainMenuDimmed: mask-image: textureid(cd_commonimage_mainmenu_dimmed);
    // 3. [GameCSS] cdcommon.css:9 #MainMenuDimmed: mask-image: textureid(cd_commonimage_mainmenu_dimmed);
    // 游戏原生主菜单暗角纹理（cd_commonimage_mainmenu_dimmed），拉伸至全屏产生四周暗化景深
    // Native main menu vignette texture (cd_commonimage_mainmenu_dimmed), stretched fullscreen for border darkening depth
    assets.DrawSprite(ctx.dc, SpriteId::Dimmed_MainMenu, full, 0.78f * ctx.openAlpha);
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

    // [GameCSS] settingsview.css:12-13 #SettingDecoLineVer (1px×780px), #SettingDecoLineHor (500px×1px) + cdcommon.css:46 .common-decoline-noise (opacity:0.05 #f6f0f0) 竖/横装饰线
    // [GameCSS] settingsview.css:12-13 #SettingDecoLineVer (1px×780px), #SettingDecoLineHor (500px×1px) + cdcommon.css:46 .common-decoline-noise (opacity:0.05 #f6f0f0) — vertical/horizontal deco lines
    ctx.theme->DrawVerticalFadeLine(ctx.dc, vp.DecoVerX(), Layout::kDecoVerTop, 1.0f,
                                    vp.DecoVerH(), D2D1::ColorF(246.0f / 255.0f, 240.0f / 255.0f, 240.0f / 255.0f, 0.08f));
    ctx.theme->DrawHorizontalFadeLine(ctx.dc, vp.DecoHorRight() - Layout::kDecoHorWidth, vp.DecoHorY(),
                                      Layout::kDecoHorWidth, 1.0f, D2D1::ColorF(246.0f / 255.0f, 240.0f / 255.0f, 240.0f / 255.0f, 0.08f));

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
                tabGlow->SetOpacity(0.50f * tabEase);
                const D2D1_ANTIALIAS_MODE prevAA = ctx.dc->GetAntialiasMode();
                ctx.dc->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);
                ctx.dc->FillOpacityMask(commonBgAtlas, tabGlow, D2D1_OPACITY_MASK_CONTENT_GRAPHICS,
                                        &glowRect, &halfCircle.rect);
                ctx.dc->SetAntialiasMode(prevAA);
                tabGlow->SetOpacity(prevOp);
            }
            // [GameCSS] tabbar.css:73 .sub-tabbar-deco-lihe-hor1 (170x2px, #ffd871) 单条平滑渐隐金色底线（无双重重叠白线）
            // [GameCSS] tabbar.css:73 .sub-tabbar-deco-lihe-hor1 (170x2px, #ffd871) single smooth gold fade underline (no overlapping double white line)
            const float lineW = std::min(170.0f, tabW + 24.0f) * (0.4f + 0.6f * tabEase);
            ctx.theme->DrawHorizontalFadeLine(ctx.dc, cx - lineW * 0.5f, Layout::kTabLineY - 1.0f,
                                              lineW, 2.0f, D2D1::ColorF(1.0f, 216.0f / 255.0f, 113.0f / 255.0f, 0.95f * tabEase));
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
        // tabbar.css: .sub-tabbar-header-text (opacity 0.7) -> .sub-tabbar-header-text-checked (#ffd292, opacity 1) 页签文字颜色态
        // tabbar.css: .sub-tabbar-header-text (opacity 0.7) -> .sub-tabbar-header-text-checked (#ffd292, opacity 1) — tab label color states
        const D2D1_RECT_F textRect = D2D1::RectF(tab.bounds.left, tab.bounds.top, tab.bounds.right, tab.bounds.bottom);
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

    // [GameHTML] settingsview.html:168-176 #SettingDescWrap (#SettingOptionDesc: font-text-caption-white 17px #f6f0f0) 描述文字样式
    // [GameHTML] settingsview.html:168-176 #SettingDescWrap (#SettingOptionDesc: font-text-caption-white 17px #f6f0f0) — description text style
    // [GameCSS] settingsview.css:35 .setting-desc-wrap (width: 455px, right: 120px) 描述面板几何, cdcommon_font.css:12 .font-text-main-yellow (24px #ffd292) 标题字体
    // [GameCSS] settingsview.css:35 .setting-desc-wrap (width: 455px, right: 120px), cdcommon_font.css:12 .font-text-main-yellow (24px #ffd292) — desc panel geometry + title font
    const std::wstring title = Utf8ToWide(row.title_utf8);
    ctx.theme->DrawTextShadowed(ctx.dc, title, ctx.theme->FormatDescTitle(),
                                D2D1::RectF(descLeft, Layout::kDescTop, descLeft + Layout::kDescWidth, Layout::kDescTop + 68.0f),
                                ctx.theme->Yellow());

    float curY = Layout::kDescTop + 42.0f;
    if (row.kind == RowKind::ModHeader && !row.subtitle_utf8.empty()) {
        const std::wstring sub = Utf8ToWide(row.subtitle_utf8);
        ctx.theme->DrawTextShadowed(ctx.dc, sub, ctx.theme->FormatSmall(),
                                    D2D1::RectF(descLeft, curY, descLeft + Layout::kDescWidth, curY + 26.0f),
                                    ctx.theme->TextDim());
        curY += 32.0f;
    }

    ctx.theme->DrawHorizontalFadeLine(ctx.dc, descLeft, curY + 6.0f, Layout::kDescWidth, 1.0f,
                                      D2D1::ColorF(246.0f / 255.0f, 240.0f / 255.0f, 240.0f / 255.0f, 0.30f));
    curY += 24.0f;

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
            ID2D1BitmapBrush* diagGlow = OverlayAssets::Instance().GetTabGlowBrush();
            if (commonBgAtlas && diagGlow) {
                const float prevOp = diagGlow->GetOpacity();
                diagGlow->SetOpacity(0.80f * ctx.keyguideHoverAlpha);
                const D2D1_ANTIALIAS_MODE prevAA = ctx.dc->GetAntialiasMode();
                ctx.dc->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);
                ctx.dc->FillOpacityMask(commonBgAtlas, diagGlow, D2D1_OPACITY_MASK_CONTENT_GRAPHICS,
                                        &glowRect, &underlineInfo.rect);
                ctx.dc->SetAntialiasMode(prevAA);
                diagGlow->SetOpacity(prevOp);
            }
            ctx.theme->DrawHorizontalFadeLine(
                ctx.dc, kcx - gw * 0.5f, kg.bounds.bottom - 2.0f, gw, 2.0f,
                D2D1::ColorF(1.0f, 216.0f / 255.0f, 113.0f / 255.0f, 0.90f * ctx.keyguideHoverAlpha));
        }
        float iconW = 0.0f;
        DrawKeyIconFitted(ctx.dc, kg.iconAtlas, kg.iconSrc, kg.bounds.left + 12.0f, cy,
                          Layout::kKeyguideIconH, hover ? 1.0f : 0.92f, &iconW);
        const D2D1_RECT_F textRect = D2D1::RectF(kg.bounds.left + 12.0f + iconW + 8.0f, kg.bounds.top,
                                                 kg.bounds.right - 12.0f, kg.bounds.bottom);
        ctx.theme->DrawTextStroked(ctx.dc, kg.label, ctx.theme->FormatKeyguide(), textRect,
                                   hover ? ctx.theme->Gold() : ctx.theme->White(), true);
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

// 渲染保存询问模态弹窗（对齐游戏原生模态框：全屏噪点暗化遮罩、主任务卡片与标题条纹理、原生聚焦金框按钮与真实生效的快捷键图标）
// Renders the save-prompt modal (aligned with native game modal: full-screen noise dimmed backdrop, main quest card & title strip textures, native gold-framed buttons with working hotkey icons)
void RenderSavePromptModal(const RenderContext& ctx) {
    if (!ctx.model->savePrompt.active) return;
    const auto& vp = ctx.viewport;
    const float fullLeft = -vp.originX / vp.scale;
    const float fullTop = -vp.originY / vp.scale;
    const float fullRight = vp.viewW + vp.originX / vp.scale;
    const float fullBottom = vp.viewH + vp.originY / vp.scale;
    const D2D1_RECT_F fullScreen = D2D1::RectF(fullLeft, fullTop, fullRight, fullBottom);

    // [GameCSS] cdcommon.css:28 .npc-menu-modal-dimmed: opacity: 0.9, background-color: #192021, background-image: textureid(cd_common_pattern_noise_01), repeat, multiply
    // [GameCSS] cdcommon.css:28 .npc-menu-modal-dimmed: opacity: 0.9, background-color: #192021, background-image: textureid(cd_common_pattern_noise_01), repeat, multiply
    ID2D1SolidColorBrush* dimBrush = ctx.theme->BrushByColor(D2D1::ColorF(0x19 / 255.0f, 0x20 / 255.0f, 0x21 / 255.0f, 0.90f));
    if (dimBrush) {
        ctx.dc->FillRectangle(fullScreen, dimBrush);
    }
    // [GameCSS] cdcommon.css:9 #MainMenuDimmed: 暗角遮罩与噪点平铺层
    // [GameCSS] cdcommon.css:9 #MainMenuDimmed: vignette overlay and noise pattern tiling layer
    OverlayAssets::Instance().DrawSprite(ctx.dc, SpriteId::Dimmed_MainMenu, fullScreen, 0.72f);
    OverlayAssets::Instance().DrawTiled(ctx.dc, SpriteId::Tile_Noise_Dark, fullScreen, 0.65f);

    const D2D1_RECT_F& pb = ctx.model->savePrompt.panelBounds;
    const float panelW = pb.right - pb.left;

    // 1. 弹窗深炭黑底板与游戏原生主任务卡片底纹（无自造直角折线与手绘菱形）
    // 1. Dark charcoal panel base with native main-quest card texture (no fabricated corner brackets or drawn diamonds)
    ID2D1SolidColorBrush* panelBg = ctx.theme->BrushByColor(D2D1::ColorF(0x1b / 255.0f, 0x1a / 255.0f, 0x19 / 255.0f, 0.96f));
    if (panelBg) {
        ctx.dc->FillRoundedRectangle(D2D1::RoundedRect(pb, 3.0f, 3.0f), panelBg);
    }
    // [GameXML] cd_itemslot_00: cd_slot_bg_main_quest_list_00 游戏原生模态大面板底纹
    // [GameXML] cd_itemslot_00: cd_slot_bg_main_quest_list_00 native modal panel base texture
    OverlayAssets::Instance().DrawSprite(ctx.dc, SpriteId::ItemSlot_MainQuestListCard, pb, 0.85f);

    // [GameXML] cd_common_00: cd_common_tooltip_title_bg_04 游戏原生弹窗标题背景横条
    // [GameXML] cd_common_00: cd_common_tooltip_title_bg_04 native popup title background strip
    const D2D1_RECT_F titleStrip = D2D1::RectF(pb.left + 20.0f, pb.top + 14.0f, pb.right - 20.0f, pb.top + 66.0f);
    OverlayAssets::Instance().DrawSprite(ctx.dc, SpriteId::Common00_TooltipTitleBg04, titleStrip, 0.80f);

    // [GameCSS] settingsview.css:13 顶部与底部平滑渐隐装饰分割线
    // [GameCSS] settingsview.css:13 smooth top and bottom ornamental fade divider lines
    ctx.theme->DrawHorizontalFadeLine(ctx.dc, pb.left + 24.0f, pb.top + 70.0f, panelW - 48.0f, 1.0f,
                                      D2D1::ColorF(249.0f / 255.0f, 213.0f / 255.0f, 152.0f / 255.0f, 0.55f));
    ctx.theme->DrawHorizontalFadeLine(ctx.dc, pb.left + 40.0f, pb.bottom - 98.0f, panelW - 80.0f, 1.0f,
                                      D2D1::ColorF(246.0f / 255.0f, 240.0f / 255.0f, 240.0f / 255.0f, 0.16f));

    // [GameCSS] cdcommon.css:46 细雅暗金外框
    // [GameCSS] cdcommon.css:46 subtle dark-gold outer border
    if (ctx.theme->GoldDim()) {
        ctx.dc->DrawRoundedRectangle(D2D1::RoundedRect(pb, 3.0f, 3.0f), ctx.theme->GoldDim(), 1.5f);
    }

    // 2. 弹窗标题与多行正文说明
    // 2. Modal title and multi-line body description
    const std::wstring title = Utf8ToWide(I18nManager::Instance().GetText("cmm_prompt_unsaved_title", "Unsaved Changes"));
    const std::wstring msg = Utf8ToWide(I18nManager::Instance().GetText("cmm_prompt_unsaved_body",
        "You have unsaved changes. Do you want to save them before leaving?"));

    ctx.theme->DrawTextShadowed(ctx.dc, title, ctx.theme->FormatSection(),
                                D2D1::RectF(pb.left + 36.0f, pb.top + 20.0f, pb.right - 36.0f, pb.top + 60.0f),
                                ctx.theme->Yellow());
    ctx.theme->DrawTextShadowed(ctx.dc, msg, ctx.theme->FormatDescBody(),
                                D2D1::RectF(pb.left + 36.0f, pb.top + 88.0f, pb.right - 36.0f, pb.bottom - 106.0f),
                                ctx.theme->White());

    // 3. 三个原生风格操作按钮：[0] 保存 (Tab/Start), [1] 不保存 (R/Y), [2] 取消 (Esc/B)
    // 3. Three native-styled action buttons: [0] Save (Tab/Start), [1] Discard (R/Y), [2] Cancel (Esc/B)
    const std::wstring btnLabels[3] = {
        Utf8ToWide(I18nManager::Instance().GetText("cmm_key_save", "Save")),
        Utf8ToWide(I18nManager::Instance().GetText("cmm_prompt_discard", "Discard")),
        Utf8ToWide(I18nManager::Instance().GetText("cmm_prompt_cancel", "Cancel"))
    };

    const bool pad = (ctx.device == InputDevice::Gamepad);
    for (int i = 0; i < 3; ++i) {
        const D2D1_RECT_F& bb = ctx.model->savePrompt.buttonBounds[i];
        const bool selected = (ctx.model->savePrompt.selectedButton == i);
        const bool hovered = PointInRect(ctx.mouseX, ctx.mouseY, bb);
        const bool highlighted = selected || hovered;

        // [GameCSS] settingsview.css:63 & selection.css:1 原生按钮底板与材质
        // [GameCSS] settingsview.css:63 & selection.css:1 native button backplate and texture
        ID2D1SolidColorBrush* bbg = ctx.theme->BrushByColor(D2D1::ColorF(0x25 / 255.0f, 0x24 / 255.0f, 0x23 / 255.0f, 0.92f));
        if (bbg) {
            ctx.dc->FillRoundedRectangle(D2D1::RoundedRect(bb, 3.0f, 3.0f), bbg);
        }
        OverlayAssets::Instance().DrawSprite(ctx.dc, SpriteId::ItemSlot_InventoryButtonBg00, bb, highlighted ? 0.95f : 0.72f);

        // [GameCSS] itemlist.css:4,37,40 & settingsview.css:36-39 聚焦/悬停态斜纹 + 暖金洗边 + 3px 原生金框
        // [GameCSS] itemlist.css:4,37,40 & settingsview.css:36-39 focused/hovered diagonal wash + warm gold tint + 3px native gold frame
        if (highlighted) {
            OverlayAssets::Instance().DrawTiled(ctx.dc, SpriteId::Pattern_Diagonal01Alpha, bb, 0.16f);
            ID2D1SolidColorBrush* gw = ctx.theme->BrushByColor(D2D1::ColorF(0xee / 255.0f, 0xd6 / 255.0f, 0xa6 / 255.0f, 0.16f));
            if (gw) {
                ctx.dc->FillRoundedRectangle(D2D1::RoundedRect(bb, 3.0f, 3.0f), gw);
            }
            if (ctx.theme->Gold()) {
                const D2D1_RECT_F borderR = D2D1::RectF(std::floor(bb.left) + 1.5f, std::floor(bb.top) + 1.5f,
                                                        std::floor(bb.right) - 1.5f, std::floor(bb.bottom) - 1.5f);
                ctx.dc->DrawRoundedRectangle(D2D1::RoundedRect(borderR, 3.0f, 3.0f), ctx.theme->Gold(), 3.0f);
            }
        } else {
            ID2D1SolidColorBrush* normBorder = ctx.theme->BrushByColor(D2D1::ColorF(0x4a / 255.0f, 0x43 / 255.0f, 0x38 / 255.0f, 0.85f));
            if (normBorder) {
                ctx.dc->DrawRoundedRectangle(D2D1::RoundedRect(bb, 3.0f, 3.0f), normBorder, 1.0f);
            }
        }

        // 每个按钮常驻显示与其直达动作 100% 一致的按键图标（左图标 + 右标签整体居中）
        // Every button persistently displays the hotkey icon matching its exact direct action (icon + label centered as a group)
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

        constexpr float kBtnIconH = 26.0f;
        constexpr float kBtnGap = 8.0f;
        const float iconDrawW = kr.valid ? (kBtnIconH * (kr.w / std::max(1.0f, kr.h))) : 0.0f;
        const float maxTextW = std::max(40.0f, (bb.right - bb.left) - 24.0f - (kr.valid ? (iconDrawW + kBtnGap) : 0.0f));
        const float labelW = std::min(maxTextW, ctx.theme->MeasureTextWidth(btnLabels[i], ctx.theme->FormatValueLeft(), maxTextW));
        const float groupW = (kr.valid ? (iconDrawW + kBtnGap) : 0.0f) + labelW;
        const float startX = std::floor(bb.left + ((bb.right - bb.left) - groupW) * 0.5f);
        const float cy = (bb.top + bb.bottom) * 0.5f;

        float textLeft = startX;
        if (kr.valid) {
            DrawKeyIconFitted(ctx.dc, pad ? AtlasId::Keyguide00 : AtlasId::Keyguide01,
                              D2D1::RectF(kr.x, kr.y, kr.x + kr.w, kr.y + kr.h),
                              startX, cy, kBtnIconH, highlighted ? 1.0f : 0.85f, nullptr);
            textLeft = startX + iconDrawW + kBtnGap;
        }
        const D2D1_RECT_F textRect = D2D1::RectF(textLeft, bb.top, bb.right - 10.0f, bb.bottom);
        ctx.theme->DrawTextShadowed(ctx.dc, btnLabels[i], ctx.theme->FormatValueLeft(), textRect,
                                    highlighted ? ctx.theme->Gold() : ctx.theme->White());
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

    // [GameCSS] cdcommon.css:28 & settingsview.css:57 深炭黑面板底板 + 细金边框
    // [GameCSS] cdcommon.css:28 & settingsview.css:57 dark charcoal panel backplate + subtle gold border
    ID2D1SolidColorBrush* bg = ctx.theme->BrushByColor(D2D1::ColorF(0x16 / 255.0f, 0x15 / 255.0f, 0x14 / 255.0f, 0.96f));
    if (bg) {
        ctx.dc->FillRoundedRectangle(D2D1::RoundedRect(box, 4.0f, 4.0f), bg);
    }
    if (ctx.theme->GoldDim()) {
        ctx.dc->DrawRoundedRectangle(D2D1::RoundedRect(box, 4.0f, 4.0f), ctx.theme->GoldDim(), 1.2f);
    }

    float curY = box.top + padY;
    if (!compW.empty()) {
        const D2D1_RECT_F cr = D2D1::RectF(box.left + padX, curY, box.right - padX, curY + compH);
        ctx.theme->DrawTextShadowed(ctx.dc, compW, ctx.theme->FormatValueLeft(), cr, ctx.theme->Gold());
        curY += compH;
        if (hasCands) {
            ctx.theme->DrawHorizontalFadeLine(ctx.dc, box.left + padX, curY + 3.0f, boxW - padX * 2.0f, 1.0f,
                                              D2D1::ColorF(249.0f / 255.0f, 213.0f / 255.0f, 152.0f / 255.0f, 0.35f));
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
                ID2D1SolidColorBrush* selBg = ctx.theme->BrushByColor(D2D1::ColorF(0xee / 255.0f, 0xd6 / 255.0f, 0xa6 / 255.0f, 0.22f));
                if (selBg) {
                    ctx.dc->FillRoundedRectangle(D2D1::RoundedRect(ir, 3.0f, 3.0f), selBg);
                }
                if (ctx.theme->Gold()) {
                    ctx.dc->DrawRoundedRectangle(D2D1::RoundedRect(ir, 3.0f, 3.0f), ctx.theme->Gold(), 1.2f);
                }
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

// 渲染居中弹窗式设置搜索面板（复用统一输入框框架，支持实时搜索结果列表与回车/点击直达跳转）
// Renders the centered spotlight-style settings search modal (uses unified text field, live results list and jump-to-result)
void RenderSearchBar(const RenderContext& ctx) {
    const auto& sb = ctx.model->search;
    if (!sb.active) return;

    const auto& vp = ctx.viewport;
    ID2D1SolidColorBrush* dim = ctx.theme->BrushByColor(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.68f));
    if (dim) ctx.dc->FillRectangle(D2D1::RectF(0.0f, 0.0f, vp.viewW, vp.viewH), dim);

    const D2D1_RECT_F& pb = sb.panelBounds;
    const float panelW = pb.right - pb.left;
    ID2D1SolidColorBrush* bg = ctx.theme->BrushByColor(D2D1::ColorF(0x14 / 255.0f, 0x13 / 255.0f, 0x12 / 255.0f, 0.97f));
    if (bg) ctx.dc->FillRoundedRectangle(D2D1::RoundedRect(pb, 6.0f, 6.0f), bg);
    ID2D1SolidColorBrush* border = ctx.theme->BrushByColor(D2D1::ColorF(0x52 / 255.0f, 0x47 / 255.0f, 0x38 / 255.0f, 0.78f));
    if (border) ctx.dc->DrawRoundedRectangle(D2D1::RoundedRect(pb, 6.0f, 6.0f), border, 1.0f);
    ctx.theme->DrawHorizontalFadeLine(ctx.dc, pb.left + 24.0f, pb.top + 1.0f, panelW - 48.0f, 1.5f,
                                      D2D1::ColorF(249.0f / 255.0f, 213.0f / 255.0f, 152.0f / 255.0f, 0.60f));

    // 1. 顶部统一搜索输入框
    // 1. Top unified search input box
    const D2D1_RECT_F& ib = sb.barBounds;
    ID2D1SolidColorBrush* ibg = ctx.theme->BrushByColor(D2D1::ColorF(0x0c / 255.0f, 0x0c / 255.0f, 0x0b / 255.0f, 0.94f));
    if (ibg) ctx.dc->FillRoundedRectangle(D2D1::RoundedRect(ib, 4.0f, 4.0f), ibg);
    if (ctx.theme->Gold()) ctx.dc->DrawRoundedRectangle(D2D1::RoundedRect(ib, 4.0f, 4.0f), ctx.theme->Gold(), 1.5f);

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
                                      D2D1::ColorF(249.0f / 255.0f, 213.0f / 255.0f, 152.0f / 255.0f, 0.30f));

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

// 渲染游戏原生风格的多行文本编辑模态框（支持滚动、选区、IME 组合串与候选窗跟随）
// Renders the game-native multiline text editor modal (supports scrolling, selection, IME composition and candidate popup)
void RenderMultilineEditModal(const RenderContext& ctx) {
    const auto& mm = ctx.model->multilineModal;
    if (!mm.active) return;

    const auto& vp = ctx.viewport;
    // [GameCSS] settingsview.css:57 全屏暗化遮罩
    // [GameCSS] settingsview.css:57 full-screen dimmed backdrop
    ID2D1SolidColorBrush* dim = ctx.theme->BrushByColor(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.72f));
    if (dim) {
        ctx.dc->FillRectangle(D2D1::RectF(0.0f, 0.0f, vp.viewW, vp.viewH), dim);
    }

    const D2D1_RECT_F& pb = mm.panelBounds;
    ID2D1SolidColorBrush* panelBg = ctx.theme->BrushByColor(D2D1::ColorF(0x16 / 255.0f, 0x16 / 255.0f, 0x15 / 255.0f, 0.96f));
    if (panelBg) {
        ctx.dc->FillRoundedRectangle(D2D1::RoundedRect(pb, 4.0f, 4.0f), panelBg);
    }
    OverlayAssets::Instance().DrawTiled(ctx.dc, SpriteId::Tile_Noise_Dark, pb, 0.42f);
    if (ctx.theme->GoldDim()) {
        ctx.dc->DrawRoundedRectangle(D2D1::RoundedRect(pb, 4.0f, 4.0f), ctx.theme->GoldDim(), 1.5f);
    }

    // 标题与平滑渐隐金线
    // Title and smooth horizontal gold fade divider
    const D2D1_RECT_F titleRect = D2D1::RectF(pb.left + 28.0f, pb.top + 18.0f, pb.right - 28.0f, pb.top + 54.0f);
    ctx.theme->DrawTextShadowed(ctx.dc, Utf8ToWide(mm.title_utf8), ctx.theme->FormatDescTitle(), titleRect, ctx.theme->Gold());
    ctx.theme->DrawHorizontalFadeLine(ctx.dc, pb.left + 24.0f, pb.top + 60.0f, (pb.right - pb.left) - 48.0f, 1.0f,
                                      D2D1::ColorF(249.0f / 255.0f, 213.0f / 255.0f, 152.0f / 255.0f, 0.42f));

    // 多行文本编辑区底板与金框
    // Multiline editor box backplate and gold frame
    const D2D1_RECT_F& eb = mm.editorBounds;
    ID2D1SolidColorBrush* edBg = ctx.theme->BrushByColor(D2D1::ColorF(0x10 / 255.0f, 0x10 / 255.0f, 0x0f / 255.0f, 0.92f));
    if (edBg) {
        ctx.dc->FillRoundedRectangle(D2D1::RoundedRect(eb, 3.0f, 3.0f), edBg);
    }
    if (ctx.theme->Gold()) {
        ctx.dc->DrawRoundedRectangle(D2D1::RoundedRect(eb, 3.0f, 3.0f), ctx.theme->Gold(), 1.5f);
    }

    const D2D1_RECT_F tr = D2D1::RectF(eb.left + 14.0f, eb.top + 12.0f, eb.right - 18.0f, eb.bottom - 12.0f);
    IDWriteTextFormat* editFmt = ctx.theme->FormatEditMultiline();
    if (editFmt) {
        ctx.dc->PushAxisAlignedClip(tr, D2D1_ANTIALIAS_MODE_ALIASED);

        const std::size_t caretByte = std::min(ctx.model->editingCaret, ctx.model->editingBuffer.size());
        const std::size_t selAnchor = std::min(ctx.model->editingSelAnchor, ctx.model->editingBuffer.size());
        const std::wstring wBefore = Utf8ToWide(ctx.model->editingBuffer.substr(0, caretByte));
        const std::wstring wComp = Utf8ToWide(ctx.model->imeComposition);
        const std::wstring wAfter = Utf8ToWide(ctx.model->editingBuffer.substr(caretByte));
        const std::wstring wAll = wBefore + wComp + wAfter;

        const float layoutW = std::max(20.0f, tr.right - tr.left);
        IDWriteTextLayout* layout = nullptr;
        if (ctx.theme->DWriteFactory()) {
            ctx.theme->DWriteFactory()->CreateTextLayout(
                wAll.c_str(), static_cast<UINT32>(wAll.size()), editFmt, layoutW, 20000.0f, &layout);
        }

        float caretX = tr.left;
        float caretTop = tr.top + 2.0f;
        float caretH = 22.0f;
        float scrollY = 0.0f;
        float maxScroll = 0.0f;
        float contentH = 0.0f;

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
                caretX = tr.left + px;
                caretTop = tr.top + py;
                if (cm.height > 4.0f) caretH = cm.height;
            }
            DWRITE_TEXT_METRICS tm{};
            if (SUCCEEDED(layout->GetMetrics(&tm))) {
                contentH = tm.height;
                const float boxH = std::max(10.0f, tr.bottom - tr.top);
                maxScroll = std::max(0.0f, tm.height - boxH);
                if (caretTop - tr.top < ctx.model->multilineScrollY) {
                    ctx.model->multilineScrollY = std::max(0.0f, caretTop - tr.top);
                } else if (caretTop + caretH - tr.top > ctx.model->multilineScrollY + boxH) {
                    ctx.model->multilineScrollY = std::min(maxScroll, caretTop + caretH - tr.top - boxH);
                }
                ctx.model->multilineScrollY = std::clamp(ctx.model->multilineScrollY, 0.0f, maxScroll);
                scrollY = ctx.model->multilineScrollY;
            }

            if (selAnchor != caretByte && wComp.empty() && ctx.theme->EditSelection()) {
                const std::size_t s0 = std::min(selAnchor, caretByte);
                const std::size_t s1 = std::max(selAnchor, caretByte);
                const auto u0 = static_cast<UINT32>(Utf8ToWide(ctx.model->editingBuffer.substr(0, s0)).size());
                const auto u1 = static_cast<UINT32>(Utf8ToWide(ctx.model->editingBuffer.substr(0, s1)).size());
                UINT32 hitCount = 0;
                layout->HitTestTextRange(u0, u1 - u0, tr.left, tr.top - scrollY, nullptr, 0, &hitCount);
                if (hitCount > 0) {
                    std::vector<DWRITE_HIT_TEST_METRICS> hits(hitCount);
                    if (SUCCEEDED(layout->HitTestTextRange(u0, u1 - u0, tr.left, tr.top - scrollY, hits.data(), hitCount, &hitCount))) {
                        for (UINT32 k = 0; k < hitCount; ++k) {
                            ctx.dc->FillRectangle(D2D1::RectF(hits[k].left, hits[k].top, hits[k].left + hits[k].width, hits[k].top + hits[k].height),
                                                  ctx.theme->EditSelection());
                        }
                    }
                }
            }

            if (ctx.theme->Shadow()) {
                ctx.dc->DrawTextLayout(D2D1::Point2F(tr.left + 2.0f, tr.top + 2.0f - scrollY), layout, ctx.theme->Shadow());
            }
            ctx.dc->DrawTextLayout(D2D1::Point2F(tr.left, tr.top - scrollY), layout,
                                   ctx.theme->PureWhite() ? ctx.theme->PureWhite() : ctx.theme->White());

            if (ctx.model->imeActive && compLenU > 0 && ctx.theme->Gold()) {
                UINT32 hitCount = 0;
                layout->HitTestTextRange(compStartU, compLenU, tr.left, tr.top - scrollY, nullptr, 0, &hitCount);
                if (hitCount > 0) {
                    std::vector<DWRITE_HIT_TEST_METRICS> hits(hitCount);
                    if (SUCCEEDED(layout->HitTestTextRange(compStartU, compLenU, tr.left, tr.top - scrollY, hits.data(), hitCount, &hitCount))) {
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
        ctx.model->imeCaretDesignX = caretX;
        ctx.model->imeCaretDesignY = visualCaretTop;
        ctx.model->imeCaretDesignH = caretH;
        OverlayInput::Instance().SetImeCaretClientPos(
            ctx.viewport.VirtualToClientX(caretX),
            ctx.viewport.VirtualToClientY(visualCaretTop),
            static_cast<int>(std::lround(caretH * ctx.viewport.scale)));

        if ((GetTickCount64() / 450) % 2 == 0 && ctx.theme->Orange()) {
            const float cx = std::floor(std::clamp(caretX, tr.left, tr.right - 2.0f)) + 0.5f;
            ctx.dc->DrawLine(D2D1::Point2F(cx, visualCaretTop), D2D1::Point2F(cx, visualCaretTop + caretH), ctx.theme->Orange(), 1.5f);
        }

        ctx.dc->PopAxisAlignedClip();

        if (maxScroll > 0.0f && contentH > 1.0f && ctx.theme->GoldDim()) {
            const float boxH = eb.bottom - eb.top - 16.0f;
            const float thumbH = std::max(24.0f, boxH * std::clamp(boxH / contentH, 0.15f, 1.0f));
            const float thumbY = eb.top + 8.0f + (boxH - thumbH) * (scrollY / maxScroll);
            ctx.dc->FillRectangle(D2D1::RectF(eb.right - 7.0f, thumbY, eb.right - 3.0f, thumbY + thumbH), ctx.theme->GoldDim());
        }
    }

    // 底部确认 / 取消两个游戏原生风格按钮
    // Bottom Confirm / Cancel native-styled buttons
    const std::wstring btnLabels[2] = {
        Utf8ToWide(I18nManager::Instance().GetText("cmm_key_confirm", "Confirm")),
        Utf8ToWide(I18nManager::Instance().GetText("cmm_key_cancel", "Cancel"))
    };
    const D2D1_RECT_F btnRects[2] = { mm.confirmBtnBounds, mm.cancelBtnBounds };
    for (int i = 0; i < 2; ++i) {
        const bool hov = PointInRect(ctx.mouseX, ctx.mouseY, btnRects[i]);
        ID2D1SolidColorBrush* bbg = ctx.theme->BrushByColor(D2D1::ColorF(0x25 / 255.0f, 0x24 / 255.0f, 0x23 / 255.0f, 0.90f));
        if (bbg) ctx.dc->FillRoundedRectangle(D2D1::RoundedRect(btnRects[i], 3.0f, 3.0f), bbg);
        OverlayAssets::Instance().DrawSprite(ctx.dc, SpriteId::ItemSlot_InventoryButtonBg00, btnRects[i], hov ? 0.95f : 0.72f);
        if (hov) {
            OverlayAssets::Instance().DrawTiled(ctx.dc, SpriteId::Pattern_Diagonal01Alpha, btnRects[i], 0.18f);
            if (ctx.theme->Gold()) ctx.dc->DrawRoundedRectangle(D2D1::RoundedRect(btnRects[i], 3.0f, 3.0f), ctx.theme->Gold(), 2.2f);
        } else if (ctx.theme->GoldDim()) {
            ctx.dc->DrawRoundedRectangle(D2D1::RoundedRect(btnRects[i], 3.0f, 3.0f), ctx.theme->GoldDim(), 1.0f);
        }
        ctx.theme->DrawTextShadowed(ctx.dc, btnLabels[i], ctx.theme->FormatValue(), btnRects[i],
                                    hov ? static_cast<ID2D1Brush*>(ctx.theme->Gold())
                                        : static_cast<ID2D1Brush*>(ctx.theme->White()));
    }
}

// 渲染通用游戏原生风格确认弹窗（按钮确认属性 / 文件覆盖确认共用）
// Renders the reusable game-native confirmation modal (shared by button confirm property and file overwrite prompt)
void RenderConfirmModal(const RenderContext& ctx) {
    const auto& cm = ctx.model->confirmModal;
    if (!cm.active) return;

    const auto& vp = ctx.viewport;
    ID2D1SolidColorBrush* dim = ctx.theme->BrushByColor(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.74f));
    if (dim) ctx.dc->FillRectangle(D2D1::RectF(0.0f, 0.0f, vp.viewW, vp.viewH), dim);

    const D2D1_RECT_F& pb = cm.panelBounds;
    ID2D1SolidColorBrush* bg = ctx.theme->BrushByColor(D2D1::ColorF(0x16 / 255.0f, 0x16 / 255.0f, 0x15 / 255.0f, 0.96f));
    if (bg) ctx.dc->FillRoundedRectangle(D2D1::RoundedRect(pb, 4.0f, 4.0f), bg);
    OverlayAssets::Instance().DrawTiled(ctx.dc, SpriteId::Tile_Noise_Dark, pb, 0.42f);
    if (ctx.theme->GoldDim()) ctx.dc->DrawRoundedRectangle(D2D1::RoundedRect(pb, 4.0f, 4.0f), ctx.theme->GoldDim(), 1.5f);

    const D2D1_RECT_F titleR = D2D1::RectF(pb.left + 32.0f, pb.top + 22.0f, pb.right - 32.0f, pb.top + 58.0f);
    ctx.theme->DrawTextShadowed(ctx.dc, Utf8ToWide(cm.title_utf8), ctx.theme->FormatDescTitle(), titleR, ctx.theme->Gold());
    ctx.theme->DrawHorizontalFadeLine(ctx.dc, pb.left + 28.0f, pb.top + 64.0f, (pb.right - pb.left) - 56.0f, 1.0f,
                                      D2D1::ColorF(249.0f / 255.0f, 213.0f / 255.0f, 152.0f / 255.0f, 0.42f));

    const D2D1_RECT_F msgR = D2D1::RectF(pb.left + 36.0f, pb.top + 80.0f, pb.right - 36.0f, pb.bottom - 92.0f);
    ctx.theme->DrawTextShadowed(ctx.dc, Utf8ToWide(cm.message_utf8), ctx.theme->FormatDescBody(), msgR, ctx.theme->White());

    const std::wstring labels[2] = {
        Utf8ToWide(cm.yes_text_utf8.empty() ? I18nManager::Instance().GetText("cmm_key_confirm", "Confirm") : cm.yes_text_utf8),
        Utf8ToWide(cm.no_text_utf8.empty() ? I18nManager::Instance().GetText("cmm_key_cancel", "Cancel") : cm.no_text_utf8)
    };
    for (int i = 0; i < 2; ++i) {
        const D2D1_RECT_F& br = cm.buttonBounds[i];
        const bool sel = (cm.selectedButton == i) || PointInRect(ctx.mouseX, ctx.mouseY, br);
        ID2D1SolidColorBrush* bbg = ctx.theme->BrushByColor(D2D1::ColorF(0x25 / 255.0f, 0x24 / 255.0f, 0x23 / 255.0f, 0.90f));
        if (bbg) ctx.dc->FillRoundedRectangle(D2D1::RoundedRect(br, 3.0f, 3.0f), bbg);
        OverlayAssets::Instance().DrawSprite(ctx.dc, SpriteId::ItemSlot_InventoryButtonBg00, br, sel ? 0.95f : 0.72f);
        if (sel) {
            OverlayAssets::Instance().DrawTiled(ctx.dc, SpriteId::Pattern_Diagonal01Alpha, br, 0.18f);
            if (ctx.theme->Gold()) ctx.dc->DrawRoundedRectangle(D2D1::RoundedRect(br, 3.0f, 3.0f), ctx.theme->Gold(), 2.5f);
        } else if (ctx.theme->GoldDim()) {
            ctx.dc->DrawRoundedRectangle(D2D1::RoundedRect(br, 3.0f, 3.0f), ctx.theme->GoldDim(), 1.0f);
        }
        ctx.theme->DrawTextShadowed(ctx.dc, labels[i], ctx.theme->FormatValue(), br,
                                    sel ? static_cast<ID2D1Brush*>(ctx.theme->Gold())
                                        : static_cast<ID2D1Brush*>(ctx.theme->White()));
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
            metaTag = L"Folder";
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
        ctx.theme->DrawTextShadowed(ctx.dc, L"File Name", ctx.theme->FormatVersion(), lblR, ctx.theme->GoldDim());

        ID2D1SolidColorBrush* fbg = ctx.theme->BrushByColor(D2D1::ColorF(0x0f / 255.0f, 0x0f / 255.0f, 0x0e / 255.0f, 0.94f));
        if (fbg) ctx.dc->FillRoundedRectangle(D2D1::RoundedRect(fnR, 4.0f, 4.0f), fbg);
        ID2D1Brush* fbr = fb.editingFileName ? static_cast<ID2D1Brush*>(ctx.theme->Gold())
                                             : static_cast<ID2D1Brush*>(ctx.theme->BrushByColor(D2D1::ColorF(0x4a / 255.0f, 0x43 / 255.0f, 0x38 / 255.0f, 0.85f)));
        if (fbr) ctx.dc->DrawRoundedRectangle(D2D1::RoundedRect(fnR, 4.0f, 4.0f), fbr, fb.editingFileName ? 1.8f : 1.0f);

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
    for (int i = 0; i < 2; ++i) {
        const bool hov = PointInRect(ctx.mouseX, ctx.mouseY, btnRects[i]);
        ID2D1SolidColorBrush* bbg = ctx.theme->BrushByColor(D2D1::ColorF(0x25 / 255.0f, 0x24 / 255.0f, 0x23 / 255.0f, 0.90f));
        if (bbg) ctx.dc->FillRoundedRectangle(D2D1::RoundedRect(btnRects[i], 3.0f, 3.0f), bbg);
        assets.DrawSprite(ctx.dc, SpriteId::ItemSlot_InventoryButtonBg00, btnRects[i], hov ? 0.95f : 0.72f);
        if (hov) {
            assets.DrawTiled(ctx.dc, SpriteId::Pattern_Diagonal01Alpha, btnRects[i], 0.18f);
            if (ctx.theme->Gold()) ctx.dc->DrawRoundedRectangle(D2D1::RoundedRect(btnRects[i], 3.0f, 3.0f), ctx.theme->Gold(), 2.2f);
        } else if (ctx.theme->GoldDim()) {
            ctx.dc->DrawRoundedRectangle(D2D1::RoundedRect(btnRects[i], 3.0f, 3.0f), ctx.theme->GoldDim(), 1.0f);
        }
        ctx.theme->DrawTextShadowed(ctx.dc, btnLabels[i], ctx.theme->FormatValue(), btnRects[i],
                                    hov ? static_cast<ID2D1Brush*>(ctx.theme->Gold())
                                        : static_cast<ID2D1Brush*>(ctx.theme->White()));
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
