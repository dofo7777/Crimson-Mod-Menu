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

namespace cmm::ui {
namespace {

void DrawArrow(const RenderContext& ctx, SpriteId id, const D2D1_RECT_F& r,
               bool focused, bool hovered, bool disabled) {
    ID2D1Brush* tint = disabled
                           ? static_cast<ID2D1Brush*>(ctx.theme->Disabled())
                           : ((focused || hovered) ? static_cast<ID2D1Brush*>(ctx.theme->Gold())
                                                   : static_cast<ID2D1Brush*>(ctx.theme->White()));
    OverlayAssets::Instance().DrawSpriteTinted(ctx.dc, id, r, tint);
}

void DrawPaginationDots(const RenderContext& ctx, float centerX, float dotY,
                        std::size_t count, int activeIndex) {
    if (count < 2u || !ctx.theme->White() || !ctx.theme->DotGray()) return;
    const float span = 9.0f; // selection.css: 3px/5px 圆点 + margin 0 2px
    const float totalW = static_cast<float>(count - 1) * span;
    const float startX = centerX - totalW * 0.5f;
    for (std::size_t i = 0; i < count; ++i) {
        const bool active = (static_cast<int>(i) == activeIndex);
        const float r = active ? 2.5f : 1.5f; // selection.css: 5px active / 3px inactive + 1px #000 border
        const D2D1_POINT_2F pt = D2D1::Point2F(startX + static_cast<float>(i) * span, dotY);
        if (ctx.theme->PureBlack()) {
            ctx.dc->FillEllipse(D2D1::Ellipse(pt, r + 1.0f, r + 1.0f), ctx.theme->PureBlack());
        }
        ctx.dc->FillEllipse(D2D1::Ellipse(pt, r, r), active ? ctx.theme->White() : ctx.theme->DotGray());
    }
}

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

void RenderRowBackground(const RenderContext& ctx, const DisplayRow& row, bool focused, bool hovered) {
    auto& assets = OverlayAssets::Instance();
    ID2D1BitmapBrush* inkMask = assets.GetInkMaskBrush(row.bounds);

    // 1. 水墨底纹（cd_ink_bg_setting_list_mask × #252423，opacity 0.6，左向渐隐 0.6）
    assets.DrawSprite(ctx.dc, SpriteId::InkRow_Sheet, row.bounds, 1.0f);

    // 2. 设置行斜纹材质带（对齐 SettingsView.css .setting-slider-list-back-color：
    //    60px diagonal_03_1 × #3f3b36，受 cd_ink_bg_setting_list_mask 边缘裁剪 + 100px 1.0 → 700px 0.3 渐隐）
    if (ctx.theme->RowDiagMaskBrush()) {
        if (inkMask) {
            D2D1_LAYER_PARAMETERS inkLp{};
            inkLp.contentBounds = row.bounds;
            inkLp.maskAntialiasMode = D2D1_ANTIALIAS_MODE_PER_PRIMITIVE;
            inkLp.opacity = 0.60f;
            inkLp.opacityBrush = inkMask;
            ctx.dc->PushLayer(inkLp, nullptr);
        }
        D2D1_LAYER_PARAMETERS lp{};
        lp.contentBounds = row.bounds;
        lp.maskAntialiasMode = D2D1_ANTIALIAS_MODE_PER_PRIMITIVE;
        lp.opacity = inkMask ? 1.0f : 0.60f;
        lp.opacityBrush = ctx.theme->RowDiagMaskBrush();
        ctx.dc->PushLayer(lp, nullptr);
        assets.DrawTiled(ctx.dc, SpriteId::Tile_Band_Diag, row.bounds, 1.0f);
        ctx.dc->PopLayer();
        if (inkMask) {
            ctx.dc->PopLayer();
        }
    }

    // 3. 悬停态斜纹叠加（itemlist.css .list-item-hover-bg.hover：#f1e9da × diagonal_01_alpha，受水墨遮罩裁剪）
    if (hovered) {
        if (inkMask) {
            D2D1_LAYER_PARAMETERS lp{};
            lp.contentBounds = row.bounds;
            lp.maskAntialiasMode = D2D1_ANTIALIAS_MODE_PER_PRIMITIVE;
            lp.opacity = (focused ? 0.06f : 0.11f) * ctx.hoverAlpha;
            lp.opacityBrush = inkMask;
            ctx.dc->PushLayer(lp, nullptr);
            assets.DrawTiled(ctx.dc, SpriteId::Pattern_Diagonal01Alpha, row.bounds, 1.0f);
            ctx.dc->PopLayer();
        } else if (!focused) {
            assets.DrawTiled(ctx.dc, SpriteId::Pattern_Diagonal01Alpha, row.bounds, 0.11f * ctx.hoverAlpha);
        }
    }

    // 4. 聚焦态：复刻游戏实机观感（2px 细腻材质金框 + 2px 暗色内隙 + 均匀暖金斜纹填充）
    if (focused) {
        const float edgeIn = std::clamp(ctx.focusInProgress * 4.4f, 0.35f, 1.0f);
        const D2D1_RECT_F inner = D2D1::RectF(std::floor(row.bounds.left) + 4.0f, std::floor(row.bounds.top) + 4.0f,
                                              std::floor(row.bounds.right) - 4.0f, std::floor(row.bounds.bottom) - 4.0f);

        // 4a. 均匀暖金水墨底色（#eed6a6，受水墨遮罩裁剪）
        if (ctx.theme->FocusInk() && ctx.theme->FocusInkMaskBrush()) {
            if (inkMask) {
                D2D1_LAYER_PARAMETERS inkLp{};
                inkLp.contentBounds = row.bounds;
                inkLp.maskAntialiasMode = D2D1_ANTIALIAS_MODE_PER_PRIMITIVE;
                inkLp.opacity = 1.0f;
                inkLp.opacityBrush = inkMask;
                ctx.dc->PushLayer(inkLp, nullptr);
            }
            D2D1_LAYER_PARAMETERS lp{};
            lp.contentBounds = inner;
            lp.maskAntialiasMode = D2D1_ANTIALIAS_MODE_PER_PRIMITIVE;
            lp.opacity = (0.72f + 0.14f * ctx.focusPulse) * edgeIn;
            lp.opacityBrush = ctx.theme->FocusInkMaskBrush();
            ctx.dc->PushLayer(lp, nullptr);
            ctx.dc->FillRectangle(inner, ctx.theme->FocusInk());
            ctx.dc->PopLayer();
            if (inkMask) {
                ctx.dc->PopLayer();
            }
        } else if (ctx.theme->FocusWash()) {
            ctx.dc->FillRectangle(inner, ctx.theme->FocusWash());
        }

        // 4b. 聚焦斜纹高光叠加（.list-item-focus-bg: diagonal_02，受水墨遮罩裁剪）
        if (inkMask) {
            D2D1_LAYER_PARAMETERS lp{};
            lp.contentBounds = inner;
            lp.maskAntialiasMode = D2D1_ANTIALIAS_MODE_PER_PRIMITIVE;
            lp.opacity = (0.10f + 0.04f * ctx.focusPulse) * edgeIn;
            lp.opacityBrush = inkMask;
            ctx.dc->PushLayer(lp, nullptr);
            assets.DrawTiled(ctx.dc, SpriteId::Pattern_Diagonal02, inner, 1.0f);
            ctx.dc->PopLayer();
        } else {
            assets.DrawTiled(ctx.dc, SpriteId::Pattern_Diagonal02, inner, (0.10f + 0.04f * ctx.focusPulse) * edgeIn);
        }

        // 4c. 4px #f9d598 实线外框（严格对齐 SettingsView.css:36-38,61 与 ItemList.css:4：
        //     4px solid #f9d598, border-radius: 3px, box-sizing: border-box）
        // Direct2D 描边沿线居中，border-box 4px 边框中心内缩 2px：left+2, top+2, right-2, bottom-2
        const D2D1_RECT_F borderRect = D2D1::RectF(std::floor(row.bounds.left) + 2.0f, std::floor(row.bounds.top) + 2.0f,
                                                   std::floor(row.bounds.right) - 2.0f, std::floor(row.bounds.bottom) - 2.0f);
        const D2D1_ROUNDED_RECT rounded = D2D1::RoundedRect(borderRect, 3.0f, 3.0f);
        if (ctx.theme->Gold()) {
            const float prevOp = ctx.theme->Gold()->GetOpacity();
            ctx.theme->Gold()->SetOpacity(edgeIn);
            ctx.dc->DrawRoundedRectangle(rounded, ctx.theme->Gold(), 4.0f);
            ctx.theme->Gold()->SetOpacity(prevOp);
        }
    }

    if (row.item.read_only && row.kind != RowKind::ModHeader && ctx.theme->DimOverlay()) {
        ctx.dc->FillRectangle(row.bounds, ctx.theme->DimOverlay());
    }
}

void RenderEditBox(const RenderContext& ctx, std::size_t index, const DisplayRow& row, bool focused) {
    const bool editing = ctx.model->isEditingText && (ctx.model->editingRowIndex == index);
    const bool multiline = row.is_multiline_text || (editing && ctx.model->editingMultiline);

    // 严格对齐 cdcommon.css .builtin_editbox.noborder-editbox：无背景框（#18181800）、无边框（#18181800）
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
                                    ? Utf8ToWide(LocalizedLabel(ctx.langCode, "（空）", "（空）", "(Empty)"))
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

    // 编辑态：无边框无背景，仅在底部绘制一条 1px 淡金下划线提示输入焦点
    ctx.theme->DrawHorizontalFadeLine(ctx.dc, ebLeft + 16.0f, ebBottom - 4.0f, (ebRight - ebLeft) - 32.0f, 1.0f,
                                      D2D1::ColorF(249.0f / 255.0f, 213.0f / 255.0f, 152.0f / 255.0f, 0.70f));

    // 编辑态左对齐文本以便精确计算光标/选区位置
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
    const float layoutH = std::max(16.0f, tr.bottom - tr.top);

    IDWriteTextLayout* layout = nullptr;
    if (ctx.theme->DWriteFactory()) {
        ctx.theme->DWriteFactory()->CreateTextLayout(
            wAll.c_str(), static_cast<UINT32>(wAll.size()), editFmt, layoutW, layoutH, &layout);
    }

    // 1. 选区高亮（Shift+方向键 / Ctrl+A）
    if (layout && selAnchor != caretByte && wComp.empty() && ctx.theme->EditSelection()) {
        const std::size_t s0Byte = std::min(selAnchor, caretByte);
        const std::size_t s1Byte = std::max(selAnchor, caretByte);
        const auto u0 = static_cast<UINT32>(Utf8ToWide(ctx.model->editingBuffer.substr(0, s0Byte)).size());
        const auto u1 = static_cast<UINT32>(Utf8ToWide(ctx.model->editingBuffer.substr(0, s1Byte)).size());
        UINT32 hitCount = 0;
        layout->HitTestTextRange(u0, u1 - u0, tr.left, tr.top, nullptr, 0, &hitCount);
        if (hitCount > 0) {
            std::vector<DWRITE_HIT_TEST_METRICS> hits(hitCount);
            if (SUCCEEDED(layout->HitTestTextRange(u0, u1 - u0, tr.left, tr.top, hits.data(), hitCount, &hitCount))) {
                for (UINT32 k = 0; k < hitCount; ++k) {
                    const auto& h = hits[k];
                    ctx.dc->FillRectangle(D2D1::RectF(h.left, h.top, h.left + h.width, h.top + h.height),
                                          ctx.theme->EditSelection());
                }
            }
        }
    }

    // 2. 绘制文本正文（带游戏 2px 阴影）
    if (layout && ctx.theme->White()) {
        if (ctx.theme->Shadow()) {
            ctx.dc->DrawTextLayout(D2D1::Point2F(tr.left + 2.0f, tr.top + 2.0f), layout, ctx.theme->Shadow());
        }
        ctx.dc->DrawTextLayout(D2D1::Point2F(tr.left, tr.top), layout, ctx.theme->PureWhite() ? ctx.theme->PureWhite() : ctx.theme->White());
    } else {
        ctx.theme->DrawTextShadowed(ctx.dc, wAll, editFmt, tr, ctx.theme->White());
    }

    // 3. IME 组合串下划线与精确光标位置计算
    float caretX = tr.left;
    float caretTop = tr.top + (multiline ? 2.0f : 10.0f);
    float caretH = multiline ? 18.0f : 22.0f;

    if (layout) {
        const auto compStartU = static_cast<UINT32>(wBefore.size());
        const auto compLenU = static_cast<UINT32>(wComp.size());
        if (ctx.model->imeActive && compLenU > 0 && ctx.theme->Gold()) {
            UINT32 hitCount = 0;
            layout->HitTestTextRange(compStartU, compLenU, tr.left, tr.top, nullptr, 0, &hitCount);
            if (hitCount > 0) {
                std::vector<DWRITE_HIT_TEST_METRICS> hits(hitCount);
                if (SUCCEEDED(layout->HitTestTextRange(compStartU, compLenU, tr.left, tr.top, hits.data(), hitCount, &hitCount))) {
                    for (UINT32 k = 0; k < hitCount; ++k) {
                        const auto& h = hits[k];
                        const float uy = std::floor(h.top + h.height) - 0.5f;
                        ctx.dc->DrawLine(D2D1::Point2F(h.left, uy), D2D1::Point2F(h.left + h.width, uy), ctx.theme->Gold(), 1.0f);
                    }
                }
            }
        }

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
        layout->Release();
    }

    // 4. 通知窗口线程更新系统 IME 候选窗到当前光标正下方
    OverlayInput::Instance().SetImeCaretClientPos(
        ctx.viewport.VirtualToClientX(caretX),
        ctx.viewport.VirtualToClientY(caretTop),
        static_cast<int>(std::lround(caretH * ctx.viewport.scale)));

    // 5. 闪烁光标（对齐 cdcommon.css .builtin_text_caret: #f19408）
    if ((GetTickCount64() / 450) % 2 == 0) {
        ID2D1Brush* caretBrush = ctx.theme->Orange() ? static_cast<ID2D1Brush*>(ctx.theme->Orange())
                                                     : static_cast<ID2D1Brush*>(ctx.theme->White());
        if (caretBrush) {
            const float cx = std::floor(std::clamp(caretX, tr.left, tr.right - 2.0f)) + 0.5f;
            ctx.dc->DrawLine(D2D1::Point2F(cx, caretTop), D2D1::Point2F(cx, caretTop + caretH), caretBrush, 1.5f);
        }
    }

    ctx.dc->PopAxisAlignedClip();
}

void RenderSettingRow(const RenderContext& ctx, std::size_t index, const DisplayRow& row) {
    auto& assets = OverlayAssets::Instance();

    // 分组标题行（同下方设置项字号 19px、白色 #f6f0f0，无左上角 |- 装饰线）
    if (row.kind == RowKind::Section) {
        const std::wstring title = Utf8ToWide(row.title_utf8);
        const D2D1_RECT_F tr = D2D1::RectF(row.bounds.left + 25.0f, row.bounds.top, row.bounds.right - 20.0f, row.bounds.bottom);
        ctx.theme->DrawTextShadowed(ctx.dc, title, ctx.theme->FormatItem(), tr, ctx.theme->White());
        return;
    }

    // 只读长文本说明块
    if (row.kind == RowKind::LongText) {
        assets.DrawSprite(ctx.dc, SpriteId::InkRow_Sheet, row.bounds, 1.0f);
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

    const bool focused = (index == ctx.model->selectedRowIndex);
    const bool hovered = PointInRect(ctx.mouseX, ctx.mouseY, row.bounds);
    RenderRowBackground(ctx, row, focused, hovered);

    if (row.is_modified && ctx.theme->Gold()) {
        const float cy = (row.bounds.top + row.bounds.bottom) * 0.5f;
        ctx.dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(row.bounds.left + 12.0f, cy), 3.0f, 3.0f), ctx.theme->Gold());
    }

    // 左侧标题（.setting-*-item-name）
    const std::wstring title = Utf8ToWide(row.title_utf8);
    const float titleRight = (row.kind == RowKind::EnumButton)
                                 ? (row.inlineBtnBounds.left - 12.0f)
                                 : (row.controlBounds.left - 16.0f);
    const D2D1_RECT_F titleRect = D2D1::RectF(row.bounds.left + 25.0f, row.bounds.top, titleRight, row.bounds.bottom);
    ID2D1Brush* tfg = row.item.read_only
                          ? static_cast<ID2D1Brush*>(ctx.theme->Disabled())
                          : (focused ? static_cast<ID2D1Brush*>(ctx.theme->Gold()) : static_cast<ID2D1Brush*>(ctx.theme->White()));
    ctx.theme->DrawTextShadowed(ctx.dc, title, ctx.theme->FormatItem(), titleRect, tfg);

    // 右侧控件区（width: 400px）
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
            ctx.theme->DrawTextShadowed(ctx.dc, val, ctx.theme->FormatValue(), vr,
                                        row.item.read_only ? ctx.theme->Disabled() : (focused ? ctx.theme->Gold() : ctx.theme->White()));
            const float cx = (row.leftArrowBounds.right + row.rightArrowBounds.left) * 0.5f;
            DrawPaginationDots(ctx, cx, cy + 15.0f, 2u, row.item.current_value.bool_val ? 1 : 0);
            break;
        }

        case RowKind::Number:
        case RowKind::Date:
        case RowKind::Time: {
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
            const float boxLeft = std::floor(row.leftArrowBounds.right + 8.0f);
            const float boxRight = std::floor(row.rightArrowBounds.left - 8.0f);
            const D2D1_RECT_F eb = D2D1::RectF(boxLeft, row.bounds.top, boxRight, row.bounds.bottom);
            const std::wstring val = Utf8ToWide(FormatItemValueText(row.item));
            ctx.theme->DrawTextShadowed(ctx.dc, val, ctx.theme->FormatValue(), eb,
                                        row.item.read_only ? ctx.theme->Disabled() : (focused ? ctx.theme->Gold() : ctx.theme->White()));
            if ((row.kind == RowKind::Date || row.kind == RowKind::Time) && focused && !row.item.read_only && ctx.theme->Gold()) {
                // 标示当前步进分段（年/月/日 或 时/分/秒）
                const float segW = (eb.right - eb.left) / 3.0f;
                const float sx = eb.left + static_cast<float>(ctx.model->activeSegment % 3u) * segW + 14.0f;
                const float uy = std::floor(row.bounds.bottom - 12.0f);
                ctx.dc->FillRectangle(D2D1::RectF(sx, uy, sx + segW - 28.0f, uy + 1.5f), ctx.theme->Gold());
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
            const float trackTop = std::floor(row.bounds.top + (row.row_height - Layout::kGaugeHeight) * 0.5f);
            const D2D1_RECT_F track = D2D1::RectF(row.sliderTrackBounds.left, trackTop,
                                                  row.sliderTrackBounds.right, trackTop + Layout::kGaugeHeight);
            assets.DrawGauge(ctx.dc, track, progress, ctx.theme->GaugeFill(), ctx.theme->GaugeBorder(), ctx.theme->GaugeBack());

            const D2D1_RECT_F vr = D2D1::RectF(row.sliderTrackBounds.right + 10.0f, row.bounds.top,
                                               row.rightArrowBounds.left - 6.0f, row.bounds.bottom);
            ctx.theme->DrawTextShadowed(ctx.dc, valStr, ctx.theme->FormatValueLeft(), vr,
                                        row.item.read_only ? ctx.theme->Disabled() : ctx.theme->White());
            break;
        }

        case RowKind::Dropdown:
        case RowKind::EnumButton: {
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
            ctx.theme->DrawTextShadowed(ctx.dc, opt, ctx.theme->FormatValue(), vr,
                                        row.item.read_only ? ctx.theme->Disabled() : (focused ? ctx.theme->Gold() : ctx.theme->White()));
            if (showDots) {
                const float cx = (row.leftArrowBounds.right + row.rightArrowBounds.left) * 0.5f;
                DrawPaginationDots(ctx, cx, cy + 15.0f, row.item.options.size(), row.item.current_value.int_val);
            }
            if (row.kind == RowKind::EnumButton) {
                const bool btnHov = PointInRect(ctx.mouseX, ctx.mouseY, row.inlineBtnBounds);
                const D2D1_RECT_F br = D2D1::RectF(std::floor(row.inlineBtnBounds.left), std::floor(row.inlineBtnBounds.top),
                                                    std::floor(row.inlineBtnBounds.right), std::floor(row.inlineBtnBounds.bottom));
                assets.DrawSprite(ctx.dc, SpriteId::InkRow_Sheet, br, btnHov ? 1.0f : 0.85f);
                assets.DrawTiled(ctx.dc, SpriteId::Pattern_Diagonal01Alpha, br, btnHov ? 0.14f : 0.06f);
                ID2D1Brush* bb = btnHov ? static_cast<ID2D1Brush*>(ctx.theme->Gold()) : static_cast<ID2D1Brush*>(ctx.theme->GaugeBorder());
                if (bb) {
                    ctx.dc->DrawRectangle(D2D1::RectF(br.left + 0.5f, br.top + 0.5f, br.right - 0.5f, br.bottom - 0.5f), bb, 1.0f);
                }
                const std::wstring bl = Utf8ToWide(row.item.button_text.empty() ? I18nManager::Instance().GetText("cmm_btn_trigger", "Run") : row.item.button_text);
                ctx.theme->DrawTextShadowed(ctx.dc, bl, ctx.theme->FormatValue(), br,
                                            btnHov ? ctx.theme->Gold() : ctx.theme->White());
            }
            break;
        }

        case RowKind::Button: {
            const std::wstring bl = Utf8ToWide(FormatItemValueText(row.item));
            const D2D1_RECT_F tr = D2D1::RectF(row.controlBounds.left + 30.0f, row.bounds.top,
                                               row.controlBounds.right - 56.0f, row.bounds.bottom);
            ctx.theme->DrawTextShadowed(ctx.dc, bl, ctx.theme->FormatValue(), tr,
                                        row.item.read_only ? ctx.theme->Disabled() : (focused ? ctx.theme->Gold() : ctx.theme->White()));
            if (focused && !row.item.read_only) {
                // 对齐游戏 SettingViewUiCommonX2：键盘 F / 手柄 X
                const bool pad = (ctx.device == InputDevice::Gamepad);
                const KeyIconRect kr = pad ? PadIconRectForBit(14) : KeyIconRectForVK('F');
                if (kr.valid) {
                    const float cy = (row.bounds.top + row.bounds.bottom) * 0.5f;
                    DrawKeyIconFitted(ctx.dc, pad ? AtlasId::Keyguide00 : AtlasId::Keyguide01,
                                      D2D1::RectF(kr.x, kr.y, kr.x + kr.w, kr.y + kr.h),
                                      row.controlBounds.right - 52.0f, cy, 28.0f, 0.95f, nullptr);
                }
            }
            break;
        }

        case RowKind::Keybind: {
            const bool capturing = (ctx.model->capturingRowIndex == index);
            DrawKeybindIcons(ctx, capturing ? std::string() : row.item.current_value.str_val, row.controlBounds, capturing);
            break;
        }

        case RowKind::ColorHeader: {
            const auto& c = row.item.current_value.color_val;
            const D2D1_RECT_F sw = D2D1::RectF(std::floor(row.controlBounds.left + 64.0f), std::floor(row.bounds.top + 13.0f),
                                               std::floor(row.controlBounds.left + 112.0f), std::floor(row.bounds.bottom - 13.0f));
            if (ctx.theme->Swatch()) {
                ctx.theme->Swatch()->SetColor(D2D1::ColorF(c.r / 255.0f, c.g / 255.0f, c.b / 255.0f, std::max(0.15f, c.a / 255.0f)));
                ctx.dc->FillRectangle(sw, ctx.theme->Swatch());
            }
            if (ctx.theme->GoldDim()) {
                ctx.dc->DrawRectangle(D2D1::RectF(sw.left + 0.5f, sw.top + 0.5f, sw.right - 0.5f, sw.bottom - 0.5f),
                                      ctx.theme->GoldDim(), 1.0f);
            }
            const std::wstring hex = Utf8ToWide(std::string(row.expanded ? "▾ " : "▸ ") + FormatItemValueText(row.item));
            const D2D1_RECT_F vr = D2D1::RectF(sw.right + 14.0f, row.bounds.top, row.controlBounds.right - 24.0f, row.bounds.bottom);
            ctx.theme->DrawTextShadowed(ctx.dc, hex, ctx.theme->FormatValueLeft(), vr, focused ? ctx.theme->Gold() : ctx.theme->White());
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

} // namespace

namespace Widgets {

void RenderBackdrop(const RenderContext& ctx, float screenW, float screenH) {
    const D2D1_RECT_F full = D2D1::RectF(0.0f, 0.0f, screenW, screenH);
    if (ctx.theme->Backdrop()) {
        const float old = ctx.theme->Backdrop()->GetOpacity();
        ctx.theme->Backdrop()->SetOpacity(old * ctx.openAlpha);
        ctx.dc->FillRectangle(full, ctx.theme->Backdrop());
        ctx.theme->Backdrop()->SetOpacity(old);
    }
    auto& assets = OverlayAssets::Instance();
    // 严格对齐 cdcommon.css:9 与 settingsview.css:57：
    // #171717 底色正片叠底 cd_common_pattern_noise_01（Tile_Noise_Dark @ 0.80），并叠加大暗角 cd_commonimage_mainmenu_dimmed
    assets.DrawTiled(ctx.dc, SpriteId::Tile_Noise_Dark, full, 0.80f * ctx.openAlpha);
    assets.DrawSprite(ctx.dc, SpriteId::Dimmed_MainMenu, full, 0.78f * ctx.openAlpha);
}

void RenderChromeAndTabbar(const RenderContext& ctx) {
    auto& assets = OverlayAssets::Instance();
    const auto& vp = ctx.viewport;

    // 右上角版本号（#VersionWrap: top:50px, right:100px, #acacac, 15px）
    const std::wstring ver = L"Crimson Mod Menu v" + Utf8ToWide(CRIMSON_MOD_MENU_VERSION_STRING);
    ctx.theme->DrawTextShadowed(ctx.dc, ver, ctx.theme->FormatVersion(),
                                D2D1::RectF(vp.viewW - 560.0f, 44.0f, vp.viewW - 100.0f, 68.0f),
                                ctx.theme->TextDim());

    // 1px 竖向与横向装饰渐隐线（随 viewW / viewH 顶底锚定；Tabbar 无全宽白线 bottom bar）
    ctx.theme->DrawVerticalFadeLine(ctx.dc, vp.DecoVerX(), Layout::kDecoVerTop, 1.0f,
                                    vp.DecoVerH(), D2D1::ColorF(246.0f / 255.0f, 240.0f / 255.0f, 240.0f / 255.0f, 0.22f));
    ctx.theme->DrawHorizontalFadeLine(ctx.dc, vp.DecoHorRight() - Layout::kDecoHorWidth, vp.DecoHorY(),
                                      Layout::kDecoHorWidth, 1.0f, D2D1::ColorF(246.0f / 255.0f, 240.0f / 255.0f, 240.0f / 255.0f, 0.20f));

    if (ctx.model->inDetail && ctx.model->tabs.size() > 1u) {
        // 对齐游戏 SubMenuMoveLeft2 / Right2：手柄 LT/RT（bit 16/17），键鼠 Q/E
        const bool pad = (ctx.device == InputDevice::Gamepad);
        const KeyIconRect lbRect = pad ? PadIconRectForBit(16) : KeyIconRectForVK('Q');
        const KeyIconRect rbRect = pad ? PadIconRectForBit(17) : KeyIconRectForVK('E');
        const AtlasId atlas = pad ? AtlasId::Keyguide00 : AtlasId::Keyguide01;
        if (lbRect.valid) {
            const bool hov = PointInRect(ctx.mouseX, ctx.mouseY, ctx.model->prevTabGuideBounds);
            assets.DrawAtlasRegion(ctx.dc, atlas, D2D1::RectF(lbRect.x, lbRect.y, lbRect.x + lbRect.w, lbRect.y + lbRect.h),
                                   ctx.model->prevTabGuideBounds, hov ? 1.0f : 0.85f);
        }
        if (rbRect.valid) {
            const bool hov = PointInRect(ctx.mouseX, ctx.mouseY, ctx.model->nextTabGuideBounds);
            assets.DrawAtlasRegion(ctx.dc, atlas, D2D1::RectF(rbRect.x, rbRect.y, rbRect.x + rbRect.w, rbRect.y + rbRect.h),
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

        if (active) {
            // 1:1 复刻 tabbar.css .sub-tabbar-header-focus-bg：cd_common_bg_circle_half_01 遮罩内的 35px 斜纹暖金光晕（无顶部硬边）
            const float glowW = std::max(180.0f, tabW + 44.0f);
            const D2D1_RECT_F glowRect = D2D1::RectF(cx - glowW * 0.5f, Layout::kTabbarTop - 4.0f,
                                                     cx + glowW * 0.5f, Layout::kTabLineY);
            const SpriteInfo halfCircle = GetSpriteInfo(SpriteId::CommonBg_CircleHalf01);
            ID2D1Bitmap* commonBgAtlas = assets.GetAtlas(halfCircle.atlas);
            ID2D1BitmapBrush* tabGlow = assets.GetTabGlowBrush();
            if (commonBgAtlas && tabGlow) {
                const float prevOp = tabGlow->GetOpacity();
                tabGlow->SetOpacity(0.55f + 0.15f * ctx.focusPulse);
                const D2D1_ANTIALIAS_MODE prevAA = ctx.dc->GetAntialiasMode();
                ctx.dc->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);
                ctx.dc->FillOpacityMask(commonBgAtlas, tabGlow, D2D1_OPACITY_MASK_CONTENT_GRAPHICS,
                                        &glowRect, &halfCircle.rect);
                ctx.dc->SetAntialiasMode(prevAA);
                tabGlow->SetOpacity(prevOp);
            }
            // 选中页签文字背后的柔和暖金高光（tabbar.css .sub-tabbar-header-focus-light 柔光效果）
            if (ctx.theme->Beige()) {
                const float prevOp = ctx.theme->Beige()->GetOpacity();
                ctx.theme->Beige()->SetOpacity(0.18f + 0.08f * ctx.focusPulse);
                const D2D1_RECT_F textGlow = D2D1::RectF(cx - tabW * 0.55f, Layout::kTabbarTop - 6.0f,
                                                         cx + tabW * 0.55f, Layout::kTabLineY);
                assets.DrawSpriteTinted(ctx.dc, SpriteId::CommonBg_CircleHalf01, textGlow, ctx.theme->Beige());
                ctx.theme->Beige()->SetOpacity(prevOp);
            }
            ctx.theme->DrawHorizontalFadeLine(ctx.dc, tab.bounds.left - 8.0f, Layout::kTabLineY - 1.0f,
                                              tabW + 16.0f, 2.0f, D2D1::ColorF(1.0f, 216.0f / 255.0f, 113.0f / 255.0f, 0.95f));
            const float hlW = std::min(80.0f, tabW * 0.55f);
            ctx.theme->DrawHorizontalFadeLine(ctx.dc, cx - hlW * 0.5f, Layout::kTabLineY - 2.0f,
                                              hlW, 1.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.90f));
        } else if (hover) {
            const D2D1_RECT_F hglowRect = D2D1::RectF(tab.bounds.left - 8.0f, Layout::kTabbarTop + 4.0f,
                                                      tab.bounds.right + 8.0f, Layout::kTabLineY);
            if (ctx.theme->DecoLine()) {
                assets.DrawSpriteTinted(ctx.dc, SpriteId::CommonBg_CircleHalf01, hglowRect, ctx.theme->DecoLine());
            }
            ctx.theme->DrawHorizontalFadeLine(ctx.dc, tab.bounds.left, Layout::kTabLineY - 1.0f,
                                              tabW, 1.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.55f));
        }

        const std::wstring wt = Utf8ToWide(tab.display_title);
        ID2D1Brush* fg = active ? static_cast<ID2D1Brush*>(ctx.theme->Yellow())
                                : (hover ? static_cast<ID2D1Brush*>(ctx.theme->White())
                                         : static_cast<ID2D1Brush*>(ctx.theme->WhiteSoft()));
        ctx.theme->DrawTextShadowed(ctx.dc, wt, ctx.theme->FormatTab(), tab.bounds, fg);
    }
}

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

void RenderDetailsPanel(const RenderContext& ctx) {
    if (ctx.model->selectedRowIndex >= ctx.model->rows.size()) return;
    const auto& row = ctx.model->rows[ctx.model->selectedRowIndex];
    const float descLeft = ctx.viewport.DescLeft();

    const std::wstring title = Utf8ToWide(row.title_utf8);
    ctx.theme->DrawTextShadowed(ctx.dc, title, ctx.theme->FormatDescTitle(),
                                D2D1::RectF(descLeft, Layout::kDescTop, descLeft + Layout::kDescWidth, Layout::kDescTop + 68.0f),
                                ctx.theme->Gold());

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

    std::string desc = row.desc_utf8;
    if (ctx.model->capturingRowIndex != SIZE_MAX) {
        desc = I18nManager::Instance().GetText("cmm_keybind_hint", "Press a key or gamepad combo to bind. Esc cancels, Delete clears.");
    } else if (ctx.model->isEditingText) {
        desc = ctx.model->editingMultiline
                   ? LocalizedLabel(ctx.langCode, "编辑多行文本：Enter 换行，Ctrl+Enter 或点击外部保存，Esc 取消。",
                                    "編輯多行文字：Enter 換行，Ctrl+Enter 或點擊外部儲存，Esc 取消。",
                                    "Multiline edit: Enter for newline, Ctrl+Enter or click outside to save, Esc to cancel.")
                   : LocalizedLabel(ctx.langCode, "编辑文本：Enter 保存，Shift+Enter 换行，Esc 取消，支持中文输入法与剪贴板。",
                                    "編輯文字：Enter 儲存，Shift+Enter 換行，Esc 取消，支援輸入法與剪貼簿。",
                                    "Edit text: Enter to save, Shift+Enter for newline, Esc to cancel. Supports IME & clipboard.");
    }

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
            const std::wstring defLine = Utf8ToWide(LocalizedLabel(ctx.langCode, "默认值：", "預設值：", "Default: ") + defVal);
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

void RenderKeyguideBar(const RenderContext& ctx) {
    const auto& vp = ctx.viewport;
    if (auto* fade = ctx.theme->BottomFadeBrush(vp.viewH)) {
        // 横向覆盖全屏（考虑 21:9 居中扩展）
        const float fullLeft = -vp.originX / vp.scale;
        const float fullRight = vp.viewW + vp.originX / vp.scale;
        ctx.dc->FillRectangle(D2D1::RectF(fullLeft, vp.BottomFadeTop(), fullRight, vp.viewH), fade);
    }

    for (const auto& kg : ctx.model->keyguides) {
        const bool hover = PointInRect(ctx.mouseX, ctx.mouseY, kg.bounds);
        const float cy = (kg.bounds.top + kg.bounds.bottom) * 0.5f;
        float iconW = 0.0f;
        DrawKeyIconFitted(ctx.dc, kg.iconAtlas, kg.iconSrc, kg.bounds.left + 12.0f, cy,
                          Layout::kKeyguideIconH, hover ? 1.0f : 0.92f, &iconW);
        const D2D1_RECT_F textRect = D2D1::RectF(kg.bounds.left + 12.0f + iconW + 8.0f, kg.bounds.top,
                                                 kg.bounds.right - 12.0f, kg.bounds.bottom);
        ctx.theme->DrawTextStroked(ctx.dc, kg.label, ctx.theme->FormatKeyguide(), textRect,
                                   hover ? ctx.theme->Gold() : ctx.theme->White(), true);
    }
}

void RenderCursor(const RenderContext& ctx) {
    if (ctx.device != InputDevice::KeyboardMouse || !ctx.mouseValid) return;
    const SpriteInfo cur = GetSpriteInfo(SpriteId::Cursor_Default);
    OverlayAssets::Instance().DrawAtlasRegion(
        ctx.dc, cur.atlas, cur.rect,
        D2D1::RectF(std::floor(ctx.mouseX), std::floor(ctx.mouseY),
                    std::floor(ctx.mouseX) + 32.0f, std::floor(ctx.mouseY) + 32.0f),
        1.0f);
}

} // namespace Widgets
} // namespace cmm::ui
