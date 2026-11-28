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
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace {
// 一次连接复用函数表，模组对象绑定 ID。
// Connect once and reuse the table through a mod object with a bound ID.
crimson::Client g_client;
crimson::Mod g_mod(g_client, "sample_nav_mod");

// 独立弹窗使用 v1 的句柄与单次结果回调，不复用按钮确认属性。
// Standalone dialogs use v1 handles and one-shot result callbacks independently of button confirmation properties.
struct DialogDemoState {
    CrimsonDialogHandle handle = 0;
    CrimsonDialogResult result = CRIMSON_DIALOG_CANCELLED;
    int callback_count = 0;
    bool chinese = false;
};
DialogDemoState g_dialog_demo;

CrimsonModSettingItem DialogResultItem(bool chinese) {
    const char* message = chinese ? "尚未选择" : "No selection yet";
    if (g_dialog_demo.callback_count) {
        if (g_dialog_demo.result == CRIMSON_DIALOG_YES) message = chinese ? "已确认" : "Confirmed";
        else if (g_dialog_demo.result == CRIMSON_DIALOG_NO) message = chinese ? "已取消" : "Declined";
        else message = chinese ? "弹窗已关闭" : "Dialog closed";
    }
    return crimson::Item(CRIMSON_CONTROL_STATUS_BADGE, "General.DialogResult",
        chinese ? "最近弹窗结果" : "Last Dialog Result", crimson::Value(message));
}

void SampleDialogResult(CrimsonDialogHandle handle, CrimsonDialogResult result, void*) {
    if (g_dialog_demo.handle != handle) return;
    g_dialog_demo.handle = 0;
    g_dialog_demo.result = result;
    ++g_dialog_demo.callback_count;
    g_mod.UpdateItem("tab_general", DialogResultItem(g_dialog_demo.chinese));
}

void ShowSampleDialog(bool hold) {
    if (g_dialog_demo.handle) return;
    const bool zh = g_dialog_demo.chinese;
    CrimsonDialogOptions options{};
    options.title = zh ? "示例模组弹窗" : "Sample Mod Dialog";
    options.message = hold
        ? (zh ? "长按确认 1 秒，或取消返回。选择结果会显示在设置列表中。" : "Hold Confirm for one second, or cancel. Your choice appears in the settings list.")
        : (zh ? "确认或取消后，选择结果会显示在设置列表中。" : "Confirm or cancel. Your choice appears in the settings list.");
    options.yes_text = zh ? "确认" : "Confirm";
    options.no_text = zh ? "取消" : "Cancel";
    options.yes_hold_ms = hold ? 1000 : 0;
    options.on_result = &SampleDialogResult;
    g_dialog_demo.handle = g_mod.ShowDialog(options);
}

void SetRouteOverlayEnabled(bool enabled) {
    CrimsonOverlayLayer update{};
    update.fields = CRIMSON_OVERLAY_ENABLED;
    update.enabled = enabled;
    g_mod.SetOverlay("sample_route_overlay", &update);
}


// 模组示例状态（模拟各设置项的当前值）
// Sample mod state (simulated current values of the settings)
bool g_route_enabled = false;
float g_route_opacity = 0.85f;
int g_route_style = 1;
struct RouteFontState {
    std::string name = "Auto";
    std::wstring family;
};
std::mutex g_route_font_mutex;
RouteFontState g_route_font;
std::string g_saved_route_font;

// 仅在设置变化时转换 UTF-8 字体名；快照使渲染与配置回调安全共享字体状态。
// Convert UTF-8 font names only when settings change; snapshots safely share font state between rendering and config callbacks.
void SetRouteFont(const char* name) {
    RouteFontState next;
    if (name && *name) next.name = name;
    if (next.name != "Auto" && next.name != "Game") {
        const int length = static_cast<int>(next.name.size());
        const int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, next.name.data(), length, nullptr, 0);
        if (count > 0) {
            next.family.resize(count);
            MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, next.name.data(), length, next.family.data(), count);
        }
    }
    std::lock_guard<std::mutex> lock(g_route_font_mutex);
    g_route_font = std::move(next);
}

RouteFontState GetRouteFont() {
    std::lock_guard<std::mutex> lock(g_route_font_mutex);
    return g_route_font;
}

int g_preset_mode = 0;
int g_scale_num = 100;
std::string g_label = "Crimson";
std::string g_notes = "Line 1\nLine 2";
std::string g_date = "2026-11-21";
std::string g_time = "11:30:00";
// 手柄 LT + RT 组合键示例，使用可读的逗号分隔名称。
// Gamepad LT + RT combo example using readable comma-separated names.
std::string g_hotkey = "LeftTrigger,RightTrigger";
std::string g_route_hotkey = "F2"; // 默认 F2（虚拟键码 113 = VK_F2）
// default F2 (virtual-key code 113 = VK_F2)
int g_multi_flags = 5; // 二进制 0101：默认选中第 1、3 项
// binary 0101: items 1 & 3 selected by default
std::string g_spawn_range = "15,65";
std::string g_open_file_path;
std::string g_export_folder_path;
std::string g_save_preset_path;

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

// 自绘页面与波形交互状态
// Custom page and waveform interactive state
int g_custom_page_mode = 0;
float g_custom_page_freq = 440.0f;
float g_custom_page_amplitude = 0.75f;
int g_custom_page_focused_btn = 0;
float g_custom_page_mouse_x = -1.0f;
float g_custom_page_mouse_y = -1.0f;

// 自绘页面 7 枚交互按钮的矩形布局结构体
// Geometry layout struct for the 7 interactive buttons on the custom page
struct CustomPageButtonLayout {
    D2D1_RECT_F rects[7];
};

// 缓存最近一次渲染的自绘页面按钮几何布局，保证输入命中测试与渲染完全对齐
// Cache button geometry from latest render to ensure input hit testing matches rendering exactly
CustomPageButtonLayout g_custom_page_btn_layout{};

// 辅助计算自绘页面 7 枚按钮的几何布局
// Helper to compute geometry layout for 7 buttons on the custom page
CustomPageButtonLayout ComputeCustomPageButtons(float panelLeft, float panelTop, float panelWidth) {
    CustomPageButtonLayout layout{};
    const float btnW = (panelWidth - 60.0f) * 0.5f;
    const float btnH = 38.0f;
    const float startY = panelTop + 145.0f;
    // 0: 正弦波 / Sine, 1: 方波 / Square
    // 0: Sine, 1: Square
    layout.rects[0] = D2D1::RectF(panelLeft + 20.0f, startY, panelLeft + 20.0f + btnW, startY + btnH);
    layout.rects[1] = D2D1::RectF(panelLeft + 40.0f + btnW, startY, panelLeft + 40.0f + 2.0f * btnW, startY + btnH);
    // 2: 三角波 / Triangle, 3: 频谱 / Spectrum
    // 2: Triangle, 3: Spectrum
    layout.rects[2] = D2D1::RectF(panelLeft + 20.0f, startY + 48.0f, panelLeft + 20.0f + btnW, startY + 48.0f + btnH);
    layout.rects[3] = D2D1::RectF(panelLeft + 40.0f + btnW, startY + 48.0f, panelLeft + 40.0f + 2.0f * btnW, startY + 48.0f + btnH);
    // 4: 降低频率 / Freq -, 5: 增加频率 / Freq +
    // 4: Freq -, 5: Freq +
    layout.rects[4] = D2D1::RectF(panelLeft + 20.0f, startY + 104.0f, panelLeft + 20.0f + btnW, startY + 104.0f + btnH);
    layout.rects[5] = D2D1::RectF(panelLeft + 40.0f + btnW, startY + 104.0f, panelLeft + 40.0f + 2.0f * btnW, startY + 104.0f + btnH);
    // 6: 返回设置页 / Return
    // 6: Return
    layout.rects[6] = D2D1::RectF(panelLeft + 20.0f, startY + 160.0f, panelLeft + 40.0f + 2.0f * btnW, startY + 160.0f + btnH);
    return layout;
}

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
    // 示例使用保留示例域名；实际模组应填写自己的完整主页网址。
    // The sample uses the reserved example domain; real mods should provide their full homepage URL.
    out_hp->url = "https://example.com/";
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
                    if (st.s.empty()) { st.s = "F5"; st.c = { 249, 213, 152, 255 }; }
                    item = crimson::Keybind(kPtr, tPtr, "F5", dPtr);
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
                                     zh ? "保存后提示重启游戏生效的示例。" : "Demonstrates a game restart notice after saving changes.");
        it3.requires_restart = 1;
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

        auto it8 = crimson::GamepadBind("General.Hotkey", zh ? "切换覆盖层快捷键 (手柄)" : "Toggle Overlay Gamepad Combo", "LeftTrigger,RightTrigger",
                                        zh ? "支持手柄组合键与原生按键图标展示。" : "Gamepad combo hotkey preview & capture.");
        it8.current_value = crimson::Value(g_hotkey.c_str());
        s_items.push_back(it8);

        auto it8k = crimson::Keybind("General.RouteHotkey", zh ? "切换覆盖层快捷键 (键盘)" : "Toggle Overlay Keyboard Hotkey", "F2",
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
            zh ? "点击此按钮或切换上方开关时，会立即更新此项标题。"
               : "Clicking this button or toggling above immediately updates this title."));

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
                                               : "Height determined by mod, contents fully custom-rendered.", true));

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
                                          zh ? "立即修改选项的控件类型、值、约束与标题。"
                                             : "Immediately updates the item's type, value, constraints and title."));

        // [GameHTML] settingsview.html:275-297 SettingButton；modalmessage.thtml:28-60：独立按钮示范当前 v1 弹窗接口。
        // [GameHTML] settingsview.html:275-297 SettingButton; modalmessage.thtml:28-60: separate buttons demonstrate current v1 dialogs.
        g_dialog_demo.chinese = zh;
        s_items.push_back(crimson::Button("General.ShowDialog", zh ? "独立弹窗示例" : "Standalone Dialog",
            zh ? "打开" : "Open", zh ? "显示确认弹窗，并通过回调更新下方结果。" : "Show a confirmation dialog and update the result through its callback."));
        s_items.push_back(crimson::Button("General.ShowHoldDialog", zh ? "长按确认弹窗" : "Hold-to-Confirm Dialog",
            zh ? "打开" : "Open", zh ? "长按确认 1 秒，取消按钮可直接点击。" : "Hold Confirm for one second; Cancel responds to a click."));
        s_items.push_back(DialogResultItem(zh));
        const uint32_t coreCount = static_cast<uint32_t>(s_items.size());

        // 新增高级控件演示分组（支持折叠，涵盖确认按钮、多选复选、范围双滑块、进度条、状态徽章、表格与全屏文件浏览/保存）
        // New advanced controls showcase section (collapsible; covers confirm button, multi-select, range slider, progress bar, status badges, table and full-screen file browser/save)
        const uint32_t advStart = static_cast<uint32_t>(s_items.size());
        {
            // 1. 带自定义确认弹窗的按钮
            // 1. Button with custom confirmation modal
            auto btnConfirm = crimson::Button(
                "General.ConfirmDanger",
                zh ? "清理测试缓存（带弹窗确认）" : "Purge Test Cache (Confirm)",
                zh ? "清理" : "Purge",
                zh ? "点击后先弹出游戏原生风格的确认弹窗，可自定义提示正文与是/否按钮文案。"
                   : "Opens a game-native confirmation modal with custom prompt and Yes/No labels before executing.");
            btnConfirm.constraints.confirm_title = zh ? "确认清理缓存" : "Confirm Cache Purge";
            btnConfirm.constraints.confirm_message = zh ? "确定要立即清理全部测试缓存吗？此操作演示按钮的自定义确认弹窗属性。"
                                                        : "Are you sure you want to purge all test cache? Demonstrates custom button confirm modal.";
            btnConfirm.constraints.confirm_yes_text = zh ? "立即清理" : "Yes, Purge";
            btnConfirm.constraints.confirm_no_text = zh ? "暂不清理" : "Keep Cache";
            s_items.push_back(btnConfirm);

            // 2. 多选复选组演示，只修改示例状态。
            // 2. Multi-select checkbox group
            static const char* kMultiOptsZh[] = { "显示主线标记", "显示支线标记", "显示采集点", "显示传送点" };
            static const char* kMultiOptsEn[] = { "Main Quests", "Side Quests", "Gathering Nodes", "Fast Travel" };
            CrimsonModSettingItem multi{};
            multi.key = "General.MultiFlags";
            multi.title = zh ? "地图标记（多选演示）" : "Map Markers (Multi-select Demo)";
            multi.description = zh ? "展开后点击选项行可勾选或取消；键盘或手柄可用确认键切换。此项仅演示多选交互，不会改变游戏地图。"
                                   : "Expand and click an option row to select or clear it, or use the keyboard or gamepad confirm button. This demonstrates selection only and does not change the game map.";
            multi.control_type = CRIMSON_CONTROL_MULTI_SELECT;
            multi.default_value = crimson::Value(5);
            multi.current_value = crimson::Value(g_multi_flags);
            multi.constraints.options = zh ? kMultiOptsZh : kMultiOptsEn;
            multi.constraints.option_count = 4;
            s_items.push_back(multi);

            // 3. 范围双滑块（min ~ max）
            // 3. Dual-thumb range slider (min ~ max)
            CrimsonModSettingItem range{};
            range.key = "General.SpawnRange";
            range.title = zh ? "随机刷新距离区间 (m)" : "Spawn Distance Range (m)";
            range.description = zh ? "单行双游标滑块：鼠标拖动最近游标，键盘/手柄按确认键切换调节下界或上界。"
                                   : "Dual-thumb range slider: drag nearest thumb with mouse, or press Activate to switch min/max thumb.";
            range.control_type = CRIMSON_CONTROL_RANGE_SLIDER;
            range.default_value = crimson::Value("15,65");
            range.current_value = crimson::Value(g_spawn_range.c_str());
            range.constraints.min_value = 0.0f;
            range.constraints.max_value = 100.0f;
            range.constraints.step = 5.0f;
            range.constraints.is_integer = 1;
            s_items.push_back(range);

            // 4. 只读进度指示条（支持自定义填充文本与语义色调）
            // 4. Read-only progress bar (custom overlay text and semantic tone)
            CrimsonModSettingItem prog{};
            prog.key = "General.LoadProgress";
            prog.title = zh ? "资源预热进度" : "Asset Warmup Progress";
            prog.description = zh ? "只读进度条控件，支持自定义填充文本与语义色调。" : "Read-only progress bar with custom fill text and semantic tone.";
            prog.control_type = CRIMSON_CONTROL_PROGRESS_BAR;
            prog.default_value = crimson::Value(72.0f);
            prog.current_value = crimson::Value(72.0f);
            prog.constraints.min_value = 0.0f;
            prog.constraints.max_value = 100.0f;
            prog.constraints.status_tone = CRIMSON_STATUS_OK;
            prog.constraints.overlay_text = zh ? "72% — 已就绪" : "72% — Ready";
            prog.read_only = 1;
            s_items.push_back(prog);

            // 5. 只读状态徽章（正常绿 / 降级黄 / 失败红）
            // 5. Read-only status badges (green OK / yellow warning / red error)
            CrimsonModSettingItem stOk{};
            stOk.key = "General.StatusOk";
            stOk.title = zh ? "渲染 Hook 状态" : "Render Hook Status";
            stOk.description = zh ? "只读状态徽章（绿色正常）。" : "Read-only status badge (green OK).";
            stOk.control_type = CRIMSON_CONTROL_STATUS_BADGE;
            stOk.default_value = crimson::Value(zh ? "正常 (DX12)" : "Active (DX12)");
            stOk.current_value = stOk.default_value;
            stOk.constraints.status_tone = CRIMSON_STATUS_OK;
            stOk.read_only = 1;
            s_items.push_back(stOk);

            CrimsonModSettingItem stWarn{};
            stWarn.key = "General.StatusWarn";
            stWarn.title = zh ? "输入法桥接状态" : "IME Bridge Status";
            stWarn.description = zh ? "只读状态徽章（黄色降级）。" : "Read-only status badge (yellow warning).";
            stWarn.control_type = CRIMSON_CONTROL_STATUS_BADGE;
            stWarn.default_value = crimson::Value(zh ? "降级 (兼容模式)" : "Degraded (Fallback)");
            stWarn.current_value = stWarn.default_value;
            stWarn.constraints.status_tone = CRIMSON_STATUS_WARNING;
            stWarn.read_only = 1;
            s_items.push_back(stWarn);

            CrimsonModSettingItem stErr{};
            stErr.key = "General.StatusErr";
            stErr.title = zh ? "实验性签名契约" : "Experimental Signature";
            stErr.description = zh ? "只读状态徽章（红色失败）。" : "Read-only status badge (red error).";
            stErr.control_type = CRIMSON_CONTROL_STATUS_BADGE;
            stErr.default_value = crimson::Value(zh ? "未命中 (已安全停用)" : "Failed (Fail-Closed)");
            stErr.current_value = stErr.default_value;
            stErr.constraints.status_tone = CRIMSON_STATUS_ERROR;
            stErr.read_only = 1;
            s_items.push_back(stErr);

            // 6. 结构化表格控件
            // 6. Structured table control
            static const char* kTblHeadersZh[] = { "模块", "状态", "耗时" };
            static const char* kTblHeadersEn[] = { "Module", "Status", "Latency" };
            static const char* kTblCellsZh[] = {
                "DXGI Present", "已安装", "0.08 ms",
                "TSF 输入法",   "UI-Less", "0.02 ms",
                "配置持久化",   "异步写回", "0.15 ms"
            };
            static const char* kTblCellsEn[] = {
                "DXGI Present", "Installed", "0.08 ms",
                "TSF IME",      "UI-Less",   "0.02 ms",
                "Config Store", "Async I/O", "0.15 ms"
            };
            CrimsonModSettingItem tbl{};
            tbl.key = "General.DiagTable";
            tbl.title = zh ? "诊断状态表（表格控件）" : "Diagnostics Table";
            tbl.description = zh ? "结构化只读表格控件，支持自定义列头与多行单元格。" : "Structured read-only table control with headers and rows.";
            tbl.control_type = CRIMSON_CONTROL_TABLE;
            tbl.constraints.table_headers = zh ? kTblHeadersZh : kTblHeadersEn;
            tbl.constraints.table_column_count = 3;
            tbl.constraints.table_cells = zh ? kTblCellsZh : kTblCellsEn;
            tbl.constraints.table_row_count = 3;
            tbl.read_only = 1;
            s_items.push_back(tbl);

            // 大表演示保留 600 行，并覆盖显式换行和长文本自动折行；回调返回后存储仍有效。
            // The large-table example retains 600 rows with explicit newlines and wrapped text; storage survives the callback.
            static std::vector<std::string> largeTableText;
            static std::vector<const char*> largeTableCells;
            largeTableText.clear();
            largeTableCells.clear();
            largeTableText.reserve(1800);
            for (unsigned r = 0; r < 600; ++r) {
                largeTableText.push_back(std::to_string(r + 1));
                largeTableText.push_back(zh ? "首行\n第二行" : "First line\nSecond line");
                largeTableText.push_back(zh ? "这一列展示较长的文本，应该按照列宽自动换行，并且完整显示在同一个单元格中。"
                    : "This longer cell wraps to the column width and remains fully readable within the same table row.");
            }
            for (const auto& text : largeTableText) largeTableCells.push_back(text.c_str());
            CrimsonModSettingItem largeTable = tbl;
            largeTable.key = "General.LargeTable";
            largeTable.title = zh ? "600 行表格" : "600 row table";
            largeTable.description = zh ? "滚动浏览全部 600 行，列内换行与行高自动适配。" : "Scroll through all 600 rows with wrapping cells and automatic row heights.";
            static const char* largeHeadersZh[]{"序号", "换行", "说明"};
            static const char* largeHeadersEn[]{"Number", "Newlines", "Description"};
            largeTable.constraints.table_headers = zh ? largeHeadersZh : largeHeadersEn;
            largeTable.constraints.table_cells = largeTableCells.data();
            largeTable.constraints.table_row_count = 600;
            s_items.push_back(largeTable);

            // 7. 全屏游戏设置风格文件浏览 / 文件夹选择 / 文件保存（含覆盖确认）
            // 7. Full-screen game-settings-styled file open / folder select / file save (with overwrite confirm)
            CrimsonModSettingItem fpOpen{};
            fpOpen.key = "General.OpenConfigFile";
            fpOpen.title = zh ? "浏览配置文件（打开文件）" : "Browse Config File (Open)";
            fpOpen.description = zh ? "打开全屏原生风格文件浏览器选择 .ini / .json 文件。" : "Opens full-screen native file browser for .ini / .json files.";
            fpOpen.control_type = CRIMSON_CONTROL_FILE_PATH;
            fpOpen.default_value = crimson::Value("");
            fpOpen.current_value = crimson::Value(g_open_file_path.c_str());
            fpOpen.constraints.file_dialog_mode = CRIMSON_FILE_OPEN;
            fpOpen.constraints.file_filter = ".ini;.json;.txt";
            s_items.push_back(fpOpen);

            CrimsonModSettingItem fpDir{};
            fpDir.key = "General.SelectExportDir";
            fpDir.title = zh ? "导出目录（选择文件夹）" : "Export Directory (Select Folder)";
            fpDir.description = zh ? "使用全屏原生风格文件浏览器选择目标文件夹。" : "Select a destination folder using the full-screen native browser.";
            fpDir.control_type = CRIMSON_CONTROL_FILE_PATH;
            fpDir.default_value = crimson::Value("");
            fpDir.current_value = crimson::Value(g_export_folder_path.c_str());
            fpDir.constraints.file_dialog_mode = CRIMSON_FILE_SELECT_FOLDER;
            s_items.push_back(fpDir);

            CrimsonModSettingItem fpSave{};
            fpSave.key = "General.SavePresetFile";
            fpSave.title = zh ? "保存预设文件（含覆盖确认）" : "Save Preset File (Overwrite Confirm)";
            fpSave.description = zh ? "支持输入新文件名或选择已有文件，覆盖已有文件时弹出原生确认弹窗。"
                                    : "Supports entering a filename or picking an existing file with native overwrite confirmation.";
            fpSave.control_type = CRIMSON_CONTROL_FILE_PATH;
            fpSave.default_value = crimson::Value("");
            fpSave.current_value = crimson::Value(g_save_preset_path.c_str());
            fpSave.constraints.file_dialog_mode = CRIMSON_FILE_SAVE;
            fpSave.constraints.confirm_overwrite = 1;
            fpSave.constraints.file_filter = ".ini;.json";
            s_items.push_back(fpSave);
        }
        const uint32_t advCount = static_cast<uint32_t>(s_items.size()) - advStart;
        const uint32_t fillerStart = static_cast<uint32_t>(s_items.size());
        AppendFillerItems(s_items, s_pool, "General.Filler", "常规测试项", "General Filler", 90, zh);

        // 切分为 4 个分区：核心项、可折叠的高级新控件演示区、以及两批填充项（第二批默认折叠）
        // Split into 4 sections: core items, collapsible new-controls showcase, and two filler batches (collapsible)
        s_sections.push_back({ "sec_core", zh ? "核心选项" : "Core Options", s_items.data(), coreCount, 0, 0, {0, 0} });
        s_sections.push_back({ "sec_new_controls", zh ? "新控件与交互演示（可折叠）" : "New Controls Showcase (Collapsible)", s_items.data() + advStart, advCount, 1, 0, {0, 0} });
        s_sections.push_back({ "sec_gen_filler_a", zh ? "常规批量测试 (1-45)" : "General Batch A (1-45)", s_items.data() + fillerStart, 45, 1, 0, {0, 0} });
        s_sections.push_back({ "sec_gen_filler_b", zh ? "常规批量测试 (46-90，默认折叠)" : "General Batch B (46-90, Collapsed)", s_items.data() + fillerStart + 45, 45, 1, 1, {0, 0} });
    // 视觉页签：透明度、颜色主题、自定义颜色与叠加层字体
    // Visuals tab: opacity, color theme, custom color and overlay font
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
                                 zh ? "展开可调节 RGBA 通道与十六进制颜色。" : "Expands to RGBA sliders and native Hex input.");
        v2.current_value = crimson::Value(g_route_color);
        s_items.push_back(v2);

        // [GameHTML] settingsview.html:275-297 SettingButton：字体选择使用宿主提供的独立设置行与全屏选择页。
        // [GameHTML] settingsview.html:275-297 SettingButton: font selection uses the host's separate setting row and full-screen picker.
        static const char* kFontOptions[] = { "Game" };
        auto font = crimson::Item(CRIMSON_CONTROL_FONT, "Visuals.Font", zh ? "叠加层字体" : "Overlay Font", crimson::Value("Auto"));
        font.description = zh ? "选择游戏字体或系统字体，立即应用于路线叠加层。" : "Choose the game font or a system font for the route overlay.";
        font.constraints.options = kFontOptions;
        font.constraints.option_count = 1;
        font.constraints.max_length = 256;
        font.current_value = crimson::Value(intern(GetRouteFont().name));
        s_items.push_back(font);
        const uint32_t appearanceCount = static_cast<uint32_t>(s_items.size());
        AppendFillerItems(s_items, s_pool, "Visuals.Filler", "视觉测试项", "Visuals Filler", 100, zh);

        s_sections.push_back({ "sec_appearance", zh ? "外观设置" : "Appearance", s_items.data(), appearanceCount });
        s_sections.push_back({ "sec_vis_filler_a", zh ? "着色与材质测试 (1-50)" : "Shader & Material Batch A", s_items.data() + appearanceCount, 50 });
        s_sections.push_back({ "sec_vis_filler_b", zh ? "着色与材质测试 (51-100)" : "Shader & Material Batch B", s_items.data() + appearanceCount + 50, 50 });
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
    g_mod.UpdateItem("tab_general", btn);
}

// 导出回调：设置变更时同步到全局状态
// Exported callback: sync the changed setting into the global state
void SampleOnSettingChanged(const char*, const char* key, const CrimsonSettingValue* new_value, void*) {
    if (!key || !new_value) return;
    if (std::strcmp(key, "General.Enabled") == 0 && new_value->type == CRIMSON_VALUE_BOOL) {
        g_route_enabled = (new_value->bool_val != 0);
        SetRouteOverlayEnabled(g_route_enabled);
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
    } else if (std::strcmp(key, "General.MultiFlags") == 0 && new_value->type == CRIMSON_VALUE_INT) {
        g_multi_flags = new_value->int_val;
    } else if (std::strcmp(key, "General.SpawnRange") == 0 && new_value->type == CRIMSON_VALUE_STRING) {
        g_spawn_range = new_value->str_val ? new_value->str_val : "15,65";
    } else if (std::strcmp(key, "General.OpenConfigFile") == 0 && new_value->type == CRIMSON_VALUE_STRING) {
        g_open_file_path = new_value->str_val ? new_value->str_val : "";
    } else if (std::strcmp(key, "General.SelectExportDir") == 0 && new_value->type == CRIMSON_VALUE_STRING) {
        g_export_folder_path = new_value->str_val ? new_value->str_val : "";
    } else if (std::strcmp(key, "General.SavePresetFile") == 0 && new_value->type == CRIMSON_VALUE_STRING) {
        g_save_preset_path = new_value->str_val ? new_value->str_val : "";
    } else if (std::strcmp(key, "General.EmptyAction") == 0) {
        ++g_button_handler_count;
    } else if (std::strcmp(key, "Visuals.Opacity") == 0 && new_value->type == CRIMSON_VALUE_FLOAT) {
        g_route_opacity = new_value->float_val;
    } else if (std::strcmp(key, "Visuals.Style") == 0 && new_value->type == CRIMSON_VALUE_INT) {
        g_route_style = new_value->int_val;
    } else if (std::strcmp(key, "Visuals.Color") == 0 && new_value->type == CRIMSON_VALUE_COLOR) {
        g_route_color = new_value->color_val;
    } else if (std::strcmp(key, "Visuals.Font") == 0 && new_value->type == CRIMSON_VALUE_STRING) {
        SetRouteFont(new_value->str_val);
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

// 第三层自绘页面进入回调
// Third-level custom page enter callback
void SampleCustomPageEnter(const char*, void*) {
    ++g_custom_page_enter_count;
}

// 第三层自绘页面退出回调
// Third-level custom page exit callback
void SampleCustomPageExit(const char*, void*) {
    ++g_custom_page_exit_count;
}

// 第三层自绘页面绘制回调：使用 Direct2D 硬件目标绘制全屏示波器网格、动态矢量波形与交互控制面板
// Third-level custom page render callback: draws fullscreen oscilloscope grid, dynamic vector waveforms and interactive controls via Direct2D
void SampleCustomPageRender(const char*, const CrimsonCustomRenderContext* ctx, void*) {
    ++g_custom_page_render_count;
    if (!ctx || !ctx->d2d1_render_target) return;
    auto* rt = static_cast<ID2D1RenderTarget*>(ctx->d2d1_render_target);
    auto* dwrite = static_cast<IDWriteFactory*>(ctx->dwrite_factory);

    // [GameCSS] settingsview.css:59 全屏内容区域裁剪与背景
    // [GameCSS] settingsview.css:59 fullscreen content bounds and background
    const D2D1_RECT_F pageBounds = D2D1::RectF(ctx->left, ctx->top, ctx->right, ctx->bottom);
    const float pageW = pageBounds.right - pageBounds.left;

    ID2D1SolidColorBrush* bgPanelBrush = nullptr;
    ID2D1SolidColorBrush* borderBrush = nullptr;
    ID2D1SolidColorBrush* goldBrush = nullptr;
    ID2D1SolidColorBrush* textBrush = nullptr;
    ID2D1SolidColorBrush* dimTextBrush = nullptr;
    ID2D1SolidColorBrush* scopeBgBrush = nullptr;
    ID2D1SolidColorBrush* scopeGridBrush = nullptr;
    ID2D1SolidColorBrush* waveBrush = nullptr;
    ID2D1SolidColorBrush* btnBgNormal = nullptr;
    ID2D1SolidColorBrush* btnBgFocus = nullptr;
    ID2D1SolidColorBrush* btnBorderNormal = nullptr;
    ID2D1SolidColorBrush* btnBorderFocus = nullptr;

    rt->CreateSolidColorBrush(D2D1::ColorF(18.0f / 255.0f, 17.0f / 255.0f, 16.0f / 255.0f, 0.96f), &bgPanelBrush);
    rt->CreateSolidColorBrush(D2D1::ColorF(203.0f / 255.0f, 168.0f / 255.0f, 114.0f / 255.0f, 0.85f), &borderBrush);
    rt->CreateSolidColorBrush(D2D1::ColorF(249.0f / 255.0f, 213.0f / 255.0f, 152.0f / 255.0f, 1.0f), &goldBrush);
    rt->CreateSolidColorBrush(D2D1::ColorF(242.0f / 255.0f, 238.0f / 255.0f, 235.0f / 255.0f, 0.95f), &textBrush);
    rt->CreateSolidColorBrush(D2D1::ColorF(160.0f / 255.0f, 152.0f / 255.0f, 142.0f / 255.0f, 0.80f), &dimTextBrush);
    rt->CreateSolidColorBrush(D2D1::ColorF(8.0f / 255.0f, 16.0f / 255.0f, 20.0f / 255.0f, 0.98f), &scopeBgBrush);
    rt->CreateSolidColorBrush(D2D1::ColorF(18.0f / 255.0f, 36.0f / 255.0f, 44.0f / 255.0f, 0.60f), &scopeGridBrush);
    rt->CreateSolidColorBrush(D2D1::ColorF(69.0f / 255.0f, 223.0f / 255.0f, 184.0f / 255.0f, 0.95f), &waveBrush);
    rt->CreateSolidColorBrush(D2D1::ColorF(28.0f / 255.0f, 26.0f / 255.0f, 24.0f / 255.0f, 0.90f), &btnBgNormal);
    rt->CreateSolidColorBrush(D2D1::ColorF(55.0f / 255.0f, 48.0f / 255.0f, 38.0f / 255.0f, 0.95f), &btnBgFocus);
    rt->CreateSolidColorBrush(D2D1::ColorF(75.0f / 255.0f, 68.0f / 255.0f, 58.0f / 255.0f, 0.75f), &btnBorderNormal);
    rt->CreateSolidColorBrush(D2D1::ColorF(249.0f / 255.0f, 213.0f / 255.0f, 152.0f / 255.0f, 0.95f), &btnBorderFocus);

    // 1. 绘制主面板背景与金边外框
    // 1. Draw main panel backplate and gold border
    if (bgPanelBrush) rt->FillRoundedRectangle(D2D1::RoundedRect(pageBounds, 4.0f, 4.0f), bgPanelBrush);
    if (borderBrush) rt->DrawRoundedRectangle(D2D1::RoundedRect(pageBounds, 4.0f, 4.0f), borderBrush, 1.5f);

    // 绘制四角 14px 装饰折线（对齐游戏原生对话框面板风格）
    // Draw 14px corner brackets (aligned with native game dialog panel style)
    if (goldBrush) {
        const float cLen = 14.0f;
        // 左上角
        // Top-left
        rt->DrawLine(D2D1::Point2F(pageBounds.left, pageBounds.top + cLen), D2D1::Point2F(pageBounds.left, pageBounds.top), goldBrush, 2.5f);
        rt->DrawLine(D2D1::Point2F(pageBounds.left, pageBounds.top), D2D1::Point2F(pageBounds.left + cLen, pageBounds.top), goldBrush, 2.5f);
        // 右上角
        // Top-right
        rt->DrawLine(D2D1::Point2F(pageBounds.right - cLen, pageBounds.top), D2D1::Point2F(pageBounds.right, pageBounds.top), goldBrush, 2.5f);
        rt->DrawLine(D2D1::Point2F(pageBounds.right, pageBounds.top), D2D1::Point2F(pageBounds.right, pageBounds.top + cLen), goldBrush, 2.5f);
        // 左下角
        // Bottom-left
        rt->DrawLine(D2D1::Point2F(pageBounds.left, pageBounds.bottom - cLen), D2D1::Point2F(pageBounds.left, pageBounds.bottom), goldBrush, 2.5f);
        rt->DrawLine(D2D1::Point2F(pageBounds.left, pageBounds.bottom), D2D1::Point2F(pageBounds.left + cLen, pageBounds.bottom), goldBrush, 2.5f);
        // 右下角
        // Bottom-right
        rt->DrawLine(D2D1::Point2F(pageBounds.right - cLen, pageBounds.bottom), D2D1::Point2F(pageBounds.right, pageBounds.bottom), goldBrush, 2.5f);
        rt->DrawLine(D2D1::Point2F(pageBounds.right, pageBounds.bottom), D2D1::Point2F(pageBounds.right, pageBounds.bottom - cLen), goldBrush, 2.5f);
    }

    // 2. 绘制顶部标题横栏与分割线
    // 2. Draw top title bar and divider line
    if (dwrite && goldBrush && dimTextBrush) {
        IDWriteTextFormat* tfTitle = nullptr;
        IDWriteTextFormat* tfSub = nullptr;
        if (SUCCEEDED(dwrite->CreateTextFormat(L"Microsoft YaHei UI", nullptr, DWRITE_FONT_WEIGHT_BOLD,
                                               DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 20.0f, L"", &tfTitle))) {
            const wchar_t* titleStr = L"示例模组自绘三级全屏页面 & Sample Mod Custom 3rd-Level Page";
            rt->DrawTextW(titleStr, static_cast<UINT32>(wcslen(titleStr)), tfTitle,
                          D2D1::RectF(pageBounds.left + 24.0f, pageBounds.top + 16.0f, pageBounds.right - 24.0f, pageBounds.top + 42.0f), goldBrush);
            tfTitle->Release();
        }
        if (SUCCEEDED(dwrite->CreateTextFormat(L"Microsoft YaHei UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                               DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 13.0f, L"", &tfSub))) {
            const wchar_t* subStr = L"实时 Direct2D 矢量示波器与交互式控制台 · 完全由模组接管渲染与输入管线";
            rt->DrawTextW(subStr, static_cast<UINT32>(wcslen(subStr)), tfSub,
                          D2D1::RectF(pageBounds.left + 24.0f, pageBounds.top + 44.0f, pageBounds.right - 24.0f, pageBounds.top + 64.0f), dimTextBrush);
            tfSub->Release();
        }
    }
    if (borderBrush) {
        rt->DrawLine(D2D1::Point2F(pageBounds.left + 20.0f, pageBounds.top + 72.0f),
                     D2D1::Point2F(pageBounds.right - 20.0f, pageBounds.top + 72.0f), borderBrush, 1.0f);
    }

    // 3. 布局左侧示波器与右侧控制面板
    // 3. Layout left oscilloscope and right control panel
    const float contentTop = pageBounds.top + 84.0f;
    const float contentBottom = pageBounds.bottom - 46.0f;
    const float splitX = pageBounds.left + pageW * 0.64f;

    const D2D1_RECT_F scopeBounds = D2D1::RectF(pageBounds.left + 20.0f, contentTop, splitX - 10.0f, contentBottom);
    const D2D1_RECT_F panelBounds = D2D1::RectF(splitX + 10.0f, contentTop, pageBounds.right - 20.0f, contentBottom);

    // 绘制示波器底板与微光网格
    // Draw oscilloscope screen backplate and subtle grid
    if (scopeBgBrush) rt->FillRoundedRectangle(D2D1::RoundedRect(scopeBounds, 4.0f, 4.0f), scopeBgBrush);
    if (scopeGridBrush) {
        // 水平网格线
        // Horizontal grid lines
        for (float gy = scopeBounds.top + 36.0f; gy < scopeBounds.bottom - 10.0f; gy += 36.0f) {
            rt->DrawLine(D2D1::Point2F(scopeBounds.left + 4.0f, gy), D2D1::Point2F(scopeBounds.right - 4.0f, gy), scopeGridBrush, 1.0f);
        }
        // 垂直网格线
        // Vertical grid lines
        for (float gx = scopeBounds.left + 40.0f; gx < scopeBounds.right - 10.0f; gx += 40.0f) {
            rt->DrawLine(D2D1::Point2F(gx, scopeBounds.top + 4.0f), D2D1::Point2F(gx, scopeBounds.bottom - 4.0f), scopeGridBrush, 1.0f);
        }
    }
    if (borderBrush) rt->DrawRoundedRectangle(D2D1::RoundedRect(scopeBounds, 4.0f, 4.0f), borderBrush, 1.2f);

    // 绘制示波器波形（正弦波 / 方波 / 三角波 / 频谱柱状图）
    // Draw oscilloscope waveform (Sine / Square / Triangle / Spectrum bars)
    const float centerY = (scopeBounds.top + scopeBounds.bottom) * 0.5f;
    const float maxAmp = (scopeBounds.bottom - scopeBounds.top) * 0.38f * g_custom_page_amplitude;
    const ULONGLONG tick = GetTickCount64();
    const float timeSec = static_cast<float>(tick) * 0.003f;

    if (g_custom_page_mode == 3) {
        // 模式 3：32 条动态频段柱状图
        // Mode 3: 32 dynamic frequency spectrum bars
        const int numBars = 32;
        const float scopeInnerW = (scopeBounds.right - scopeBounds.left) - 40.0f;
        const float barW = (scopeInnerW / static_cast<float>(numBars)) * 0.70f;
        const float barGap = (scopeInnerW / static_cast<float>(numBars)) * 0.30f;
        const float startBarX = scopeBounds.left + 20.0f;
        const float baseBarY = scopeBounds.bottom - 24.0f;
        const float totalBarH = (scopeBounds.bottom - scopeBounds.top) - 80.0f;

        for (int i = 0; i < numBars; ++i) {
            const float p = static_cast<float>(i) * 0.28f + timeSec * (g_custom_page_freq / 200.0f);
            const float hNorm = 0.15f + 0.80f * (0.5f + 0.5f * std::sin(p));
            const float bh = totalBarH * hNorm * g_custom_page_amplitude;
            const float bx = startBarX + static_cast<float>(i) * (barW + barGap);
            const D2D1_RECT_F bRect = D2D1::RectF(bx, baseBarY - bh, bx + barW, baseBarY);
            if (waveBrush) rt->FillRectangle(bRect, waveBrush);
        }
    } else {
        // 模式 0/1/2：连续矢量波形曲线
        // Mode 0/1/2: continuous vector waveform curve
        const int steps = 160;
        const float stepW = ((scopeBounds.right - scopeBounds.left) - 40.0f) / static_cast<float>(steps);
        const float startX = scopeBounds.left + 20.0f;
        const float freqScale = (g_custom_page_freq / 440.0f) * 0.04f;

        D2D1_POINT_2F prevPt{};
        for (int i = 0; i <= steps; ++i) {
            const float x = startX + static_cast<float>(i) * stepW;
            const float phase = static_cast<float>(i) * freqScale * 6.2831853f + timeSec * 5.0f;
            float val = 0.0f;
            if (g_custom_page_mode == 0) {
                // 正弦波
                // Sine wave
                val = std::sin(phase);
            } else if (g_custom_page_mode == 1) {
                // 方波
                // Square wave
                val = (std::sin(phase) >= 0.0f ? 1.0f : -1.0f);
            } else {
                // 三角波
                // Triangle wave
                val = (std::asin(std::sin(phase)) / 1.5707963f);
            }
            const float y = centerY - val * maxAmp;
            const D2D1_POINT_2F currPt = D2D1::Point2F(x, y);
            if (i > 0 && waveBrush) {
                rt->DrawLine(prevPt, currPt, waveBrush, 2.2f);
            }
            prevPt = currPt;
        }
    }

    // 绘制示波器 HUD 状态指示
    // Draw oscilloscope HUD status indicators
    if (dwrite && goldBrush && dimTextBrush) {
        IDWriteTextFormat* tfHud = nullptr;
        if (SUCCEEDED(dwrite->CreateTextFormat(L"Consolas", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                               DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 12.0f, L"", &tfHud))) {
            const wchar_t* modeNames[] = { L"SINE WAVE", L"SQUARE WAVE", L"TRIANGLE WAVE", L"SPECTRUM FFT" };
            wchar_t hudTopLeft[128]{};
            swprintf_s(hudTopLeft, L"[MODE: %s] [FREQ: %.1f Hz] [AMP: %.0f%%]",
                       modeNames[g_custom_page_mode % 4], g_custom_page_freq, g_custom_page_amplitude * 100.0f);
            rt->DrawTextW(hudTopLeft, static_cast<UINT32>(wcslen(hudTopLeft)), tfHud,
                          D2D1::RectF(scopeBounds.left + 16.0f, scopeBounds.top + 10.0f, scopeBounds.right - 16.0f, scopeBounds.top + 28.0f), goldBrush);

            wchar_t hudBottom[128]{};
            swprintf_s(hudBottom, L"[D2D1 HARDWARE TARGET] [FRAMES: %d] [INPUTS: %d]",
                       g_custom_page_render_count, g_custom_page_input_count);
            rt->DrawTextW(hudBottom, static_cast<UINT32>(wcslen(hudBottom)), tfHud,
                          D2D1::RectF(scopeBounds.left + 16.0f, scopeBounds.bottom - 24.0f, scopeBounds.right - 16.0f, scopeBounds.bottom - 6.0f), dimTextBrush);
            tfHud->Release();
        }
    }

    // 4. 绘制右侧控制面板与交互按钮
    // 4. Draw right control panel and interactive buttons
    if (bgPanelBrush) rt->FillRoundedRectangle(D2D1::RoundedRect(panelBounds, 4.0f, 4.0f), bgPanelBrush);
    if (borderBrush) rt->DrawRoundedRectangle(D2D1::RoundedRect(panelBounds, 4.0f, 4.0f), borderBrush, 1.2f);

    if (dwrite && goldBrush && textBrush && dimTextBrush) {
        IDWriteTextFormat* tfPanelTitle = nullptr;
        if (SUCCEEDED(dwrite->CreateTextFormat(L"Microsoft YaHei UI", nullptr, DWRITE_FONT_WEIGHT_BOLD,
                                               DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 16.0f, L"", &tfPanelTitle))) {
            const wchar_t* pTitle = L"波形参数与交互控制 / Controls";
            rt->DrawTextW(pTitle, static_cast<UINT32>(wcslen(pTitle)), tfPanelTitle,
                          D2D1::RectF(panelBounds.left + 16.0f, panelBounds.top + 16.0f, panelBounds.right - 16.0f, panelBounds.top + 38.0f), goldBrush);
            tfPanelTitle->Release();
        }

        // 显示当前参数指示卡片
        // Display current parameters indicator card
        const D2D1_RECT_F infoCard = D2D1::RectF(panelBounds.left + 16.0f, panelBounds.top + 46.0f, panelBounds.right - 16.0f, panelBounds.top + 130.0f);
        if (btnBgNormal) rt->FillRoundedRectangle(D2D1::RoundedRect(infoCard, 3.0f, 3.0f), btnBgNormal);
        if (btnBorderNormal) rt->DrawRoundedRectangle(D2D1::RoundedRect(infoCard, 3.0f, 3.0f), btnBorderNormal, 1.0f);

        IDWriteTextFormat* tfCard = nullptr;
        if (SUCCEEDED(dwrite->CreateTextFormat(L"Microsoft YaHei UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                               DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 13.0f, L"", &tfCard))) {
            const wchar_t* modeNamesZh[] = { L"正弦波 (Sine)", L"方波 (Square)", L"三角波 (Triangle)", L"音频动态频谱 (Spectrum)" };
            wchar_t cardText[256]{};
            swprintf_s(cardText, L"当前波形模式: %s\n基础振荡频率: %.1f Hz  (步进 ±50 Hz)\n交互支持: 键盘方向键 / 确认 / 滚轮调频 / 鼠标点击",
                       modeNamesZh[g_custom_page_mode % 4], g_custom_page_freq);
            rt->DrawTextW(cardText, static_cast<UINT32>(wcslen(cardText)), tfCard,
                          D2D1::RectF(infoCard.left + 12.0f, infoCard.top + 8.0f, infoCard.right - 12.0f, infoCard.bottom - 8.0f), textBrush);
            tfCard->Release();
        }
    }

    // 绘制 7 个控制按钮并缓存布局供输入命中测试
    // Draw 7 control buttons and cache layout for input hit-testing
    g_custom_page_btn_layout = ComputeCustomPageButtons(panelBounds.left, panelBounds.top, panelBounds.right - panelBounds.left);
    const wchar_t* btnLabels[7] = {
        L"正弦波 / Sine",
        L"方波 / Square",
        L"三角波 / Triangle",
        L"动态频谱 / Spectrum",
        L"降低频率 (-50Hz)",
        L"增加频率 (+50Hz)",
        L"返回设置菜单 / Return (Esc)"
    };

    IDWriteTextFormat* tfBtn = nullptr;
    if (dwrite) {
        dwrite->CreateTextFormat(L"Microsoft YaHei UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                 DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 13.0f, L"", &tfBtn);
        if (tfBtn) {
            tfBtn->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
            tfBtn->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        }
    }

    for (int i = 0; i < 7; ++i) {
        const D2D1_RECT_F bRect = g_custom_page_btn_layout.rects[i];
        const bool isFocused = (g_custom_page_focused_btn == i);
        const bool isSelectedMode = (i < 4 && g_custom_page_mode == i);

        ID2D1SolidColorBrush* bBg = (isFocused || isSelectedMode) ? btnBgFocus : btnBgNormal;
        ID2D1SolidColorBrush* bBorder = isFocused ? btnBorderFocus : (isSelectedMode ? borderBrush : btnBorderNormal);
        ID2D1SolidColorBrush* bText = isFocused ? goldBrush : (isSelectedMode ? goldBrush : textBrush);

        if (bBg) rt->FillRoundedRectangle(D2D1::RoundedRect(bRect, 3.0f, 3.0f), bBg);
        if (bBorder) rt->DrawRoundedRectangle(D2D1::RoundedRect(bRect, 3.0f, 3.0f), bBorder, isFocused ? 1.6f : 1.0f);
        if (tfBtn && bText) {
            rt->DrawTextW(btnLabels[i], static_cast<UINT32>(wcslen(btnLabels[i])), tfBtn, bRect, bText);
        }
    }
    if (tfBtn) tfBtn->Release();

    // 5. 底部提示栏
    // 5. Bottom tip bar
    if (dwrite && dimTextBrush) {
        IDWriteTextFormat* tfTip = nullptr;
        if (SUCCEEDED(dwrite->CreateTextFormat(L"Microsoft YaHei UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                               DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 12.0f, L"", &tfTip))) {
            const wchar_t* tipStr = L"[Esc / B] 返回设置  [↑/↓/←/→] 选择控制项  [Enter / A] 确认触发  [鼠标滚轮] 调节频率  [左键点击] 切换与返回";
            rt->DrawTextW(tipStr, static_cast<UINT32>(wcslen(tipStr)), tfTip,
                          D2D1::RectF(pageBounds.left + 20.0f, pageBounds.bottom - 36.0f, pageBounds.right - 20.0f, pageBounds.bottom - 12.0f), dimTextBrush);
            tfTip->Release();
        }
    }

    // 释放全部临时画刷
    // Release all temporary brushes
    if (bgPanelBrush) bgPanelBrush->Release();
    if (borderBrush) borderBrush->Release();
    if (goldBrush) goldBrush->Release();
    if (textBrush) textBrush->Release();
    if (dimTextBrush) dimTextBrush->Release();
    if (scopeBgBrush) scopeBgBrush->Release();
    if (scopeGridBrush) scopeGridBrush->Release();
    if (waveBrush) waveBrush->Release();
    if (btnBgNormal) btnBgNormal->Release();
    if (btnBgFocus) btnBgFocus->Release();
    if (btnBorderNormal) btnBorderNormal->Release();
    if (btnBorderFocus) btnBorderFocus->Release();
}

// 第三层自绘页面输入分发回调：全面支持键盘、手柄导航、鼠标移动/悬停、点击激活与滚轮调频
// Third-level custom page input dispatch callback: full support for keyboard, gamepad nav, mouse move/hover, click activation & wheel frequency tuning
int SampleCustomPageInput(const char*, const CrimsonCustomInputEvent* event, void*) {
    ++g_custom_page_input_count;
    if (!event) return 1;

    // 若尚未完成首次渲染，使用默认虚拟面板几何布局
    // If first render hasn't occurred yet, use default virtual panel layout
    CustomPageButtonLayout layout = g_custom_page_btn_layout;
    if (layout.rects[0].right <= layout.rects[0].left) {
        layout = ComputeCustomPageButtons(1194.0f, 244.0f, 540.0f);
    }

    // 执行指定索引按钮的对应动作
    // Execute the action corresponding to the button at given index
    auto executeBtn = [&](int idx) {
        // 自绘页面显式使用可选音效 API；不可用时仍执行操作，所有权由宿主管理。
        // Custom pages explicitly use the optional audio API; actions still work when unavailable and the host owns playback.
        if (idx >= 0 && idx <= 6) g_client.PlaySound(idx == 6 ? CRIMSON_SOUND_CANCEL : CRIMSON_SOUND_DEFAULT);
        if (idx >= 0 && idx <= 3) {
            // 切换波形模式
            // Switch waveform mode
            g_custom_page_mode = idx;
        } else if (idx == 4) {
            // 降低频率（最低 50Hz）
            // Decrease frequency (min 50Hz)
            g_custom_page_freq = std::max(50.0f, g_custom_page_freq - 50.0f);
        } else if (idx == 5) {
            // 增加频率（最高 2000Hz）
            // Increase frequency (max 2000Hz)
            g_custom_page_freq = std::min(2000.0f, g_custom_page_freq + 50.0f);
        } else if (idx == 6) {
            // 返回并关闭第三层自绘页面
            // Return and close the third-level custom page
            g_mod.ClosePage();
        }
    };

    // 1. 归一化导航动作处理（键盘方向键、Enter、Esc 及手柄摇杆/Dpad/按键）
    // 1. Normalized navigation action handling (keyboard arrows, Enter, Esc, and gamepad stick/dpad/buttons)
    if (event->kind == CRIMSON_INPUT_ACTION) {
        if (event->action == CRIMSON_NAV_BACK) {
            g_client.PlaySound(CRIMSON_SOUND_CANCEL);
            g_mod.ClosePage();
            return 1;
        }
        if (event->action == CRIMSON_NAV_UP) {
            g_client.PlaySound(CRIMSON_SOUND_NAVIGATE);
            g_custom_page_focused_btn = (g_custom_page_focused_btn + 7 - 1) % 7;
            return 1;
        }
        if (event->action == CRIMSON_NAV_DOWN) {
            g_client.PlaySound(CRIMSON_SOUND_NAVIGATE);
            g_custom_page_focused_btn = (g_custom_page_focused_btn + 1) % 7;
            return 1;
        }
        if (event->action == CRIMSON_NAV_LEFT) {
            if (g_custom_page_focused_btn == 4 || g_custom_page_focused_btn == 5) {
                g_custom_page_freq = std::max(50.0f, g_custom_page_freq - 50.0f);
            } else {
                g_custom_page_focused_btn = (g_custom_page_focused_btn + 7 - 1) % 7;
            }
            return 1;
        }
        if (event->action == CRIMSON_NAV_RIGHT) {
            if (g_custom_page_focused_btn == 4 || g_custom_page_focused_btn == 5) {
                g_custom_page_freq = std::min(2000.0f, g_custom_page_freq + 50.0f);
            } else {
                g_custom_page_focused_btn = (g_custom_page_focused_btn + 1) % 7;
            }
            return 1;
        }
        if (event->action == CRIMSON_NAV_ACTIVATE) {
            executeBtn(g_custom_page_focused_btn);
            return 1;
        }
    }

    // 2. 鼠标移动与悬停高亮
    // 2. Mouse movement and hover highlight
    if (event->kind == CRIMSON_INPUT_MOUSE_MOVE) {
        g_custom_page_mouse_x = event->mouse_x;
        g_custom_page_mouse_y = event->mouse_y;
        for (int i = 0; i < 7; ++i) {
            const auto& r = layout.rects[i];
            if (event->mouse_x >= r.left && event->mouse_x <= r.right &&
                event->mouse_y >= r.top && event->mouse_y <= r.bottom) {
                g_custom_page_focused_btn = i;
                break;
            }
        }
        return 1;
    }

    // 3. 鼠标左键点击命中测试
    // 3. Mouse left button click hit-test
    if (event->kind == CRIMSON_INPUT_MOUSE_DOWN) {
        for (int i = 0; i < 7; ++i) {
            const auto& r = layout.rects[i];
            if (event->mouse_x >= r.left && event->mouse_x <= r.right &&
                event->mouse_y >= r.top && event->mouse_y <= r.bottom) {
                g_custom_page_focused_btn = i;
                executeBtn(i);
                return 1;
            }
        }
        return 1;
    }

    // 4. 鼠标滚轮调节振荡频率
    // 4. Mouse wheel frequency adjustment
    if (event->kind == CRIMSON_INPUT_MOUSE_WHEEL) {
        const float delta = event->wheel_delta > 0.0f ? 50.0f : -50.0f;
        g_custom_page_freq = std::clamp(g_custom_page_freq + delta, 50.0f, 2000.0f);
        return 1;
    }

    return 0;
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

// 自绘行绘制回调：使用 Direct2D 实时绘制动态音频频谱与原生风格操作按钮
// Custom row render callback: draws dynamic audio spectrum and native-style action button via Direct2D
void SampleCustomRowRender(const char*, const char*, const CrimsonCustomRenderContext* ctx, void*) {
    ++g_custom_row_render_count;
    if (!ctx || !ctx->d2d1_render_target) return;
    auto* rt = static_cast<ID2D1RenderTarget*>(ctx->d2d1_render_target);

    // 绘制自绘区域半透明底板与聚焦外框
    // Draw custom area semi-transparent background and focus frame
    const D2D1_RECT_F bounds = D2D1::RectF(ctx->left, ctx->top, ctx->right, ctx->bottom);
    ID2D1SolidColorBrush* bgBrush = nullptr;
    ID2D1SolidColorBrush* borderBrush = nullptr;
    ID2D1SolidColorBrush* barBrush = nullptr;
    ID2D1SolidColorBrush* textBrush = nullptr;
    ID2D1SolidColorBrush* btnBgBrush = nullptr;
    ID2D1SolidColorBrush* btnBorderBrush = nullptr;

    rt->CreateSolidColorBrush(D2D1::ColorF(24.0f / 255.0f, 22.0f / 255.0f, 21.0f / 255.0f, 0.85f), &bgBrush);
    rt->CreateSolidColorBrush(ctx->focused ? D2D1::ColorF(249.0f / 255.0f, 213.0f / 255.0f, 152.0f / 255.0f, 0.95f)
                                           : D2D1::ColorF(60.0f / 255.0f, 54.0f / 255.0f, 48.0f / 255.0f, 0.70f), &borderBrush);
    rt->CreateSolidColorBrush(D2D1::ColorF(249.0f / 255.0f, 213.0f / 255.0f, 152.0f / 255.0f, 0.90f), &barBrush);
    rt->CreateSolidColorBrush(D2D1::ColorF(246.0f / 255.0f, 240.0f / 255.0f, 240.0f / 255.0f, 0.95f), &textBrush);
    rt->CreateSolidColorBrush(D2D1::ColorF(35.0f / 255.0f, 32.0f / 255.0f, 29.0f / 255.0f, 0.90f), &btnBgBrush);
    rt->CreateSolidColorBrush(D2D1::ColorF(203.0f / 255.0f, 168.0f / 255.0f, 114.0f / 255.0f, 0.90f), &btnBorderBrush);

    if (bgBrush) {
        rt->FillRoundedRectangle(D2D1::RoundedRect(bounds, 3.0f, 3.0f), bgBrush);
    }
    if (borderBrush) {
        rt->DrawRoundedRectangle(D2D1::RoundedRect(bounds, 3.0f, 3.0f), borderBrush, ctx->focused ? 1.5f : 1.0f);
    }

    // 绘制标题与模式指示文本
    // Draw title and mode indicator text
    if (textBrush && ctx->dwrite_factory) {
        auto* dwrite = static_cast<IDWriteFactory*>(ctx->dwrite_factory);
        IDWriteTextFormat* tf = nullptr;
        if (SUCCEEDED(dwrite->CreateTextFormat(L"Microsoft YaHei UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                                               DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 14.0f, L"", &tf))) {
            const wchar_t* modeNames[] = { L"正弦波 / Sine", L"方波 / Square", L"三角波 / Triangle", L"动态频谱 / Spectrum" };
            wchar_t titleBuf[128]{};
            swprintf_s(titleBuf, L"自绘波形条目 [%s | %.0f Hz]", modeNames[g_custom_page_mode % 4], g_custom_page_freq);
            rt->DrawTextW(titleBuf, static_cast<UINT32>(wcslen(titleBuf)), tf,
                          D2D1::RectF(bounds.left + 20.0f, bounds.top + 8.0f, bounds.right - 260.0f, bounds.top + 28.0f), textBrush);
            tf->Release();
        }
    }

    // 绘制动态频谱或波形图元
    // Draw dynamic spectrum bars or waveform primitives
    if (barBrush) {
        const float barStartY = bounds.top + 34.0f;
        const float barMaxH = std::max(10.0f, (bounds.bottom - bounds.top) - 44.0f);
        const float startX = bounds.left + 20.0f;
        const float availW = std::max(50.0f, (bounds.right - bounds.left) - 280.0f);
        const float barW = 6.0f;
        const float barGap = 4.0f;
        const int numBars = std::clamp(static_cast<int>(availW / (barW + barGap)), 6, 40);
        const ULONGLONG tick = GetTickCount64();

        for (int i = 0; i < numBars; ++i) {
            float hNorm = 0.5f;
            if (g_custom_page_mode == 0) {
                // 正弦波
                // Sine wave
                hNorm = 0.5f + 0.45f * std::sin(static_cast<float>(i) * 0.4f + static_cast<float>(tick) * 0.005f);
            } else if (g_custom_page_mode == 1) {
                // 方波
                // Square wave
                const float s = std::sin(static_cast<float>(i) * 0.4f + static_cast<float>(tick) * 0.005f);
                hNorm = s >= 0 ? 0.90f : 0.15f;
            } else if (g_custom_page_mode == 2) {
                // 三角波
                // Triangle wave
                const float s = std::sin(static_cast<float>(i) * 0.4f + static_cast<float>(tick) * 0.005f);
                hNorm = 0.5f + 0.45f * (std::asin(s) / 1.5707963f);
            } else {
                // 动态频谱
                // Dynamic spectrum
                const float phase = static_cast<float>(i) * 0.35f + static_cast<float>(tick) * 0.005f;
                hNorm = 0.20f + 0.75f * (0.5f + 0.5f * std::sin(phase));
            }
            const float bh = barMaxH * std::clamp(hNorm, 0.08f, 1.0f);
            const float bx = startX + static_cast<float>(i) * (barW + barGap);
            const D2D1_RECT_F barRect = D2D1::RectF(bx, barStartY + (barMaxH - bh), bx + barW, barStartY + barMaxH);
            rt->FillRectangle(barRect, barBrush);
        }
    }

    // 在右侧绘制原生风格操作按钮：打开三级自绘页面
    // Draw native-style action button on the right side: open third-level custom page
    const D2D1_RECT_F btnRect = D2D1::RectF(bounds.right - 230.0f, bounds.top + 16.0f, bounds.right - 20.0f, bounds.bottom - 16.0f);
    if (btnBgBrush && btnBorderBrush) {
        rt->FillRoundedRectangle(D2D1::RoundedRect(btnRect, 3.0f, 3.0f), btnBgBrush);
        rt->DrawRoundedRectangle(D2D1::RoundedRect(btnRect, 3.0f, 3.0f), btnBorderBrush, 1.2f);
    }
    if (textBrush && ctx->dwrite_factory) {
        auto* dwrite = static_cast<IDWriteFactory*>(ctx->dwrite_factory);
        IDWriteTextFormat* tfBtn = nullptr;
        if (SUCCEEDED(dwrite->CreateTextFormat(L"Microsoft YaHei UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                               DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 13.0f, L"", &tfBtn))) {
            tfBtn->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
            tfBtn->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            const wchar_t* btnLabel = L"打开三级页面 [点击/Enter]";
            rt->DrawTextW(btnLabel, static_cast<UINT32>(wcslen(btnLabel)), tfBtn, btnRect, textBrush);
            tfBtn->Release();
        }
    }

    if (bgBrush) bgBrush->Release();
    if (borderBrush) borderBrush->Release();
    if (barBrush) barBrush->Release();
    if (textBrush) textBrush->Release();
    if (btnBgBrush) btnBgBrush->Release();
    if (btnBorderBrush) btnBorderBrush->Release();
}

// 自绘行输入分发回调：全面支持键盘/手柄左右调频、确认切模与鼠标点击直达三级自绘页面
// Custom row input dispatch callback: full support for left/right freq adjustment, activate mode toggle & click to open 3rd page
int SampleCustomRowInput(const char*, const char*, const CrimsonCustomInputEvent* event, void*) {
    ++g_custom_row_input_count;
    if (!event) return 1;

    // 处理键盘与手柄归一化导航动作
    // Handle keyboard and gamepad normalized navigation actions
    if (event->kind == CRIMSON_INPUT_ACTION) {
        if (event->action == CRIMSON_NAV_LEFT) {
            // 向左：降低频率
            // Left: decrease frequency
            g_custom_page_freq = std::max(50.0f, g_custom_page_freq - 50.0f);
            return 1;
        }
        if (event->action == CRIMSON_NAV_RIGHT) {
            // 向右：增加频率
            // Right: increase frequency
            g_custom_page_freq = std::min(2000.0f, g_custom_page_freq + 50.0f);
            return 1;
        }
        if (event->action == CRIMSON_NAV_ACTIVATE) {
            // 确认键：轮换波形模式
            // Activate: cycle waveform mode
            g_custom_page_mode = (g_custom_page_mode + 1) % 4;
            return 1;
        }
    }

    // 处理鼠标点击事件：点击自绘行或其内置按钮打开第三层全屏页面
    // Handle mouse click event: click custom row or its embedded button to open third-level page
    if (event->kind == CRIMSON_INPUT_MOUSE_DOWN) {
        CrimsonModCustomPageCallbacks cbs{};
        cbs.on_enter = &SampleCustomPageEnter;
        cbs.on_render = &SampleCustomPageRender;
        cbs.on_input = &SampleCustomPageInput;
        cbs.on_exit = &SampleCustomPageExit;
        g_mod.OpenPage("sample_custom_page", cbs);
        return 1;
    }

    // 未处理的事件必须返回 0，避免吞掉宿主的导航/返回等动作
    // Unhandled events must return 0 so host navigation/back actions are never swallowed
    return 0;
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

        // [GameCSS] cdcommon_font.css:19 .font-text-sub-white font-family: Basefont；自动与游戏选项使用宿主字体，系统选项传入所选字体族。
        // [GameCSS] cdcommon_font.css:19 .font-text-sub-white font-family: Basefont; Auto and Game use the host font, while system choices supply the selected family.
        const auto routeFont = GetRouteFont();
        const wchar_t* customFont = routeFont.family.empty() ? nullptr : routeFont.family.c_str();
        CrimsonDrawTextParams textStyle{18.0f, &gold, 1, 0, 1, customFont};
        g_client.DrawText(ctx->d2d1_render_target, "[Sample Nav Mod] Route Overlay Active", 65.0f, 60.0f, 360.0f, 26.0f, &textStyle);

        // 显示 HDR 颜色模式信息（0=SDR, 1=scRGB, 2=HDR10 PQ）
        // Display HDR color mode information (0=SDR, 1=scRGB, 2=HDR10 PQ)
        const char* hdrDesc = "Color Space: SDR sRGB (Standard)";
        if (ctx->hdr_mode == 1) {
            hdrDesc = "Color Space: HDR scRGB (FP16 Linear)";
        } else if (ctx->hdr_mode == 2) {
            hdrDesc = "Color Space: HDR10 PQ (10-bit UNORM)";
        }
        textStyle.font_size = 15.0f; textStyle.color = &white;
        g_client.DrawText(ctx->d2d1_render_target, hdrDesc, 65.0f, 92.0f, 360.0f, 22.0f, &textStyle);

        char nitsBuf[64];
        std::snprintf(nitsBuf, sizeof(nitsBuf), "Paper White: %.0f nits | Style: %d", ctx->paper_white_nits, g_route_style);
        textStyle.font_size = 14.0f; textStyle.color = &green;
        g_client.DrawText(ctx->d2d1_render_target, nitsBuf, 65.0f, 120.0f, 360.0f, 22.0f, &textStyle);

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
        noShadowParams.custom_font_family = customFont;
        const std::string fontLabel = "Font: " + routeFont.name + " (Shadow Disabled)";
        g_client.DrawText(ctx->d2d1_render_target, fontLabel.c_str(), 65.0f, 148.0f, 360.0f, 20.0f, &noShadowParams);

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
    if (std::strcmp(key, "General.ShowDialog") == 0) {
        ShowSampleDialog(false);
    } else if (std::strcmp(key, "General.ShowHoldDialog") == 0) {
        ShowSampleDialog(true);
    } else if (std::strcmp(key, "General.ResetAll") == 0) {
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
            g_mod.UpdateItem("tab_general", slider);
        } else {
            auto drop = crimson::Dropdown("General.DynamicItem",
                                          "动态选项 (已实时变更为下拉枚举)",
                                          1, kDynamicOptions,
                                          "已通过 UpdateItem 彻底修改为下拉框类型与枚举选项！");
            drop.current_value = crimson::Value(1);
            g_mod.UpdateItem("tab_general", drop);
        }
    } else if (std::strcmp(key, "General.OpenCustomPage") == 0) {
        CrimsonModCustomPageCallbacks cbs{};
        cbs.on_enter = &SampleCustomPageEnter;
        cbs.on_render = &SampleCustomPageRender;
        cbs.on_input = &SampleCustomPageInput;
        cbs.on_exit = &SampleCustomPageExit;
        g_mod.OpenPage("sample_custom_page", cbs);
    }
}

// 通过回调组注册的按钮回调（仅计数）
// Button callback registered through the callback group (counter only)
void SampleRegisteredButtonCb(const char*, const char*, void*) {
    ++g_button_handler_count;
}

// 通过回调组注册的激活回调（仅计数）
// Item activation callback registered through the callback group (counter only)
void SampleRegisteredActivatedCb(const char*, const char*, const char*, void*) {
    ++g_activated_handler_count;
}

// 导出回调：恢复默认设置（tab_key 为空表示全部页签）
// Exported callback: restore defaults (null tab_key means all tabs)
void SampleResetDefaults(const char* tab_key, void*) {
    if (!tab_key || std::strcmp(tab_key, "tab_general") == 0) {
        g_route_enabled = false;
        SetRouteOverlayEnabled(false);
        g_scale_num = 100;
        g_preset_mode = 0;
        g_label = "Crimson";
        g_notes = "Line 1\nLine 2";
        g_date = "2026-11-21";
        g_time = "11:30:00";
        g_hotkey = "LeftTrigger,RightTrigger";
        g_route_hotkey = "F2";
        g_multi_flags = 5;
        g_spawn_range = "15,65";
        g_open_file_path.clear();
        g_export_folder_path.clear();
        g_save_preset_path.clear();
    }
    if (!tab_key || std::strcmp(tab_key, "tab_visuals") == 0) {
        g_route_opacity = 0.85f;
        g_route_style = 1;
        g_route_color = { 255, 210, 146, 255 };
        SetRouteFont("Auto");
    }
}

// 导出回调：接收全量配置快照并记录字体值，供测试验证保存回调。
// Exported callback: receive the full config snapshot and record the font value for save-callback verification.
void SampleOnSaveConfig(const CrimsonModConfigEntry* entries, std::uint32_t count, void*) {
    ++g_save_called_count;
    g_saved_entries_count = static_cast<int>(count);
    for (uint32_t i = 0; entries && i < count; ++i) {
        const auto& entry = entries[i];
        if (entry.item_key && std::strcmp(entry.item_key, "Visuals.Font") == 0 && entry.value.type == CRIMSON_VALUE_STRING) {
            std::lock_guard<std::mutex> lock(g_route_font_mutex);
            g_saved_route_font = entry.value.str_val ? entry.value.str_val : "";
        }
    }
}

// 注册线程的停止事件与线程句柄
// Stop event and thread handle of the registration worker
HANDLE g_stop_event = nullptr;
HANDLE g_reg_thread = nullptr;

// 宿主在渲染线程触发快捷键，无需后台轮询；回调只更新模组状态。
// The host triggers shortcuts on the render thread without background polling; the callback only updates mod state.
void SampleHotkeyTriggered(const CrimsonHotkeyEvent*, void*) {
    g_route_enabled = !g_route_enabled;
    SetRouteOverlayEnabled(g_route_enabled);
    UpdateDynamicTitle();
}

// 后台工作线程：重试注册模组，直到成功或收到停止事件。
// Background worker thread: retry mod registration until success or stop event.
DWORD WINAPI RegisterWorker(void*) {
    CrimsonModRegistration reg{};
    // 当前 SDK 的 Mod::Register 自动填写 ABI 版本、结构大小与构造时绑定的模组 ID。
    // The current SDK's Mod::Register supplies the ABI version, structure size and ID bound at construction.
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
        if (g_client.Connect() && g_mod.Register(reg)) {
            // 示例：键盘快捷键接受功能键，保留菜单开关键 F5；宿主复制名单，可使用局部数组。
            // Example: accept function keys for the shortcut but reserve menu-toggle F5; the host copies local lists.
            const uint32_t reservedKeys[]={VK_F5};
            CrimsonBindingFilter filter{sizeof(CrimsonBindingFilter),CRIMSON_BIND_FUNCTION,nullptr,0,reservedKeys,1};
            g_mod.SetBindingFilter("","General.RouteHotkey",&filter);
            CrimsonItemCallbacks buttonCallbacks{&SampleRegisteredButtonCb, nullptr, nullptr, nullptr};
            g_mod.SetItemCallbacks("General.ResetAll", &buttonCallbacks);
            CrimsonItemCallbacks activationCallbacks{nullptr, nullptr, &SampleRegisteredActivatedCb, nullptr};
            g_mod.SetItemCallbacks("General.Enabled", &activationCallbacks);
            CrimsonOverlayLayer layer{CRIMSON_OVERLAY_ALL, "Route Overlay", &SampleOverlayRender, nullptr, 10, g_route_enabled};
            g_mod.SetOverlay("sample_route_overlay", &layer);
            // 关联设置项后自动使用当前值，菜单改键无需模组再次注册或轮询。
            // Item listeners follow current values automatically without mod polling or registration after rebinding.
            if (!g_mod.ListenItemHotkey("route_keyboard", "tab_general", "General.RouteHotkey", &SampleHotkeyTriggered) ||
                !g_mod.ListenItemHotkey("route_gamepad", "tab_general", "General.Hotkey", &SampleHotkeyTriggered)) {
                g_mod.Unregister();
                return 0;
            }
            // 初始与 g_route_enabled=false 保持一致，避免空闲时常驻合成叠加层
            // Match initial g_route_enabled=false so the overlay layer does not composite while disabled
            registered = true;
            break;
        }
        // 收到停止信号（或等待出错）立即退出
        // Exit immediately when the stop event is signaled (or the wait fails)
        if (WaitForSingleObject(g_stop_event, 100) != WAIT_TIMEOUT) return 0;
    }
    if (!registered) return 0;

    return 0;
}

} // namespace

extern "C" {

// 显式卸载前在 DllMain 外停止线程并注销；宿主持有回调模块，不能依赖 DLL 分离通知触发注销。
// Stop the worker and unregister outside DllMain before explicit unloading; host callback retention prevents relying on DLL detach to unregister.
__declspec(dllexport) int SampleMod_Shutdown() {
    if (g_stop_event) SetEvent(g_stop_event);
    if (g_reg_thread) {
        if (WaitForSingleObject(g_reg_thread, INFINITE) != WAIT_OBJECT_0) return 0;
        CloseHandle(g_reg_thread);
        g_reg_thread = nullptr;
    }
    if (g_stop_event) {
        CloseHandle(g_stop_event);
        g_stop_event = nullptr;
    }
    g_mod.Unregister();
    g_dialog_demo.handle = 0;
    return 1;
}

// 导出给测试进程：获取最近保存快照中的字体，返回当前线程持有的字符串副本。
// Exported for the test harness: retrieve the last saved font as a string copy owned by the calling thread.
__declspec(dllexport) const char* SampleMod_GetSavedFont() {
    static thread_local std::string saved;
    std::lock_guard<std::mutex> lock(g_route_font_mutex);
    saved = g_saved_route_font;
    return saved.c_str();
}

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

// DLL 入口：附加时启动注册线程；显式卸载必须先调用 SampleMod_Shutdown，避免在加载器锁内等待线程或调用宿主。
// DLL entry: start the registration worker on attach; explicit unloading must call SampleMod_Shutdown first to avoid waiting or calling the host under the loader lock.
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
        // 正常显式卸载已在 Shutdown 中清理，此处只释放初始化失败时可能遗留的句柄。
        // Normal explicit unloading is cleaned up in Shutdown; only handles left by failed initialization are released here.
        if (g_stop_event) SetEvent(g_stop_event);
        if (g_reg_thread) CloseHandle(g_reg_thread);
        if (g_stop_event) CloseHandle(g_stop_event);
    }
    return TRUE;
}
