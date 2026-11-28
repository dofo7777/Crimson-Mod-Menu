// v1 适配器只通过函数表对外暴露操作；内部状态由共享服务管理。
// The v1 adapter exposes operations only through its table; shared services own internal state.
#include "crimson_mod_menu_api_v1.h"
#include "cmm_api_versions.h"
#include "cmm_api_guard.h"
#include "mod_discovery/cmm_registry.h"
#include "core/cmm_log.h"
#include "overlay/cmm_overlay.h"
#include "overlay/cmm_overlay_text.h"
#include "overlay/ui/cmm_external_text_editor.h"
#include <cstring>

namespace {

// C API：注册 Mod，成功返回 1
// C API: register a mod, returns 1 on success
int Register(const CrimsonModRegistration* reg) {
    return cmm::api::Guarded("Register", 0, [&] {
        if (!cmm::ModRegistry::Instance().RegisterMod(reg)) return 0;
        cmm::LogInfo("Registered mod id='%s' version='%s' homepage=%u",
                     reg->mod_id ? reg->mod_id : "?",
                     reg->mod_version ? reg->mod_version : "?",
                     static_cast<unsigned>(reg->has_homepage));
        return 1;
    });
}

// C API：注销 Mod
// C API: unregister a mod
int Unregister(const char* mod_id) {
    if (!mod_id || !mod_id[0]) return 0;
    return cmm::api::Guarded("Unregister", 0, [&] {
        const bool ok = cmm::ModRegistry::Instance().UnregisterMod(mod_id);
        if (ok) cmm::LogInfo("Unregistered mod id='%s'", mod_id);
        return ok ? 1 : 0;
    });
}

// C API：设置按键过滤策略；不改变旧设置项结构的布局。
// C API: set binding filters without changing the legacy setting-item layout.
int SetBindingFilter(const char* mod_id,const char* tab_key,const char* item_key,const CrimsonBindingFilter* filter) {
    if (!mod_id || !item_key) return 0;
    return cmm::api::Guarded("SetBindingFilter", 0, [&] { return cmm::ModRegistry::Instance().SetBindingFilter(mod_id,tab_key ? tab_key : "",item_key,filter) ? 1 : 0; });
}

// C API：运行时替换设置项的完整数据。
// C API: replace a setting item's complete data at runtime.
int UpdateItem(const char* mod_id, const char* tab_key, const char* item_key, const CrimsonModSettingItem* new_item) {
    if (!mod_id || !item_key || !new_item) return 0;
    return cmm::api::Guarded("UpdateItem", 0, [&] { return cmm::ModRegistry::Instance().UpdateItem(mod_id, tab_key ? tab_key : "", item_key, *new_item) ? 1 : 0; });
}

// C API：直接更新页签内容（new_content 可为 NULL，表示使缓存失效）
// C API: update tab content directly (NULL new_content invalidates the cache)
int UpdateTabContent(const char* mod_id, const char* tab_key, const CrimsonModTabContent* new_content) {
    if (!mod_id || !mod_id[0] || !tab_key || !tab_key[0]) return 0;
    return cmm::api::Guarded("UpdateTabContent", 0, [&] { return cmm::ModRegistry::Instance().UpdateTabContent(mod_id, tab_key, new_content) ? 1 : 0; });
}

// C API：设置分区可见性
// C API: set section visibility
int SetSectionVisible(const char* mod_id, const char* tab_key, const char* section_key, int visible) {
    if (!mod_id || !section_key) return 0;
    return cmm::api::Guarded("SetSectionVisible", 0, [&] { return cmm::ModRegistry::Instance().SetSectionVisible(mod_id, tab_key ? tab_key : "", section_key, visible != 0) ? 1 : 0; });
}

// C API：打开自定义页面
// C API: open a custom page
int OpenCustomPage(const char* mod_id, const char* page_id, const CrimsonModCustomPageCallbacks* callbacks, void* user_data) {
    if (!mod_id || !page_id || !callbacks) return 0;
    return cmm::api::Guarded("OpenCustomPage", 0, [&] { return cmm::ModRegistry::Instance().OpenCustomPage(mod_id, page_id, callbacks, user_data) ? 1 : 0; });
}

// C API：关闭自定义页面（mod_id 传 NULL 表示无条件关闭）
// C API: close the custom page (NULL mod_id closes unconditionally)
int CloseCustomPage(const char* mod_id) {
    return cmm::api::Guarded("CloseCustomPage", 0, [&] { return cmm::ModRegistry::Instance().CloseCustomPage(mod_id ? mod_id : "") ? 1 : 0; });
}

// C API：查询当前屏幕上可见的条目列表
// C API: query the items currently visible on screen
int GetVisibleItems(const char* mod_id, CrimsonVisibleItemInfo* out_items, uint32_t max_count, uint32_t* out_total_count) {
    if (!mod_id || !mod_id[0]) return 0;
    return cmm::api::Guarded("GetVisibleItems", 0, [&] { return cmm::ModRegistry::Instance().GetVisibleItems(mod_id, out_items, max_count, out_total_count) ? 1 : 0; });
}

// C API：查询 Mod Menu 是否处于打开状态。
// C API: query whether the Mod Menu is currently open.
int IsMenuOpen(void) {
    return cmm::api::Guarded("IsMenuOpen", 0, [&] { return cmm::Overlay::Instance().IsOpen() ? 1 : 0; });
}

CrimsonTextEditorHandle CreateTextEditor(const char* initial_utf8, uint32_t max_bytes, int multiline) {
    return cmm::api::Guarded("CreateTextEditor", CrimsonTextEditorHandle{}, [&] { return cmm::ui::CreateTextEditor(initial_utf8, max_bytes, multiline); });
}

void DestroyTextEditor(CrimsonTextEditorHandle editor) {
    cmm::api::GuardedVoid("DestroyTextEditor", [&] { cmm::ui::DestroyTextEditor(editor); });
}

void DefaultTextEditorStyle(CrimsonTextEditorStyle* style) {
    cmm::api::GuardedVoid("DefaultTextEditorStyle", [&] { cmm::ui::DefaultTextEditorStyle(style); });
}

uint32_t DrawTextEditor(CrimsonTextEditorHandle editor, void* d2d1_render_target, float x, float y, float width, float height, const CrimsonTextEditorStyle* style) {
    return cmm::api::Guarded("DrawTextEditor", uint32_t{0}, [&] { return cmm::ui::DrawTextEditor(editor, d2d1_render_target, x, y, width, height, style); });
}

uint32_t GetTextEditorText(CrimsonTextEditorHandle editor, char* buffer, uint32_t capacity) {
    return cmm::api::Guarded("GetTextEditorText", uint32_t{0}, [&] { return cmm::ui::GetTextEditorText(editor, buffer, capacity); });
}

int SetTextEditorText(CrimsonTextEditorHandle editor, const char* text_utf8) {
    return cmm::api::Guarded("SetTextEditorText", 0, [&] { return cmm::ui::SetTextEditorText(editor, text_utf8); });
}

int FocusTextEditor(CrimsonTextEditorHandle editor) {
    return cmm::api::Guarded("FocusTextEditor", 0, [&] { return cmm::ui::FocusTextEditor(editor); });
}

int DrawTextUtf8(void* d2d1_render_target, const char* text_utf8, float x, float y, float width, float height, const CrimsonDrawTextParams* params) {
    return cmm::api::Guarded("DrawTextUtf8", 0, [&] { return cmm::DrawTextUtf8Ex(d2d1_render_target, text_utf8, x, y, width, height, params); });
}

int DrawTextWide(void* d2d1_render_target, const wchar_t* text_wide, float x, float y, float width, float height, const CrimsonDrawTextParams* params) {
    return cmm::api::Guarded("DrawTextWide", 0, [&] { return cmm::DrawTextWideEx(d2d1_render_target, text_wide, x, y, width, height, params); });
}

int RefreshImpl(const char* mod_id, const char* tab_key, CrimsonRefreshScope scope) {
    auto& registry = cmm::ModRegistry::Instance();
    if (scope == CRIMSON_REFRESH_MOD_LIST) {
        if ((mod_id && *mod_id) || (tab_key && *tab_key)) return 0;
        registry.RefreshModList();
        return 1;
    }
    if (!mod_id || !*mod_id) return 0;
    switch (scope) {
        case CRIMSON_REFRESH_MOD: return (!tab_key || !*tab_key) && registry.RefreshTab(mod_id, "");
        case CRIMSON_REFRESH_TABS: return (!tab_key || !*tab_key) && registry.UpdateTabs(mod_id);
        case CRIMSON_REFRESH_TAB: return tab_key && *tab_key && (registry.RefreshTab(mod_id, tab_key) || registry.UpdateTabContent(mod_id, tab_key, nullptr));
        default: return 0;
    }
}

int Refresh(const char* mod_id, const char* tab_key, CrimsonRefreshScope scope) {
    return cmm::api::Guarded("Refresh", 0, [&] { return RefreshImpl(mod_id, tab_key, scope); });
}

int SetItemCallbacks(const char* mod_id, const char* item_key, const CrimsonItemCallbacks* callbacks) {
    return cmm::api::Guarded("SetItemCallbacks", 0, [&] { return (mod_id && item_key && cmm::ModRegistry::Instance().SetItemCallbacks(mod_id, item_key, callbacks)) ? 1 : 0; });
}

int SetOverlayLayer(const char* mod_id, const char* layer_id, const CrimsonOverlayLayer* layer) {
    return cmm::api::Guarded("SetOverlayLayer", 0, [&] { return (mod_id && layer_id && cmm::ModRegistry::Instance().SetOverlayLayer(mod_id, layer_id, layer)) ? 1 : 0; });
}

CrimsonDialogHandle ShowDialog(const char* mod_id, const CrimsonDialogOptions* options) {
    return cmm::api::Guarded("ShowDialog", CrimsonDialogHandle{}, [&] { return mod_id && options ? cmm::ModRegistry::Instance().ShowDialog(mod_id, *options) : 0; });
}

int CloseDialog(const char* mod_id, CrimsonDialogHandle dialog) {
    return cmm::api::Guarded("CloseDialog", 0, [&] { return (mod_id && cmm::ModRegistry::Instance().CloseDialog(mod_id, dialog)) ? 1 : 0; });
}

const CrimsonModMenuApiV1 kApiV1 = {
    CRIMSON_MOD_MENU_API_VERSION_1,
    sizeof(CrimsonModMenuApiV1),
    &Register,
    &Unregister,
    &SetBindingFilter,
    &UpdateItem,
    &CreateTextEditor,
    &DestroyTextEditor,
    &DefaultTextEditorStyle,
    &DrawTextEditor,
    &GetTextEditorText,
    &SetTextEditorText,
    &FocusTextEditor,
    &UpdateTabContent,
    &SetSectionVisible,
    &OpenCustomPage,
    &CloseCustomPage,
    &GetVisibleItems,
    &IsMenuOpen,
    &DrawTextUtf8,
    &DrawTextWide,
    &Refresh,
    &SetItemCallbacks,
    &SetOverlayLayer,
    &ShowDialog,
    &CloseDialog,
};
}

namespace cmm::api {
int CopyV1(void* out_api, std::uint32_t out_size) {
    if (!out_api || out_size < sizeof(kApiV1)) return 0;
    std::memcpy(out_api, &kApiV1, sizeof(kApiV1));
    return 1;
}
}
