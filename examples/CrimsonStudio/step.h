#pragma once
// 此插入点位于时钟缩放之后、累计模拟时间之前。保留游戏实际帧间隔，不改变系统计时器。
// Intercept the scaled delta before simulation time accumulates. Leave real time and system clocks intact.
struct Simulation {
    std::atomic<int> rate{-1};
    std::atomic<unsigned long long> consumed{0}, completed{0};
    bool updateHook = false;
    void complete(unsigned long long tick) {
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        if (tick && consumed.load() == tick)
            completed.store(now.QuadPart);
    }
    unsigned objectOffset = 0, deltaOffset = 0;
    std::atomic<bool> ready{false};

    // 延时摄影每次推进一个完整的采样间隔。限制单次逻辑增量，避免长间隔一次跨过物理事件。
    // Advance one time lapse interval per request. Bound each logic delta to avoid jumping long physics intervals.
    std::atomic<float> multiplier{1};
    std::atomic<double> remaining{0};
    void accelerate(double interval, int fps) {
        consumed.store(0);
        completed.store(0);
        multiplier.store(float(interval * fps));
        remaining.store(interval);
        rate.store(-2);
    }
    void release() {
        rate.store(-1);
    }
    void pause() {
        rate.store(0);
    }
    void arm(int hz) {
        consumed.store(0);
        completed.store(0);
        rate.store(hz);
    }
    bool tick(void* owner) noexcept {
        int hz = rate.load();
        if (hz == -1)
            return false;
        auto* timer = *reinterpret_cast<unsigned char**>(static_cast<unsigned char*>(owner) + objectOffset);
        if (!timer)
            return false;
        auto* delta = reinterpret_cast<float*>(timer + deltaOffset);
        if (hz == -2) {
            const double left = remaining.load();
            const double amount = std::min(left, std::clamp(double(*delta) * multiplier.load(), 0., .1));
            if (!std::isfinite(amount) || rate.load() != hz)
                return false;
            *delta = float(amount);
            remaining.store(left - amount);
            if (left - amount > 1.e-7)
                return true;
            if (!rate.compare_exchange_strong(hz, 0))
                return false;
        } else {
            if (hz > 0 && !rate.compare_exchange_strong(hz, 0))
                return false;
            *delta = hz ? 1.f / hz : 0.f;
        }
        if (hz) {
            LARGE_INTEGER now;
            QueryPerformanceCounter(&now);
            consumed.store(now.QuadPart);
        }
        return true;
    }
};
static Simulation simulation;
extern "C" {
void StudioStepHook();
void* originalStep = nullptr;
void* finishStep = nullptr;
bool StudioStep(void* owner) noexcept {
    return simulation.tick(owner);
}
}
// 从分支和两处指令中提取时钟对象与浮点字段，只有两边一致才启用。
// Decode the timer and delta from both sides of the branch and require matching operands.
static void* findStep() {
    int matches = 0;
    const auto hit = FindPattern(
        "80 3D ?? ?? ?? ?? 01 75 ?? C5 7A 11 25 ?? ?? ?? ?? 48 8B 4F ?? 8B C6 C5 78 2F 69 ??", &matches);
    if (matches != 1)
        return nullptr;
    unsigned char op[28]{}, tail[13]{};
    if (!ReadBytes(hit, op, sizeof op) || op[8] < 28 || op[8] >= 128)
        return nullptr;
    const auto dest = hit + 9 + op[8];
    const unsigned char load[]{0x48, 0x8b, 0x47, op[20], 0xc5, 0xfa, 0x10, 0x40, op[27], 0xc5, 0xfa, 0x59, 0x0d};
    if (!ReadBytes(dest, tail, sizeof tail) || memcmp(load, tail, sizeof load) || op[20] >= 128 || op[27] >= 128)
        return nullptr;
    simulation.objectOffset = op[20];
    simulation.deltaOffset = op[27];
    finishStep = reinterpret_cast<void*>(dest);
    return reinterpret_cast<void*>(hit);
}

// 时钟函数写入本步增量后，上层仍会更新游戏对象。只在同一调用返回时确认该步。
// The parent still updates game objects after the clock writes its delta. Acknowledge the step on its return.
using GameUpdate = uintptr_t(__fastcall*)(void*);
static GameUpdate originalUpdate;
static uintptr_t __fastcall updateGame(void* owner) {
    const auto previous = simulation.consumed.load();
    const auto result = originalUpdate(owner);
    const auto current = simulation.consumed.load();
    if (current && current != previous)
        simulation.complete(current);
    return result;
}

// 通过异常表确定时钟函数边界，再校验调用目标和调用方传递的对象，不写死地址。
// Locate the clock in the unwind table, then verify the call target and owner register without fixed addresses.
static const RUNTIME_FUNCTION* enclosingFunction(uintptr_t address) {
    const auto nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(
        g_base + reinterpret_cast<const IMAGE_DOS_HEADER*>(g_base)->e_lfanew);
    const auto dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
    const auto first = reinterpret_cast<const RUNTIME_FUNCTION*>(g_base + dir.VirtualAddress);
    const auto end = first + dir.Size / sizeof(RUNTIME_FUNCTION);
    auto item = std::upper_bound(first, end, address - g_base,
                                 [](uintptr_t rva, const RUNTIME_FUNCTION& f) { return rva < f.BeginAddress; });
    if (item == first || address - g_base >= (item - 1)->EndAddress)
        return nullptr;
    return item - 1;
}
static void* findUpdate(void* step) {
    if (!step)
        return nullptr;
    const auto clock = enclosingFunction(reinterpret_cast<uintptr_t>(step));
    if (!clock)
        return nullptr;
    uintptr_t match = 0;
    for (auto site : scanCode({0x49, 0x8b, 0xcd, 0xe8, -1, -1, -1, -1, 0x49, 0x8b, 0x8d}, SIZE_MAX)) {
        int32_t displacement;
        if (!ReadBytes(site + 4, &displacement, sizeof displacement) ||
            site + 8 + displacement != g_base + clock->BeginAddress)
            continue;
        const auto caller = enclosingFunction(site);
        if (!caller || match)
            return nullptr;
        const auto start = g_base + caller->BeginAddress;
        const unsigned char saveOwner[] = {0x4c, 0x8b, 0xe9};
        const auto begin = reinterpret_cast<const unsigned char*>(start);
        const auto end = reinterpret_cast<const unsigned char*>(site);
        if (std::search(begin, end, std::begin(saveOwner), std::end(saveOwner)) == end)
            return nullptr;
        match = start;
    }
    return reinterpret_cast<void*>(match);
}
