// 非模态通知层：复用设置行材质、主题字体与模态进出节奏，菜单关闭时也绘制，从不接触输入。
// Non-modal toast layer: reuses the settings-row material, theme fonts and modal motion, renders while the menu is closed and never touches input.
#include "cmm_ui_controller.h"
#include "cmm_ui_native_opacity.h"
#include "audio/cmm_ui_audio.h"
#include "core/cmm_config.h"
#include "mod_discovery/cmm_toasts.h"
#include "overlay/cmm_overlay_assets.h"

#include <algorithm>
#include <cmath>

namespace cmm::ui {
namespace {
// 1920x1080 设计坐标下的通知尺寸；位置贴近屏幕角并随视口缩放。
// Toast metrics in 1920x1080 design coordinates; anchored near a screen corner and scaled with the viewport.
constexpr float kToastWidth = 440.0f;
constexpr float kMarginX = 40.0f;
constexpr float kMarginTop = 40.0f;
// 底部锚点避开菜单的底部按键栏（KeyguideY 位于内容底部上方 72px）。
// The bottom anchor clears the menu's bottom keyguide bar (KeyguideY sits 72px above the content bottom).
constexpr float kMarginBottom = 100.0f;
constexpr float kGap = 8.0f;
constexpr float kPadLeft = 24.0f, kPadRight = 20.0f, kPadTop = 10.0f, kPadBottom = 12.0f;
constexpr float kModLineH = 22.0f, kTitleH = 28.0f, kBodyLineH = 26.0f;
constexpr std::uint32_t kMaxBodyLines = 4;
constexpr float kSlide = 36.0f;
constexpr float kAccentW = 3.0f;

D2D1_COLOR_F SeverityColor(std::uint32_t severity) {
    switch (severity) {
        // [GameCSS] 成功用柔和绿色，警告沿用主题橙色 #f19408，错误用柔和红色。
        // [GameCSS] Success uses a muted green, warning reuses the theme orange #f19408, error a muted red.
        case CRIMSON_TOAST_SUCCESS: return D2D1::ColorF(150.0f / 255, 196.0f / 255, 112.0f / 255, 1.0f);
        case CRIMSON_TOAST_WARNING: return D2D1::ColorF(241.0f / 255, 148.0f / 255, 8.0f / 255, 1.0f);
        case CRIMSON_TOAST_ERROR: return D2D1::ColorF(222.0f / 255, 86.0f / 255, 66.0f / 255, 1.0f);
        // [GameCSS] settingsview.css:36 #f9d598 金色主色。
        // [GameCSS] settingsview.css:36 #f9d598 primary gold.
        default: return D2D1::ColorF(249.0f / 255, 213.0f / 255, 152.0f / 255, 1.0f);
    }
}

float EaseOutCubic(float t) { t = std::clamp(t, 0.0f, 1.0f); return 1 - (1 - t) * (1 - t) * (1 - t); }
float EaseInCubic(float t) { t = std::clamp(t, 0.0f, 1.0f); return t * t * t; }
}

void UiController::RenderToasts(ID2D1RenderTarget* dc, float width, float height, const std::string& language) {
    RenderToastsAt(dc, width, height, language, GetTickCount64());
}

void UiController::RenderToastsAt(ID2D1RenderTarget* dc, float width, float height, const std::string& language, ULONGLONG now) {
    auto& queue = ToastQueue::Instance();
    if (!queue.HasWork()) { m_toastSlots.clear(); m_toastTick = 0; return; }
    if (!dc || width <= 0 || height <= 0) return;
    const auto config = HostConfigStore::Instance().GetSnapshot();
    if (!config.toasts_enabled) { queue.Clear(); m_toastSlots.clear(); m_toastTick = 0; return; }
    const auto toasts = queue.Advance(now);
    if (toasts.empty()) { m_toastSlots.clear(); m_toastTick = 0; return; }
    m_theme.EnsureResources(dc, m_dwriteFactory, m_selfModule, language);
    const auto vp = ComputeViewportMetrics(width, height);
    const float dt = m_toastTick && now > m_toastTick ? static_cast<float>(std::min<ULONGLONG>(now - m_toastTick, 100)) : 0.0f;
    m_toastTick = now;

    // 复用已有槽位保留纵向位置；内容修订变化时重新测量高度。
    // Reuse existing slots to keep their vertical position; re-measure height when the content revision changes.
    const float textW = kToastWidth - kPadLeft - kPadRight;
    std::vector<ToastSlot> slots;
    slots.reserve(toasts.size());
    std::vector<bool> placed;
    for (const auto& toast : toasts) {
        const auto old = std::find_if(m_toastSlots.begin(), m_toastSlots.end(), [&](const ToastSlot& s) { return s.id == toast.id; });
        ToastSlot slot = old != m_toastSlots.end() ? *old : ToastSlot{};
        placed.push_back(old != m_toastSlots.end());
        if (slot.id != toast.id || slot.revision != toast.revision) {
            slot.id = toast.id;
            slot.revision = toast.revision;
            slot.mod = Utf8ToWide(toast.mod_name);
            slot.title = Utf8ToWide(toast.title);
            slot.text = Utf8ToWide(toast.text);
            std::uint32_t lines = 1;
            if (auto* layout = m_theme.AcquireTextLayout(slot.text, m_theme.FormatDescBody(), textW, 1000.0f)) {
                DWRITE_TEXT_METRICS metrics{};
                if (SUCCEEDED(layout->GetMetrics(&metrics))) lines = std::clamp<std::uint32_t>(metrics.lineCount, 1, kMaxBodyLines);
                layout->Release();
            }
            slot.height = kPadTop + kModLineH + (slot.title.empty() ? 0.0f : kTitleH) + lines * kBodyLineH + kPadBottom;
        }
        // [GameSeq] 首次显示时播放一次提示音；静音或设备不可用时音频层自行忽略。
        // [GameSeq] Play one cue on first appearance; the audio layer ignores it when muted or without a device.
        if (toast.sound_now) audio::Play(CRIMSON_SOUND_MODAL_OPEN);
        slots.push_back(std::move(slot));
    }

    // 右上角向下堆叠、右下角向上堆叠；以屏幕实际右边缘为基准，超宽屏也贴近角落。
    // Top-right stacks downward and bottom-right upward; anchor to the real screen edge so ultrawide screens stay in the corner.
    const bool bottom = config.toast_position == ToastPosition::BottomRight;
    const float right = (vp.screenW - vp.originX) / vp.scale - kMarginX;
    const float left = right - kToastWidth;
    float cursor = bottom ? vp.ContentHeight() - kMarginBottom : kMarginTop;
    const float follow = 1.0f - std::exp(-dt / 80.0f);
    for (std::size_t i = 0; i < slots.size(); ++i) {
        const float target = bottom ? cursor - slots[i].height : cursor;
        cursor = bottom ? target - kGap : target + slots[i].height + kGap;
        slots[i].y = placed[i] ? slots[i].y + (target - slots[i].y) * follow : target;
    }

    D2D1_MATRIX_3X2_F previousTransform;
    dc->GetTransform(&previousTransform);
    const auto base = D2D1::Matrix3x2F::Scale(vp.scale, vp.scale) * D2D1::Matrix3x2F::Translation(vp.originX, vp.originY);
    auto& assets = OverlayAssets::Instance();
    for (std::size_t i = 0; i < slots.size(); ++i) {
        const auto& toast = toasts[i];
        const auto& slot = slots[i];
        // [GameSeq] cd_seq_ui_modalmessage_appear/disappear.paseq：淡入淡出并从屏幕边缘滑入、滑出。
        // [GameSeq] cd_seq_ui_modalmessage_appear/disappear.paseq: fade in and out while sliding from and back to the screen edge.
        const float enter = static_cast<float>(now >= toast.shown ? now - toast.shown : 0) / ToastQueue::kEnterMs;
        const float leave = toast.leaving ? static_cast<float>(now >= toast.leaving ? now - toast.leaving : 0) / ToastQueue::kLeaveMs : 0.0f;
        const float alpha = EaseOutCubic(enter) * (1.0f - EaseInCubic(leave));
        if (alpha <= 0.0f) continue;
        const float slide = (1.0f - EaseOutCubic(enter)) * kSlide + EaseInCubic(leave) * kSlide;
        const D2D1_RECT_F panel{left, slot.y, right, slot.y + slot.height};
        dc->SetTransform(D2D1::Matrix3x2F::Translation(slide, 0) * base);
        if (alpha < 1) dc->PushLayer(D2D1::LayerParameters(panel, nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::Matrix3x2F::Identity(), alpha), nullptr);
        dc->PushAxisAlignedClip(panel, D2D1_ANTIALIAS_MODE_ALIASED);
        // [GameCSS] cdcommon.css:28 模态遮罩色作为底色，保证在明亮游戏画面上可读；再叠加设置行的墨纹与斜纹材质。
        // [GameCSS] cdcommon.css:28 modal backdrop color as the base keeps text readable over bright gameplay; the settings-row ink and diagonal materials go on top.
        dc->FillRectangle(panel, m_theme.BrushByColor(D2D1::ColorF(25.0f / 255, 32.0f / 255, 33.0f / 255, 0.82f)));
        const float material = shader::NativeTextureOpacity(1.0f);
        assets.DrawNativeGlow(dc, OverlayAssets::NativeGlow::RowBase, panel, material);
        assets.DrawNativeGlow(dc, OverlayAssets::NativeGlow::RowDiagonal, panel, material);
        const auto accent = SeverityColor(toast.severity);
        dc->FillRectangle(D2D1::RectF(panel.left, panel.top, panel.left + kAccentW, panel.bottom), m_theme.BrushByColor(accent));
        m_theme.DrawHorizontalFadeLine(dc, panel.left - kToastWidth, panel.top, kToastWidth * 2.0f, 1.0f,
            D2D1::ColorF(accent.r, accent.g, accent.b, 0.8f));
        m_theme.DrawHorizontalFadeLine(dc, panel.left - kToastWidth, panel.bottom - 1.0f, kToastWidth * 2.0f, 1.0f,
            D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.12f));
        float y = panel.top + kPadTop;
        const float x = panel.left + kPadLeft;
        m_theme.DrawTextShadowed(dc, slot.mod, m_theme.FormatSmall(), D2D1::RectF(x, y, x + textW, y + kModLineH), m_theme.TextDim());
        y += kModLineH;
        if (!slot.title.empty()) {
            m_theme.DrawTextShadowed(dc, slot.title, m_theme.FormatItem(), D2D1::RectF(x, y, x + textW, y + kTitleH),
                toast.severity == CRIMSON_TOAST_INFO ? m_theme.Yellow() : m_theme.BrushByColor(accent));
            y += kTitleH;
        }
        m_theme.DrawTextShadowed(dc, slot.text, m_theme.FormatDescBody(), D2D1::RectF(x, y, x + textW, panel.bottom - kPadBottom + 4.0f), m_theme.White());
        dc->PopAxisAlignedClip();
        if (alpha < 1) dc->PopLayer();
    }
    dc->SetTransform(previousTransform);
    m_toastSlots = std::move(slots);
}
}
