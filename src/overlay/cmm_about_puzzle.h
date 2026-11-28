#pragma once

#include "cmm_overlay_assets.h"
#include "ui/cmm_ui_native_opacity.h"
#include "../bridge/cmm_i18n.h"
#include "../mod_discovery/cmm_registry.h"
#include "crimson_mod_menu_helpers.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <wrl/client.h>

namespace cmm::about_puzzle {

// [GameCSS] subsettingsview.css:59-60 的 256px 徽记框与 settingsview.css:91 的 14px 内边距保持不变。
// [GameCSS] Preserve the 256px emblem box from subsettingsview.css:59-60 and the 14px padding from settingsview.css:91.
inline constexpr float kSize = 256.0f;
inline constexpr float kPadding = 14.0f;
inline constexpr float kRowHeight = kSize + kPadding * 2.0f;

// 棋盘仅由菜单渲染与输入线程访问；内容查询只发布说明刷新请求。
// Only menu rendering and input access the board; content queries only publish description refresh requests.
struct Board {
    std::array<unsigned, 9> tiles{0, 1, 2, 3, 4, 5, 6, 7, 8};
    unsigned cursor = 4;
    int picked = -1;
    std::uint32_t moves = 0;
    std::uint64_t random = 0;
    bool initialized = false;
    bool playing = false;
    bool mouseNavigation = false;
    bool solved = false;

    void Shuffle() {
        if (!random) random = GetTickCount64() | 1ull;
        for (unsigned i = 0; i < tiles.size(); ++i) tiles[i] = i;
        for (unsigned i = 8; i > 0; --i) {
            random ^= random << 13;
            random ^= random >> 7;
            random ^= random << 17;
            std::swap(tiles[i], tiles[random % (i + 1u)]);
        }
        if (IsSolved()) std::swap(tiles[0], tiles[1]);
        cursor = 4;
        picked = -1;
        moves = 0;
        playing = false;
        solved = false;
        initialized = true;
    }

    bool IsSolved() const {
        for (unsigned i = 0; i < tiles.size(); ++i) if (tiles[i] != i) return false;
        return true;
    }

    void Select(unsigned index) {
        if (index >= tiles.size() || solved) return;
        playing = true;
        cursor = index;
        if (picked < 0) picked = static_cast<int>(index);
        else if (static_cast<unsigned>(picked) == index) picked = -1;
        else {
            std::swap(tiles[static_cast<unsigned>(picked)], tiles[index]);
            picked = -1;
            ++moves;
            solved = IsSolved();
            if (solved) playing = false;
        }
    }
};

inline Board board;
inline std::atomic<bool> descriptionDirty{true};
inline std::string displayedLanguage;
inline int displayedDevice = -1;
inline D2D1_RECT_F bounds{};
inline Microsoft::WRL::ComPtr<ID2D1RenderTarget> brushTarget;
inline Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brush;

inline bool Matches(const char* tab, const char* item) {
    return tab && item && std::strcmp(tab, "About") == 0 && std::strcmp(item, "About.Icon") == 0;
}

inline void ReleaseRenderResources() {
    brush.Reset();
    brushTarget.Reset();
    bounds = {};
    board.playing = false;
    board.picked = -1;
    descriptionDirty.store(true, std::memory_order_release);
}

inline void StopPlaying() {
    if (!board.playing && board.picked < 0) return;
    board.playing = false;
    board.picked = -1;
    descriptionDirty.store(true, std::memory_order_release);
}

inline void Shuffle() {
    board.Shuffle();
    descriptionDirty.store(true, std::memory_order_release);
}

inline int HitTile(float x, float y) {
    if (!std::isfinite(x) || !std::isfinite(y) || bounds.right <= bounds.left ||
        x < bounds.left || x >= bounds.right || y < bounds.top || y >= bounds.bottom) return -1;
    const float step = (bounds.right - bounds.left) / 3.0f;
    return static_cast<int>((y - bounds.top) / step) * 3 + static_cast<int>((x - bounds.left) / step);
}

inline int Input(const CrimsonCustomInputEvent& event) {
    if (!board.initialized) Shuffle();
    if (event.kind == CRIMSON_INPUT_MOUSE_MOVE) {
        const int hit = HitTile(event.mouse_x, event.mouse_y);
        if (hit >= 0) { board.cursor = static_cast<unsigned>(hit); board.mouseNavigation = true; }
        return 0;
    }
    if (event.kind == CRIMSON_INPUT_MOUSE_DOWN && event.mouse_button == 1) {
        const int hit = HitTile(event.mouse_x, event.mouse_y);
        if (hit < 0) return 0;
        board.mouseNavigation = true;
        board.Select(static_cast<unsigned>(hit));
        descriptionDirty.store(true, std::memory_order_release);
        return 1;
    }
    if (event.kind != CRIMSON_INPUT_ACTION) return 0;
    if (event.action == CRIMSON_NAV_RESET) { Shuffle(); return 1; }
    if (event.action == CRIMSON_NAV_BACK) {
        if (!board.playing) return 0;
        StopPlaying();
        return 1;
    }
    if (event.action == CRIMSON_NAV_ACTIVATE) {
        board.mouseNavigation = false;
        if (!board.solved) {
            if (board.playing) board.Select(board.cursor);
            else board.playing = true;
        }
        descriptionDirty.store(true, std::memory_order_release);
        return 1;
    }
    if (!board.playing) return 0;
    unsigned x = board.cursor % 3u, y = board.cursor / 3u;
    switch (event.action) {
        case CRIMSON_NAV_LEFT: x = (x + 2u) % 3u; break;
        case CRIMSON_NAV_RIGHT: x = (x + 1u) % 3u; break;
        case CRIMSON_NAV_UP: y = (y + 2u) % 3u; break;
        case CRIMSON_NAV_DOWN: y = (y + 1u) % 3u; break;
        default: return 0;
    }
    board.cursor = y * 3u + x;
    board.mouseNavigation = false;
    return 1;
}

inline void PublishDescription(const char* language, int device) {
    const std::string lang = language ? language : "eng";
    const bool dirty = descriptionDirty.exchange(false, std::memory_order_acq_rel);
    if (!dirty && displayedLanguage == lang && displayedDevice == device) return;
    displayedLanguage = lang;
    displayedDevice = device;
    const auto text = [&](const char* key) { return I18nManager::Instance().GetTextForLanguage(lang, key); };
    const auto title = text("cmm_puzzle_title");
    auto moves = text("cmm_puzzle_moves");
    if (const auto position = moves.find("{}"); position != std::string::npos)
        moves.replace(position, 2, std::to_string(board.moves));
    std::string description = title + "\n\n" + moves + "\n\n";
    if (board.solved) description += text("cmm_puzzle_solved");
    else {
        if (!board.playing) description += text("cmm_puzzle_ready") + "\n\n";
        description += text("cmm_puzzle_mouse") + "\n\n" +
            text(device == 1 ? "cmm_puzzle_gamepad" : "cmm_puzzle_keyboard");
    }
    const auto item = crimson::CustomRow("About.Icon", title.c_str(), kRowHeight, description.c_str(), true);
    // 沿用原生说明区的字体、换行和阴影，只在状态变化时更新文案；小游戏不写入配置。
    // Reuse the native details panel's fonts, wrapping and shadows, updating only on state changes; the game never writes configuration.
    if (!ModRegistry::Instance().UpdateItem("CDModMenu", "About", "About.Icon", item))
        descriptionDirty.store(true, std::memory_order_release);
}

inline void Render(const CrimsonCustomRenderContext& context) {
    auto* dc = static_cast<ID2D1RenderTarget*>(context.d2d1_render_target);
    if (!dc) return;
    if (!board.initialized) Shuffle();
    if (!context.focused) StopPlaying();
    PublishDescription(context.lang_code, context.input_device);
    // [GameCSS] settingsview.css:64 的 25px 左缩进及 15px 右留白；三等分仅用于用户要求的拼图玩法。
    // [GameCSS] settingsview.css:64 supplies 25px left and 15px right insets; thirds implement the requested puzzle gameplay.
    const float size = std::min(kSize, std::max(1.0f, context.right - context.left - 40.0f));
    bounds = {context.left + 25.0f, context.top + kPadding,
        context.left + 25.0f + size, context.top + kPadding + size};
    auto& assets = OverlayAssets::Instance();
    if (board.solved) {
        assets.DrawSprite(dc, SpriteId::AboutIcon, bounds);
        return;
    }
    if (brushTarget.Get() != dc) {
        brush.Reset();
        brushTarget = dc;
    }
    if (!brush) dc->CreateSolidColorBrush(D2D1::ColorF(0x252423, 0.6f), brush.GetAddressOf());
    const auto sprite = GetSpriteInfo(SpriteId::AboutIcon);
    const float sourceW = (sprite.rect.right - sprite.rect.left) / 3.0f;
    const float sourceH = (sprite.rect.bottom - sprite.rect.top) / 3.0f;
    const float step = size / 3.0f;
    for (unsigned index = 0; index < board.tiles.size(); ++index) {
        const float left = bounds.left + static_cast<float>(index % 3u) * step;
        const float top = bounds.top + static_cast<float>(index / 3u) * step;
        // [GameCSS] settingsview.css:60,63 的 2px 外边距及 #252423、0.6 底色用于区分透明图块。
        // [GameCSS] settingsview.css:60,63 supplies 2px margins and the #252423, 0.6 background to distinguish transparent tiles.
        const D2D1_RECT_F tile{left + 2.0f, top + 2.0f, left + step - 2.0f, top + step - 2.0f};
        const float opacity = ui::shader::NativeTextureOpacity(0.6f);
        assets.DrawNativeGlow(dc, OverlayAssets::NativeGlow::RowBase, tile, opacity);
        assets.DrawNativeGlow(dc, OverlayAssets::NativeGlow::RowDiagonal, tile, opacity);
        const auto piece = board.tiles[index];
        const float sx = sprite.rect.left + static_cast<float>(piece % 3u) * sourceW;
        const float sy = sprite.rect.top + static_cast<float>(piece / 3u) * sourceH;
        assets.DrawAtlasRegion(dc, sprite.atlas, {sx, sy, sx + sourceW, sy + sourceH}, tile);
        if (!brush || !context.focused) continue;
        const bool picked = board.picked == static_cast<int>(index);
        const bool hover = context.hovered && HitTile(context.mouse_x, context.mouse_y) == static_cast<int>(index);
        const bool cursor = board.playing && !board.mouseNavigation && board.cursor == index;
        // [GameCSS] itemlist.css:4 .list-item-focus-line 的 4px #f9d598、3px 圆角与 :37 .color-long-bg 的 #eed6a6、0.1 选中墨纹。
        // [GameCSS] itemlist.css:4 .list-item-focus-line supplies 4px #f9d598 borders and 3px corners; :37 .color-long-bg supplies the #eed6a6, 0.1 selected ink.
        if (picked) {
            assets.DrawNativeGlow(dc, OverlayAssets::NativeGlow::RowFocus, tile, ui::shader::NativeTextureOpacity(0.1f));
        }
        if (picked || hover || cursor) {
            brush->SetColor(D2D1::ColorF(0xf9d598));
            const D2D1_RECT_F outline{tile.left + 2.0f, tile.top + 2.0f, tile.right - 2.0f, tile.bottom - 2.0f};
            dc->DrawRoundedRectangle(D2D1::RoundedRect(outline, 3.0f, 3.0f), brush.Get(), 4.0f);
        }
    }
    if (brush && context.focused && !board.playing) {
        brush->SetColor(D2D1::ColorF(0xf9d598));
        dc->DrawRoundedRectangle(D2D1::RoundedRect(bounds, 3.0f, 3.0f), brush.Get(), 4.0f);
    }
}

}
