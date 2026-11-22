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

// 渲染文本/数值编辑框：非编辑态显示值文本；编辑态绘制选区高亮、IME 组合串下划线、精确光标与闪烁插入符
// Renders a text/number edit box: shows the value text when not editing; while editing draws selection highlight, IME composition underline, exact caret and blinking insert cursor
void RenderEditBox(const RenderContext& ctx, std::size_t index, const DisplayRow& row, bool focused) {
    const bool editing = ctx.model->isEditingText && (ctx.model->editingRowIndex == index);
    const bool multiline = row.is_multiline_text || (editing && ctx.model->editingMultiline);

    // 严格对齐 cdcommon.css .builtin_editbox.noborder-editbox：无背景框（#18181800）、无边框（#18181800）
    // Strictly aligned with cdcommon.css .builtin_editbox.noborder-editbox: transparent background (#18181800) and no border (#18181800)
    const float ebLeft = std::floor(row.controlBounds.left + 20.0f);
    const float ebRight = std::floor(row.controlBounds.right - 24.0f);
    const float ebTop = std::floor(row.bounds.top + (multiline ? 8.0f : 4.0f));
    const float ebBottom = std::floor(row.bounds.bottom - (multiline ? 8.0f : 4.0f));
    const D2D1_RECT_F tr = D2D1::RectF(ebLeft, ebTop, ebRight, ebBottom);
    IDWriteTextFormat* fmt = multiline ? ctx.theme->FormatEditMultiline() : ctx.theme->FormatValue();
    if (!fmt) return;

    ctx.dc->PushAxisAlignedClip(D2D1::RectF(ebLeft - 2.0f, ebTop, ebRight + 2.0f, ebBottom),
                                D2D1_ANTIALIAS_MODE_ALIASED);

    if (!editing) {
        const std::string valUtf8 = FormatItemValueText(row.item);
        const std::wstring ws = valUtf8.empty()
                                    ? Utf8ToWide(I18nManager::Instance().GetText("cmm_val_empty", "(Empty)"))
                                    : Utf8ToWide(valUtf8);
        ID2D1Brush* fg = row.item.read_only
                             ? static_cast<ID2D1Brush*>(ctx.theme->Disabled())
                             : (valUtf8.empty()
                                    ? static_cast<ID2D1Brush*>(ctx.theme->TextDim())
                                    : (focused ? static_cast<ID2D1Brush*>(ctx.theme->Gold())
                                               : static_cast<ID2D1Brush*>(ctx.theme->White())));
        if (multiline) {
            const float layoutW = std::max(10.0f, tr.right - tr.left);
            IDWriteTextLayout* viewLayout = nullptr;
            if (ctx.theme->DWriteFactory()) {
                ctx.theme->DWriteFactory()->CreateTextLayout(
                    ws.c_str(), static_cast<UINT32>(ws.size()), fmt, layoutW, 20000.0f, &viewLayout);
            }
            if (viewLayout) {
                DWRITE_TEXT_METRICS tm{};
                if (SUCCEEDED(viewLayout->GetMetrics(&tm))) {
                    const float boxH = std::max(10.0f, tr.bottom - tr.top);
                    const float maxScroll = std::max(0.0f, tm.height - boxH);
                    const float scrollY = std::clamp(ctx.model->multilineScrollY, 0.0f, maxScroll);
                    if (ctx.theme->Shadow()) {
                        ctx.dc->DrawTextLayout(D2D1::Point2F(tr.left + 2.0f, tr.top + 2.0f - scrollY), viewLayout, ctx.theme->Shadow());
                    }
                    ctx.dc->DrawTextLayout(D2D1::Point2F(tr.left, tr.top - scrollY), viewLayout, fg);
                    if (maxScroll > 0.0f && ctx.theme->GoldDim()) {
                        const float thumbRatio = std::clamp(boxH / tm.height, 0.15f, 1.0f);
                        const float thumbH = std::max(12.0f, boxH * thumbRatio);
                        const float thumbY = tr.top + (boxH - thumbH) * (scrollY / maxScroll);
                        ctx.dc->FillRectangle(D2D1::RectF(tr.right - 3.0f, thumbY, tr.right, thumbY + thumbH), ctx.theme->GoldDim());
                    }
                }
                viewLayout->Release();
            } else {
                ctx.theme->DrawTextShadowed(ctx.dc, ws, fmt, tr, fg);
            }
        } else {
            ctx.theme->DrawTextShadowed(ctx.dc, ws, fmt, tr, fg);
        }
        ctx.dc->PopAxisAlignedClip();
        return;
    }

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

    // 4. 通知窗口线程更新系统 IME 候选窗到当前光标正下方
    // 4. Notifies the window thread to move the system IME candidate window right below the current caret
    const float visualCaretTop = caretTop - multilineScrollY;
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

    // 分组标题行（同下方设置项字号 19px、白色 #f6f0f0，无左上角 |- 装饰线） 不要修改，也不能改成游戏风格
    // Section header row (same 19px font as setting items below, white #f6f0f0, no top-left |- corner deco line)
    if (row.kind == RowKind::Section) {
        const std::wstring title = Utf8ToWide(row.title_utf8);
        const D2D1_RECT_F tr = D2D1::RectF(row.bounds.left + 25.0f, row.bounds.top, row.bounds.right - 20.0f, row.bounds.bottom);
        ctx.theme->DrawTextShadowed(ctx.dc, title, ctx.theme->FormatItem(), tr, ctx.theme->White());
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
            // [GameCSS] itemlist.css & selection.css: 原生排序项控件绘制（序号标签 + 上下移动箭头 + 开关胶囊按钮）
            // [GameCSS] itemlist.css & selection.css: native reorder item rendering (rank badge + up/down arrows + toggle pill)
            const float cy = (row.bounds.top + row.bounds.bottom) * 0.5f;

            // 1. 绘制层级序号徽标（例如 "#1"）
            // 1. Draw layer order rank badge (e.g. "#1")
            const int rank = row.order_index + 1;
            const int total = std::max(1, row.order_total);
            char badgeBuf[32]{};
            std::snprintf(badgeBuf, sizeof(badgeBuf), "#%d", rank);
            const std::wstring badgeText = Utf8ToWide(badgeBuf);
            const D2D1_RECT_F badgeRect = D2D1::RectF(row.controlBounds.left + 8.0f, cy - 14.0f,
                                                     row.controlBounds.left + 64.0f, cy + 14.0f);
            ctx.theme->DrawTextShadowed(ctx.dc, badgeText, ctx.theme->FormatValue(), badgeRect,
                                       focused ? ctx.theme->Gold() : ctx.theme->White());

            // 2. 绘制上下移动箭头按钮
            // 2. Draw up/down move arrow buttons
            const bool upDisabled = (row.order_index <= 0) || row.item.read_only;
            const bool downDisabled = (row.order_index >= total - 1) || row.item.read_only;
            const bool upHovered = PointInRect(ctx.mouseX, ctx.mouseY, row.upArrowBounds);
            const bool downHovered = PointInRect(ctx.mouseX, ctx.mouseY, row.downArrowBounds);

            // 上箭头（▲）
            // Up arrow (▲)
            ID2D1Brush* upBrush = upDisabled ? static_cast<ID2D1Brush*>(ctx.theme->Disabled())
                                             : (upHovered ? static_cast<ID2D1Brush*>(ctx.theme->Gold())
                                                          : static_cast<ID2D1Brush*>(ctx.theme->White()));
            ctx.theme->DrawTextShadowed(ctx.dc, L"▲", ctx.theme->FormatValue(), row.upArrowBounds, upBrush);

            // 下箭头（▼）
            // Down arrow (▼)
            ID2D1Brush* downBrush = downDisabled ? static_cast<ID2D1Brush*>(ctx.theme->Disabled())
                                                 : (downHovered ? static_cast<ID2D1Brush*>(ctx.theme->Gold())
                                                                : static_cast<ID2D1Brush*>(ctx.theme->White()));
            ctx.theme->DrawTextShadowed(ctx.dc, L"▼", ctx.theme->FormatValue(), row.downArrowBounds, downBrush);

            // 3. 绘制右侧开关胶囊按钮（Pill）
            // 3. Draw right-side toggle switch pill button
            const bool pillHovered = PointInRect(ctx.mouseX, ctx.mouseY, row.toggleBounds);
            const bool isEnabled = (row.item.current_value.bool_val != 0);

            // 胶囊底板与边框（使用已缓存主题画刷，零逐帧 COM 分配）
            // Pill background and border (uses cached theme brushes, zero per-frame COM allocations)
            const D2D1_ROUNDED_RECT pillR = D2D1::RoundedRect(row.toggleBounds, 3.0f, 3.0f);
            if (ctx.theme->SlotBg()) {
                ctx.dc->FillRoundedRectangle(pillR, ctx.theme->SlotBg());
            }
            ID2D1Brush* pillBorder = (focused || pillHovered)
                ? static_cast<ID2D1Brush*>(ctx.theme->Gold())
                : (isEnabled ? static_cast<ID2D1Brush*>(ctx.theme->GoldDim())
                             : static_cast<ID2D1Brush*>(ctx.theme->Disabled()));
            if (pillBorder) {
                ctx.dc->DrawRoundedRectangle(pillR, pillBorder, 1.0f);
            }

            // 状态文字：已启用 / 已禁用
            // Status text: Enabled / Disabled
            const std::wstring statusText = isEnabled
                ? Utf8ToWide(I18nManager::Instance().GetText("cmm_val_on", "ON"))
                : Utf8ToWide(I18nManager::Instance().GetText("cmm_val_off", "OFF"));
            ID2D1Brush* textBrush = isEnabled
                ? ((focused || pillHovered) ? ctx.theme->Gold() : ctx.theme->White())
                : ctx.theme->Disabled();
            ctx.theme->DrawTextShadowed(ctx.dc, statusText, ctx.theme->FormatValue(), row.toggleBounds, textBrush);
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
            const float lineW = std::min(170.0f, tabW + 24.0f) * (0.4f + 0.6f * tabEase);
            ctx.theme->DrawHorizontalFadeLine(ctx.dc, cx - lineW * 0.5f, Layout::kTabLineY - 1.0f,
                                              lineW, 2.0f, D2D1::ColorF(1.0f, 216.0f / 255.0f, 113.0f / 255.0f, 0.95f * tabEase));
            const float hlW = std::min(80.0f, tabW * 0.55f) * tabEase;
            ctx.theme->DrawHorizontalFadeLine(ctx.dc, cx - hlW * 0.5f, Layout::kTabLineY - 2.0f,
                                              hlW, 1.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.90f * tabEase));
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

// 渲染保存询问模态弹窗（对齐游戏原生模态框：全屏噪点暗化遮罩、主任务卡片纹理面板、金边框与原生按键材质）
// Renders the save-prompt modal (aligned with native game modal: full-screen noise dimmed backdrop, main quest card texture panel, gold frame & native button textures)
void RenderSavePromptModal(const RenderContext& ctx) {
    if (!ctx.model->savePrompt.active) return;
    const auto& vp = ctx.viewport;
    const float fullLeft = -vp.originX / vp.scale;
    const float fullTop = -vp.originY / vp.scale;
    const float fullRight = vp.viewW + vp.originX / vp.scale;
    const float fullBottom = vp.viewH + vp.originY / vp.scale;

    // [GameCSS] cdcommon.css:28 .npc-menu-modal-dimmed: opacity: 0.9, background-color: #192021, background-image: textureid(cd_common_pattern_noise_01), repeat, multiply
    // [GameCSS] cdcommon.css:28 .npc-menu-modal-dimmed: opacity: 0.9, background-color: #192021, background-image: textureid(cd_common_pattern_noise_01), repeat, multiply
    ID2D1SolidColorBrush* dimBrush = ctx.theme->BrushByColor(D2D1::ColorF(0x19 / 255.0f, 0x20 / 255.0f, 0x21 / 255.0f, 0.92f));
    if (dimBrush) {
        ctx.dc->FillRectangle(D2D1::RectF(fullLeft, fullTop, fullRight, fullBottom), dimBrush);
    }
    // [GameCSS] settingsview.css: 主菜单暗角遮罩
    // [GameCSS] settingsview.css: main menu vignette overlay
    OverlayAssets::Instance().DrawSprite(ctx.dc, SpriteId::Dimmed_MainMenu,
                                        D2D1::RectF(fullLeft, fullTop, fullRight, fullBottom), 0.75f);
    // [GameCSS] cdcommon.css:28 噪点平铺层
    // [GameCSS] cdcommon.css:28 noise pattern tiling layer
    OverlayAssets::Instance().DrawTiled(ctx.dc, SpriteId::Pattern_Noise01,
                                       D2D1::RectF(fullLeft, fullTop, fullRight, fullBottom), 0.08f);

    const D2D1_RECT_F& pb = ctx.model->savePrompt.panelBounds;

    // 绘制弹窗深色底板
    // Draw dialog panel dark backplate
    ID2D1SolidColorBrush* panelBg = ctx.theme->BrushByColor(D2D1::ColorF(0x19 / 255.0f, 0x18 / 255.0f, 0x17 / 255.0f, 0.97f));
    if (panelBg) {
        ctx.dc->FillRoundedRectangle(D2D1::RoundedRect(pb, 4.0f, 4.0f), panelBg);
    }

    // [GameCSS] itemlist.css cd_slot_bg_main_quest_list_00 游戏主任务卡片/模态大面板底纹
    // [GameCSS] itemlist.css cd_slot_bg_main_quest_list_00 game main quest card / modal large panel background texture
    OverlayAssets::Instance().DrawSprite(ctx.dc, SpriteId::ItemSlot_MainQuestListCard, pb, 0.88f);

    // [GameCSS] settingsview.css:24 #TitleLineHor02 顶部金色渐隐分割线
    // [GameCSS] settingsview.css:24 #TitleLineHor02 top gold fade divider line
    ctx.theme->DrawHorizontalFadeLine(ctx.dc, pb.left + 24.0f, pb.top + 60.0f, pb.right - pb.left - 48.0f, 2.0f,
                                      D2D1::ColorF(0.97f, 0.83f, 0.59f, 0.75f));

    // 金色外框与内衬双线
    // Gold outer frame and inner double lines
    if (ctx.theme->Gold()) {
        ctx.dc->DrawRoundedRectangle(D2D1::RoundedRect(pb, 4.0f, 4.0f), ctx.theme->Gold(), 1.6f);
    }
    ID2D1SolidColorBrush* innerBorder = ctx.theme->BrushByColor(D2D1::ColorF(0x45 / 255.0f, 0x3c / 255.0f, 0x30 / 255.0f, 0.75f));
    if (innerBorder) {
        const D2D1_RECT_F innerPb = D2D1::RectF(pb.left + 4.0f, pb.top + 4.0f, pb.right - 4.0f, pb.bottom - 4.0f);
        ctx.dc->DrawRoundedRectangle(D2D1::RoundedRect(innerPb, 2.0f, 2.0f), innerBorder, 1.0f);
    }

    // 绘制四角金色装饰直角线（各长 14px）
    // Draw gold ornamental corner brackets on all 4 corners (14px each)
    if (ctx.theme->Gold()) {
        const float cLen = 14.0f;
        // 左上
        // Top-left
        ctx.dc->DrawLine(D2D1::Point2F(pb.left + 2.0f, pb.top + 2.0f), D2D1::Point2F(pb.left + 2.0f + cLen, pb.top + 2.0f), ctx.theme->Gold(), 2.2f);
        ctx.dc->DrawLine(D2D1::Point2F(pb.left + 2.0f, pb.top + 2.0f), D2D1::Point2F(pb.left + 2.0f, pb.top + 2.0f + cLen), ctx.theme->Gold(), 2.2f);
        // 右上
        // Top-right
        ctx.dc->DrawLine(D2D1::Point2F(pb.right - 2.0f, pb.top + 2.0f), D2D1::Point2F(pb.right - 2.0f - cLen, pb.top + 2.0f), ctx.theme->Gold(), 2.2f);
        ctx.dc->DrawLine(D2D1::Point2F(pb.right - 2.0f, pb.top + 2.0f), D2D1::Point2F(pb.right - 2.0f, pb.top + 2.0f + cLen), ctx.theme->Gold(), 2.2f);
        // 左下
        // Bottom-left
        ctx.dc->DrawLine(D2D1::Point2F(pb.left + 2.0f, pb.bottom - 2.0f), D2D1::Point2F(pb.left + 2.0f + cLen, pb.bottom - 2.0f), ctx.theme->Gold(), 2.2f);
        ctx.dc->DrawLine(D2D1::Point2F(pb.left + 2.0f, pb.bottom - 2.0f), D2D1::Point2F(pb.left + 2.0f, pb.bottom - 2.0f - cLen), ctx.theme->Gold(), 2.2f);
        // 右下
        // Bottom-right
        ctx.dc->DrawLine(D2D1::Point2F(pb.right - 2.0f, pb.bottom - 2.0f), D2D1::Point2F(pb.right - 2.0f - cLen, pb.bottom - 2.0f), ctx.theme->Gold(), 2.2f);
        ctx.dc->DrawLine(D2D1::Point2F(pb.right - 2.0f, pb.bottom - 2.0f), D2D1::Point2F(pb.right - 2.0f, pb.bottom - 2.0f - cLen), ctx.theme->Gold(), 2.2f);
    }

    // 绘制标题与装饰小菱形图标
    // Draw title and ornamental diamond icon
    if (ctx.theme->Gold()) {
        const float dX = pb.left + 36.0f;
        const float dY = pb.top + 36.0f;
        const float dS = 5.0f;
        ctx.dc->DrawLine(D2D1::Point2F(dX, dY - dS), D2D1::Point2F(dX + dS, dY), ctx.theme->Gold(), 1.5f);
        ctx.dc->DrawLine(D2D1::Point2F(dX + dS, dY), D2D1::Point2F(dX, dY + dS), ctx.theme->Gold(), 1.5f);
        ctx.dc->DrawLine(D2D1::Point2F(dX, dY + dS), D2D1::Point2F(dX - dS, dY), ctx.theme->Gold(), 1.5f);
        ctx.dc->DrawLine(D2D1::Point2F(dX - dS, dY), D2D1::Point2F(dX, dY - dS), ctx.theme->Gold(), 1.5f);
    }

    const std::wstring title = Utf8ToWide(I18nManager::Instance().GetText("cmm_prompt_unsaved_title", "Unsaved Changes"));
    const std::wstring msg = Utf8ToWide(I18nManager::Instance().GetText("cmm_prompt_unsaved_body",
        "You have unsaved changes. Do you want to save them before leaving?"));

    ctx.theme->DrawTextShadowed(ctx.dc, title, ctx.theme->FormatSection(),
                                D2D1::RectF(pb.left + 50.0f, pb.top + 18.0f, pb.right - 36.0f, pb.top + 54.0f),
                                ctx.theme->Yellow());
    ctx.theme->DrawTextShadowed(ctx.dc, msg, ctx.theme->FormatDescBody(),
                                D2D1::RectF(pb.left + 36.0f, pb.top + 76.0f, pb.right - 36.0f, pb.top + 130.0f),
                                ctx.theme->White());

    // 绘制三个游戏原生风格操作按钮：[0] 保存, [1] 不保存, [2] 取消
    // Draw the three game-styled action buttons: [0] Save, [1] Discard, [2] Cancel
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

        // 按钮深色底面
        // Button dark backplate
        ID2D1SolidColorBrush* bbg = ctx.theme->BrushByColor(D2D1::ColorF(0x25 / 255.0f, 0x24 / 255.0f, 0x23 / 255.0f, 0.90f));
        if (bbg) {
            ctx.dc->FillRoundedRectangle(D2D1::RoundedRect(bb, 3.0f, 3.0f), bbg);
        }

        // [GameHTML] settingsview.html:180 #SettingButtonWrap component="Selection.CommonButtonWithText"
        // [GameCSS] selection.css:1 #ButtonBackBg 使用 cd_inventory_button_bg_00 游戏原生按钮材质
        // [GameCSS] selection.css:1 #ButtonBackBg uses cd_inventory_button_bg_00 native game button texture
        OverlayAssets::Instance().DrawSprite(ctx.dc, SpriteId::ItemSlot_InventoryButtonBg00, bb, highlighted ? 0.96f : 0.80f);

        // 悬停/选中高亮：斜纹平铺 wash 与暖金 wash
        // Hover / selected highlight: diagonal pattern wash and warm-gold wash
        if (highlighted) {
            OverlayAssets::Instance().DrawTiled(ctx.dc, SpriteId::Pattern_Diagonal01Alpha, bb, 0.22f);
            ID2D1SolidColorBrush* gw = ctx.theme->BrushByColor(D2D1::ColorF(0xee / 255.0f, 0xd6 / 255.0f, 0xa6 / 255.0f, 0.20f));
            if (gw) {
                ctx.dc->FillRoundedRectangle(D2D1::RoundedRect(bb, 3.0f, 3.0f), gw);
            }
            if (ctx.theme->Gold()) {
                ctx.dc->DrawRoundedRectangle(D2D1::RoundedRect(bb, 3.0f, 3.0f), ctx.theme->Gold(), 1.8f);
            }
        } else {
            ID2D1SolidColorBrush* normBorder = ctx.theme->BrushByColor(D2D1::ColorF(0x54 / 255.0f, 0x4c / 255.0f, 0x3d / 255.0f, 0.90f));
            if (normBorder) {
                ctx.dc->DrawRoundedRectangle(D2D1::RoundedRect(bb, 3.0f, 3.0f), normBorder, 1.0f);
            }
        }

        // 按钮文本（居中，带阴影）
        // Button text (centered, with shadow)
        const float textRight = (highlighted ? bb.right - 34.0f : bb.right - 8.0f);
        const D2D1_RECT_F textRect = D2D1::RectF(bb.left + 10.0f, bb.top, textRight, bb.bottom);
        ctx.theme->DrawTextShadowed(ctx.dc, btnLabels[i], ctx.theme->FormatItem(), textRect,
                                    highlighted ? ctx.theme->Gold() : ctx.theme->White());

        // 选中时在按钮右侧绘制原生按键提示图标（保存: Enter/A, 丢弃: D/X, 取消: Esc/B）
        // When highlighted, draw native key prompt icon on the right (Save: Enter/A, Discard: D/X, Cancel: Esc/B)
        if (highlighted) {
            KeyIconRect kr{};
            if (pad) {
                if (i == 0) kr = PadIconRectForBit(12);      // A
                else if (i == 1) kr = PadIconRectForBit(14); // X
                else kr = PadIconRectForBit(13);             // B
            } else {
                if (i == 0) kr = KeyIconRectForVK(VK_RETURN);
                else if (i == 1) kr = KeyIconRectForVK('D');
                else kr = KeyIconRectForVK(VK_ESCAPE);
            }
            if (kr.valid) {
                const float cy = (bb.top + bb.bottom) * 0.5f;
                DrawKeyIconFitted(ctx.dc, pad ? AtlasId::Keyguide00 : AtlasId::Keyguide01,
                                  D2D1::RectF(kr.x, kr.y, kr.x + kr.w, kr.y + kr.h),
                                  bb.right - 24.0f, cy, 24.0f, 0.95f, nullptr);
            }
        }
    }
}

// 渲染鼠标光标（仅键鼠设备且鼠标位置有效时），绘制 32x32 覆盖层光标图标
// Renders the mouse cursor (keyboard/mouse device only, when the mouse position is valid), drawing the 32x32 overlay cursor icon
void RenderCursor(const RenderContext& ctx) {
    if (ctx.device != InputDevice::KeyboardMouse || !ctx.mouseValid) return;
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
