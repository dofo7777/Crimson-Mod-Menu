// v1 客户端只依赖公开 C ABI；宿主加载后可显式获取一次函数表并重复调用。
// The v1 client depends only on the public C ABI; callers can load a table once after host loading and reuse it.
#pragma once
#include "crimson_mod_menu_api_v1.h"
#include <windows.h>
#include <string>

namespace crimson::v1 {
namespace detail {
// 兼容 ASI 宿主和导出接口的测试主程序；不缓存句柄或失败结果，支持延迟加载及重试。
// Support the ASI host and exporting test executables; do not cache handles or failures so late loading and retry work.
inline HMODULE HostModule() {
    const auto host = GetModuleHandleW(L"CrimsonModMenu.asi");
    return host ? host : GetModuleHandleW(nullptr);
}

inline bool Query(CrimsonModMenuGetApiFn get_api, CrimsonModMenuApiV1& api) {
    return get_api(CRIMSON_MOD_MENU_API_VERSION_1, &api, sizeof(api)) != 0 &&
           api.api_version == CRIMSON_MOD_MENU_API_VERSION_1 && api.struct_size == sizeof(api) &&
           api.register_mod && api.unregister_mod;
}

// 有协商入口时严格遵循其结果，拒绝版本后不能再回退旧符号绕过检查。
// Honor negotiation whenever available; never bypass a rejected version by falling back to legacy symbols.
template<class Fn>
inline Fn Resolve(Fn CrimsonModMenuApiV1::*member, const char* legacy_name, HMODULE host = HostModule()) {
    if (!host) return nullptr;
    const auto get_api = reinterpret_cast<CrimsonModMenuGetApiFn>(GetProcAddress(host, "CrimsonModMenu_GetApi"));
    if (!get_api) return reinterpret_cast<Fn>(GetProcAddress(host, legacy_name));
    CrimsonModMenuApiV1 api{};
    return Query(get_api, api) ? api.*member : nullptr;
}
// v1 解析辅助命名空间结束。
// End of the v1 resolution helper namespace.
}

// 成功时替换输出，失败清零；旧宿主缺失的可选函数保持为空，至少要求注册与注销可用。
// Replace output on success and clear it on failure; optional legacy functions remain null, and register/unregister are required.
// 表不持有模块引用；宿主卸载前停止调用，重新加载后重新获取。不要在 DllMain 内协商或注册。
// Tables do not retain module references; stop calls before host unloading and reacquire after reload. Do not negotiate or register in DllMain.
inline bool LoadApi(CrimsonModMenuApiV1& out, HMODULE host = detail::HostModule()) {
    out = {};
    if (!host) return false;
    CrimsonModMenuApiV1 api{};
    const auto get_api = reinterpret_cast<CrimsonModMenuGetApiFn>(GetProcAddress(host, "CrimsonModMenu_GetApi"));
    if (get_api) {
        if (!detail::Query(get_api, api)) return false;
    } else {
        api.api_version = CRIMSON_MOD_MENU_API_VERSION_1;
        api.struct_size = sizeof(api);
        api.register_mod = reinterpret_cast<CrimsonModMenuRegisterFn>(GetProcAddress(host, "CrimsonModMenu_Register"));
        api.unregister_mod = reinterpret_cast<CrimsonModMenuUnregisterFn>(GetProcAddress(host, "CrimsonModMenu_Unregister"));
        api.refresh_tab = reinterpret_cast<CrimsonModMenuRefreshTabFn>(GetProcAddress(host, "CrimsonModMenu_RefreshTab"));
        api.refresh_mod_list = reinterpret_cast<CrimsonModMenuRefreshModListFn>(GetProcAddress(host, "CrimsonModMenu_RefreshModList"));
        api.set_binding_filter = reinterpret_cast<CrimsonModMenuSetBindingFilterFn>(GetProcAddress(host, "CrimsonModMenu_SetBindingFilter"));
        api.update_item = reinterpret_cast<CrimsonModMenuUpdateItemFn>(GetProcAddress(host, "CrimsonModMenu_UpdateItem"));
        api.create_text_editor = reinterpret_cast<CrimsonModMenuCreateTextEditorFn>(GetProcAddress(host, "CrimsonModMenu_CreateTextEditor"));
        api.destroy_text_editor = reinterpret_cast<CrimsonModMenuDestroyTextEditorFn>(GetProcAddress(host, "CrimsonModMenu_DestroyTextEditor"));
        api.default_text_editor_style = reinterpret_cast<CrimsonModMenuDefaultTextEditorStyleFn>(GetProcAddress(host, "CrimsonModMenu_DefaultTextEditorStyle"));
        api.draw_text_editor = reinterpret_cast<CrimsonModMenuDrawTextEditorFn>(GetProcAddress(host, "CrimsonModMenu_DrawTextEditor"));
        api.get_text_editor_text = reinterpret_cast<CrimsonModMenuGetTextEditorTextFn>(GetProcAddress(host, "CrimsonModMenu_GetTextEditorText"));
        api.set_text_editor_text = reinterpret_cast<CrimsonModMenuSetTextEditorTextFn>(GetProcAddress(host, "CrimsonModMenu_SetTextEditorText"));
        api.focus_text_editor = reinterpret_cast<CrimsonModMenuFocusTextEditorFn>(GetProcAddress(host, "CrimsonModMenu_FocusTextEditor"));
        api.register_button = reinterpret_cast<CrimsonModMenuRegisterButtonFn>(GetProcAddress(host, "CrimsonModMenu_RegisterButton"));
        api.register_item_activated = reinterpret_cast<CrimsonModMenuRegisterItemActivatedFn>(GetProcAddress(host, "CrimsonModMenu_RegisterItemActivated"));
        api.update_tabs = reinterpret_cast<CrimsonModMenuUpdateTabsFn>(GetProcAddress(host, "CrimsonModMenu_UpdateTabs"));
        api.update_tab_content = reinterpret_cast<CrimsonModMenuUpdateTabContentFn>(GetProcAddress(host, "CrimsonModMenu_UpdateTabContent"));
        api.set_section_visible = reinterpret_cast<CrimsonModMenuSetSectionVisibleFn>(GetProcAddress(host, "CrimsonModMenu_SetSectionVisible"));
        api.open_custom_page = reinterpret_cast<CrimsonModMenuOpenCustomPageFn>(GetProcAddress(host, "CrimsonModMenu_OpenCustomPage"));
        api.close_custom_page = reinterpret_cast<CrimsonModMenuCloseCustomPageFn>(GetProcAddress(host, "CrimsonModMenu_CloseCustomPage"));
        api.get_visible_items = reinterpret_cast<CrimsonModMenuGetVisibleItemsFn>(GetProcAddress(host, "CrimsonModMenu_GetVisibleItems"));
        api.is_menu_open = reinterpret_cast<CrimsonModMenuIsMenuOpenFn>(GetProcAddress(host, "CrimsonModMenu_IsMenuOpen"));
        api.register_overlay_layer = reinterpret_cast<CrimsonModMenuRegisterOverlayLayerFn>(GetProcAddress(host, "CrimsonModMenu_RegisterOverlayLayer"));
        api.unregister_overlay_layer = reinterpret_cast<CrimsonModMenuUnregisterOverlayLayerFn>(GetProcAddress(host, "CrimsonModMenu_UnregisterOverlayLayer"));
        api.set_overlay_layer_order = reinterpret_cast<CrimsonModMenuSetOverlayLayerOrderFn>(GetProcAddress(host, "CrimsonModMenu_SetOverlayLayerOrder"));
        api.set_overlay_layer_enabled = reinterpret_cast<CrimsonModMenuSetOverlayLayerEnabledFn>(GetProcAddress(host, "CrimsonModMenu_SetOverlayLayerEnabled"));
        api.draw_text_utf8 = reinterpret_cast<CrimsonModMenuDrawTextUtf8Fn>(GetProcAddress(host, "CrimsonModMenu_DrawTextUtf8"));
        api.draw_text_wide = reinterpret_cast<CrimsonModMenuDrawTextWideFn>(GetProcAddress(host, "CrimsonModMenu_DrawTextWide"));
        api.draw_text_utf8_ex = reinterpret_cast<CrimsonModMenuDrawTextUtf8ExFn>(GetProcAddress(host, "CrimsonModMenu_DrawTextUtf8Ex"));
        api.draw_text_wide_ex = reinterpret_cast<CrimsonModMenuDrawTextWideExFn>(GetProcAddress(host, "CrimsonModMenu_DrawTextWideEx"));
    }
    if (!api.register_mod || !api.unregister_mod) return false;
    out = api;
    return true;
}

// 注册或更新模组，返回宿主是否接受
// Register or update a mod; returns whether the host accepted it
inline bool Register(const CrimsonModRegistration* reg) {
    if (!reg) return false;
    auto fn = detail::Resolve(&CrimsonModMenuApiV1::register_mod, "CrimsonModMenu_Register");
    return fn ? (fn(reg) != 0) : false;
}

// 注销指定模组
// Unregister the given mod
inline bool Unregister(const char* mod_id) {
    if (!mod_id) return false;
    auto fn = detail::Resolve(&CrimsonModMenuApiV1::unregister_mod, "CrimsonModMenu_Unregister");
    return fn ? (fn(mod_id) != 0) : false;
}

// 立即刷新指定模组页签（tab_key 为空时刷新页签列表及当前页签）
// Immediately refresh a mod tab (null tab_key refreshes the tab list and current tab)
inline bool RefreshTab(const char* mod_id, const char* tab_key = nullptr) {
    auto fn = detail::Resolve(&CrimsonModMenuApiV1::refresh_tab, "CrimsonModMenu_RefreshTab");
    return fn ? (fn(mod_id, tab_key) != 0) : false;
}

// 立即刷新模组列表信息
// Immediately refresh the mod list info
inline void RefreshModList() {
    auto fn = detail::Resolve(&CrimsonModMenuApiV1::refresh_mod_list, "CrimsonModMenu_RefreshModList");
    if (fn) fn();
}

// 为按钮项注册触发回调
// Register a click callback for a button item
inline bool RegisterButton(const char* mod_id, const char* item_key, CrimsonModButtonCallbackFn cb, void* user_data = nullptr) {
    auto fn = detail::Resolve(&CrimsonModMenuApiV1::register_button, "CrimsonModMenu_RegisterButton");
    return fn ? (fn(mod_id, item_key, cb, user_data) != 0) : false;
}

// 为设置项注册激活事件回调
// Register an activation callback for a setting item
inline bool RegisterItemActivated(const char* mod_id, const char* item_key, CrimsonModItemActivatedFn cb, void* user_data = nullptr) {
    auto fn = detail::Resolve(&CrimsonModMenuApiV1::register_item_activated, "CrimsonModMenu_RegisterItemActivated");
    return fn ? (fn(mod_id, item_key, cb, user_data) != 0) : false;
}

// 标记页签列表需要更新（仅当前模组且菜单打开时才刷新）
// Mark the tab list as needing an update (applied only for the current mod while the menu is open)
inline bool UpdateTabs(const char* mod_id) {
    auto fn = detail::Resolve(&CrimsonModMenuApiV1::update_tabs, "CrimsonModMenu_UpdateTabs");
    return fn ? (fn(mod_id) != 0) : false;
}

// 实时更新任意页签的分组与内容（非当前页或菜单未打开时不触发渲染）
// Update any tab's sections and content at runtime (no render unless it is the current tab with menu open)
inline bool UpdateTabContent(const char* mod_id, const char* tab_key, const CrimsonModTabContent* new_content = nullptr) {
    auto fn = detail::Resolve(&CrimsonModMenuApiV1::update_tab_content, "CrimsonModMenu_UpdateTabContent");
    return fn ? (fn(mod_id, tab_key, new_content) != 0) : false;
}

// 实时设置配置分组可见性
// Set a section's visibility at runtime
inline bool SetSectionVisible(const char* mod_id, const char* tab_key, const char* section_key, bool visible) {
    auto fn = detail::Resolve(&CrimsonModMenuApiV1::set_section_visible, "CrimsonModMenu_SetSectionVisible");
    return fn ? (fn(mod_id, tab_key, section_key, visible ? 1 : 0) != 0) : false;
}

// 打开第三层模组完全自绘页面（完整接管键盘/手柄/鼠标生命周期）
// Open a third-level fully custom page (takes over the full keyboard/gamepad/mouse lifecycle)
inline bool OpenCustomPage(const char* mod_id, const char* page_id, const CrimsonModCustomPageCallbacks* callbacks, void* user_data = nullptr) {
    auto fn = detail::Resolve(&CrimsonModMenuApiV1::open_custom_page, "CrimsonModMenu_OpenCustomPage");
    return fn ? (fn(mod_id, page_id, callbacks, user_data) != 0) : false;
}

// 自绘文本框的持久句柄包装，析构自动释放；在宿主渲染线程创建与使用。
// Persistent custom text-field handle wrapper with automatic destruction; create and use on the host render thread.
class TextEditor {
public:
    TextEditor(const char* initial = "", uint32_t maxBytes = 4096, bool multiline = false) {
        if (auto fn = detail::Resolve(&CrimsonModMenuApiV1::create_text_editor, "CrimsonModMenu_CreateTextEditor")) handle_ = fn(initial, maxBytes, multiline);
    }
    ~TextEditor() { if (auto fn = detail::Resolve(&CrimsonModMenuApiV1::destroy_text_editor, "CrimsonModMenu_DestroyTextEditor")) fn(handle_); }
    TextEditor(const TextEditor&) = delete;
    TextEditor& operator=(const TextEditor&) = delete;
    TextEditor(TextEditor&& other) noexcept : handle_(other.handle_) { other.handle_ = 0; }
    uint32_t Draw(void* target, float x, float y, float width, float height, const CrimsonTextEditorStyle* style = nullptr) {
        auto fn = detail::Resolve(&CrimsonModMenuApiV1::draw_text_editor, "CrimsonModMenu_DrawTextEditor");
        return fn ? fn(handle_, target, x, y, width, height, style) : 0;
    }
    std::string GetText() const {
        auto fn = detail::Resolve(&CrimsonModMenuApiV1::get_text_editor_text, "CrimsonModMenu_GetTextEditorText");
        const auto count = fn ? fn(handle_, nullptr, 0) : 0;
        if (!count) return {};
        std::string text(count, '\0');
        fn(handle_, text.data(), count); text.pop_back(); return text;
    }
    bool SetText(const char* text) {
        auto fn = detail::Resolve(&CrimsonModMenuApiV1::set_text_editor_text, "CrimsonModMenu_SetTextEditorText");
        return fn && fn(handle_, text);
    }
    bool Focus() {
        auto fn = detail::Resolve(&CrimsonModMenuApiV1::focus_text_editor, "CrimsonModMenu_FocusTextEditor");
        return fn && fn(handle_);
    }
    static CrimsonTextEditorStyle DefaultStyle() {
        CrimsonTextEditorStyle style{};
        if (auto fn = detail::Resolve(&CrimsonModMenuApiV1::default_text_editor_style, "CrimsonModMenu_DefaultTextEditorStyle")) fn(&style);
        return style;
    }
private:
    CrimsonTextEditorHandle handle_ = 0;
};

// 关闭第三层自定义页面，返回设置页
// Close the third-level custom page and return to the settings page
inline bool CloseCustomPage(const char* mod_id) {
    auto fn = detail::Resolve(&CrimsonModMenuApiV1::close_custom_page, "CrimsonModMenu_CloseCustomPage");
    return fn ? (fn(mod_id) != 0) : false;
}

// 查询当前屏幕上实际可见的配置项列表
// Query the setting items actually visible on screen right now
inline bool GetVisibleItems(const char* mod_id, CrimsonVisibleItemInfo* out_items, uint32_t max_count, uint32_t* out_total_count) {
    auto fn = detail::Resolve(&CrimsonModMenuApiV1::get_visible_items, "CrimsonModMenu_GetVisibleItems");
    return fn ? (fn(mod_id, out_items, max_count, out_total_count) != 0) : false;
}

// 查询模组菜单当前是否处于打开状态
// Query whether the mod menu is currently open
inline bool IsMenuOpen() {
    auto fn = detail::Resolve(&CrimsonModMenuApiV1::is_menu_open, "CrimsonModMenu_IsMenuOpen");
    return fn ? (fn() != 0) : false;
}

// 注册游戏叠加层绘制层（每帧直接绘制到游戏画面，不接管输入）
// Register a game overlay layer (drawn onto the game frame every frame, no input capture)
inline bool RegisterOverlayLayer(const char* mod_id, const char* layer_id, const char* display_name, int32_t z_order, CrimsonModOverlayRenderFn render_fn, void* user_data = nullptr) {
    auto fn = detail::Resolve(&CrimsonModMenuApiV1::register_overlay_layer, "CrimsonModMenu_RegisterOverlayLayer");
    return fn ? (fn(mod_id, layer_id, display_name, z_order, render_fn, user_data) != 0) : false;
}

// 注销指定的叠加层
// Unregister the given overlay layer
inline bool UnregisterOverlayLayer(const char* mod_id, const char* layer_id) {
    auto fn = detail::Resolve(&CrimsonModMenuApiV1::unregister_overlay_layer, "CrimsonModMenu_UnregisterOverlayLayer");
    return fn ? (fn(mod_id, layer_id) != 0) : false;
}

// 调整叠加层的 z 序（Mod Menu 自身始终在最顶层）
// Change an overlay layer's z-order (the Mod Menu itself always stays on top)
inline bool SetOverlayLayerOrder(const char* mod_id, const char* layer_id, int32_t z_order) {
    auto fn = detail::Resolve(&CrimsonModMenuApiV1::set_overlay_layer_order, "CrimsonModMenu_SetOverlayLayerOrder");
    return fn ? (fn(mod_id, layer_id, z_order) != 0) : false;
}

// 启用或禁用指定的叠加层
// Enable or disable the given overlay layer
inline bool SetOverlayLayerEnabled(const char* mod_id, const char* layer_id, bool enabled) {
    auto fn = detail::Resolve(&CrimsonModMenuApiV1::set_overlay_layer_enabled, "CrimsonModMenu_SetOverlayLayerEnabled");
    return fn ? (fn(mod_id, layer_id, enabled ? 1 : 0) != 0) : false;
}

// 配置按键类别与黑白名单；独立接口不会改变已发布设置项的二进制布局。
// Configure binding categories and allow/deny lists without changing the published setting-item binary layout.
inline bool SetBindingFilter(const char* mod_id, const char* tab_key, const char* item_key, const CrimsonBindingFilter* filter) {
    auto fn=detail::Resolve(&CrimsonModMenuApiV1::set_binding_filter, "CrimsonModMenu_SetBindingFilter");
    return fn && fn(mod_id,tab_key,item_key,filter)!=0;
}

// 实时彻底更新设置项的完整数据（类型、值、约束、标题、说明、可见性与只读等）
// Thoroughly update a setting item's complete data at runtime (type, value, constraints, title, description, visibility, etc.)
inline bool UpdateItem(const char* mod_id, const char* tab_key, const char* item_key, const CrimsonModSettingItem& new_item) {
    auto fn = detail::Resolve(&CrimsonModMenuApiV1::update_item, "CrimsonModMenu_UpdateItem");
    return fn ? (fn(mod_id, tab_key, item_key, &new_item) != 0) : false;
}

// 在叠加层上使用游戏原生字体绘制 UTF-8 文本（支持自定义字号、颜色、原生阴影开关、对齐方式与自定义字体族）
// Render UTF-8 text on the overlay using the game's native font (supports custom size, color, shadow toggle, alignment, and custom font family)
inline bool DrawText(void* d2d1_render_target, const char* text_utf8, float x, float y, float width, float height,
                     float font_size = 18.0f, const CrimsonColorRGBA* color = nullptr, bool shadowed = true,
                     int align = 0, int valign = 1, const wchar_t* custom_font = nullptr) {
    CrimsonDrawTextParams params{};
    params.font_size = font_size;
    params.color = color;
    params.shadowed = shadowed ? 1 : 0;
    params.text_alignment = align;
    params.paragraph_alignment = valign;
    params.custom_font_family = custom_font;
    auto fnEx = detail::Resolve(&CrimsonModMenuApiV1::draw_text_utf8_ex, "CrimsonModMenu_DrawTextUtf8Ex");
    if (fnEx) return fnEx(d2d1_render_target, text_utf8, x, y, width, height, &params) != 0;
    auto fn = detail::Resolve(&CrimsonModMenuApiV1::draw_text_utf8, "CrimsonModMenu_DrawTextUtf8");
    return fn ? (fn(d2d1_render_target, text_utf8, x, y, width, height, font_size, color, shadowed ? 1 : 0) != 0) : false;
}

// 在叠加层上使用游戏原生字体绘制宽字符文本（支持自定义字号、颜色、原生阴影开关、对齐方式与自定义字体族）
// Render wide-character text on the overlay using the game's native font (supports custom size, color, shadow toggle, alignment, and custom font family)
inline bool DrawText(void* d2d1_render_target, const wchar_t* text_wide, float x, float y, float width, float height,
                     float font_size = 18.0f, const CrimsonColorRGBA* color = nullptr, bool shadowed = true,
                     int align = 0, int valign = 1, const wchar_t* custom_font = nullptr) {
    CrimsonDrawTextParams params{};
    params.font_size = font_size;
    params.color = color;
    params.shadowed = shadowed ? 1 : 0;
    params.text_alignment = align;
    params.paragraph_alignment = valign;
    params.custom_font_family = custom_font;
    auto fnEx = detail::Resolve(&CrimsonModMenuApiV1::draw_text_wide_ex, "CrimsonModMenu_DrawTextWideEx");
    if (fnEx) return fnEx(d2d1_render_target, text_wide, x, y, width, height, &params) != 0;
    auto fn = detail::Resolve(&CrimsonModMenuApiV1::draw_text_wide, "CrimsonModMenu_DrawTextWide");
    return fn ? (fn(d2d1_render_target, text_wide, x, y, width, height, font_size, color, shadowed ? 1 : 0) != 0) : false;
}

// 通过扩展参数结构体在叠加层上绘制 UTF-8 文本
// Render UTF-8 text on the overlay using the extended parameter struct
inline bool DrawText(void* d2d1_render_target, const char* text_utf8, float x, float y, float width, float height, const CrimsonDrawTextParams& params) {
    auto fn = detail::Resolve(&CrimsonModMenuApiV1::draw_text_utf8_ex, "CrimsonModMenu_DrawTextUtf8Ex");
    return fn ? (fn(d2d1_render_target, text_utf8, x, y, width, height, &params) != 0) : false;
}

// 通过扩展参数结构体在叠加层上绘制宽字符文本
// Render wide-character text on the overlay using the extended parameter struct
inline bool DrawText(void* d2d1_render_target, const wchar_t* text_wide, float x, float y, float width, float height, const CrimsonDrawTextParams& params) {
    auto fn = detail::Resolve(&CrimsonModMenuApiV1::draw_text_wide_ex, "CrimsonModMenu_DrawTextWideEx");
    return fn ? (fn(d2d1_render_target, text_wide, x, y, width, height, &params) != 0) : false;
}

// v1 客户端命名空间结束。
// End of the v1 client namespace.
}
