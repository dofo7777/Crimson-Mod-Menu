#pragma once

#include "cmm_function_hooks.h"

#include <array>
#include <cstdint>

namespace cmm::hook {

// 各导出独立维护安装进度。模块由宿主持有，直到停止时一起重置。
// Each export tracks its own progress. The host retains its module until reset at shutdown.
struct DxgiBootstrapExport {
    static constexpr std::uint64_t kIdle = UINT64_MAX;
    std::uint64_t nextAttempt = 0;
    unsigned attempts = 0;
    bool installed = false;
    bool chainedEntry = false;

    template<class Install>
    void Advance(std::uint64_t now, Install install) {
        // 在游戏创建首个工厂前立即重试一次，后续由工作线程按时间调度。
        // Retry once immediately before the first factory can be missed, then defer to the worker.
        constexpr std::array<unsigned, 4> delaysMs{0, 250, 1000, 4000};
        while (nextAttempt != kIdle && now >= nextAttempt) {
            HookInstallDiagnostic detail{};
            ++attempts;
            installed = install(detail);
            chainedEntry = detail.chainedEntry;
            nextAttempt = kIdle;
            if (!installed && detail.retryableEntryChange && attempts <= delaysMs.size())
                nextAttempt = now + delaysMs[attempts - 1];
        }
    }
};

struct DxgiFactoryProgress {
    std::uint32_t installedMask = 0;
    std::uint64_t nextAttempt = DxgiBootstrapExport::kIdle;
    bool directFactory1 = false;
};

// 重试时间与已捕获的工厂和交换链无关。仅首次直接安装的入口可用于主动探测。
// Retry timing is independent of captured factories and chains. Only a first-pass direct install can probe.
inline DxgiFactoryProgress FactoryProgress(const std::array<DxgiBootstrapExport, 3>& exports) {
    DxgiFactoryProgress progress{};
    for (unsigned i = 0; i < exports.size(); ++i) {
        if (exports[i].installed) progress.installedMask |= 1u << i;
        if (exports[i].nextAttempt < progress.nextAttempt) progress.nextAttempt = exports[i].nextAttempt;
    }
    const auto& create1 = exports[1];
    progress.directFactory1 = create1.installed && create1.attempts == 1 && !create1.chainedEntry;
    return progress;
}

}
