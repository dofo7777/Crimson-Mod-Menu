#pragma once

#include "rendering/cmm_gfx.h"
#include "rendering/cmm_gfx.h"
#include <windows.h>

#include <cmath>
#include <list>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>
#include <wrl/client.h>
#include "../cmm_key_icons.h"

// 本文件：UiTheme 主题与 ViewportMetrics 布局度量声明 —— 游戏原生配色、字体栈与响应式视口坐标换算
// This file: declares UiTheme, game-native colours and font stacks, plus ViewportMetrics for responsive viewport mapping.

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

// [GameXML] uigameconfig.xml:5,306 ReferenceDimension(1920x1080) 与 UIWindow GameMain auto-scaling="true" use-auto-pr="true"
// [GameXML] uigameconfig.xml:5,306 ReferenceDimension(1920x1080) and UIWindow GameMain auto-scaling="true" use-auto-pr="true"
// [GameCode] CrimsonDesert.exe RVA 0x123d94d0（阈值初始化 0x394280 -> 1.59, 0x394380 -> 2.40）：
// [GameCode] CrimsonDesert.exe RVA 0x123d94d0 (thresholds initialized at 0x394280 -> 1.59, 0x394380 -> 2.40):
// 宽高比在 (1.59, 2.40) 内按高缩放 screenH/1080，超出区间取 min(screenW/1920, screenH/1080)
// Use screenH/1080 when aspect is in (1.59, 2.40), otherwise min(screenW/1920, screenH/1080)
// [GameCSS] gamecommon.css:74 .ui-view-max-size-21-9（max-width:2520px, max-height:1080px, top:50%, left:50%, translate(-50%,-50%)）
// [GameCSS] gamecommon.css:74 .ui-view-max-size-21-9 (max-width:2520px, max-height:1080px, top:50%, left:50%, translate(-50%,-50%))
// [GameHTML] settingsview.html:145 与 itemquickslotview2.html:54 均使用 #UIViewMaxSize.ui-view-max-size-21-9
// [GameHTML] settingsview.html:145 and itemquickslotview2.html:54 both use #UIViewMaxSize.ui-view-max-size-21-9
// contentScale 叠加在分辨率缩放之上：>1 时所有设计空间内容等比放大、可见设计空间等比缩小（与游戏 CSS transform: scale 一致）。
// contentScale is multiplied on top of the resolution scale: >1 enlarges all design-space content uniformly and
// shrinks the visible design space proportionally (matching the game's CSS transform: scale behavior).
inline ViewportMetrics ComputeViewportMetrics(float renderW, float renderH,
                                              float clientW = 0.0f, float clientH = 0.0f,
                                              float contentScale = 1.0f) noexcept {
    ViewportMetrics m{};
    m.screenW = std::max(1.0f, renderW);
    m.screenH = std::max(1.0f, renderH);
    m.clientW = (clientW > 1.0f) ? clientW : m.screenW;
    m.clientH = (clientH > 1.0f) ? clientH : m.screenH;

    constexpr float kRefW = 1920.0f;
    constexpr float kRefH = 1080.0f;
    constexpr float kMinHeightScaleAspect = 1.59f;
    constexpr float kMaxHeightScaleAspect = 2.40f;
    constexpr float kMaxViewW = 2520.0f;
    constexpr float kMaxViewH = 1080.0f;

    const double scaleW = static_cast<double>(m.screenW) / static_cast<double>(kRefW);
    const double scaleH = static_cast<double>(m.screenH) / static_cast<double>(kRefH);
    const float aspect = m.screenW / m.screenH;
    const double rawScale = (aspect > kMinHeightScaleAspect && aspect < kMaxHeightScaleAspect)
        ? scaleH
        : std::min(scaleW, scaleH);
    const double safeContentScale = std::max(0.1, static_cast<double>(contentScale));
    const double safeScale = std::max(1e-3, rawScale * safeContentScale);
    m.scale = static_cast<float>(safeScale);

    const float logicalW = static_cast<float>(static_cast<double>(m.screenW) / safeScale);
    const float logicalH = static_cast<float>(static_cast<double>(m.screenH) / safeScale);
    m.viewW = std::min(logicalW, kMaxViewW);
    m.viewH = std::min(logicalH, kMaxViewH);
    m.originX = std::max(0.0f, std::floor((m.screenW - m.viewW * m.scale) * 0.5f));
    m.originY = std::max(0.0f, std::floor((m.screenH - m.viewH * m.scale) * 0.5f));
    return m;
}

// 游戏原生 SettingsView / Tabbar / Selection / CdCommon / Gauge 固定尺寸常量
// Fixed layout constants of the game's native SettingsView / Tabbar / Selection / CdCommon / Gauge
namespace Layout {
    // [GameHTML] settingsview.html:35,261 使用 overflow-y:scroll；widgets/builtincontroller.thtml:9-10 将滑块放在自动轨道内。
    // [GameHTML] settingsview.html:35,261 uses overflow-y:scroll; widgets/builtincontroller.thtml:9-10 nests the thumb inside the automatic track.
    // [GameCSS] widgets/builtincontroller.css:6 的轨道 right:0、width:13；cdcommon.css:75 的滑块 right:-2、width:5。
    // [GameCSS] widgets/builtincontroller.css:6 sets track right:0,width:13; cdcommon.css:75 sets thumb right:-2,width:5.
    inline gfx::Rect SettingsScrollTrack(const gfx::Rect& list) noexcept {
        return gfx::MakeRect(list.right - 13.0f, list.top, list.right, list.bottom);
    }
    inline gfx::Rect SettingsScrollThumb(const gfx::Rect& track, float top, float height) noexcept {
        return gfx::MakeRect(track.right + 2.0f - 5.0f, top, track.right + 2.0f, top + height);
    }
    // 拾取范围包含轨道及伸出父框的滑块，视觉盒与输入共同使用上述原生几何。
    // The hit area includes the track and protruding thumb; rendering and input share the native geometry above.
    inline gfx::Rect SettingsScrollHitBounds(const gfx::Rect& track) noexcept {
        return gfx::MakeRect(track.left, track.top, track.right + 2.0f, track.bottom);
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
    inline BottomKeyguideIconMetrics ComputeBottomKeyguideIconMetrics(bool keyboardAtlas, const gfx::Rect& src) noexcept {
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

// 游戏原生配色与预创建的绘制资源（零逐帧分配）
// Game-native palette and pre-created drawing resources (zero per-frame allocation)
class UiTheme {

public:
    UiTheme() = default;
    ~UiTheme() { Release(); }

    UiTheme(const UiTheme&) = delete;
    UiTheme& operator=(const UiTheme&) = delete;

    // 确保画刷与文本格式就绪（语言切换时重建文本格式）
    // Ensure brushes and text formats are ready (text formats rebuilt on language change)
    void EnsureResources(gfx::Surface* dc, HMODULE selfModule, const std::string& langCode);
    // 释放全部画刷与文本格式
    // Release all brushes and text formats
    void Release();

    // [GameCSS] cdcommon_font.css:10 .font-text-main：后台预览复用原有白色正文与阴影核，使用独立绘图资源。
    // [GameCSS] cdcommon_font.css:10 .font-text-main: background previews reuse the existing white text and shadow kernel with independent drawing resources.
    static bool DrawIsolatedPreviewText(gfx::Surface* dc, gfx::TextFormat* format,
                                       const std::wstring& text, const gfx::Rect& bounds);

    // 绘制带阴影的文本
    // Draw text with a drop shadow
    void DrawTextShadowed(gfx::Surface* dc, const std::wstring& text,
                          gfx::TextFormat* fmt, const gfx::Rect& rect, gfx::Brush* fg) const;

    // [GameHTML] modalmessage.thtml:1745 输入框引用 font-text-minor-white；只绘制阴影，可复用已有编辑布局。
    // [GameHTML] modalmessage.thtml:1745 inputs use font-text-minor-white; draw only the shadow and optionally reuse an existing edit layout.
    void DrawTextShadowOnly(gfx::Surface* dc, const std::wstring& text,
                            gfx::TextFormat* fmt, const gfx::Rect& rect,
                            gfx::TextLayoutView* layout = nullptr) const;

    // [GameHTML] keyguide.thtml:63 继承 font-text-sub-white 的 2px 阴影；shadow3 仅保留旧调用接口兼容性。
    // [GameHTML] keyguide.thtml:63 inherits the 2px shadow from font-text-sub-white; shadow3 only preserves compatibility with existing callers.
    void DrawTextStroked(gfx::Surface* dc, const std::wstring& text,
                         gfx::TextFormat* fmt, const gfx::Rect& rect,
                         gfx::Brush* fg, bool shadow3, float strokeAlpha = 102.0f / 255.0f) const;
    // [GameCSS] templatecommon.css:366 .interaction-keyguide-text：25px 行高、#f6f0f0 正文与 1px 黑色描边。
    // [GameCSS] templatecommon.css:366 .interaction-keyguide-text: 25px line height, #f6f0f0 text and a 1px black stroke.
    void DrawInteractionKeyguideText(gfx::Surface* dc, const std::wstring& text,
                                     const gfx::Rect& rect, bool stroked = true) const;

    // 测量文本宽度（受 maxWidth 限制）
    // Measure text width (clamped by maxWidth)
    // 缓存排版供绘制、度量和命中共用；返回的引用由调用方 Release。
    // Share cached layouts across drawing, measurement and hit testing; callers Release the returned reference.
    gfx::TextLayoutView* AcquireTextLayout(const std::wstring& text, gfx::TextFormat* format, float width, float height) const;
    float MeasureTextWidth(const std::wstring& text, gfx::TextFormat* fmt, float maxWidth = 1000.0f) const;

    // 绘制水平渐隐线（中心色向两端透明）
    // Draw a horizontal fade line (center color fading to transparent at both ends)
    void DrawHorizontalFadeLine(gfx::Surface* dc, float x, float y, float width,
                                float height, const gfx::Color& centerColor) const;
    // 绘制垂直渐隐线（顶色向下透明）
    // Draw a vertical fade line (top color fading downward to transparent)
    void DrawVerticalFadeLine(gfx::Surface* dc, float x, float y, float width,
                              float height, const gfx::Color& topColor) const;


    // 画刷访问器
    // Brush accessors
    // 金色主色画刷（#f9d598）
    // Primary gold brush (#f9d598)
    gfx::Brush* Gold() const noexcept          { return m_goldBrush; }
    // 黄色强调画刷（#ffd292）
    // Yellow accent brush (#ffd292)
    gfx::Brush* Yellow() const noexcept        { return m_yellowBrush; }
    // 页签下划线画刷（#ffd871）
    // Tab underline brush (#ffd871)
    gfx::Brush* TabUnderline() const noexcept  { return m_tabUnderlineBrush; }
    // 米色画刷（#ffe7c2）
    // Beige brush (#ffe7c2)
    gfx::Brush* Beige() const noexcept         { return m_beigeBrush; }
    // 暗金色画刷（#f9d598 45%）
    // Dim gold brush (#f9d598 @ 45%)
    gfx::Brush* GoldDim() const noexcept       { return m_goldDimBrush; }
    // 聚焦微光底刷（#f9d598 8%）
    // Focus wash brush (#f9d598 @ 8%)
    gfx::Brush* FocusWash() const noexcept     { return m_focusWashBrush; }
    // 主白色画刷（#f6f0f0）
    // Main white brush (#f6f0f0)
    gfx::Brush* White() const noexcept         { return m_whiteBrush; }
    // 柔白画刷（#f6f0f0 70%）
    // Soft white brush (#f6f0f0 @ 70%)
    gfx::Brush* WhiteSoft() const noexcept     { return m_whiteSoftBrush; }
    // 柔白画刷别名
    // Soft white brush alias
    gfx::Brush* WhiteDim() const noexcept      { return m_whiteSoftBrush; }
    // 纯白色画刷（#ffffff）
    // Pure white brush (#ffffff)
    gfx::Brush* PureWhite() const noexcept     { return m_pureWhiteBrush; }
    // 核心阴影画刷（#181818）
    // Core shadow brush (#181818)
    gfx::Brush* Shadow() const noexcept        { return m_shadowBrush; }
    // 描边黑画刷（#000000 45%）
    // Stroke black brush (#000000 @ 45%)
    gfx::Brush* Stroke() const noexcept        { return m_strokeBrush; }
    // 次级文本灰画刷（#acacac）
    // Secondary text gray brush (#acacac)
    gfx::Brush* TextDim() const noexcept       { return m_textDimBrush; }
    // 圆点灰画刷（#9e9e9e）
    // Dot gray brush (#9e9e9e)
    gfx::Brush* DotGray() const noexcept       { return m_dotGrayBrush; }
    // 禁用灰画刷（#515151）
    // Disabled gray brush (#515151)
    gfx::Brush* Disabled() const noexcept      { return m_disabledBrush; }
    // 全屏暗色背景遮罩画刷（#171717 96%）
    // Full-screen dark backdrop overlay brush (#171717 @ 96%)
    gfx::Brush* Backdrop() const noexcept      { return m_backdropBrush; }
    // 插槽背景画刷（#252423 65%）
    // Slot background brush (#252423 @ 65%)
    gfx::Brush* SlotBg() const noexcept        { return m_slotBgBrush; }
    // 轨道背景画刷（#1c1b1a 88%）
    // Track background brush (#1c1b1a @ 88%)
    gfx::Brush* TrackBg() const noexcept       { return m_trackBgBrush; }
    // 装饰线画刷（#f6f0f0 24%）
    // Deco line brush (#f6f0f0 @ 24%)
    gfx::Brush* DecoLine() const noexcept      { return m_decoLineBrush; }
    // [GameCSS] itemquickslotview2.css:326 #ItemSignalText.cpp-select color #ffd9a8：轮盘聚焦扇区标签色。
    // [GameCSS] itemquickslotview2.css:326 #ItemSignalText.cpp-select color #ffd9a8: the label colour of the focused wheel segment.
    gfx::Brush* SliceFocus() const noexcept    { return m_sliceFocusBrush; }
    // 滚动条轨道画刷
    // Scrollbar track brush
    gfx::Brush* ScrollTrack() const noexcept   { return m_scrollTrackBrush; }
    // 量规边框画刷（#6c6c6c）
    // Gauge border brush (#6c6c6c)
    gfx::Brush* GaugeBorder() const noexcept   { return m_gaugeBorderBrush; }
    // 量规填充画刷（#f3f0e1）
    // Gauge fill brush (#f3f0e1)
    gfx::Brush* GaugeFill() const noexcept     { return m_gaugeFillBrush; }
    // 量规槽底画刷（#101010）
    // Gauge trough background brush (#101010)
    gfx::Brush* GaugeBack() const noexcept     { return m_gaugeBackBrush; }
    // 编辑框背景画刷（#353535）
    // Edit box background brush (#353535)
    gfx::Brush* EditBg() const noexcept        { return m_editBgBrush; }
    // 编辑框边框画刷（#535353）
    // Edit box border brush (#535353)
    gfx::Brush* EditBorder() const noexcept    { return m_editBorderBrush; }
    // 编辑框文字画刷（#c8c8c8）
    // Edit box text brush (#c8c8c8)
    gfx::Brush* EditText() const noexcept      { return m_editTextBrush; }
    // 编辑选区高亮画刷（#f19408 35%）
    // Edit selection highlight brush (#f19408 @ 35%)
    gfx::Brush* EditSelection() const noexcept { return m_editSelBrush; }
    // 橙色强调画刷（#f19408）
    // Orange accent brush (#f19408)
    gfx::Brush* Orange() const noexcept        { return m_orangeBrush; }
    // 只读遮罩画刷（#171717 65%）
    // Read-only dim overlay brush (#171717 @ 65%)
    gfx::Brush* DimOverlay() const noexcept    { return m_dimOverlayBrush; }
    // 调色板画刷
    // Color swatch brush
    gfx::Brush* Swatch() const noexcept        { return m_swatchBrush; }
    gfx::Brush* BorderDark() const noexcept    { return m_borderDarkBrush; }   // 聚焦边框暗金颗粒
                                                                                // Dark-gold grain of the focused border
    gfx::Brush* BorderBright() const noexcept  { return m_borderBrightBrush; } // 聚焦边框亮金高光颗粒
                                                                                // Bright-gold highlight grain of the focused border
    gfx::Brush* FocusInk() const noexcept      { return m_focusInkBrush; }     // #eed6a6 聚焦水墨光晕
                                                                                // #eed6a6 focused ink glow
    gfx::Brush* HoverDiagTint() const noexcept { return m_hoverDiagTintBrush; }// #f1e9da 悬停斜纹着色
                                                                                // #f1e9da hover diagonal tint
    gfx::Brush* PureBlack() const noexcept     { return m_pureBlackBrush; }    // #000000 分页点外框
                                                                                // #000000 outline of the page dot
    // 复用 swatch 调色画刷设置指定颜色（避免逐帧临时分配画刷）
    // Reuse the swatch brush with the given color (avoids per-frame temporary allocations)
    gfx::Brush* BrushByColor(const gfx::Color& color) const noexcept {
        if (m_swatchBrush) {
            m_swatchBrush->SetColor(color);
            return m_swatchBrush;
        }
        return m_backdropBrush;
    }

    // 底部渐隐渐变画刷（按指定起止 Y 生成）
    // Bottom-fade gradient brush (generated for the given start and end Y)
    gfx::Brush* BottomFadeBrush(float startY, float bottomY) const noexcept;
    // 底部渐隐渐变画刷兼容重载（默认 145px 高渐变带）
    // Bottom-fade gradient brush compatibility overload (defaults to 145px height band)
    gfx::Brush* BottomFadeBrush(float bottomY) const noexcept;

    // 文本格式访问器
    // Text-format accessors
    gfx::TextFormat* FormatTab() const noexcept          { return m_formatTab; }
    gfx::TextFormat* FormatSection() const noexcept      { return m_formatSection; }
    gfx::TextFormat* FormatItem() const noexcept         { return m_formatItem; }
    gfx::TextFormat* FormatValue() const noexcept        { return m_formatValue; }
    gfx::TextFormat* FormatValueLeft() const noexcept    { return m_formatValueLeft; }
    // 线程安全检查值字体与 DirectWrite 工厂是否就绪，供窗口线程使用。
    // Thread-safely check whether the value font and DirectWrite factory are ready for window-thread callers.
    bool HasValueFormatThreadSafe() const;
    // 线程安全地按当前值字体测量单行文本宽度，不触碰渲染线程独占的布局缓存。
    // Thread-safely measure single-line text width with the current value font without touching the render-thread layout cache.
    bool MeasureValueTextWidthThreadSafe(const std::wstring& text, float maxWidth, float& outWidth) const;
    gfx::TextFormat* FormatTable() const noexcept        { return m_formatTable; }
    std::uint64_t TextFormatRevision() const noexcept      { return m_textFormatRevision; }
    gfx::TextFormat* FormatDescTitle() const noexcept    { return m_formatDescTitle; }
    gfx::TextFormat* FormatDescBody() const noexcept     { return m_formatDescBody; }
    gfx::TextFormat* FormatToastShort() const noexcept { return m_formatToastShort; }
    gfx::TextFormat* FormatToastPanel() const noexcept { return m_formatToastPanel; }
    gfx::TextFormat* FormatToastTitle() const noexcept { return m_formatToastTitle; }
    gfx::TextFormat* FormatToastEventTitle() const noexcept { return m_formatToastEventTitle; }
    gfx::TextFormat* FormatToastEventBody() const noexcept { return m_formatToastEventBody; }
    gfx::TextFormat* FormatChartCaption() const noexcept { return m_formatChartCaption; }
    gfx::TextFormat* FormatSmall() const noexcept        { return m_formatSmall; }
    gfx::TextFormat* FormatVersion() const noexcept      { return m_formatVersion; }
    // [GameCSS] knowledgepanel2.css:174 #KnowledgeInfoDiscriptionText 的 15px 米色正文。
    // [GameCSS] knowledgepanel2.css:174 15px beige body of #KnowledgeInfoDiscriptionText.
    gfx::TextFormat* FormatKnowledgeBody() const noexcept { return m_formatKnowledgeBody; }
    gfx::TextFormat* FormatKeyguide() const noexcept     { return m_formatKeyguide; }
    // [GameCSS] templatecommon.css:366：交互气泡的 23px 字形盒与 25px 行高。
    // [GameCSS] templatecommon.css:366: 23px glyph box and 25px line height for interaction bubbles.
    gfx::TextFormat* FormatInteractionKeyguide() const noexcept { return m_formatInteractionKeyguide; }
    gfx::TextFormat* FormatModalTitle() const noexcept   { return m_formatModalTitle; }
    gfx::TextFormat* FormatModalBody() const noexcept    { return m_formatModalBody; }
    gfx::TextFormat* FormatEdit() const noexcept         { return m_formatEdit; }
    gfx::TextFormat* FormatEditMultiline() const noexcept{ return m_formatEditMultiline; }

private:
    // [GameCSS] cdcommon_font.css:6-45 的阴影与 templatecommon.css:366 的描边由绘制目标按字形覆盖率生成，
    // 主题不再维护离屏遮罩缓存。
    // [GameCSS] cdcommon_font.css:6-45 shadows and templatecommon.css:366 strokes are produced by the drawing
    // target from glyph coverage, so the theme no longer keeps an off-screen mask cache.

    // 创建全部纯色/渐变画刷
    // Create all solid/gradient brushes
    void CreateBrushes(gfx::Surface* dc);
    // 释放全部画刷
    // Release all brushes
    void ReleaseBrushes();
    // 按语言创建文本格式（字体族随游戏内置字体切换）
    // Create text formats for the given language (font family follows the in-game font)
    void CreateTextFormats(const std::string& langCode);
    // 释放全部文本格式
    // Release all text formats
    void ReleaseTextFormats();

    gfx::Surface*      m_dc = nullptr;

    gfx::Brush* m_goldBrush = nullptr;
    gfx::Brush* m_yellowBrush = nullptr;
    gfx::Brush* m_tabUnderlineBrush = nullptr;
    gfx::Brush* m_beigeBrush = nullptr;
    gfx::Brush* m_goldDimBrush = nullptr;
    gfx::Brush* m_focusWashBrush = nullptr;
    gfx::Brush* m_whiteBrush = nullptr;
    gfx::Brush* m_whiteSoftBrush = nullptr;
    gfx::Brush* m_pureWhiteBrush = nullptr;
    gfx::Brush* m_shadowBrush = nullptr;
    gfx::Brush* m_strokeBrush = nullptr;
    gfx::Brush* m_textDimBrush = nullptr;
    gfx::Brush* m_dotGrayBrush = nullptr;
    gfx::Brush* m_disabledBrush = nullptr;
    gfx::Brush* m_backdropBrush = nullptr;
    gfx::Brush* m_slotBgBrush = nullptr;
    gfx::Brush* m_trackBgBrush = nullptr;
    gfx::Brush* m_decoLineBrush = nullptr;
    gfx::Brush* m_sliceFocusBrush = nullptr;
    gfx::Brush* m_scrollTrackBrush = nullptr;
    gfx::Brush* m_gaugeBorderBrush = nullptr;
    gfx::Brush* m_gaugeFillBrush = nullptr;
    gfx::Brush* m_gaugeBackBrush = nullptr;
    gfx::Brush* m_editBgBrush = nullptr;
    gfx::Brush* m_editBorderBrush = nullptr;
    gfx::Brush* m_editTextBrush = nullptr;
    gfx::Brush* m_editSelBrush = nullptr;
    gfx::Brush* m_lineBrush = nullptr;
    gfx::Brush* m_orangeBrush = nullptr;
    gfx::Brush* m_dimOverlayBrush = nullptr;
    gfx::Brush* m_swatchBrush = nullptr;
    gfx::Brush* m_borderDarkBrush = nullptr;
    gfx::Brush* m_borderBrightBrush = nullptr;
    gfx::Brush* m_focusInkBrush = nullptr;
    gfx::Brush* m_hoverDiagTintBrush = nullptr;
    gfx::Brush* m_pureBlackBrush = nullptr;

    gfx::Brush* m_bottomFadeBrush = nullptr;

    gfx::TextFormat*    m_formatTab = nullptr;
    gfx::TextFormat*    m_formatSection = nullptr;
    gfx::TextFormat*    m_formatItem = nullptr;
    gfx::TextFormat*    m_formatValue = nullptr;
    gfx::TextFormat*    m_formatValueLeft = nullptr;
    gfx::TextFormat*    m_formatTable = nullptr;
    std::uint64_t        m_textFormatRevision = 0;
    gfx::TextFormat*    m_formatDescTitle = nullptr;
    gfx::TextFormat*    m_formatDescBody = nullptr;
    gfx::TextFormat* m_formatToastShort = nullptr;
    gfx::TextFormat* m_formatToastPanel = nullptr;
    gfx::TextFormat* m_formatToastTitle = nullptr;
    gfx::TextFormat* m_formatToastEventTitle = nullptr;
    gfx::TextFormat* m_formatToastEventBody = nullptr;
    gfx::TextFormat* m_formatChartCaption = nullptr;
    gfx::TextFormat*    m_formatSmall = nullptr;
    gfx::TextFormat*    m_formatVersion = nullptr;
    gfx::TextFormat*    m_formatKnowledgeBody = nullptr;
    gfx::TextFormat*    m_formatKeyguide = nullptr;
    // [GameCSS] templatecommon.css:366：交互提示使用独立的 23px 字形盒，完整保留 25px 行高。
    // [GameCSS] templatecommon.css:366: interaction prompts use a separate 23px glyph box with the full 25px line height.
    gfx::TextFormat*    m_formatInteractionKeyguide = nullptr;
    gfx::TextFormat*    m_formatModalTitle = nullptr;
    gfx::TextFormat*    m_formatModalBody = nullptr;
    gfx::TextFormat*    m_formatEdit = nullptr;
    gfx::TextFormat*    m_formatEditMultiline = nullptr;
    // 窗口线程与渲染线程共享的值字体快照及互斥锁，防止跨线程释放与缓存竞争。
    // Shared value-font snapshot and mutex for window and render threads to prevent cross-thread release and cache races.
    mutable std::mutex     m_valueFormatMutex;
    gfx::TextFormat*       m_threadSafeValueLeft = nullptr;

    // 上次应用的语言与字体（用于检测语言/字体集变化）
    // Last applied language and font (used to detect language/font-collection changes)
    struct LayoutEntry {
        std::wstring text;
        gfx::TextFormat* format = nullptr;
        gfx::TextLayoutView* layout = nullptr;
        float width = 0.0f, height = 0.0f;
        gfx::TextAlign align = gfx::TextAlign::Leading;
        gfx::ParagraphAlign paragraph = gfx::ParagraphAlign::Near;
        gfx::TextWrap wrap = gfx::TextWrap::Wrap;
    };
    // 布局缓存键；text 指向链表节点内的字符串（节点地址稳定）。
    // Layout cache key; text views the string inside the list node (node addresses are stable).
    struct LayoutKey {
        std::wstring_view text;
        gfx::TextFormat* format;
        float width, height;
        gfx::TextAlign align;
        gfx::ParagraphAlign paragraph;
        gfx::TextWrap wrap;
        bool operator==(const LayoutKey&) const = default;
    };
    struct LayoutKeyHash { std::size_t operator()(const LayoutKey& key) const noexcept; };
    // 哈希索引加最近使用链表（表头最新），查找与淘汰均为常数时间。
    // Hash index plus a most-recently-used list (front is newest): lookup and eviction are constant time.
    mutable std::list<LayoutEntry> m_layouts;
    mutable std::unordered_map<LayoutKey, std::list<LayoutEntry>::iterator, LayoutKeyHash> m_layoutIndex;
    void ClearLayoutCache() const { m_layoutIndex.clear(); m_layouts.clear(); }
    std::string           m_lastLangCode;
    // 上次应用的游戏字体修订；变化时重建文本格式。
    // Game-font revision last applied; text formats rebuild when it changes.
    std::uint64_t         m_fontRevision = 0;
    std::wstring          m_currentFontFamily;

    // 布局锁（两个配置都会编译）：无守卫前缀的偏移锁定为生产配置。测试专用状态不再占用类内数据成员（见下方
    // 副表），因此带与不带 CMM_UNIT_TESTS 编译时类布局完全一致；任何改动前缀或重新引入类内守卫成员的改动都会
    // 让断言失败。偏移为 MSVC x64 取值——前缀合法变化时须 deliberate 地更新它们。
    // Layout lock (compiled in BOTH configurations): the unguarded prefix offsets are locked to the production
    // configuration. No test-only state occupies class data members any more (it lives in the side table below),
    // so the class layout is identical with and without CMM_UNIT_TESTS; changing the prefix or reintroducing a
    // guarded data member fails these asserts. Offsets are MSVC x64 values — update them deliberately when the
    // prefix legitimately changes.
    static void VerifyPrefixLayoutLock() noexcept {
        static_assert(offsetof(UiTheme, m_dc) == 0,
            "UiTheme layout changed: update this lock deliberately and keep test-only state out of class data members");
        static_assert(offsetof(UiTheme, m_currentFontFamily) == 704,
            "UiTheme layout changed: update this lock deliberately and keep test-only state out of class data members");
    }

#ifdef CMM_UNIT_TESTS
public:
    // 测试专用缓存计数：按实例键控的副表，而不是数据成员。类内守卫成员会让 sizeof(UiTheme) 随配置变化，而
    // UiController 按值内嵌 UiTheme，会把这一差异传递给 m_theme 之后的所有成员（IsClosing() 等内联访问器在混合
    // 构建中因此读取错位——正是本锁所防护的 hazard）。副表使两个配置下的类布局完全一致。
    // Test-only cache counters: a side table keyed by instance, NOT a data member. A guarded member would make
    // sizeof(UiTheme) configuration-dependent, and UiController embeds UiTheme by value, propagating the
    // difference to every member after m_theme (inline accessors such as IsClosing() then read shifted offsets
    // in mixed builds — the hazard this lock guards). The side table keeps the layout identical in both
    // configurations.
    struct CacheCounters { uint64_t maskHits=0, maskMisses=0, layoutHits=0, layoutMisses=0, scratchPixels=0, glyphPixels=0; double rasterMs=0, filterMs=0, uploadMs=0; };
    // 表与互斥量故意泄漏（函数内静态指针）：没有静态析构顺序隐患；条目按实例地址键控，进程内有效。
    // Table and mutex are deliberately leaked (function-local static pointers): no static-destruction-order
    // hazards; entries are keyed by instance address and live for the process.
    static std::unordered_map<const UiTheme*, CacheCounters>& CacheCounterTable() {
        static auto* table = new std::unordered_map<const UiTheme*, CacheCounters>();
        return *table;
    }
    static std::mutex& CacheCounterMutex() {
        static auto* mutex = new std::mutex();
        return *mutex;
    }
    // 测试读写计数的入口；返回的引用在进程内有效（表不删除节点）。
    // Test entry point for reading/writing the counters; the returned reference stays valid for the process
    // (the table never erases nodes).
    CacheCounters& CacheCountersForTests() const {
        std::lock_guard<std::mutex> lock(CacheCounterMutex());
        return CacheCounterTable()[this];
    }
#endif
};

} // namespace cmm::ui
