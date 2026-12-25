#pragma once

#include <cstdint>
#include <string>

// 本文件：诊断页使用的运行环境快照声明 —— 系统、CPU、内存、显卡、显示模式与游戏可执行文件信息
// This file: declares the runtime environment snapshot used by the diagnostics page — system, CPU, memory, graphics adapter, display mode and game executable information

namespace cmm {

struct EnvironmentSnapshot {
    // 系统与区域
    // System and locales
    std::string windows_version;
    std::string system_locale;
    // 处理器与内存（MiB）
    // Processor and memory (MiB)
    std::string cpu;
    std::uint64_t ram_total_mib = 0;
    std::uint64_t ram_available_mib = 0;
    // 首选显卡与显存（MiB）
    // Preferred graphics adapter and its VRAM (MiB)
    std::string gpu;
    std::uint64_t vram_mib = 0;
    // 全部硬件适配器的专用显存合计（MiB）
    // Total dedicated VRAM across all hardware adapters (MiB)
    std::uint64_t vram_total_mib = 0;
    // 主显示器当前模式
    // Current mode of the primary monitor
    std::uint32_t display_width = 0;
    std::uint32_t display_height = 0;
    std::uint32_t display_refresh_hz = 0;
    // 游戏可执行文件
    // Game executable
    std::string game_exe;
    std::string game_version;
};

// 采集一次环境快照；首次调用会枚举 DXGI 适配器，之后复用缓存
// Collect the environment snapshot once; the first call enumerates DXGI adapters and later calls reuse the cache
const EnvironmentSnapshot& GetEnvironmentSnapshot();

// 实时内存与显存占用（MiB）；系统整体与游戏进程分成两组，诊断页的曲线因此能同时画出两者
// Live memory and VRAM occupancy (MiB); the system and the game process are kept in separate pairs, so the diagnostics
// curves can plot both at once
struct LiveMemoryUsage {
    // 整机已用与总内存
    // Machine-wide used and total memory
    std::uint64_t ram_used_mib = 0;
    std::uint64_t ram_total_mib = 0;
    // 整机已用显存与显存总量（全部适配器上的专用显存）
    // Machine-wide used VRAM and total VRAM (dedicated memory across every adapter)
    std::uint64_t vram_used_mib = 0;
    std::uint64_t vram_total_mib = 0;
    // 游戏进程自身的工作集与本地显存占用
    // The game process's own working set and local video memory usage
    std::uint64_t process_ram_used_mib = 0;
    std::uint64_t process_vram_used_mib = 0;
};

// 读取实时内存与显存占用；一秒内复用上次采样，供诊断页曲线逐秒读取
// Read the live memory and VRAM occupancy; one sample is reused for a second so the diagnostics curves can read it every second
const LiveMemoryUsage& GetLiveMemoryUsage();

// 处理器与显卡整体占用百分比；GPU 依赖 Windows GPU Engine 性能计数器，不可读时 available 为 false
// Overall processor and graphics utilisation in percent; the GPU value needs the Windows GPU Engine performance
// counters, so available stays false when they cannot be read
struct LiveUsage {
    // 整机占用：CPU 为全核使用率，GPU 为最忙引擎的使用率
    // Machine-wide utilisation: CPU across all cores, GPU taken from the busiest engine
    float cpu_percent = 0.0f;
    float gpu_percent = 0.0f;
    bool cpu_available = false;
    bool gpu_available = false;
    // 游戏进程占用：CPU 按核心数折算成整机比例，GPU 为该进程各引擎之和
    // Game process utilisation: CPU is expressed as a share of the whole machine and GPU sums that process's engines
    float process_cpu_percent = 0.0f;
    float process_gpu_percent = 0.0f;
    bool process_cpu_available = false;
    bool process_gpu_available = false;
};

// 读取实时占用；一秒内复用上次采样，供诊断页逐秒推送曲线
// Read the live utilisation; one sample is reused for a second so the diagnostics page can push one curve point per second
const LiveUsage& GetLiveUsage();

// 触发一次后台实时占用与内存采样（非阻塞；若后台采样通道正忙或距上次请求不足 950ms 则跳过）
// Request one asynchronous live memory and utilisation sample (non-blocking; skipped if the diagnostics background lane is busy or within 950 ms)
void RequestLiveMetricsSample();

// 非阻塞读取最近一次后台采样的内存与占用快照；若尚未完成首次采样则返回 false
// Read the latest cached live memory and utilisation snapshot without blocking; returns false before the first sample completes
bool ReadCachedLiveMetrics(LiveMemoryUsage* out_memory, LiveUsage* out_usage);

// 诊断后台任务完全停止后调用的统一清理入口：释放首选适配器引用并关闭 PDH 查询，避免 ASI 卸载时泄漏。
// Unified cleanup entry to call after diagnostics background tasks have fully stopped: releases the preferred adapter reference and closes the PDH queries so unloading the ASI leaks nothing.
void ShutdownEnvironmentDiagnostics();

// 结束 cmm 命名空间。
// End the cmm namespace.
}
