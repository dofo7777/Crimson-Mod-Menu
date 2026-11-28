#include "overlay/ui/cmm_ui_controller.h"
#include "overlay/cmm_overlay_input.h"
#include "mod_discovery/cmm_registry.h"

#include <cstdio>
#include <string>
#include <vector>

namespace cmm::ui {
// 直接驱动控制器的延迟操作入口，验证页面变化后的目标身份。
// Drive the controller's deferred-action entry points directly to verify target identity after page changes.
struct DeferredTargetTestAccess {
    static void Rebuild(UiController& c) { c.RebuildModel("eng"); }
    static void Activate(UiController& c, std::size_t row) {
        c.m_model.selectedRowIndex = row;
        c.ActivateRow(c.m_model.rows[row]);
    }
    static void OpenFile(UiController& c, std::size_t row) { c.OpenFileBrowserForRow(c.m_model.rows[row]); }
    static void CommitPath(UiController& c, const std::string& path) { c.CommitFileBrowserPath(path); }
    static void CommitText(UiController& c) { c.CommitTextEdit(); }
    static void Confirm(UiController& c) { c.ExecuteConfirmModalChoice(0); }
};
}

namespace {

// 0 = 初始页面，1 = 目标被移除且其他条目占据相同下标，2 = 目标仍在但换了位置
// 0 = initial page, 1 = targets removed with other items taking their indices, 2 = targets still present at other indices
int g_phase = 0;
std::vector<std::string> g_clicked;
int g_changed = 0;
bool g_unregisterOther = false;
bool g_unregisterSelf = false;

CrimsonModSettingItem MakeItem(const char* key, CrimsonControlType type) {
    CrimsonModSettingItem item{};
    item.key = key;
    item.title = key;
    item.control_type = type;
    item.constraints.max_length = 64;
    const bool text = type == CRIMSON_CONTROL_TEXT || type == CRIMSON_CONTROL_FILE_PATH;
    item.default_value.type = item.current_value.type = text ? CRIMSON_VALUE_STRING :
        type == CRIMSON_CONTROL_TOGGLE ? CRIMSON_VALUE_BOOL : CRIMSON_VALUE_NONE;
    if (text) item.default_value.str_val = item.current_value.str_val = "";
    return item;
}

int GetContent(const char*, const char*, CrimsonModTabContent* out, void*) {
    static std::vector<CrimsonModSettingItem> items;
    static CrimsonModSection section{};
    CrimsonModSettingItem danger = MakeItem("danger", CRIMSON_CONTROL_BUTTON);
    danger.constraints.confirm_message = "Delete?";
    if (g_phase == 0) {
        items = {MakeItem("name", CRIMSON_CONTROL_TEXT), MakeItem("path", CRIMSON_CONTROL_FILE_PATH), danger,
                 MakeItem("flag", CRIMSON_CONTROL_TOGGLE)};
    } else if (g_phase == 1) {
        items = {MakeItem("flag", CRIMSON_CONTROL_TOGGLE), MakeItem("note", CRIMSON_CONTROL_TEXT),
                 MakeItem("other", CRIMSON_CONTROL_BUTTON)};
    } else {
        items = {MakeItem("flag", CRIMSON_CONTROL_TOGGLE), danger, MakeItem("path", CRIMSON_CONTROL_FILE_PATH),
                 MakeItem("name", CRIMSON_CONTROL_TEXT)};
    }
    section.key = "main";
    section.title = "";
    section.items = items.data();
    section.item_count = static_cast<std::uint32_t>(items.size());
    out->sections = &section;
    out->section_count = 1;
    return 1;
}

int GetTabs(const char*, CrimsonModTabList* out, void*) {
    static CrimsonModTabDescriptor tab{"page", "Page"};
    out->tabs = &tab;
    out->tab_count = 1;
    return 1;
}

// 第二个模组在加载页面内容的回调里注销其他模组或自身，模拟回调期间的列表收缩。
// The second mod unregisters another mod or itself from its content callback, simulating the list shrinking mid-callback.
int GetShrinkingContent(const char* tab, const char* lang, CrimsonModTabContent* out, void* user) {
    if (g_unregisterOther) cmm::ModRegistry::Instance().UnregisterMod("cmm_deferred_a");
    if (g_unregisterSelf) cmm::ModRegistry::Instance().UnregisterMod("cmm_deferred_b");
    return GetContent(tab, lang, out, user);
}

void OnButton(const char*, const char* item, void*) { g_clicked.emplace_back(item); }
void OnChanged(const char*, const char*, const CrimsonSettingValue*, void*) { ++g_changed; }

bool Register(const char* id, CrimsonModGetTabContentFn content) {
    CrimsonModRegistration registration{};
    registration.abi_version = CRIMSON_MOD_SETTINGS_ABI_VERSION;
    registration.struct_size = sizeof(registration);
    registration.mod_id = id;
    registration.fallback_name = id;
    registration.get_tabs = GetTabs;
    registration.get_tab_content = content;
    registration.on_button_clicked = OnButton;
    registration.on_setting_changed = OnChanged;
    return cmm::ModRegistry::Instance().RegisterMod(&registration);
}

const cmm::RegisteredItem* FindItem(const std::vector<cmm::RegisteredMod>& mods, const std::string& key) {
    for (const auto& mod : mods)
        for (const auto& tab : mod.tabs)
            for (const auto& sec : tab.sections)
                for (const auto& item : sec.items)
                    if (item.key == key) return &item;
    return nullptr;
}

std::size_t RowOf(const cmm::ui::UiModel& model, const std::string& key) {
    for (std::size_t i = 0; i < model.rows.size(); ++i)
        if (model.rows[i].item.key == key) return i;
    return SIZE_MAX;
}

}

// 延迟 UI 操作（文本编辑、确认弹窗、文件浏览器）在页面变化后只作用于原目标，目标消失时取消。
// Deferred UI actions (text edit, confirm modal, file browser) act only on their original target after page changes and cancel when it vanished.
int TestDeferredUiTargetIdentity() {
    using namespace cmm;
    using namespace cmm::ui;
#define DEFER_CHECK(condition) do { if (!(condition)) { std::fprintf(stderr, "Deferred target check failed at %d: %s\n", __LINE__, #condition); return 1; } } while (false)
    auto& registry = ModRegistry::Instance();
    auto& input = OverlayInput::Instance();
    registry.Clear();
    input.Reset();
    struct Cleanup { ~Cleanup() { ModRegistry::Instance().Clear(); OverlayInput::Instance().Reset(); OverlayInput::Instance().SetTextEditing(false, false); } } cleanup;
    DEFER_CHECK(Register("cmm_deferred", GetContent));

    UiController controller;
    auto& model = controller.TestModel();
    const auto setPhase = [&](int phase) {
        g_phase = phase;
        registry.RefreshTab("cmm_deferred", "page");
        DeferredTargetTestAccess::Rebuild(controller);
    };
    const auto openPage = [&] {
        g_phase = 0;
        g_clicked.clear();
        g_changed = 0;
        model.inDetail = true;
        model.activeModId = "cmm_deferred";
        model.activeTabIndex = 0;
        registry.RefreshTab("cmm_deferred", "page");
        DeferredTargetTestAccess::Rebuild(controller);
        return model.rows.size() == 4;
    };

    // 文本编辑期间目标被移除、开关落到同一下标：编辑被取消，开关与新文本项都不被改写。
    // The edited item is removed and a toggle takes its index: the edit is cancelled and neither the toggle nor the new text item is written.
    DEFER_CHECK(openPage());
    DeferredTargetTestAccess::Activate(controller, RowOf(model, "name"));
    DEFER_CHECK(model.isEditingText && model.editingRowIndex == RowOf(model, "name"));
    model.Editor().text = "hello";
    setPhase(1);
    DEFER_CHECK(!model.isEditingText && model.editingRowIndex == SIZE_MAX);
    DeferredTargetTestAccess::CommitText(controller);
    {
        const auto mods = registry.GetModsSnapshot();
        const auto* flag = FindItem(mods, "flag");
        const auto* note = FindItem(mods, "note");
        DEFER_CHECK(flag && flag->current_value.type == CRIMSON_VALUE_BOOL && !flag->current_value.bool_val);
        DEFER_CHECK(note && note->current_value.str_val.empty());
        DEFER_CHECK(g_changed == 0);
    }

    // 目标只是换了位置：编辑行按键跟随，提交写入原目标。
    // The target merely moved: the editing row follows it by key and the commit writes to the original item.
    DEFER_CHECK(openPage());
    DeferredTargetTestAccess::Activate(controller, RowOf(model, "name"));
    model.Editor().text = "moved";
    setPhase(2);
    DEFER_CHECK(model.isEditingText && model.editingRowIndex == RowOf(model, "name") && model.editingRowIndex == 3);
    DeferredTargetTestAccess::CommitText(controller);
    {
        const auto mods = registry.GetModsSnapshot();
        DEFER_CHECK(FindItem(mods, "name")->current_value.str_val == "moved");
        DEFER_CHECK(FindItem(mods, "flag")->current_value.type == CRIMSON_VALUE_BOOL);
    }

    // 确认弹窗期间按钮被移除、另一个按钮落到同一下标：确认被取消，不触发任何按钮。
    // The confirmed button is removed and another button takes its index: confirming is cancelled and no button fires.
    DEFER_CHECK(openPage());
    DeferredTargetTestAccess::Activate(controller, RowOf(model, "danger"));
    DEFER_CHECK(model.confirmModal.active && g_clicked.empty());
    setPhase(1);
    DeferredTargetTestAccess::Confirm(controller);
    DEFER_CHECK(!model.confirmModal.active && g_clicked.empty());

    // 按钮只是换了位置：确认仍触发原按钮一次。
    // The button merely moved: confirming still fires the original button once.
    DEFER_CHECK(openPage());
    DeferredTargetTestAccess::Activate(controller, RowOf(model, "danger"));
    setPhase(2);
    DeferredTargetTestAccess::Confirm(controller);
    DEFER_CHECK(g_clicked.size() == 1 && g_clicked[0] == "danger");

    // 文件浏览期间路径项被移除、文本项落到同一下标：浏览器关闭，文本项不被改写。
    // The file-path item is removed while browsing and a text item takes its index: the browser closes and the text item is untouched.
    DEFER_CHECK(openPage());
    DeferredTargetTestAccess::OpenFile(controller, RowOf(model, "path"));
    DEFER_CHECK(model.fileBrowser.active);
    setPhase(1);
    DeferredTargetTestAccess::CommitPath(controller, "C:\\cmm_deferred_target.txt");
    DEFER_CHECK(!model.fileBrowser.active);
    DEFER_CHECK(FindItem(registry.GetModsSnapshot(), "note")->current_value.str_val.empty());
    DEFER_CHECK(g_changed == 0);

    // 注册表本身：非文本控件拒绝文本写入，期望键不符时拒绝所有按下标的修改。
    // Registry itself: non-text controls reject text writes, and mismatched expected keys reject every index-based mutation.
    DEFER_CHECK(openPage());
    DEFER_CHECK(!registry.SetItemTextValue(0, 0, 0, 3, "corrupt"));
    DEFER_CHECK(!registry.SetItemTextValue(0, 0, 0, 2, "corrupt"));
    DEFER_CHECK(FindItem(registry.GetModsSnapshot(), "flag")->current_value.type == CRIMSON_VALUE_BOOL);
    DEFER_CHECK(!registry.SetItemTextValue(0, 0, 0, 0, "x", "cmm_deferred", "page", "path"));
    DEFER_CHECK(registry.SetItemTextValue(0, 0, 0, 0, "x", "cmm_deferred", "page", "name"));
    DEFER_CHECK(!registry.NotifyItemActivated(0, 0, 0, 0, "cmm_deferred", "page", "flag"));
    DEFER_CHECK(!registry.InteractWithItem(0, 0, 0, 2, 0, nullptr, "cmm_deferred", "page", "other"));
    DEFER_CHECK(!registry.DiscardModChanges(0, "someone_else"));
    DEFER_CHECK(!registry.ResetToDefaults(0, 0, "cmm_deferred", "other_tab"));
    DEFER_CHECK(g_clicked.empty());

    // 页面内容回调注销了排在前面的模组：详情页按 mod_id 重新定位，不越界读取。
    // The content callback unregisters an earlier mod: the detail page re-locates by mod_id without an out-of-bounds read.
    registry.Clear();
    DEFER_CHECK(Register("cmm_deferred_a", GetContent) && Register("cmm_deferred_b", GetShrinkingContent));
    g_phase = 0;
    g_unregisterOther = true;
    model.inDetail = true;
    model.activeModId = "cmm_deferred_b";
    model.activeTabIndex = 0;
    DeferredTargetTestAccess::Rebuild(controller);
    g_unregisterOther = false;
    DEFER_CHECK(registry.GetModsSnapshot().size() == 1);
    DEFER_CHECK(model.inDetail && model.activeModIndex == 0 && model.rows.size() == 4);
    for (const auto& row : model.rows) DEFER_CHECK(row.mod_id == "cmm_deferred_b");

    // 回调注销自身：退出详情页。
    // The callback unregisters its own mod: leave the detail page.
    g_unregisterSelf = true;
    registry.RefreshTab("cmm_deferred_b", "page");
    DeferredTargetTestAccess::Rebuild(controller);
    g_unregisterSelf = false;
    DEFER_CHECK(registry.GetModsSnapshot().empty() && !model.inDetail && model.rows.empty());

    std::printf("[PASS] TestDeferredUiTargetIdentity\n");
    return 0;
#undef DEFER_CHECK
}
