#pragma once

#include <d2d1_1.h>
#include <dwrite.h>
#include <windows.h>

#include <cmath>
#include <list>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>
#include <wrl/client.h>
#include "../cmm_key_icons.h"

// 本文件：UiTheme 主题与 ViewportMetrics 布局度量声明 —— 游戏原生配色画刷、DWrite 文本格式与响应式视口坐标换算
// This file: declares UiTheme (game-native color brushes and DWrite text formats) and ViewportMetrics (responsive viewport coordinate mapping).

namespace cmm::ui {

// 视口响应式缩放度量（基于游戏实际渲染分辨率，顶/底紧贴屏幕边缘，21:9 限宽 2520px 居中）
// Responsive viewport metrics (based on the actual render resolution; top/bottom flush with the screen edges, 21:9 capped at 2520px and centered)
struct ViewportMetrics {
    float screenW = 1920.0f; // 交换链实际渲染宽度
                             // Actual swap-chain render width
    float screenH = 1080.0f; // 交换链实际渲染高度
                             // Actual swap-chain render height
    float clientW = 1920.0f; // 窗口客户区宽度（用于鼠标/IME坐标映射）
                             // Client-area width (used for mouse/IME coordinate mapping)
    float clientH = 1080.0f; // 窗口客户区高度
                             // Client-area height
    // [GameCSS] gamecommon.css:9 .fit-all；用户要求底部键盘占位，缩短可用内容区域。
    // [GameCSS] gamecommon.css:9 .fit-all; the requested bottom keyboard reserves space in the content viewport.
    float keyboardInset = 0.0f;
    float ContentHeight() const noexcept { return viewH - keyboardInset; }
    float scale   = 1.0f;
    float viewW   = 1920.0f; // 逻辑宽度（21:9 上限 2520px）
                             // Logical width (capped at 2520px for 21:9)
    float viewH   = 1080.0f; // 逻辑高度（1080p 参考基准）
                             // Logical height (1080p reference baseline)
    float originX = 0.0f;    // 渲染分辨率水平居中偏移（21:9 / 32:9 超宽屏居中）
                             // Horizontal centering offset (centered for 21:9 / 32:9 ultrawide)
    float originY = 0.0f;    // 渲染分辨率垂直居中偏移（16:10 / 4:3 窄屏上下居中）
                             // Vertical centering offset (centered for 16:10 / 4:3 narrow aspect)

    // [GameCSS] settingsview.css:26,33,35 .setting-option-wrap (top:140px), .setting-container (left:100px, width:1000px, height:800px), .setting-desc-wrap (right:120px, width:455px)
    // [GameCSS] settingsview.css:26,33,35 — .setting-option-wrap top:140px; .setting-container left:100px width:1000px height:800px; .setting-desc-wrap right:120px width:455px
    // [GameHTML] settingsview.html:52-76 ui-scale-left-top (页签栏) / ui-scale-center-mid (设置列表与装饰线) / ui-scale-right-bot (底部按键提示栏)
    // [GameHTML] settingsview.html:52-76 ui-scale-left-top (tabbar) / ui-scale-center-mid (settings list & deco lines) / ui-scale-right-bot (bottom keyguide bar)
    // [GameCSS] settingsview.css:12-13 #SettingDecoLineVer (top:127px, right:100px, height:780px@1080p), #SettingDecoLineHor (top:950px@1080p, right:110px, width:500px)
    // [GameCSS] settingsview.css:12-13 — #SettingDecoLineVer top:127px right:100px height:780px@1080p; #SettingDecoLineHor top:950px@1080p right:110px width:500px
    // [GameCSS] keyguide.css:402,404 .keyguide-horizontal-section.right-sticky (padding-bottom:48px, padding-right:87px)
    // [GameCSS] keyguide.css:402,404 — .keyguide-horizontal-section.right-sticky padding-bottom:48px padding-right:87px
    float ListTop() const noexcept       { return 140.0f; }
    float ListBottom() const noexcept    { return std::floor(ContentHeight() - 140.0f); }
    float ListHeight() const noexcept    { return std::max(0.0f, ListBottom() - ListTop()); }
    float DescLeft() const noexcept      { return std::floor(viewW - 120.0f - 455.0f); }
    float DecoVerX() const noexcept      { return std::floor(viewW - 100.0f); }
    float DecoVerH() const noexcept      { return std::max(200.0f, ListHeight() - 20.0f); }
    float DecoHorY() const noexcept      { return std::floor(ListBottom() + 10.0f); }
    float DecoHorRight() const noexcept  { return std::floor(viewW - 110.0f); }
    // [GameCSS] templatecommon.css:565 的 53px 容器和 48px 底部 padding 由原生 flex 解释；未闭环前保留现有纵向锚点。
    // [GameCSS] templatecommon.css:565 uses a 53px section and 48px bottom padding interpreted by native flex; retain the existing vertical anchor pending verification.
    float KeyguideY() const noexcept     { return std::floor(ContentHeight() - 32.0f - 40.0f); }
    float KeyguideRight() const noexcept { return std::floor(viewW - 87.0f); }
    float BottomFadeTop() const noexcept { return std::floor(ContentHeight() - 260.0f); }

    // 客户区物理像素 <-> 1920x1080 设计逻辑坐标（先映射至游戏渲染分辨率，再变换到逻辑坐标）
    // Client-area physical pixels <-> 1920x1080 design logical coordinates (map to the render resolution first, then to logical coordinates)
    float ScreenToVirtualX(float clientX) const noexcept {
        const float rx = clientX * (screenW / std::max(1.0f, clientW));
        return (rx - originX) / scale;
    }
    float ScreenToVirtualY(float clientY) const noexcept {
        const float ry = clientY * (screenH / std::max(1.0f, clientH));
        return (ry - originY) / scale;
    }
    int VirtualToClientX(float vx) const noexcept {
        const float rx = vx * scale + originX;
        return static_cast<int>(std::lround(rx * (clientW / std::max(1.0f, screenW))));
    }
    int VirtualToClientY(float vy) const noexcept {
        const float ry = vy * scale + originY;
        return static_cast<int>(std::lround(ry * (clientH / std::max(1.0f, screenH))));
    }
};

// [GameCSS] gamecommon.css:74 .ui-view-max-size-21-9（max-width:2520px）与 settingsview.html:52-76 边角锚定容器（ui-scale-left-top / ui-scale-right-bot）
// [GameCSS] gamecommon.css:74 .ui-view-max-size-21-9 (max-width:2520px) and settingsview.html:52-76 corner-anchored layers (ui-scale-left-top / ui-scale-right-bot)
// [GameCSS] gamecommon.css:78 .reference-size（1920px × 1080px 设计基准）
// [GameCSS] gamecommon.css:78 .reference-size (1920px x 1080px design baseline)
// 视口度量计算（实机 1920x1200 / 1920x1080 / 21:9 像素实证）：
// Viewport metrics computation (verified against live 1920x1200 / 1920x1080 / 21:9 captures):
// 1. 常规及宽屏（16:10 如 1920x1200、16:9、21:9、32:9）：统一按 1080p 屏高缩放（scale = screenH / 1080），
//    逻辑高度恒为 1080px，逻辑宽度为 min(screenW / scale, 2520px) 并水平居中（16:10 为 1728x1080，与游戏完全一致）
// 1. Standard & widescreen (16:10 like 1920x1200, 16:9, 21:9, 32:9): always scale by 1080p height (scale = screenH / 1080),
//    logical height is always 1080px, logical width is min(screenW / scale, 2520px) centered horizontally (1728x1080 on 16:10, exact match to game)
// 2. 极窄屏（如 4:3 / 5:4，逻辑宽度小于 1680px 时）：按 1680 设计宽度缩放，防止左右两栏重叠
// 2. Very narrow aspects (e.g. 4:3 / 5:4 where logical width < 1680px): scale by 1680 design width to prevent column overlap
inline ViewportMetrics ComputeViewportMetrics(float renderW, float renderH,
                                              float clientW = 0.0f, float clientH = 0.0f) noexcept {
    ViewportMetrics m{};
    m.screenW = std::max(1.0f, renderW);
    m.screenH = std::max(1.0f, renderH);
    m.clientW = (clientW > 1.0f) ? clientW : m.screenW;
    m.clientH = (clientH > 1.0f) ? clientH : m.screenH;

    // 优先按 1080p 屏高缩放（实测 1920x1200 游戏 scale = 1200/1080 = 1.1111, viewW = 1728, viewH = 1080）
    // Prefer 1080p height scaling (measured on live 1920x1200 game: scale = 1200/1080 = 1.1111, viewW = 1728, viewH = 1080)
    const float heightScale = std::max(0.25f, m.screenH / 1080.0f);
    const float logicalWByH = static_cast<float>(static_cast<double>(m.screenW) * 1080.0 / static_cast<double>(m.screenH));

    if (logicalWByH >= 1680.0f) {
        m.scale = heightScale;
        m.viewW = std::min(logicalWByH, 2520.0f);
        m.viewH = 1080.0f;
        m.originX = (logicalWByH > 2520.0f)
            ? std::max(0.0f, std::floor((m.screenW - m.viewW * m.scale) * 0.5f))
            : 0.0f;
        m.originY = 0.0f;
    } else {
        m.scale = std::max(0.25f, m.screenW / 1680.0f);
        m.viewW = 1680.0f;
        m.viewH = std::max(1080.0f, m.screenH / m.scale);
        m.originX = 0.0f;
        m.originY = 0.0f;
    }
    return m;
}

// 游戏原生 SettingsView / Tabbar / Selection / CdCommon / Gauge 固定尺寸常量
// Fixed layout constants of the game's native SettingsView / Tabbar / Selection / CdCommon / Gauge
namespace Layout {
    // [GameHTML] settingsview.html:35,261 使用 overflow-y:scroll；widgets/builtincontroller.thtml:9-10 将滑块放在自动轨道内。
    // [GameHTML] settingsview.html:35,261 uses overflow-y:scroll; widgets/builtincontroller.thtml:9-10 nests the thumb inside the automatic track.
    // [GameCSS] widgets/builtincontroller.css:6 的轨道 right:0、width:13；cdcommon.css:75 的滑块 right:-2、width:5。
    // [GameCSS] widgets/builtincontroller.css:6 sets track right:0,width:13; cdcommon.css:75 sets thumb right:-2,width:5.
    inline D2D1_RECT_F SettingsScrollTrack(const D2D1_RECT_F& list) noexcept {
        return D2D1::RectF(list.right - 13.0f, list.top, list.right, list.bottom);
    }
    inline D2D1_RECT_F SettingsScrollThumb(const D2D1_RECT_F& track, float top, float height) noexcept {
        return D2D1::RectF(track.right + 2.0f - 5.0f, top, track.right + 2.0f, top + height);
    }
    // 拾取范围包含轨道及伸出父框的滑块，视觉盒与输入共同使用上述原生几何。
    // The hit area includes the track and protruding thumb; rendering and input share the native geometry above.
    inline D2D1_RECT_F SettingsScrollHitBounds(const D2D1_RECT_F& track) noexcept {
        return D2D1::RectF(track.left, track.top, track.right + 2.0f, track.bottom);
    }

    constexpr float kDesignW         = 1920.0f;
    constexpr float kDesignH         = 1080.0f;

    // [GameCSS] tabbar.css:47,50,85：容器 top=78、高 40、底部对齐 21px 行高；按键见 cdcommon.css:149。
    // [GameCSS] tabbar.css:47,50,85: container top=78, height=40, bottom-aligned 21px line height; keys follow cdcommon.css:149.
    constexpr float kTabbarLeft      = 50.0f;
    constexpr float kTabbarTop       = 97.0f;
    constexpr float kTabbarHeight    = 21.0f;
    constexpr float kTabKeyguideSize = 40.0f;
    constexpr float kTabMinWidth     = 160.0f;
    constexpr float kTabMaxWidth     = 220.0f;

    // 左侧设置列表（.setting-container left:100px width:1000px）
    // Left settings list (.setting-container left:100px width:1000px)
    constexpr float kListLeft        = 100.0f;
    constexpr float kListTop         = 140.0f;
    constexpr float kListWidth       = 1000.0f;

    // 设置行尺寸（.setting-*-item-wrap height:53px, margin: 2px 0；CSS 相邻外边距折叠后行距为 2px）
    // Settings row size (.setting-*-item-wrap height:53px, margin: 2px 0; vertical margins collapse to 2px in CSS)
    constexpr float kRowHeight       = 53.0f;
    // [GameCSS] settingsview.css:60,64 .setting-button-item-wrap 与 .setting-button-item-name：表格沿用 53px 行高及单层 25px、15px 文字边距。
    // [GameCSS] settingsview.css:60,64 .setting-button-item-wrap and .setting-button-item-name: tables reuse the 53px row height and a single 25px, 15px pair of text margins.
    constexpr float kTableRowHeight  = kRowHeight;
    constexpr float kTableCellLeft   = 25.0f;
    constexpr float kTableCellRight  = 15.0f;
    constexpr float kMultilineRowH   = 118.0f;
    constexpr float kRowGap          = 4.0f;  // margin-top: 2px + margin-bottom: 2px（实机 1200p 测量行间距 3.8px）
    constexpr float kControlColW     = 400.0f;
    constexpr float kArrowW          = 24.0f;
    constexpr float kArrowH          = 33.0f;
    constexpr float kArrowMargin     = 30.0f;
    constexpr float kGaugeWidth      = 150.0f;
    constexpr float kGaugeHeight     = 5.0f;   // gauge.css: .common-gauge-bar-wrap height: 5px
                                               // gauge bar height 5px (gauge.css .common-gauge-bar-wrap)

    // 右侧说明区（.setting-desc-wrap width:455px；实机首行对齐第一行设置项中部 y~156）
    // Right description panel (.setting-desc-wrap width:455px; live top line sits at y~156 aligned with row 0)
    constexpr float kDescTop         = 156.0f;
    constexpr float kDescWidth       = 455.0f;
    constexpr float kDecoVerTop      = 127.0f;
    constexpr float kDecoHorWidth    = 500.0f;

    // 底部按键提示栏（[GameCSS] keyguide.css:304 & cdcommon.css:303,369,371：方键 40x40，宽键 50x30，栏高 40px）
    // Bottom keyguide bar ([GameCSS] keyguide.css:304 & cdcommon.css:303,369,371: square keys 40x40, wide keys 50x30, bar height 40px)
    constexpr float kKeyguideBarH    = 40.0f;
    constexpr float kKeyguideIconH   = 40.0f;
    constexpr float kKeyguideWideH   = 30.0f;

    // [GameCSS] templatecommon.css:519,556 按键组右外边距 10px，标签左右外边距各 5px。
    // [GameCSS] templatecommon.css:519,556 set a 10px group right margin and 5px margins on both sides of the label.
    constexpr float kKeyguideGroupRightMargin = 10.0f;
    constexpr float kKeyguideLabelMargin = 5.0f;

    // [GameCSS] cdcommon.css:303,329,372 普通键为 40×40；:362-371,385-392 宽键为 50×30，四边 margin 为 2px。
    // [GameCSS] cdcommon.css:303,329,372 use 40x40 regular keys; :362-371,385-392 use 50x30 wide keys with 2px margins on all sides.
    struct BottomKeyguideIconMetrics {
        float width = 40.0f;
        float height = 40.0f;
        float margin = 0.0f;
    };

    // [GameCSS] cdcommon.css:362-371,385-392 按具体键种匹配宽键规则，不能从图集裁剪框比例推导 CSS 尺寸。
    // [GameCSS] cdcommon.css:362-371,385-392 select wide-key rules by key identity, not by the atlas crop aspect ratio.
    inline BottomKeyguideIconMetrics ComputeBottomKeyguideIconMetrics(bool keyboardAtlas, const D2D1_RECT_F& src) noexcept {
        if (keyboardAtlas) {
            constexpr unsigned wideKeys[] = {
                VK_CONTROL, VK_LCONTROL, VK_RCONTROL, VK_MENU, VK_SHIFT, VK_LSHIFT, VK_RSHIFT,
                VK_SPACE, VK_TAB, VK_ESCAPE, VK_CAPITAL, VK_BACK, VK_INSERT, VK_HOME,
                VK_PRIOR, VK_NEXT, VK_DELETE, VK_END
            };
            for (const unsigned vk : wideKeys) {
                const auto key = KeyIconRectForVK(vk);
                if (key.valid && src.left == key.x && src.top == key.y &&
                    src.right == key.x + key.w && src.bottom == key.y + key.h) {
                    return {50.0f, 30.0f, 2.0f};
                }
            }
        }
        return {};
    }

    // 根据图集源尺寸计算底部按键图标的绘制宽高（对齐 cdcommon.css:303/369/371）
    // Compute bottom keyguide icon draw dimensions from atlas source size (aligned with cdcommon.css:303/369/371)
    inline void ComputeKeyguideIconSize(float srcW, float srcH, float& outW, float& outH) noexcept {
        const float safeW = (srcW > 1.0f) ? srcW : 1.0f;
        const float safeH = (srcH > 1.0f) ? srcH : 1.0f;
        const bool isWide = (safeW > safeH * 1.15f);
        outH = isWide ? kKeyguideWideH : kKeyguideIconH;
        outW = outH * (safeW / safeH);
    }
} // namespace Layout

// 游戏原生配色与预创建 D2D/DWrite 主题资源（零逐帧分配）
// Game-native palette and pre-created D2D/DWrite theme resources (zero per-frame allocation)
class UiTheme {

public:
    UiTheme() = default;
    ~UiTheme() { Release(); }

    UiTheme(const UiTheme&) = delete;
    UiTheme& operator=(const UiTheme&) = delete;

    // 确保画刷与文本格式就绪（语言切换时重建文本格式）
    // Ensure brushes and text formats are ready (text formats rebuilt on language change)
    void EnsureResources(ID2D1RenderTarget* dc, IDWriteFactory* dwriteFactory,
                         HMODULE selfModule, const std::string& langCode);
    // 释放全部画刷与文本格式
    // Release all brushes and text formats
    void Release();

    // [GameCSS] cdcommon_font.css:10 .font-text-main：后台预览复用原有白色正文与阴影核，使用独立绘图资源。
    // [GameCSS] cdcommon_font.css:10 .font-text-main: background previews reuse the existing white text and shadow kernel with independent drawing resources.
    static bool DrawIsolatedPreviewText(ID2D1RenderTarget* dc, IDWriteFactory* factory,
                                       IDWriteTextFormat* format, const std::wstring& text, const D2D1_RECT_F& bounds);

    // 绘制带阴影的文本
    // Draw text with a drop shadow
    void DrawTextShadowed(ID2D1RenderTarget* dc, const std::wstring& text,
                          IDWriteTextFormat* fmt, const D2D1_RECT_F& rect, ID2D1Brush* fg) const;

    // [GameHTML] modalmessage.thtml:1745 输入框引用 font-text-minor-white；只绘制阴影，可复用已有编辑布局。
    // [GameHTML] modalmessage.thtml:1745 inputs use font-text-minor-white; draw only the shadow and optionally reuse an existing edit layout.
    void DrawTextShadowOnly(ID2D1RenderTarget* dc, const std::wstring& text,
                            IDWriteTextFormat* fmt, const D2D1_RECT_F& rect,
                            IDWriteTextLayout* layout = nullptr) const;

    // [GameHTML] keyguide.thtml:63 继承 font-text-sub-white 的 2px 阴影；shadow3 仅保留旧调用接口兼容性。
    // [GameHTML] keyguide.thtml:63 inherits the 2px shadow from font-text-sub-white; shadow3 only preserves compatibility with existing callers.
    void DrawTextStroked(ID2D1RenderTarget* dc, const std::wstring& text,
                         IDWriteTextFormat* fmt, const D2D1_RECT_F& rect,
                         ID2D1Brush* fg, bool shadow3) const;

    // 测量文本宽度（受 maxWidth 限制）
    // Measure text width (clamped by maxWidth)
    // 缓存排版供绘制、度量和命中共用；返回的引用由调用方 Release。
    // Share cached layouts across drawing, measurement and hit testing; callers Release the returned reference.
    IDWriteTextLayout* AcquireTextLayout(const std::wstring& text, IDWriteTextFormat* format, float width, float height) const;
#ifdef CMM_UNIT_TESTS
    struct CacheCounters { uint64_t maskHits=0, maskMisses=0, layoutHits=0, layoutMisses=0, scratchPixels=0, glyphPixels=0; double rasterMs=0, filterMs=0, uploadMs=0; };
    mutable CacheCounters cacheCounters;
#endif
    float MeasureTextWidth(const std::wstring& text, IDWriteTextFormat* fmt, float maxWidth = 1000.0f) const;

    // 绘制水平渐隐线（中心色向两端透明）
    // Draw a horizontal fade line (center color fading to transparent at both ends)
    void DrawHorizontalFadeLine(ID2D1RenderTarget* dc, float x, float y, float width,
                                float height, const D2D1_COLOR_F& centerColor) const;
    // 绘制垂直渐隐线（顶色向下透明）
    // Draw a vertical fade line (top color fading downward to transparent)
    void DrawVerticalFadeLine(ID2D1RenderTarget* dc, float x, float y, float width,
                              float height, const D2D1_COLOR_F& topColor) const;


    // 画刷访问器
    // Brush accessors
    // 金色主色画刷（#f9d598）
    // Primary gold brush (#f9d598)
    ID2D1SolidColorBrush* Gold() const noexcept          { return m_goldBrush; }
    // 黄色强调画刷（#ffd292）
    // Yellow accent brush (#ffd292)
    ID2D1SolidColorBrush* Yellow() const noexcept        { return m_yellowBrush; }
    // 页签下划线画刷（#ffd871）
    // Tab underline brush (#ffd871)
    ID2D1SolidColorBrush* TabUnderline() const noexcept  { return m_tabUnderlineBrush; }
    // 米色画刷（#ffe7c2）
    // Beige brush (#ffe7c2)
    ID2D1SolidColorBrush* Beige() const noexcept         { return m_beigeBrush; }
    // 暗金色画刷（#f9d598 45%）
    // Dim gold brush (#f9d598 @ 45%)
    ID2D1SolidColorBrush* GoldDim() const noexcept       { return m_goldDimBrush; }
    // 聚焦微光底刷（#f9d598 8%）
    // Focus wash brush (#f9d598 @ 8%)
    ID2D1SolidColorBrush* FocusWash() const noexcept     { return m_focusWashBrush; }
    // 主白色画刷（#f6f0f0）
    // Main white brush (#f6f0f0)
    ID2D1SolidColorBrush* White() const noexcept         { return m_whiteBrush; }
    // 柔白画刷（#f6f0f0 70%）
    // Soft white brush (#f6f0f0 @ 70%)
    ID2D1SolidColorBrush* WhiteSoft() const noexcept     { return m_whiteSoftBrush; }
    // 柔白画刷别名
    // Soft white brush alias
    ID2D1SolidColorBrush* WhiteDim() const noexcept      { return m_whiteSoftBrush; }
    // 纯白色画刷（#ffffff）
    // Pure white brush (#ffffff)
    ID2D1SolidColorBrush* PureWhite() const noexcept     { return m_pureWhiteBrush; }
    // 核心阴影画刷（#181818）
    // Core shadow brush (#181818)
    ID2D1SolidColorBrush* Shadow() const noexcept        { return m_shadowBrush; }
    // 柔边光晕画刷（#181818）
    // Soft edge halo brush (#181818)
    ID2D1SolidColorBrush* ShadowSoft() const noexcept    { return m_shadowSoftBrush; }
    // 描边黑画刷（#000000 45%）
    // Stroke black brush (#000000 @ 45%)
    ID2D1SolidColorBrush* Stroke() const noexcept        { return m_strokeBrush; }
    // 次级文本灰画刷（#acacac）
    // Secondary text gray brush (#acacac)
    ID2D1SolidColorBrush* TextDim() const noexcept       { return m_textDimBrush; }
    // 圆点灰画刷（#9e9e9e）
    // Dot gray brush (#9e9e9e)
    ID2D1SolidColorBrush* DotGray() const noexcept       { return m_dotGrayBrush; }
    // 禁用灰画刷（#515151）
    // Disabled gray brush (#515151)
    ID2D1SolidColorBrush* Disabled() const noexcept      { return m_disabledBrush; }
    // 全屏暗色背景遮罩画刷（#171717 96%）
    // Full-screen dark backdrop overlay brush (#171717 @ 96%)
    ID2D1SolidColorBrush* Backdrop() const noexcept      { return m_backdropBrush; }
    // 插槽背景画刷（#252423 65%）
    // Slot background brush (#252423 @ 65%)
    ID2D1SolidColorBrush* SlotBg() const noexcept        { return m_slotBgBrush; }
    // 轨道背景画刷（#1c1b1a 88%）
    // Track background brush (#1c1b1a @ 88%)
    ID2D1SolidColorBrush* TrackBg() const noexcept       { return m_trackBgBrush; }
    // 装饰线画刷（#f6f0f0 24%）
    // Deco line brush (#f6f0f0 @ 24%)
    ID2D1SolidColorBrush* DecoLine() const noexcept      { return m_decoLineBrush; }
    // 滚动条轨道画刷
    // Scrollbar track brush
    ID2D1SolidColorBrush* ScrollTrack() const noexcept   { return m_scrollTrackBrush; }
    // 量规边框画刷（#6c6c6c）
    // Gauge border brush (#6c6c6c)
    ID2D1SolidColorBrush* GaugeBorder() const noexcept   { return m_gaugeBorderBrush; }
    // 量规填充画刷（#f3f0e1）
    // Gauge fill brush (#f3f0e1)
    ID2D1SolidColorBrush* GaugeFill() const noexcept     { return m_gaugeFillBrush; }
    // 量规槽底画刷（#101010）
    // Gauge trough background brush (#101010)
    ID2D1SolidColorBrush* GaugeBack() const noexcept     { return m_gaugeBackBrush; }
    // 编辑框背景画刷（#353535）
    // Edit box background brush (#353535)
    ID2D1SolidColorBrush* EditBg() const noexcept        { return m_editBgBrush; }
    // 编辑框边框画刷（#535353）
    // Edit box border brush (#535353)
    ID2D1SolidColorBrush* EditBorder() const noexcept    { return m_editBorderBrush; }
    // 编辑框文字画刷（#c8c8c8）
    // Edit box text brush (#c8c8c8)
    ID2D1SolidColorBrush* EditText() const noexcept      { return m_editTextBrush; }
    // 编辑选区高亮画刷（#f19408 35%）
    // Edit selection highlight brush (#f19408 @ 35%)
    ID2D1SolidColorBrush* EditSelection() const noexcept { return m_editSelBrush; }
    // 橙色强调画刷（#f19408）
    // Orange accent brush (#f19408)
    ID2D1SolidColorBrush* Orange() const noexcept        { return m_orangeBrush; }
    // 只读遮罩画刷（#171717 65%）
    // Read-only dim overlay brush (#171717 @ 65%)
    ID2D1SolidColorBrush* DimOverlay() const noexcept    { return m_dimOverlayBrush; }
    // 调色板画刷
    // Color swatch brush
    ID2D1SolidColorBrush* Swatch() const noexcept        { return m_swatchBrush; }
    ID2D1SolidColorBrush* BorderDark() const noexcept    { return m_borderDarkBrush; }   // 聚焦边框暗金颗粒
                                                                                // Dark-gold grain of the focused border
    ID2D1SolidColorBrush* BorderBright() const noexcept  { return m_borderBrightBrush; } // 聚焦边框亮金高光颗粒
                                                                                // Bright-gold highlight grain of the focused border
    ID2D1SolidColorBrush* FocusInk() const noexcept      { return m_focusInkBrush; }     // #eed6a6 聚焦水墨光晕
                                                                                // #eed6a6 focused ink glow
    ID2D1SolidColorBrush* HoverDiagTint() const noexcept { return m_hoverDiagTintBrush; }// #f1e9da 悬停斜纹着色
                                                                                // #f1e9da hover diagonal tint
    ID2D1SolidColorBrush* PureBlack() const noexcept     { return m_pureBlackBrush; }    // #000000 分页点外框
                                                                                // #000000 outline of the page dot
    // 复用 swatch 调色画刷设置指定颜色（避免逐帧临时分配画刷）
    // Reuse the swatch brush with the given color (avoids per-frame temporary allocations)
    ID2D1SolidColorBrush* BrushByColor(const D2D1_COLOR_F& color) const noexcept {
        if (m_swatchBrush) {
            m_swatchBrush->SetColor(color);
            return m_swatchBrush;
        }
        return m_backdropBrush;
    }

    // 底部渐隐渐变画刷（按指定起止 Y 生成）
    // Bottom-fade gradient brush (generated for the given start and end Y)
    ID2D1LinearGradientBrush* BottomFadeBrush(float startY, float bottomY) const noexcept;
    // 底部渐隐渐变画刷兼容重载（默认 145px 高渐变带）
    // Bottom-fade gradient brush compatibility overload (defaults to 145px height band)
    ID2D1LinearGradientBrush* BottomFadeBrush(float bottomY) const noexcept;

    // 文本格式访问器
    // Text-format accessors
    IDWriteFactory*    DWriteFactory() const noexcept      { return m_dwriteFactory; }
    // 获取 DWrite 工厂别名（兼容性访问）
    // Get DWrite factory alias (compatibility accessor)
    IDWriteFactory*    GetDWriteFactory() const noexcept   { return m_dwriteFactory; }
    IDWriteTextFormat* FormatTab() const noexcept          { return m_formatTab; }
    IDWriteTextFormat* FormatSection() const noexcept      { return m_formatSection; }
    IDWriteTextFormat* FormatItem() const noexcept         { return m_formatItem; }
    IDWriteTextFormat* FormatValue() const noexcept        { return m_formatValue; }
    IDWriteTextFormat* FormatValueLeft() const noexcept    { return m_formatValueLeft; }
    IDWriteTextFormat* FormatTable() const noexcept        { return m_formatTable; }
    std::uint64_t TextFormatRevision() const noexcept      { return m_textFormatRevision; }
    IDWriteTextFormat* FormatDescTitle() const noexcept    { return m_formatDescTitle; }
    IDWriteTextFormat* FormatDescBody() const noexcept     { return m_formatDescBody; }
    IDWriteTextFormat* FormatSmall() const noexcept        { return m_formatSmall; }
    IDWriteTextFormat* FormatVersion() const noexcept      { return m_formatVersion; }
    IDWriteTextFormat* FormatKeyguide() const noexcept     { return m_formatKeyguide; }
    IDWriteTextFormat* FormatModalTitle() const noexcept   { return m_formatModalTitle; }
    IDWriteTextFormat* FormatModalBody() const noexcept    { return m_formatModalBody; }
    IDWriteTextFormat* FormatEdit() const noexcept         { return m_formatEdit; }
    IDWriteTextFormat* FormatEditMultiline() const noexcept{ return m_formatEditMultiline; }

private:
    // [GameCSS] cdcommon_font.css:6-45 text-shadow:2px 2px 1px #181818；缓存原生九点核过滤后的文字阴影。
    // [GameCSS] cdcommon_font.css:6-45 text-shadow:2px 2px 1px #181818; cache text shadows filtered with the native nine-tap kernel.
    struct TextShadowCache;
    mutable TextShadowCache* m_textShadowCache = nullptr;
    // [GameCSS] templatecommon.css:366 text-stroke:1px #00000066；描边与阴影复用覆盖率表面及有界缓存。
    // [GameCSS] templatecommon.css:366 text-stroke:1px #00000066; stroke and shadow reuse the coverage surface and bounded cache.
    bool DrawCachedTextMask(ID2D1RenderTarget* dc, const std::wstring& text,
                            IDWriteTextFormat* fmt, const D2D1_RECT_F& rect,
                            IDWriteTextLayout* existingLayout = nullptr,
                            bool stroke = false, float fillColorAlpha = 1.0f) const;
    void ReleaseTextShadows();

    // 创建全部纯色/渐变画刷
    // Create all solid/gradient brushes
    void CreateBrushes(ID2D1RenderTarget* dc);
    // 释放全部画刷
    // Release all brushes
    void ReleaseBrushes();
    // 按语言创建文本格式（字体族随游戏内置字体切换）
    // Create text formats for the given language (font family follows the in-game font)
    void CreateTextFormats(IDWriteFactory* dwriteFactory, const std::string& langCode);
    // 释放全部文本格式
    // Release all text formats
    void ReleaseTextFormats();

    ID2D1RenderTarget*      m_dc = nullptr;
    IDWriteFactory*         m_dwriteFactory = nullptr;
    IDWriteRenderingParams* m_textRenderingParams = nullptr;

    ID2D1SolidColorBrush* m_goldBrush = nullptr;
    ID2D1SolidColorBrush* m_yellowBrush = nullptr;
    ID2D1SolidColorBrush* m_tabUnderlineBrush = nullptr;
    ID2D1SolidColorBrush* m_beigeBrush = nullptr;
    ID2D1SolidColorBrush* m_goldDimBrush = nullptr;
    ID2D1SolidColorBrush* m_focusWashBrush = nullptr;
    ID2D1SolidColorBrush* m_whiteBrush = nullptr;
    ID2D1SolidColorBrush* m_whiteSoftBrush = nullptr;
    ID2D1SolidColorBrush* m_pureWhiteBrush = nullptr;
    ID2D1SolidColorBrush* m_shadowBrush = nullptr;
    ID2D1SolidColorBrush* m_shadowSoftBrush = nullptr;
    ID2D1SolidColorBrush* m_strokeBrush = nullptr;
    ID2D1SolidColorBrush* m_textDimBrush = nullptr;
    ID2D1SolidColorBrush* m_dotGrayBrush = nullptr;
    ID2D1SolidColorBrush* m_disabledBrush = nullptr;
    ID2D1SolidColorBrush* m_backdropBrush = nullptr;
    ID2D1SolidColorBrush* m_slotBgBrush = nullptr;
    ID2D1SolidColorBrush* m_trackBgBrush = nullptr;
    ID2D1SolidColorBrush* m_decoLineBrush = nullptr;
    ID2D1SolidColorBrush* m_scrollTrackBrush = nullptr;
    ID2D1SolidColorBrush* m_gaugeBorderBrush = nullptr;
    ID2D1SolidColorBrush* m_gaugeFillBrush = nullptr;
    ID2D1SolidColorBrush* m_gaugeBackBrush = nullptr;
    ID2D1SolidColorBrush* m_editBgBrush = nullptr;
    ID2D1SolidColorBrush* m_editBorderBrush = nullptr;
    ID2D1SolidColorBrush* m_editTextBrush = nullptr;
    ID2D1SolidColorBrush* m_editSelBrush = nullptr;
    ID2D1SolidColorBrush* m_lineBrush = nullptr;
    ID2D1SolidColorBrush* m_orangeBrush = nullptr;
    ID2D1SolidColorBrush* m_dimOverlayBrush = nullptr;
    ID2D1SolidColorBrush* m_swatchBrush = nullptr;
    ID2D1SolidColorBrush* m_borderDarkBrush = nullptr;
    ID2D1SolidColorBrush* m_borderBrightBrush = nullptr;
    ID2D1SolidColorBrush* m_focusInkBrush = nullptr;
    ID2D1SolidColorBrush* m_hoverDiagTintBrush = nullptr;
    ID2D1SolidColorBrush* m_pureBlackBrush = nullptr;

    ID2D1LinearGradientBrush* m_bottomFadeBrush = nullptr;

    IDWriteTextFormat*    m_formatTab = nullptr;
    IDWriteTextFormat*    m_formatSection = nullptr;
    IDWriteTextFormat*    m_formatItem = nullptr;
    IDWriteTextFormat*    m_formatValue = nullptr;
    IDWriteTextFormat*    m_formatValueLeft = nullptr;
    IDWriteTextFormat*    m_formatTable = nullptr;
    std::uint64_t        m_textFormatRevision = 0;
    IDWriteTextFormat*    m_formatDescTitle = nullptr;
    IDWriteTextFormat*    m_formatDescBody = nullptr;
    IDWriteTextFormat*    m_formatSmall = nullptr;
    IDWriteTextFormat*    m_formatVersion = nullptr;
    IDWriteTextFormat*    m_formatKeyguide = nullptr;
    IDWriteTextFormat*    m_formatModalTitle = nullptr;
    IDWriteTextFormat*    m_formatModalBody = nullptr;
    IDWriteTextFormat*    m_formatEdit = nullptr;
    IDWriteTextFormat*    m_formatEditMultiline = nullptr;

    // 上次应用的语言与字体（用于检测语言/字体集变化）
    // Last applied language and font (used to detect language/font-collection changes)
    struct LayoutEntry {
        std::wstring text;
        Microsoft::WRL::ComPtr<IDWriteTextFormat> format;
        Microsoft::WRL::ComPtr<IDWriteTextLayout> layout;
        float width, height;
        DWRITE_TEXT_ALIGNMENT align;
        DWRITE_PARAGRAPH_ALIGNMENT paragraph;
        DWRITE_WORD_WRAPPING wrap;
    };
    // 布局缓存键；text 指向链表节点内的字符串（节点地址稳定）。
    // Layout cache key; text views the string inside the list node (node addresses are stable).
    struct LayoutKey {
        std::wstring_view text;
        IDWriteTextFormat* format;
        float width, height;
        DWRITE_TEXT_ALIGNMENT align;
        DWRITE_PARAGRAPH_ALIGNMENT paragraph;
        DWRITE_WORD_WRAPPING wrap;
        bool operator==(const LayoutKey&) const = default;
    };
    struct LayoutKeyHash { std::size_t operator()(const LayoutKey& key) const noexcept; };
    // 哈希索引加最近使用链表（表头最新），查找与淘汰均为常数时间。
    // Hash index plus a most-recently-used list (front is newest): lookup and eviction are constant time.
    mutable std::list<LayoutEntry> m_layouts;
    mutable std::unordered_map<LayoutKey, std::list<LayoutEntry>::iterator, LayoutKeyHash> m_layoutIndex;
    void ClearLayoutCache() const { m_layoutIndex.clear(); m_layouts.clear(); }
    std::string           m_lastLangCode;
    std::wstring          m_currentFontFamily;
    IDWriteFontCollection* m_lastFontCollection = nullptr;
};

} // namespace cmm::ui
