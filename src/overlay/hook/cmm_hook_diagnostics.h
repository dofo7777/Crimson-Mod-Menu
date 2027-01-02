#pragma once

#include <array>
#include <cstdint>

// 本文件：Hook 诊断目录与日志输出 —— 日志按同一份清单遍历所有 Hook 分组，状态变化时输出一条有界英文日志
// This file: hook diagnostics catalog and log output — the log walks one catalog covering every hook group and emits one bounded English line whenever state changes.

namespace cmm::hook {

// 诊断分组：日志按组划分，便于一次核对同一类 Hook
// Diagnostic group: the log splits hooks by group so one class of hook can be verified at a glance
enum class HookDiagnosticGroup : std::uint8_t {
    // 运行时与呈现捕获
    // Runtime and present capture
    Runtime,
    // DXGI 与 Streamline 工厂导出
    // DXGI and Streamline factory exports
    DxgiFactoryExport,
    // 工厂方法（创建交换链）
    // Factory methods (swap-chain creation)
    DxgiFactory,
    // 交换链方法
    // Swap-chain methods
    DxgiSwapChain,
    // 游戏 EXE 的 IAT 输入屏蔽
    // Game EXE IAT input suppression
    InputIat,
    // XInput 内联钩子
    // XInput inline hooks
    XInput
};

// 掩码来源：决定条目去读哪一份状态掩码
// Mask source: which state mask an entry reads
enum class HookDiagnosticMask : std::uint8_t {
    // 交换链是否已被捕获（可呈现）
    // Whether a drawable swap chain has been captured
    RuntimeSwapChain,
    // 游戏窗口是否已子类化
    // Whether the game window is subclassed
    RuntimeSubclass,
    // dxgi.dll 导出钩子
    // dxgi.dll export hooks
    DxgiFactoryExport,
    // IDXGIFactory 方法钩子
    // IDXGIFactory method hooks
    DxgiFactory,
    // IDXGISwapChain 方法钩子
    // IDXGISwapChain method hooks
    DxgiSwapChain,
    // 游戏 EXE IAT 输入槽
    // Game EXE IAT input slots
    InputIat,
    // XInput 内联模块
    // XInput inline modules
    XInput,
    // 无掩码，恒为未安装之外的普通条目
    // No mask; a plain entry that is never reported as installed through a bit
    None
};

// 目录条目：日志名、分组、掩码来源、位、是否可选
// Catalog entry: log name, group, mask source, bit and optionality
struct HookDiagnosticEntry {
    const char* log_name;
    HookDiagnosticGroup group;
    HookDiagnosticMask mask;
    std::uint32_t bit;
    // 可选钩子缺失只影响功能，不影响日志结论
    // A missing optional hook only limits a feature and never invalidates the log conclusion
    bool optional;
};

// 与日志共用的唯一清单；新增 Hook 时只在这里补一条
// The single catalog shared with the log; add new hooks here only
// 注意：2.2.x 原生 UI Hook 不再 hook Present，Present/Present1 两个位没有任何安装路径，恒为 missing/waiting 纯噪声，已从目录移除
// Note: the 2.2.x native UI hook never hooks Present, so the Present/Present1 bits have no install path at all and were permanent noise; removed from the catalog
// IAT 目录必须与 cmm_overlay_input.cpp 的 kIatDiagnosticBits 位表保持一致，否则掩码里会出现日志无法解释的位
// The IAT catalog must stay in sync with the kIatDiagnosticBits table in cmm_overlay_input.cpp, otherwise the mask shows bits the log cannot explain
inline constexpr std::array<HookDiagnosticEntry, 25> kHookDiagnosticsCatalog{{
    {"game_swap_chain", HookDiagnosticGroup::Runtime, HookDiagnosticMask::RuntimeSwapChain, 0x1u, false},
    {"window_subclass", HookDiagnosticGroup::Runtime, HookDiagnosticMask::RuntimeSubclass, 0x1u, true},
    {"dxgi_create_factory", HookDiagnosticGroup::DxgiFactoryExport, HookDiagnosticMask::DxgiFactoryExport, 0x1u, false},
    {"dxgi_create_factory1", HookDiagnosticGroup::DxgiFactoryExport, HookDiagnosticMask::DxgiFactoryExport, 0x2u, false},
    {"dxgi_create_factory2", HookDiagnosticGroup::DxgiFactoryExport, HookDiagnosticMask::DxgiFactoryExport, 0x4u, false},
    {"factory_create_swap_chain", HookDiagnosticGroup::DxgiFactory, HookDiagnosticMask::DxgiFactory, 0x1u, true},
    {"factory_create_swap_chain_for_hwnd", HookDiagnosticGroup::DxgiFactory, HookDiagnosticMask::DxgiFactory, 0x2u, false},
    {"factory_create_swap_chain_for_core_window", HookDiagnosticGroup::DxgiFactory, HookDiagnosticMask::DxgiFactory, 0x4u, true},
    {"factory_create_swap_chain_for_composition", HookDiagnosticGroup::DxgiFactory, HookDiagnosticMask::DxgiFactory, 0x8u, true},
    {"swap_chain_resize_buffers", HookDiagnosticGroup::DxgiSwapChain, HookDiagnosticMask::DxgiSwapChain, 0x4u, true},
    {"swap_chain_resize_buffers1", HookDiagnosticGroup::DxgiSwapChain, HookDiagnosticMask::DxgiSwapChain, 0x8u, true},
    {"swap_chain_set_color_space1", HookDiagnosticGroup::DxgiSwapChain, HookDiagnosticMask::DxgiSwapChain, 0x10u, true},
    {"iat_get_raw_input_data", HookDiagnosticGroup::InputIat, HookDiagnosticMask::InputIat, 0x001u, false},
    {"iat_get_raw_input_buffer", HookDiagnosticGroup::InputIat, HookDiagnosticMask::InputIat, 0x002u, true},
    {"iat_get_async_key_state", HookDiagnosticGroup::InputIat, HookDiagnosticMask::InputIat, 0x004u, true},
    {"iat_get_key_state", HookDiagnosticGroup::InputIat, HookDiagnosticMask::InputIat, 0x008u, true},
    {"iat_get_keyboard_state", HookDiagnosticGroup::InputIat, HookDiagnosticMask::InputIat, 0x010u, true},
    {"iat_set_cursor_pos", HookDiagnosticGroup::InputIat, HookDiagnosticMask::InputIat, 0x020u, true},
    {"iat_get_cursor_pos", HookDiagnosticGroup::InputIat, HookDiagnosticMask::InputIat, 0x040u, true},
    {"iat_clip_cursor", HookDiagnosticGroup::InputIat, HookDiagnosticMask::InputIat, 0x080u, true},
    {"iat_xinput_get_state", HookDiagnosticGroup::InputIat, HookDiagnosticMask::InputIat, 0x100u, true},
    {"iat_set_cursor", HookDiagnosticGroup::InputIat, HookDiagnosticMask::InputIat, 0x200u, true},
    {"iat_show_cursor", HookDiagnosticGroup::InputIat, HookDiagnosticMask::InputIat, 0x400u, true},
    {"iat_get_clip_cursor", HookDiagnosticGroup::InputIat, HookDiagnosticMask::InputIat, 0x800u, true},
    {"xinput_inline_module", HookDiagnosticGroup::XInput, HookDiagnosticMask::XInput, 0x1u, true},
}};

// 输入与运行时状态由调用方提供，Hook 层不反向包含叠加层与输入实现
// Input and runtime state are supplied by the caller so the hook layer never includes the overlay or input implementation
struct HookDiagnosticInputState {
    // 已改写的游戏 EXE IAT 槽掩码，位定义见目录
    // Mask of patched game EXE IAT slots; bit layout is defined by the catalog
    std::uint32_t iat_mask = 0;
    // 已改写的 IAT 槽数量
    // Number of patched IAT slots
    std::uint32_t iat_slots = 0;
    // 已安装内联钩子的 XInput DLL 数量
    // Number of XInput DLLs with inline hooks installed
    std::uint32_t xinput_modules = 0;
    // 正在子类化的游戏窗口数量
    // Number of subclassed game windows
    std::uint32_t subclass_windows = 0;
};

// 一次快照所需的全部外部状态
// Every external state a snapshot needs
struct HookDiagnosticsContext {
    HookDiagnosticInputState input{};
    // 是否使用 Present 后端；DirectComposition 下不安装交换链钩子，因此图形 Hook 记为停用而不是缺失
    // Whether the Present backend is in use; the DirectComposition backend installs no swap-chain hooks, so graphics hooks read as disabled instead of missing
    bool present_backend = true;
};

// 输出一条完整快照日志；reason 标注触发原因
// Emit one full snapshot log line; reason names what triggered it
void LogHookDiagnosticsSnapshot(const char* reason, const HookDiagnosticsContext& context);

// 周期调用：状态与上次输出不同才写日志，避免刷屏
// Call periodically: writes a log line only when state differs from the last emission, so the log never floods
void TickHookDiagnostics(const HookDiagnosticsContext& context);

} // namespace cmm::hook
