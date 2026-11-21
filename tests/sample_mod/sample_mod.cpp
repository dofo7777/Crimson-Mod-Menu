// 示例导航模组 DLL：演示 6 个页签、500+ 填充设置项、全部控件类型与动态标题刷新的测试模组
// Sample navigation mod DLL: demo mod exercising 6 tabs, 500+ filler settings, all control types and dynamic title updates
#include "crimson_mod_menu.hpp"

#include <d2d1.h>
#include <d2d1helper.h>
#include <dwrite.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

// 模组示例状态（模拟各设置项的当前值）
// Sample mod state (simulated current values of the settings)
bool g_route_enabled = false;
float g_route_opacity = 0.85f;
int g_route_style = 1;
int g_preset_mode = 0;
int g_scale_num = 100;
std::string g_label = "Crimson";
std::string g_notes = "Line 1\nLine 2";
std::string g_date = "2026-11-21";
std::string g_time = "11:30:00";
std::string g_hotkey = "Pad:196608"; // LT (65536) | RT (131072) 组合键示例
// gamepad LT+RT combo example: 65536 | 131072 = 196608
std::string g_route_hotkey = "Key:0+113"; // 默认 F2（虚拟键码 113 = VK_F2）
// default F2 (virtual-key code 113 = VK_F2)

// 各类回调计数器与路线颜色，供导出函数读取
// Callback counters and route color, exposed via the exported functions
int g_reset_clicked_count = 0;
int g_save_called_count = 0;
int g_button_handler_count = 0;
int g_activated_handler_count = 0;
int g_dynamic_click_count = 0;
int g_transform_click_count = 0;
CrimsonColorRGBA g_route_color = { 255, 210, 146, 255 };

// 新生命周期回调计数器（全量保存快照、自绘行、第三层自绘页面与叠加层）
// New lifecycle callback counters (bulk config save, custom row, 3rd page & overlay)
int g_custom_row_enter_count = 0;
int g_custom_row_exit_count = 0;
int g_custom_row_render_count = 0;
int g_custom_row_input_count = 0;
int g_custom_page_enter_count = 0;
int g_custom_page_exit_count = 0;
int g_custom_page_render_count = 0;
int g_custom_page_input_count = 0;
int g_overlay_render_count = 0;
int g_saved_entries_count = 0;

// 填充虚假设置的状态缓存（按 key 保存，切换页签或语言时保持状态）
// State cache for filler settings (keyed by setting key, persists across tab/language switches)
struct FillerState {
    bool b = false;
    int i = 0;
    float f = 0.5f;
    std::string s;
    CrimsonColorRGBA c{ 249, 213, 152, 255 };
};
std::unordered_map<std::string, FillerState> g_filler_states;

// 判断语言码是否为简体中文
// Check whether the language code means Simplified Chinese
bool IsZhCn(const char* lang) {
    // 兼容 zho-cn 与 zh-cn 两种写法
    // Accept both "zho-cn" and "zh-cn"
    return lang && (std::strcmp(lang, "zho-cn") == 0 || std::strcmp(lang, "zh-cn") == 0);
}

// 导出回调：按语言返回模组名称与描述
// Exported callback: returns the localized mod name and description
int SampleGetModInfo(const char* lang_code, CrimsonModInfo* out_info, void*) {
    if (!out_info) return 0;
    if (IsZhCn(lang_code)) {
        out_info->mod_name = "示例导航模组";
        out_info->mod_description = "演示按需懒加载、6页签 500+ 设置项、全控件类型与动态选项标题的模组示例。";
    } else {
        out_info->mod_name = "Sample Navigation Mod";
        out_info->mod_description = "Demonstrates lazy-loaded 6 tabs, 500+ settings, all control types, and dynamic titles.";
    }
    return 1;
}

// 导出回调：按语言返回主页标题与摘要
// Exported callback: returns the localized homepage title and summary
int SampleGetHomepage(const char* lang_code, CrimsonModHomepage* out_hp, void*) {
    if (!out_hp) return 0;
    if (IsZhCn(lang_code)) {
        out_hp->title = "主页";
        out_hp->summary = "欢迎使用示例导航模组 v1.0.0。\n\n本模组包含 6 个页签与 500+ 填充设置项，覆盖全部原生控件类型与动态标题更新。";
    } else {
        out_hp->title = "Home";
        out_hp->summary = "Welcome to Sample Navigation Mod v1.0.0.\n\nIncludes 6 tabs and 500+ filler settings covering all control types and dynamic titles.";
    }
    return 1;
}

// 导出回调：返回 6 个页签描述符（标题按语言本地化）
// Exported callback: returns 6 tab descriptors (titles localized by language)
int SampleGetTabs(const char* lang_code, CrimsonModTabList* out_tabs, void*) {
    if (!out_tabs) return 0;
    // thread_local 静态缓冲：返回给宿主的指针在该线程内保持有效
    // thread_local static buffer: the pointer handed to the host stays valid on this thread
    static thread_local CrimsonModTabDescriptor s_tabs[6];
    if (IsZhCn(lang_code)) {
        s_tabs[0] = { "tab_general",    "常规" };
        s_tabs[1] = { "tab_visuals",    "视觉效果" };
        s_tabs[2] = { "tab_gameplay",   "玩法与战斗" };
        s_tabs[3] = { "tab_world",      "世界与导航" };
        s_tabs[4] = { "tab_audio_perf", "音频与性能" };
        s_tabs[5] = { "tab_about",      "关于与许可证" };
    } else {
        s_tabs[0] = { "tab_general",    "General" };
        s_tabs[1] = { "tab_visuals",    "Visuals" };
        s_tabs[2] = { "tab_gameplay",   "Gameplay" };
        s_tabs[3] = { "tab_world",      "World & Nav" };
        s_tabs[4] = { "tab_audio_perf", "Audio & Perf" };
        s_tabs[5] = { "tab_about",      "About" };
    }
    out_tabs->tabs = s_tabs;
    out_tabs->tab_count = 6;
    return 1;
}

// 辅助函数：生成大批量填充设置项，覆盖全部 13 种控件类型
// Helper: generate bulk filler settings covering all 13 control types
void AppendFillerItems(
    std::vector<CrimsonModSettingItem>& items,
    std::deque<std::string>& pool,
    const char* prefix,
    const char* label_zh,
    const char* label_en,
    int count,
    bool zh
) {
    static const char* kOptsZh[] = { "低", "中", "高", "极高" };
    static const char* kOptsEn[] = { "Low", "Medium", "High", "Ultra" };
    // 字符串驻留：存入 pool，保证返回的 const char* 在本次调用内有效
    // String interning: store into the pool so the returned const char* stays valid for this call
    auto intern = [&](std::string s) -> const char* {
        pool.push_back(std::move(s));
        return pool.back().c_str();
    };

    // 逐个生成填充项，key 依次为 <prefix>.Item_1 .. <prefix>.Item_<count>
    // Generate filler items one by one; keys run <prefix>.Item_1 .. <prefix>.Item_<count>
    for (int idx = 1; idx <= count; ++idx) {
        const std::string key = std::string(prefix) + ".Item_" + std::to_string(idx);
        const char* kPtr = intern(key);
        const std::string titleStr = std::string(zh ? label_zh : label_en) + " #" + std::to_string(idx);
        const char* tPtr = intern(titleStr);
        const std::string descStr = std::string(zh ? "压力测试与 UI 一致性验证填充项：" : "UI stress-test & consistency filler item: ") + key;
        const char* dPtr = intern(descStr);

        auto& st = g_filler_states[key];
        // 按序号轮转控件类型，12 个分支覆盖全部控件
        // Rotate the control type by item index; the 12 branches cover every control
        const int kind = (idx - 1) % 12;
        CrimsonModSettingItem item{};
        switch (kind) {
            case 0: // 开关
            // toggle switch
                // 首次访问时按奇偶初始化状态缓存
                // Lazily init the state cache on first access (even/odd by index)
                if (st.s.empty()) { st.b = (idx % 2 == 0); st.s = "init"; }
                item = crimson::Toggle(kPtr, tPtr, (idx % 2 == 0), dPtr);
                item.current_value = crimson::Value(st.b);
                break;
            case 1: // 浮点滑块
            // float slider
                if (st.s.empty()) { st.f = 0.25f + 0.05f * static_cast<float>(idx % 15); st.s = "init"; }
                item = crimson::Slider(kPtr, tPtr, 0.50f, 0.0f, 1.0f, 0.05f, "%.2f", dPtr);
                item.current_value = crimson::Value(st.f);
                break;
            case 2: // 整数滑块
            // int slider
                if (st.s.empty()) { st.i = 10 + (idx % 90); st.s = "init"; }
                item = crimson::IntSlider(kPtr, tPtr, 50, 0, 100, 5, "%d%%", dPtr);
                item.current_value = crimson::Value(st.i);
                break;
            case 3: // 数字输入框
            // number input
                if (st.s.empty()) { st.i = 100 + idx; st.s = "init"; }
                item = crimson::Number(kPtr, tPtr, 100.0f, 0.0f, 999.0f, 1.0f, true, "%d", dPtr);
                item.current_value = crimson::Value(st.i);
                break;
            case 4: // 下拉框，默认选中第 2 项
            // dropdown with default index 1
                if (st.s.empty()) { st.i = idx % 4; st.s = "init"; }
                item = crimson::Dropdown(kPtr, tPtr, 1, zh ? kOptsZh : kOptsEn, dPtr);
                item.current_value = crimson::Value(st.i);
                break;
            case 5: // 下拉框，默认选中第 1 项
            // dropdown with default index 0
                if (st.s.empty()) { st.i = idx % 4; st.s = "init"; }
                item = crimson::Dropdown(kPtr, tPtr, 0, zh ? kOptsZh : kOptsEn, dPtr);
                item.current_value = crimson::Value(st.i);
                break;
            case 6: // 按钮
            // button
                item = crimson::Button(kPtr, tPtr, zh ? "执行" : "Run", dPtr);
                break;
            case 7: // 单行文本
            // single-line text
                if (st.s.empty()) { st.s = std::string("Sample_") + std::to_string(idx); }
                item = crimson::Text(kPtr, tPtr, intern(st.s), 64, dPtr);
                item.current_value = crimson::Value(intern(st.s));
                break;
            case 8: // 多行文本
            // multiline text
                if (st.s.empty()) { st.s = std::string("Note ") + std::to_string(idx) + "\nDetail line"; }
                item = crimson::MultilineText(kPtr, tPtr, intern(st.s), 256, dPtr);
                item.current_value = crimson::Value(intern(st.s));
                break;
            case 9: // 日期
            // date picker
                if (st.s.empty()) { st.s = "2026-11-21"; }
                item = crimson::Date(kPtr, tPtr, "2026-11-21", dPtr);
                item.current_value = crimson::Value(intern(st.s));
                break;
            case 10: // 时间
            // time picker
                if (st.s.empty()) { st.s = "12:30:00"; }
                item = crimson::Time(kPtr, tPtr, "12:30:00", dPtr);
                item.current_value = crimson::Value(intern(st.s));
                break;
            // 手柄按键绑定（每 24 项一个）与颜色选择器
            // keybind (one per 24 items) and color picker
            case 11:
            default:
                // 每 24 项插入一个 Keybind，其余为颜色选择器
                // insert a Keybind every 24 items, color pickers otherwise
                if (idx % 24 == 12) {
                    if (st.s.empty()) { st.s = "Key:0+116"; st.c = { 249, 213, 152, 255 }; }
                    item = crimson::Keybind(kPtr, tPtr, "Key:0+116", dPtr);
                    item.current_value = crimson::Value(intern(st.s));
                } else {
                    if (st.s.empty()) {
                        st.s = "init";
                        // 由 idx 派生的伪随机 RGBA 颜色
                        // pseudo-random RGBA color derived from idx
                        st.c = {
                            static_cast<uint8_t>(80 + (idx * 17) % 175),
                            static_cast<uint8_t>(90 + (idx * 29) % 165),
                            static_cast<uint8_t>(100 + (idx * 43) % 155),
                            255
                        };
                    }
                    item = crimson::Color(kPtr, tPtr, st.c, dPtr);
                    item.current_value = crimson::Value(st.c);
                }
                break;
        }
        items.push_back(item);
    }
}

// 导出回调：按页签 key 与语言构建设置项与分区（按需懒加载）
// Exported callback: builds setting items and sections for the given tab key and language (lazy, on demand)
int SampleGetTabContent(const char* tab_key, const char* lang_code, CrimsonModTabContent* out_content, void*) {
    if (!tab_key || !out_content) return 0;
    const bool zh = IsZhCn(lang_code);

    static const char* kRouteStyles[] = { "Classic Gold", "Crimson Red", "Azure Blue" };
    static const char* kPresetModes[] = { "Balanced", "Performance", "Minimal" };
    // thread_local 工作缓冲：每次调用清空重建，返回给宿主的指针在本线程内有效
    // thread_local work buffers: cleared and rebuilt per call; pointers handed to the host stay valid on this thread
    static thread_local std::deque<std::string> s_pool;
    static thread_local std::vector<CrimsonModSettingItem> s_items;
    static thread_local std::vector<CrimsonModSection> s_sections;
    s_pool.clear();
    s_items.clear();
    s_sections.clear();

    // 字符串驻留到 s_pool，保证 const char* 在本次调用内有效
    // Intern strings into s_pool so the const char* stays valid for this call
    auto intern = [&](std::string s) -> const char* {
        s_pool.push_back(std::move(s));
        return s_pool.back().c_str();
    };

    // 常规页签：覆盖全部原生控件类型
    // General tab: covers every native control type
    if (std::strcmp(tab_key, "tab_general") == 0) {
        auto it0 = crimson::Toggle("General.Enabled", zh ? "启用路线覆盖层" : "Enable Route Overlay", false,
                                   zh ? "在小地图与世界地图上显示导航指引。" : "Shows navigation guidance on the minimap and world map.");
        it0.current_value = crimson::Value(g_route_enabled);
        s_items.push_back(it0);

        s_items.push_back(crimson::Button("General.ResetAll", zh ? "恢复默认" : "Reset Defaults", "Reset",
                                          zh ? "将所有示例模组设置恢复为默认值。" : "Restores all sample mod settings to defaults."));

        auto it2 = crimson::Number("General.Scale", zh ? "渲染缩放 (%)" : "Render Scale (%)", 100.0f, 50.0f, 200.0f, 5.0f, true, "%d%%",
                                   zh ? "支持左右步进或直接输入数字。" : "Supports stepping or direct numeric input.");
        it2.current_value = crimson::Value(g_scale_num);
        s_items.push_back(it2);

        auto it3 = crimson::Dropdown("General.Preset", zh ? "预设模式" : "Preset Mode", 0, kPresetModes,
                                     zh ? "枚举选项切换示例。" : "Enum option selector.");
        it3.current_value = crimson::Value(g_preset_mode);
        s_items.push_back(it3);
        s_items.push_back(crimson::Button("General.ApplyPreset", zh ? "应用预设" : "Apply Preset", zh ? "应用" : "Apply",
                                          zh ? "独立动作按钮示例。" : "Standalone action button."));

        auto it4 = crimson::Text("General.Label", zh ? "自定义标签 (单行文本)" : "Custom Label (Text)", "Crimson", 32,
                                 zh ? "单行文本输入框示例（无边框无背景）。" : "Single-line borderless text input.");
        it4.current_value = crimson::Value(g_label.c_str());
        s_items.push_back(it4);

        auto it5 = crimson::MultilineText("General.Notes", zh ? "备注 (多行文本)" : "Notes (Multiline)", "Line 1\nLine 2", 512,
                                          zh ? "支持 Enter 换行、IME 与剪贴板的多行文本。" : "Multiline text input with IME & clipboard.");
        it5.current_value = crimson::Value(g_notes.c_str());
        s_items.push_back(it5);

        auto it6 = crimson::Date("General.Date", zh ? "计划日期" : "Schedule Date", "2026-11-21",
                                 zh ? "点击或左右调整年/月/日。" : "Adjust YYYY-MM-DD segments or edit directly.");
        it6.current_value = crimson::Value(g_date.c_str());
        s_items.push_back(it6);

        auto it7 = crimson::Time("General.Time", zh ? "计划时间" : "Schedule Time", "11:30:00",
                                 zh ? "点击或左右调整时/分/秒。" : "Adjust HH:MM:SS segments or edit directly.");
        it7.current_value = crimson::Value(g_time.c_str());
        s_items.push_back(it7);

        auto it8 = crimson::GamepadBind("General.Hotkey", zh ? "切换覆盖层快捷键 (手柄)" : "Toggle Overlay Gamepad Combo", "Pad:196608",
                                        zh ? "支持手柄组合键与原生按键图标展示。" : "Gamepad combo hotkey preview & capture.");
        it8.current_value = crimson::Value(g_hotkey.c_str());
        s_items.push_back(it8);

        auto it8k = crimson::Keybind("General.RouteHotkey", zh ? "切换覆盖层快捷键 (键盘)" : "Toggle Overlay Keyboard Hotkey", "Key:0+113",
                                     zh ? "默认 F2，控制测试模组叠加层的显示与隐藏。" : "Default F2, toggles test mod overlay visibility.");
        it8k.current_value = crimson::Value(g_route_hotkey.c_str());
        s_items.push_back(it8k);

        auto itEmpty = crimson::EmptyRow("General.EmptyAction", zh ? "空设置行示例" : "Empty Row Example",
                                         zh ? "演示整行可点击激活的空设置行（无右侧控件）。" : "Demonstrates clickable empty setting row (no right control).");
        s_items.push_back(itEmpty);

        // 动态标题示例项
        // dynamic title demo item
        const std::string dynTitle = zh
            ? ("动态状态标题 [覆盖层: " + std::string(g_route_enabled ? "开启" : "关闭") + " | 计数: " + std::to_string(g_dynamic_click_count) + "]")
            : ("Dynamic Status Title [Overlay: " + std::string(g_route_enabled ? "ON" : "OFF") + " | Hits: " + std::to_string(g_dynamic_click_count) + "]");
        s_items.push_back(crimson::Button(
            "General.DynamicTitle",
            intern(dynTitle),
            zh ? "刷新标题" : "Refresh",
            zh ? "点击此按钮或切换上方开关时，将通过 CrimsonModMenu_UpdateItem 实时更新此项标题。"
               : "Clicking this button or toggling above updates this title live via CrimsonModMenu_UpdateItem."));

        // 第三层自绘页面启动按钮与自绘配置行示例
        // Third-level custom page open button and custom-row item demo
        s_items.push_back(crimson::Button("General.OpenCustomPage",
                                          zh ? "打开自绘三级页面" : "Open Custom Page",
                                          zh ? "打开" : "Open",
                                          zh ? "打开由本模组完全自绘的第三层全屏页面。"
                                             : "Opens a third-level full-screen page completely custom-drawn by this mod."));

        s_items.push_back(crimson::CustomRow("General.CustomWaveform",
                                            zh ? "自绘波形条目" : "Custom Waveform Row",
                                            80.0f,
                                            zh ? "本条目高度由模组决定，内容完全由模组自绘。"
                                               : "Height determined by mod, contents fully custom-rendered."));

        // 可变形动态设置项测试（初始为开关）
        // Thoroughly transformable dynamic setting item demo (toggle initially)
        auto dynItem = crimson::Toggle("General.DynamicItem",
                                       zh ? "动态可变选项 (当前: 开关)" : "Dynamic Item (Current: Toggle)",
                                       true,
                                       zh ? "点击下方按钮将调用 UpdateItem 彻底修改为滑块或下拉框。"
                                          : "Clicking the button below will thoroughly transform this via UpdateItem.");
        dynItem.current_value = crimson::Value(true);
        s_items.push_back(dynItem);

        // 触发彻底变形更新的按钮
        // Button triggering thorough item update
        s_items.push_back(crimson::Button("General.TransformItem",
                                          zh ? "彻底修改选项数据" : "Thoroughly Transform Item",
                                          zh ? "变形" : "Transform",
                                          zh ? "调用 CrimsonModMenu_UpdateItem 实时修改类型、值、约束与标题等全量数据。"
                                             : "Calls CrimsonModMenu_UpdateItem live to modify type, value, constraints, title, etc."));

        const uint32_t coreCount = static_cast<uint32_t>(s_items.size());
        AppendFillerItems(s_items, s_pool, "General.Filler", "常规测试项", "General Filler", 90, zh);

        // 切分为 3 个分区：核心项加两批填充项（分区指针指向 s_items 内部）
        // Split into 3 sections: core items plus two filler batches (section pointers point into s_items)
        s_sections.push_back({ "sec_core", zh ? "核心选项" : "Core Options", s_items.data(), coreCount });
        s_sections.push_back({ "sec_gen_filler_a", zh ? "常规批量测试 (1-45)" : "General Batch A (1-45)", s_items.data() + coreCount, 45 });
        s_sections.push_back({ "sec_gen_filler_b", zh ? "常规批量测试 (46-90)" : "General Batch B (46-90)", s_items.data() + coreCount + 45, 45 });
    // 视觉页签：透明度、颜色主题与自定义颜色
    // Visuals tab: opacity, color theme and custom color
    } else if (std::strcmp(tab_key, "tab_visuals") == 0) {
        auto v0 = crimson::Slider("Visuals.Opacity", zh ? "路线透明度" : "Line Opacity", 0.85f, 0.1f, 1.0f, 0.05f, "%.2f",
                                  zh ? "调整导航线的透明度 (0.1 - 1.0)。" : "Adjusts transparency of the rendered route line (0.1 - 1.0).");
        v0.current_value = crimson::Value(g_route_opacity);
        s_items.push_back(v0);

        auto v1 = crimson::Dropdown("Visuals.Style", zh ? "颜色主题" : "Color Theme", 1, kRouteStyles,
                                    zh ? "选择导航标记的主色调预设。" : "Selects the primary color preset for navigation markers.");
        v1.current_value = crimson::Value(g_route_style);
        s_items.push_back(v1);

        auto v2 = crimson::Color("Visuals.Color", zh ? "路线颜色" : "Route Color", { 255, 210, 146, 255 },
                                 zh ? "展开可调节 RGBA 通道与十六进制颜色。" : "Expands to R/G/B/A sliders and native Hex input.");
        v2.current_value = crimson::Value(g_route_color);
        s_items.push_back(v2);

        AppendFillerItems(s_items, s_pool, "Visuals.Filler", "视觉测试项", "Visuals Filler", 100, zh);

        s_sections.push_back({ "sec_appearance", zh ? "外观设置" : "Appearance", s_items.data(), 3 });
        s_sections.push_back({ "sec_vis_filler_a", zh ? "着色与材质测试 (1-50)" : "Shader & Material Batch A", s_items.data() + 3, 50 });
        s_sections.push_back({ "sec_vis_filler_b", zh ? "着色与材质测试 (51-100)" : "Shader & Material Batch B", s_items.data() + 53, 50 });
    // 玩法与战斗页签：纯填充项
    // Gameplay tab: filler items only
    } else if (std::strcmp(tab_key, "tab_gameplay") == 0) {
        AppendFillerItems(s_items, s_pool, "Gameplay.Filler", "战斗与操作项", "Gameplay Option", 105, zh);
        s_sections.push_back({ "sec_gp_a", zh ? "战斗辅助 (1-55)" : "Combat Assist (1-55)", s_items.data(), 55 });
        s_sections.push_back({ "sec_gp_b", zh ? "探索与交互 (56-105)" : "Exploration & Interaction (56-105)", s_items.data() + 55, 50 });
    // 世界与导航页签：纯填充项
    // World and navigation tab: filler items only
    } else if (std::strcmp(tab_key, "tab_world") == 0) {
        AppendFillerItems(s_items, s_pool, "World.Filler", "地图与导航项", "World & Nav Option", 105, zh);
        s_sections.push_back({ "sec_world_a", zh ? "世界地图标记 (1-55)" : "World Map Markers (1-55)", s_items.data(), 55 });
        s_sections.push_back({ "sec_world_b", zh ? "路径规划参数 (56-105)" : "Pathfinding Params (56-105)", s_items.data() + 55, 50 });
    // 音频与性能页签：纯填充项
    // Audio and performance tab: filler items only
    } else if (std::strcmp(tab_key, "tab_audio_perf") == 0) {
        AppendFillerItems(s_items, s_pool, "AudioPerf.Filler", "性能与音频项", "Audio & Perf Option", 105, zh);
        s_sections.push_back({ "sec_ap_a", zh ? "帧率与渲染管线 (1-55)" : "Framerate & Pipeline (1-55)", s_items.data(), 55 });
        s_sections.push_back({ "sec_ap_b", zh ? "音效与反馈 (56-105)" : "Audio & Feedback (56-105)", s_items.data() + 55, 50 });
    // 关于页签：长文本许可证加诊断填充项
    // About tab: long-text license plus diagnostic filler items
    } else if (std::strcmp(tab_key, "tab_about") == 0) {
        s_items.push_back(crimson::LongText("About.License", zh ? "MIT 许可证与压力测试说明" : "MIT License & Stress Test Info",
                                            zh ? "示例导航模组 v1.0.0\n版权所有 (c) 2026 Crimson Team。\n本模组共注册 6 个页签、超过 500 个设置项，覆盖全部原生控件与动态标题刷新。"
                                               : "Sample Navigation Mod v1.0.0\nCopyright (c) 2026 Crimson Team.\nRegisters 6 tabs and 500+ settings covering all controls and dynamic title updates."));
        AppendFillerItems(s_items, s_pool, "About.Filler", "诊断与统计项", "Diagnostic Item", 20, zh);
        s_sections.push_back({ "sec_about", zh ? "关于" : "About", s_items.data(), 1 });
        s_sections.push_back({ "sec_about_diag", zh ? "扩展信息" : "Extended Info", s_items.data() + 1, 20 });
    } else {
        return 0; // 未知页签 key
        // unknown tab key
    }

    out_content->sections = s_sections.data();
    out_content->section_count = static_cast<uint32_t>(s_sections.size());
    return 1;
}

// 通过宿主 API 实时刷新动态标题项
// Refresh the dynamic title item live via the host API
void UpdateDynamicTitle() {
    const std::string title = "Dynamic Status Title [Overlay: " + std::string(g_route_enabled ? "ON" : "OFF") +
                              " | Hits: " + std::to_string(g_dynamic_click_count) + "]";
    auto btn = crimson::Button("General.DynamicTitle", title.c_str(), "Refresh", "Dynamic title button");
    crimson::UpdateItem("sample_nav_mod", "tab_general", "General.DynamicTitle", btn);
}

// 导出回调：设置变更时同步到全局状态
// Exported callback: sync the changed setting into the global state
void SampleOnSettingChanged(const char*, const char* key, const CrimsonSettingValue* new_value, void*) {
    if (!key || !new_value) return;
    if (std::strcmp(key, "General.Enabled") == 0 && new_value->type == CRIMSON_VALUE_BOOL) {
        g_route_enabled = (new_value->bool_val != 0);
        crimson::SetOverlayLayerEnabled("sample_nav_mod", "sample_route_overlay", g_route_enabled);
        UpdateDynamicTitle();
    } else if (std::strcmp(key, "General.Scale") == 0 && new_value->type == CRIMSON_VALUE_INT) {
        g_scale_num = new_value->int_val;
    } else if (std::strcmp(key, "General.Preset") == 0 && new_value->type == CRIMSON_VALUE_INT) {
        g_preset_mode = new_value->int_val;
    } else if (std::strcmp(key, "General.Label") == 0 && new_value->type == CRIMSON_VALUE_STRING) {
        g_label = new_value->str_val ? new_value->str_val : "";
    } else if (std::strcmp(key, "General.Notes") == 0 && new_value->type == CRIMSON_VALUE_STRING) {
        g_notes = new_value->str_val ? new_value->str_val : "";
    } else if (std::strcmp(key, "General.Date") == 0 && new_value->type == CRIMSON_VALUE_STRING) {
        g_date = new_value->str_val ? new_value->str_val : "";
    } else if (std::strcmp(key, "General.Time") == 0 && new_value->type == CRIMSON_VALUE_STRING) {
        g_time = new_value->str_val ? new_value->str_val : "";
    } else if (std::strcmp(key, "General.Hotkey") == 0 && new_value->type == CRIMSON_VALUE_STRING) {
        g_hotkey = new_value->str_val ? new_value->str_val : "";
    } else if (std::strcmp(key, "General.RouteHotkey") == 0 && new_value->type == CRIMSON_VALUE_STRING) {
        g_route_hotkey = new_value->str_val ? new_value->str_val : "";
    } else if (std::strcmp(key, "General.EmptyAction") == 0) {
        ++g_button_handler_count;
    } else if (std::strcmp(key, "Visuals.Opacity") == 0 && new_value->type == CRIMSON_VALUE_FLOAT) {
        g_route_opacity = new_value->float_val;
    } else if (std::strcmp(key, "Visuals.Style") == 0 && new_value->type == CRIMSON_VALUE_INT) {
        g_route_style = new_value->int_val;
    } else if (std::strcmp(key, "Visuals.Color") == 0 && new_value->type == CRIMSON_VALUE_COLOR) {
        g_route_color = new_value->color_val;
    } else {
        // 其余 key 都是填充项：按值类型写入状态缓存
        // Any other key is a filler item: store by value type into the state cache
        auto& st = g_filler_states[key];
        st.s = "init";
        if (new_value->type == CRIMSON_VALUE_BOOL) st.b = (new_value->bool_val != 0);
        else if (new_value->type == CRIMSON_VALUE_INT) st.i = new_value->int_val;
        else if (new_value->type == CRIMSON_VALUE_FLOAT) st.f = new_value->float_val;
        else if (new_value->type == CRIMSON_VALUE_STRING) st.s = new_value->str_val ? new_value->str_val : "";
        else if (new_value->type == CRIMSON_VALUE_COLOR) st.c = new_value->color_val;
    }
}

// 自绘行焦点进入回调
// Custom row focus enter callback
void SampleCustomRowEnter(const char*, const char*, void*) {
    ++g_custom_row_enter_count;
}

// 自绘行焦点离开回调
// Custom row focus exit callback
void SampleCustomRowExit(const char*, const char*, void*) {
    ++g_custom_row_exit_count;
}

// 自绘行绘制回调：使用 Direct2D 实时绘制动态音频频谱柱状图与状态文本
// Custom row render callback: draws a live dynamic audio spectrum bar chart and status text via Direct2D
void SampleCustomRowRender(const char*, const char*, const CrimsonCustomRenderContext* ctx, void*) {
    ++g_custom_row_render_count;
    if (!ctx || !ctx->d2d1_render_target) return;
    auto* rt = static_cast<ID2D1RenderTarget*>(ctx->d2d1_render_target);

    // 绘制自绘区域半透明底板与聚焦外框
    // Draw custom area semi-transparent background and focus frame
    const D2D1_RECT_F bounds = D2D1::RectF(ctx->left, ctx->top, ctx->right, ctx->bottom);
    ID2D1SolidColorBrush* bgBrush = nullptr;
    ID2D1SolidColorBrush* barBrush = nullptr;
    ID2D1SolidColorBrush* textBrush = nullptr;

    rt->CreateSolidColorBrush(D2D1::ColorF(28.0f / 255.0f, 26.0f / 255.0f, 24.0f / 255.0f, 0.70f), &bgBrush);
    rt->CreateSolidColorBrush(ctx->focused ? D2D1::ColorF(249.0f / 255.0f, 213.0f / 255.0f, 152.0f / 255.0f, 0.95f)
                                           : D2D1::ColorF(180.0f / 255.0f, 160.0f / 255.0f, 130.0f / 255.0f, 0.65f), &barBrush);
    rt->CreateSolidColorBrush(D2D1::ColorF(246.0f / 255.0f, 240.0f / 255.0f, 240.0f / 255.0f, 0.90f), &textBrush);

    if (bgBrush) {
        rt->FillRoundedRectangle(D2D1::RoundedRect(bounds, 3.0f, 3.0f), bgBrush);
    }
    if (barBrush && ctx->focused) {
        rt->DrawRoundedRectangle(D2D1::RoundedRect(bounds, 3.0f, 3.0f), barBrush, 1.5f);
    }

    // 绘制动态频谱柱状图
    // Draw dynamic spectrum bars
    if (barBrush) {
        const float barStartY = bounds.top + 34.0f;
        const float barMaxH = std::max(10.0f, (bounds.bottom - bounds.top) - 44.0f);
        const float startX = bounds.left + 24.0f;
        const float barW = 8.0f;
        const float barGap = 6.0f;
        const int numBars = std::clamp(static_cast<int>((bounds.right - bounds.left - 48.0f) / (barW + barGap)), 8, 48);
        const ULONGLONG tick = GetTickCount64();

        for (int i = 0; i < numBars; ++i) {
            const float phase = static_cast<float>(i) * 0.35f + static_cast<float>(tick) * 0.005f;
            const float hNorm = 0.25f + 0.70f * (0.5f + 0.5f * std::sin(phase));
            const float bh = barMaxH * hNorm;
            const float bx = startX + static_cast<float>(i) * (barW + barGap);
            const D2D1_RECT_F barRect = D2D1::RectF(bx, barStartY + (barMaxH - bh), bx + barW, barStartY + barMaxH);
            rt->FillRectangle(barRect, barBrush);
        }
    }

    // 绘制标题文本提示
    // Draw title text hint
    if (textBrush && ctx->dwrite_factory) {
        auto* dwrite = static_cast<IDWriteFactory*>(ctx->dwrite_factory);
        IDWriteTextFormat* tf = nullptr;
        if (SUCCEEDED(dwrite->CreateTextFormat(L"Microsoft YaHei UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                               DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 15.0f, L"", &tf))) {
            const wchar_t* msg = L"自绘波形条目（Direct2D 实时动态渲染） / Custom Waveform Row (Live Direct2D)";
            rt->DrawTextW(msg, static_cast<UINT32>(wcslen(msg)), tf,
                          D2D1::RectF(bounds.left + 24.0f, bounds.top + 8.0f, bounds.right - 24.0f, bounds.top + 30.0f), textBrush);
            tf->Release();
        }
    }

    if (bgBrush) bgBrush->Release();
    if (barBrush) barBrush->Release();
    if (textBrush) textBrush->Release();
}

// 自绘行输入分发回调
// Custom row input dispatch callback
int SampleCustomRowInput(const char*, const char*, const CrimsonCustomInputEvent*, void*) {
    ++g_custom_row_input_count;
    return 1;
}

// 第三层自绘页面进入回调
// Third-level custom page enter callback
void SampleCustomPageEnter(const char*, void*) {
    ++g_custom_page_enter_count;
}

// 第三层自绘页面绘制回调
// Third-level custom page render callback
void SampleCustomPageRender(const char*, const CrimsonCustomRenderContext*, void*) {
    ++g_custom_page_render_count;
}

// 第三层自绘页面输入分发回调
// Third-level custom page input dispatch callback
int SampleCustomPageInput(const char*, const CrimsonCustomInputEvent*, void*) {
    ++g_custom_page_input_count;
    return 1;
}

// 第三层自绘页面退出回调
// Third-level custom page exit callback
void SampleCustomPageExit(const char*, void*) {
    ++g_custom_page_exit_count;
}

// 游戏画面叠加层绘制回调：演示 Direct2D 原生图元绘制、游戏字体渲染与 HDR 颜色模式适配
// Game screen overlay render callback: demonstrates Direct2D primitive drawing, game font text and HDR color mode adaptation
void SampleOverlayRender(const char*, const CrimsonOverlayRenderContext* ctx, void*) {
    ++g_overlay_render_count;
    if (!ctx || !ctx->d2d1_render_target || !g_route_enabled) return;

    auto dc = static_cast<ID2D1RenderTarget*>(ctx->d2d1_render_target);

    // [GameCSS] itemlist.css:40 .list-item-hover-bg 半透明底板与金边
    // [GameCSS] itemlist.css:40 .list-item-hover-bg semi-transparent backplate with gold border
    ID2D1SolidColorBrush* bgBrush = nullptr;
    ID2D1SolidColorBrush* borderBrush = nullptr;
    if (SUCCEEDED(dc->CreateSolidColorBrush(D2D1::ColorF(0x0c0b0a, 0.85f), &bgBrush)) && bgBrush &&
        SUCCEEDED(dc->CreateSolidColorBrush(D2D1::ColorF(0xcba872, 0.90f), &borderBrush)) && borderBrush) {

        D2D1_ROUNDED_RECT cardRect{ D2D1::RectF(50.0f, 50.0f, 440.0f, 215.0f), 4.0f, 4.0f };
        dc->FillRoundedRectangle(cardRect, bgBrush);
        dc->DrawRoundedRectangle(cardRect, borderBrush, 1.5f);

        // 使用宿主导出的原生文字函数在叠加层上绘制文字（带原生 2px 阴影）
        // Render text on the overlay using host-exported native text functions (with native 2px shadow)
        CrimsonColorRGBA gold{ 237, 201, 125, 255 };
        CrimsonColorRGBA white{ 242, 242, 242, 255 };
        CrimsonColorRGBA green{ 115, 217, 115, 255 };

        crimson::DrawText(ctx->d2d1_render_target, "[Sample Nav Mod] Route Overlay Active", 65.0f, 60.0f, 360.0f, 26.0f, 18.0f, &gold, true);

        // 显示 HDR 颜色模式信息（0=SDR, 1=scRGB, 2=HDR10 PQ）
        // Display HDR color mode information (0=SDR, 1=scRGB, 2=HDR10 PQ)
        const char* hdrDesc = "Color Space: SDR sRGB (Standard)";
        if (ctx->hdr_mode == 1) {
            hdrDesc = "Color Space: HDR scRGB (FP16 Linear)";
        } else if (ctx->hdr_mode == 2) {
            hdrDesc = "Color Space: HDR10 PQ (10-bit UNORM)";
        }
        crimson::DrawText(ctx->d2d1_render_target, hdrDesc, 65.0f, 92.0f, 360.0f, 22.0f, 15.0f, &white, true);

        char nitsBuf[64];
        std::snprintf(nitsBuf, sizeof(nitsBuf), "Paper White: %.0f nits | Style: %d", ctx->paper_white_nits, g_route_style);
        crimson::DrawText(ctx->d2d1_render_target, nitsBuf, 65.0f, 120.0f, 360.0f, 22.0f, 14.0f, &green, true);

        // 演示通过扩展参数绘制无阴影原生文字（shadowed = 0）
        // Demonstrate native font text rendering with shadow disabled via extended parameters (shadowed = 0)
        CrimsonColorRGBA grey{ 180, 180, 180, 255 };
        CrimsonDrawTextParams noShadowParams{};
        noShadowParams.font_size = 13.0f;
        noShadowParams.color = &grey;
        noShadowParams.shadowed = 0; // 关闭阴影
        // Turn off shadow
        noShadowParams.text_alignment = 0; // 左对齐
        // Left alignment
        crimson::DrawText(ctx->d2d1_render_target, "Overlay Text Engine: Native Font (Shadow Disabled)", 65.0f, 148.0f, 360.0f, 20.0f, noShadowParams);

        // 绘制高亮路径示意线（验证 D2D 矢量图元在 HDR 全屏合成管线下的正确合成）
        // Draw highlighted route line (verifies correct compositing of D2D vector primitives under HDR fullscreen pipeline)
        dc->DrawLine(D2D1::Point2F(65.0f, 180.0f), D2D1::Point2F(425.0f, 180.0f), borderBrush, 2.0f);
    }
    if (bgBrush) bgBrush->Release();
    if (borderBrush) borderBrush->Release();
}

// 导出回调：按钮点击计数并刷新动态标题，或打开第三层完全自绘页面，或彻底变形设置项
// Exported callback: count clicks, update dynamic title, open 3rd page, or thoroughly transform setting item
void SampleOnButtonClicked(const char*, const char* key, void*) {
    if (!key) return;
    if (std::strcmp(key, "General.ResetAll") == 0) {
        ++g_reset_clicked_count;
    } else if (std::strcmp(key, "General.DynamicTitle") == 0) {
        ++g_dynamic_click_count;
        UpdateDynamicTitle();
    } else if (std::strcmp(key, "General.TransformItem") == 0) {
        // 调用 UpdateItem 彻底修改一个选项的所有数据（类型、值、约束、标题、说明等）
        // Call UpdateItem to thoroughly modify all data of an option (type, value, constraints, title, desc, etc.)
        ++g_transform_click_count;
        static const char* kDynamicOptions[] = { "Mode Alpha", "Mode Beta", "Mode Gamma" };
        if (g_transform_click_count % 2 == 1) {
            auto slider = crimson::Slider("General.DynamicItem",
                                          "动态选项 (已实时变更为浮点滑块)",
                                          75.0f, 0.0f, 100.0f, 2.5f, "%.1f",
                                          "已通过 UpdateItem 彻底修改为滑块类型与全新数值约束！");
            slider.current_value = crimson::Value(75.0f);
            crimson::UpdateItem("sample_nav_mod", "tab_general", "General.DynamicItem", slider);
        } else {
            auto drop = crimson::Dropdown("General.DynamicItem",
                                          "动态选项 (已实时变更为下拉枚举)",
                                          1, kDynamicOptions,
                                          "已通过 UpdateItem 彻底修改为下拉框类型与枚举选项！");
            drop.current_value = crimson::Value(1);
            crimson::UpdateItem("sample_nav_mod", "tab_general", "General.DynamicItem", drop);
        }
    } else if (std::strcmp(key, "General.OpenCustomPage") == 0) {
        CrimsonModCustomPageCallbacks cbs{};
        cbs.on_enter = &SampleCustomPageEnter;
        cbs.on_render = &SampleCustomPageRender;
        cbs.on_input = &SampleCustomPageInput;
        cbs.on_exit = &SampleCustomPageExit;
        crimson::OpenCustomPage("sample_nav_mod", "sample_custom_page", &cbs, nullptr);
    }
}

// 通过 RegisterButton 注册的按钮回调（仅计数）
// Button callback registered via RegisterButton (counter only)
void SampleRegisteredButtonCb(const char*, const char*, void*) {
    ++g_button_handler_count;
}

// 通过 RegisterItemActivated 注册的激活回调（仅计数）
// Item-activated callback registered via RegisterItemActivated (counter only)
void SampleRegisteredActivatedCb(const char*, const char*, const char*, void*) {
    ++g_activated_handler_count;
}

// 导出回调：恢复默认设置（tab_key 为空表示全部页签）
// Exported callback: restore defaults (null tab_key means all tabs)
void SampleResetDefaults(const char* tab_key, void*) {
    if (!tab_key || std::strcmp(tab_key, "tab_general") == 0) {
        g_route_enabled = false;
        crimson::SetOverlayLayerEnabled("sample_nav_mod", "sample_route_overlay", false);
        g_scale_num = 100;
        g_preset_mode = 0;
        g_label = "Crimson";
        g_notes = "Line 1\nLine 2";
        g_date = "2026-11-21";
        g_time = "11:30:00";
        g_hotkey = "Pad:196608";
    }
    if (!tab_key || std::strcmp(tab_key, "tab_visuals") == 0) {
        g_route_opacity = 0.85f;
        g_route_style = 1;
        g_route_color = { 255, 210, 146, 255 };
    }
}

// 导出回调：批量接收全量配置项快照并落盘
// Exported callback: receive bulk full config entries snapshot and persist
void SampleOnSaveConfig(const CrimsonModConfigEntry* entries, std::uint32_t count, void*) {
    ++g_save_called_count;
    g_saved_entries_count = static_cast<int>(count);
    (void)entries;
}

// 注册线程的停止事件与线程句柄
// Stop event and thread handle of the registration worker
HANDLE g_stop_event = nullptr;
HANDLE g_reg_thread = nullptr;

// 后台工作线程：重试注册模组，直到成功或收到停止事件
// Background worker thread: retry mod registration until success or stop event
DWORD WINAPI RegisterWorker(void*) {
    CrimsonModRegistration reg{};
    // ABI 版本协商：宿主据此判断回调结构是否兼容
    // ABI version negotiation: the host checks callback-struct compatibility against this
    reg.abi_version = CRIMSON_MOD_SETTINGS_ABI_VERSION;
    reg.mod_id = "sample_nav_mod";
    reg.fallback_name = "Sample Navigation Mod";
    reg.mod_version = "1.0.0";
    reg.mod_author = "dofo7777";
    reg.has_homepage = 1;
    reg.get_mod_info = &SampleGetModInfo;
    reg.get_tabs = &SampleGetTabs;
    reg.get_tab_content = &SampleGetTabContent;
    reg.get_homepage = &SampleGetHomepage;
    reg.on_setting_changed = &SampleOnSettingChanged;
    reg.on_button_clicked = &SampleOnButtonClicked;
    reg.reset_defaults = &SampleResetDefaults;
    reg.on_save_config = &SampleOnSaveConfig;
    reg.on_custom_row_enter = &SampleCustomRowEnter;
    reg.on_custom_row_exit = &SampleCustomRowExit;
    reg.on_custom_row_render = &SampleCustomRowRender;
    reg.on_custom_row_input = &SampleCustomRowInput;

    // 最多重试 100 次，每次间隔 100ms
    // Retry up to 100 times with a 100ms interval
    bool registered = false;
    for (int i = 0; i < 100; ++i) {
        if (crimson::Register(&reg)) {
            crimson::RegisterButton("sample_nav_mod", "General.ResetAll", &SampleRegisteredButtonCb);
            crimson::RegisterItemActivated("sample_nav_mod", "General.Enabled", &SampleRegisteredActivatedCb);
            crimson::RegisterOverlayLayer("sample_nav_mod", "sample_route_overlay", "Route Overlay", 10, &SampleOverlayRender, nullptr);
            registered = true;
            break;
        }
        // 收到停止信号（或等待出错）立即退出
        // Exit immediately when the stop event is signaled (or the wait fails)
        if (WaitForSingleObject(g_stop_event, 100) != WAIT_TIMEOUT) return 0;
    }
    if (!registered) return 0;

    // 后台热键轮询：在菜单关闭时监听 F2 切换路线叠加层显示状态
    // Background hotkey polling: poll F2 while menu is closed to toggle route overlay
    bool prevKeyDown = false;
    while (WaitForSingleObject(g_stop_event, 25) == WAIT_TIMEOUT) {
        // 菜单打开时不响应独立叠加层热键
        // Do not respond to standalone overlay hotkeys while the menu is open
        if (crimson::IsMenuOpen()) {
            prevKeyDown = false;
            continue;
        }
        const bool keyDown = (GetAsyncKeyState(VK_F2) & 0x8000) != 0;
        if (keyDown && !prevKeyDown) {
            g_route_enabled = !g_route_enabled;
            crimson::SetOverlayLayerEnabled("sample_nav_mod", "sample_route_overlay", g_route_enabled);
            UpdateDynamicTitle();
        }
        prevKeyDown = keyDown;
    }
    return 0;
}

} // namespace

extern "C" {

// 导出给测试进程：读取模组内部状态，返回值为保存回调触发次数
// Exported for the test harness: read internal mod state; the return value is the save-callback count
__declspec(dllexport) int SampleMod_GetLastState(bool* out_enabled, float* out_opacity, int* out_style, int* out_reset_count) {
    if (out_enabled) *out_enabled = g_route_enabled;
    if (out_opacity) *out_opacity = g_route_opacity;
    if (out_style) *out_style = g_route_style;
    if (out_reset_count) *out_reset_count = g_reset_clicked_count;
    return g_save_called_count;
}

// 导出给测试进程：读取已注册回调的触发次数
// Exported for the test harness: read the hit counts of the registered callbacks
__declspec(dllexport) void SampleMod_GetExtraCounts(int* out_btn_handler, int* out_act_handler) {
    if (out_btn_handler) *out_btn_handler = g_button_handler_count;
    if (out_act_handler) *out_act_handler = g_activated_handler_count;
}

// 导出给测试进程：读取新生命周期回调计数（全量配置保存、自绘行、第三层自绘页面与叠加层）
// Exported for the test harness: read new lifecycle callback hit counts (bulk config save, custom row, 3rd page & overlay)
__declspec(dllexport) void SampleMod_GetLifecycleCounts(
    int* out_saved_entries, int* out_custom_row_enter, int* out_custom_row_render,
    int* out_custom_page_enter, int* out_custom_page_render, int* out_overlay_render) {
    if (out_saved_entries) *out_saved_entries = g_saved_entries_count;
    if (out_custom_row_enter) *out_custom_row_enter = g_custom_row_enter_count;
    if (out_custom_row_render) *out_custom_row_render = g_custom_row_render_count;
    if (out_custom_page_enter) *out_custom_page_enter = g_custom_page_enter_count;
    if (out_custom_page_render) *out_custom_page_render = g_custom_page_render_count;
    if (out_overlay_render) *out_overlay_render = g_overlay_render_count;
}

} // extern "C"

// DLL 入口：附加时启动注册线程，分离时通知并等待其退出
// DLL entry: start the registration thread on attach; signal and join it on detach
BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID reserved) {
    if (reason == DLL_PROCESS_ATTACH) {
        // 本 DLL 不需要线程级通知，禁用以减少开销
        // No thread-level notifications are needed; disable them to reduce overhead
        DisableThreadLibraryCalls(module);
        g_stop_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (g_stop_event) {
            g_reg_thread = CreateThread(nullptr, 0, RegisterWorker, nullptr, 0, nullptr);
        }
    } else if (reason == DLL_PROCESS_DETACH && !reserved) {
        // reserved 非空表示进程终止，此时跳过清理
        // reserved != null means process termination; skip cleanup in that case
        if (g_stop_event) SetEvent(g_stop_event);
        if (g_reg_thread) {
            WaitForSingleObject(g_reg_thread, 2000);
            CloseHandle(g_reg_thread);
        }
        if (g_stop_event) CloseHandle(g_stop_event);
        crimson::Unregister("sample_nav_mod");
    }
    return TRUE;
}
