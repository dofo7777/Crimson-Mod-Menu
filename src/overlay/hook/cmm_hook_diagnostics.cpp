#include "cmm_hook_diagnostics.h"
#include "cmm_dxgi_present_hook.h"
#include "../../core/cmm_log.h"

#include <atomic>
#include <cstdio>
#include <cstring>
#include <string>

// 本文件：Hook 诊断快照实现 —— 读取各层已发布的原子状态，按目录判定每项 Hook 状态并写一条有界日志
// This file: hook diagnostics snapshot implementation — reads the atomic state published by each layer, resolves every catalog entry and writes one bounded log line.

namespace cmm::hook {
namespace {

// 上次输出快照的摘要值，用于只记录真实变化
// Digest of the last emitted snapshot so only real changes are logged
std::atomic<std::uint64_t> g_lastDiagnosticsDigest{0};
// 是否已有过一次输出；首次由调用方显式标注原因，这里只负责后续变化
// Whether a snapshot has been emitted; the first line is emitted explicitly by the caller, so this covers later changes only
std::atomic<bool> g_diagnosticsPublished{false};
// 首次输出快照的节拍，用于把"尚未就绪"和"始终没就绪"分开
// Tick of the first emitted snapshot, separating "not ready yet" from "never became ready"
std::atomic<ULONGLONG> g_diagnosticsFirstTick{0};
// 必需 Hook 缺失升级为警告的稳定等待时间
// Settle time before a missing required hook is escalated to a warning
constexpr ULONGLONG kDiagnosticsSettleMs = 15000;

// 各层已发布的状态掩码
// State masks published by each layer
struct HookDiagnosticMasks {
    std::uint32_t runtimeSwapChain = 0;
    std::uint32_t runtimeSubclass = 0;
    std::uint32_t dxgiFactoryExport = 0;
    std::uint32_t streamlineFactoryExport = 0;
    std::uint32_t dxgiFactory = 0;
    std::uint32_t dxgiSwapChain = 0;
    std::uint32_t inputIat = 0;
    std::uint32_t xinput = 0;
};

// 只读取原子发布值，不取任何 Hook 安装锁
// Read only atomically published values and take no hook-install lock
HookDiagnosticMasks ReadHookDiagnosticMasks(const HookDiagnosticsContext& context) {
    const DxgiPresentHookEngine& engine = DxgiPresentHookEngine::Instance();
    HookDiagnosticMasks masks{};
    masks.runtimeSwapChain = engine.IsSwapChainHooked() ? 0x1u : 0u;
    masks.runtimeSubclass = context.input.subclass_windows != 0 ? 0x1u : 0u;
    masks.dxgiFactoryExport = engine.GetDxgiExportHookMask();
    masks.streamlineFactoryExport = engine.GetStreamlineExportHookMask();
    masks.dxgiFactory = engine.GetFactoryMethodHookMask();
    masks.dxgiSwapChain = engine.GetSwapChainHookMask();
    masks.inputIat = context.input.iat_mask;
    masks.xinput = context.input.xinput_modules != 0 ? 0x1u : 0u;
    return masks;
}

// 按条目掩码来源取出对应掩码
// Resolve the mask a catalog entry reads
std::uint32_t HookDiagnosticMaskValue(const HookDiagnosticMasks& masks,
                                      HookDiagnosticMask source) {
    switch (source) {
        case HookDiagnosticMask::RuntimeSwapChain: return masks.runtimeSwapChain;
        case HookDiagnosticMask::RuntimeSubclass: return masks.runtimeSubclass;
        case HookDiagnosticMask::DxgiFactoryExport: return masks.dxgiFactoryExport;
        case HookDiagnosticMask::StreamlineFactoryExport: return masks.streamlineFactoryExport;
        case HookDiagnosticMask::DxgiFactory: return masks.dxgiFactory;
        case HookDiagnosticMask::DxgiSwapChain: return masks.dxgiSwapChain;
        case HookDiagnosticMask::InputIat: return masks.inputIat;
        case HookDiagnosticMask::XInput: return masks.xinput;
        case HookDiagnosticMask::None: return 0;
    }
    return 0;
}

// 该分组的 Hook 是否属于 Present 后端专属
// Whether a group belongs exclusively to the Present backend
bool IsPresentBackendGroup(HookDiagnosticGroup group) {
    return group == HookDiagnosticGroup::DxgiFactoryExport ||
        group == HookDiagnosticGroup::DxgiFactory ||
        group == HookDiagnosticGroup::DxgiSwapChain;
}

// 判定单项 Hook 状态：installed / missing / waiting / disabled
// Resolve one entry state: installed / missing / waiting / disabled
const char* HookDiagnosticState(const HookDiagnosticMasks& masks,
                                const HookDiagnosticsContext& context,
                                const HookDiagnosticEntry& entry) {
    const std::uint32_t value = HookDiagnosticMaskValue(masks, entry.mask);
    if ((value & entry.bit) != 0) return "installed";
    // 尚未附加游戏窗口时输入屏蔽根本未开始安装，记为等待而不是缺失
    // Input suppression cannot start before the game window is attached, so it reads as waiting instead of missing
    if ((entry.group == HookDiagnosticGroup::InputIat ||
         entry.group == HookDiagnosticGroup::XInput) &&
        context.input.subclass_windows == 0 && context.input.iat_slots == 0) {
        return "waiting";
    }
    // Present 后端未启用时图形 Hook 不会安装，记为停用而不是缺失
    // Graphics hooks are never installed without the Present backend, so they read as disabled instead of missing
    if (IsPresentBackendGroup(entry.group) && !context.present_backend) return "disabled";
    return entry.optional ? "waiting" : "missing";
}

// 摘要值：任一位、计数或开关变化都会改变它
// Digest: any bit, counter or flag change alters it
std::uint64_t HookDiagnosticsDigest(const HookDiagnosticMasks& masks,
                                    const HookDiagnosticsContext& context) {
    std::uint64_t digest = 0xcbf29ce484222325ull;
    const auto mix = [&digest](std::uint64_t value) {
        digest ^= value;
        digest *= 0x100000001b3ull;
    };
    mix(masks.runtimeSwapChain);
    mix(masks.runtimeSubclass);
    mix(masks.dxgiFactoryExport);
    mix(masks.streamlineFactoryExport);
    mix(masks.dxgiFactory);
    mix(masks.dxgiSwapChain);
    mix(masks.inputIat);
    mix(masks.xinput);
    mix(context.input.iat_slots);
    mix(context.input.xinput_modules);
    mix(context.input.subclass_windows);
    mix(context.present_backend ? 1u : 0u);
    return digest;
}

// 拼接一条有界快照日志
// Build one bounded snapshot log line
std::string BuildHookDiagnosticsLine(const char* reason,
                                     const HookDiagnosticMasks& masks,
                                     const HookDiagnosticsContext& context,
                                     std::uint32_t* out_missingRequired) {
    char buffer[512]{};
    std::snprintf(buffer, sizeof(buffer),
                  "hook_diagnostics=1; reason=%s; catalog_count=%zu; "
                  "present_backend=%u; swap_chain_mask=0x%x; dxgi_factory_export_mask=0x%x; "
                  "streamline_factory_export_mask=0x%x; dxgi_factory_mask=0x%x; "
                  "input_iat_mask=0x%x; iat_slots=%u; xinput_inline_modules=%u; "
                  "subclass_windows=%u",
                  reason ? reason : "snapshot", kHookDiagnosticsCatalog.size(),
                  context.present_backend ? 1u : 0u,
                  masks.runtimeSwapChain, masks.dxgiFactoryExport,
                  masks.streamlineFactoryExport, masks.dxgiFactory,
                  masks.inputIat, context.input.iat_slots,
                  context.input.xinput_modules, context.input.subclass_windows);
    std::string line = buffer;
    std::uint32_t missingRequired = 0;
    for (const HookDiagnosticEntry& entry : kHookDiagnosticsCatalog) {
        const char* state = HookDiagnosticState(masks, context, entry);
        if (!entry.optional && std::strcmp(state, "missing") == 0) ++missingRequired;
        line += "; ";
        line += entry.log_name;
        line += "=";
        line += state;
    }
    line += "; missing_required=";
    line += std::to_string(missingRequired);
    if (out_missingRequired) *out_missingRequired = missingRequired;
    return line;
}

} // namespace

void LogHookDiagnosticsSnapshot(const char* reason, const HookDiagnosticsContext& context) {
    const HookDiagnosticMasks masks = ReadHookDiagnosticMasks(context);
    std::uint32_t missingRequired = 0;
    const std::string line =
        BuildHookDiagnosticsLine(reason, masks, context, &missingRequired);
    const ULONGLONG now = GetTickCount64();
    const ULONGLONG firstTick = g_diagnosticsFirstTick.load(std::memory_order_acquire);
    if (firstTick == 0) g_diagnosticsFirstTick.store(now, std::memory_order_release);
    const bool settled = firstTick != 0 && now >= firstTick && now - firstTick >= kDiagnosticsSettleMs;
    // 只有在稳定等待之后仍缺必需 Hook 才升级为警告，启动初期只记录信息
    // Escalate to warning only when a required hook is still missing after the settle time; early snapshots stay informative
    if (missingRequired != 0 && settled) {
        LogWarn("%s", line.c_str());
    } else {
        LogInfo("%s", line.c_str());
    }
    g_lastDiagnosticsDigest.store(HookDiagnosticsDigest(masks, context),
                                 std::memory_order_release);
    g_diagnosticsPublished.store(true, std::memory_order_release);
}

void TickHookDiagnostics(const HookDiagnosticsContext& context) {
    const HookDiagnosticMasks masks = ReadHookDiagnosticMasks(context);
    const std::uint64_t digest = HookDiagnosticsDigest(masks, context);
    if (g_diagnosticsPublished.load(std::memory_order_acquire) &&
        digest == g_lastDiagnosticsDigest.load(std::memory_order_acquire)) {
        return;
    }
    LogHookDiagnosticsSnapshot("state_change", context);
}

} // namespace cmm::hook
