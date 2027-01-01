#pragma once
#include <windows.h>
#include <MinHook.h>
#include <intrin.h>
#include <cstdio>
#include <cmath>
#include <string>
#include <vector>
#include <algorithm>
#include <mutex>
#include <atomic>
#include <cstdint>
#include "deps/world/guard.h"
thread_local cdk::FaultInfo cdk::t_fault{};
static uintptr_t g_base;
static bool g_on;
static std::mutex poseLock;
// 原相机函数返回后，记录渲染器实际接收的机位代次和时间。
// Publish the pose revision and timestamp only after the renderer's own camera setter returns.
static uint64_t poseRevision = 0, appliedRevision = 0, appliedAt = 0;
static void acknowledgePose(uint64_t revision) {
    if (!revision)
        return;
    std::lock_guard lock(poseLock);
    if (revision <= appliedRevision)
        return;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    appliedAt = now.QuadPart;
    appliedRevision = revision;
}
static bool poseCaptured(uint64_t revision, uint64_t stamp) {
    if (!revision)
        return true;
    std::lock_guard lock(poseLock);
    return appliedRevision >= revision && stamp > appliedAt;
}
static float bank;
struct Pose {
    float x, y, z, yaw, pitch, roll;
};
static void Log(const char* fmt, ...) {
    char buf[1024];
    va_list a;
    va_start(a, fmt);
    vsnprintf(buf, sizeof buf, fmt, a);
    va_end(a);
#ifdef STUDIO_OFFLINE
    puts(buf);
#endif
    OutputDebugStringA(buf);
    OutputDebugStringA("\n");
}
// 只读映像未重定位，离线查表时将函数指针换算到首选基址。
// Convert pointers to preferred addresses for the unrelocated read-only image.
static uintptr_t tableAddress(uintptr_t address) {
#ifdef STUDIO_OFFLINE
    auto pe = reinterpret_cast<const IMAGE_NT_HEADERS64*>(
        g_base + reinterpret_cast<const IMAGE_DOS_HEADER*>(g_base)->e_lfanew);
    return address - g_base + pe->OptionalHeader.ImageBase;
#else
    return address;
#endif
}
// 用映像自身的异常表验证相机调用目标是函数起点，不绑定发布日期或固定地址。
// Validate the camera call using the image unwind table, independent of build dates and fixed addresses.
static bool isFunctionStart(uintptr_t addr) {
    auto nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(
        g_base + reinterpret_cast<const IMAGE_DOS_HEADER*>(g_base)->e_lfanew);
    auto dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
    auto first = reinterpret_cast<const RUNTIME_FUNCTION*>(g_base + dir.VirtualAddress);
    auto end = first + dir.Size / sizeof(RUNTIME_FUNCTION);
    auto item =
        std::lower_bound(first, end, addr - g_base, [](auto& f, uintptr_t rva) { return f.BeginAddress < rva; });
    return item != end && item->BeginAddress == addr - g_base;
}
// 选取较少出现的固定字节作为锚点，游戏与环境共用同一套扫描器。
// Use an uncommon fixed byte as an anchor for both camera and environment discovery.
static std::vector<uintptr_t> scanCode(const std::vector<int>& pattern, size_t cap) {
    std::vector<uintptr_t> hits;
    if (pattern.empty() || !g_base || !cap)
        return hits;
    size_t anchor = 0;
    for (size_t i = 0; i < pattern.size(); i++) {
        int x = pattern[i];
        if (x < 0)
            continue;
        anchor = i;
        if (x > 0x10 && x != 0x48 && x != 0x8b && x != 0x89 && x != 0xff && x != 0xc5 && x != 0xc4)
            break;
    }
    if (pattern[anchor] < 0)
        return hits;
    auto nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(
        g_base + reinterpret_cast<const IMAGE_DOS_HEADER*>(g_base)->e_lfanew);
    auto section = IMAGE_FIRST_SECTION(nt);
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
        if (!(section[i].Characteristics & IMAGE_SCN_MEM_EXECUTE) || section[i].Misc.VirtualSize < pattern.size())
            continue;
        auto start = reinterpret_cast<const unsigned char*>(g_base + section[i].VirtualAddress);
        auto cursor = start + anchor;
        auto end = cursor + section[i].Misc.VirtualSize - pattern.size() + 1;
        while (cursor < end) {
            auto pos = static_cast<const unsigned char*>(memchr(cursor, pattern[anchor], end - cursor));
            if (!pos)
                break;
            auto match = pos - anchor;
            cursor = pos + 1;
            size_t j = 0;
            while (j < pattern.size() && (pattern[j] < 0 || match[j] == pattern[j]))
                ++j;
            if (j == pattern.size()) {
                hits.push_back(uintptr_t(match));
                if (hits.size() == cap)
                    return hits;
            }
        }
    }
    return hits;
}
#include "build/camera.inc"
static uint64_t currentPoseRevision() {
    std::lock_guard lock(poseLock);
    return g_on && g_init ? poseRevision : 0;
}

#include "step.h"
static void cameraAxes(float yaw, float pitch, float roll, float* r, float* u, float* f) {
    BaseAxes(yaw, pitch, r, u, f);
    float a = roll * 0.01745329252f;
    for (int i = 0; i < 3; i++) {
        float t = r[i];
        r[i] = t * cosf(a) + u[i] * sinf(a);
        u[i] = u[i] * cosf(a) - t * sinf(a);
    }
}
#include "camera_pose.h"
static bool WriteBytes(uintptr_t p, const void* data, size_t n) {
#ifdef STUDIO_OFFLINE
    return false;
#else
    __try {
        memcpy((void*)p, data, n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
#endif
}
static bool InstallInternalHook(void* fn, void* replacement, void** old, const char*) {
#ifdef STUDIO_OFFLINE
    // 离线探针只检查解析结果，不安装钩子。
    // The offline probe checks resolved addresses without installing hooks.
    return fn != nullptr;
#else
    if (MH_CreateHook(fn, replacement, old) != MH_OK)
        return false;
    if (MH_EnableHook(fn) == MH_OK)
        return true;
    MH_RemoveHook(fn);
    return false;
#endif
}
#include "build/weather.inc"
#include "native.h"
using Pump = uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
static Pump originalPump;
static uint64_t pump(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e, uint64_t f, uint64_t g,
                     uint64_t h) {
    auto ret = originalPump(a, b, c, d, e, f, g, h);
    core::EnvironmentTick();
    return ret;
}
static std::atomic<bool> cameraReady, clockReady;
#include "lens.h"
// 相机成对创建、一次启用。撤销仅限本次成功创建的入口，其他功能分别安装。
// Create both camera hooks before enabling them together. Roll back only owned entries and install other features independently.
static bool installCamera() {
    if (!Resolve(false) || MH_CreateHook(g_fnSetXf, (void*)HookSetXf, (void**)&g_origSetXf) != MH_OK)
        return false;
    if (MH_CreateHook(g_fnSetCamPose, (void*)HookSetCamPose, (void**)&g_origSetCamPose) == MH_OK) {
        if (MH_QueueEnableHook(g_fnSetXf) == MH_OK && MH_QueueEnableHook(g_fnSetCamPose) == MH_OK &&
            MH_ApplyQueued() == MH_OK)
            return true;
        MH_RemoveHook(g_fnSetCamPose);
    }
    MH_RemoveHook(g_fnSetXf);
    return false;
}
static void installGame() {
    g_base = (uintptr_t)GetModuleHandleW(nullptr);
    auto status = MH_Initialize();
    if (status != MH_OK && status != MH_ERROR_ALREADY_INITIALIZED)
        return;
#ifndef STUDIO_OFFLINE
    auto clock = resolveOptions();
    if (!clock || !(optics.dofReady || optics.hdrReady) ||
        !InstallInternalHook((void*)clock, (void*)clockWithOptions, (void**)&originalClock, "display")) {
        optics.dofReady = optics.hdrReady = false;
    }
    if (auto entry = findStep()) {
        auto update = findUpdate(entry);
        simulation.ready = InstallInternalHook(entry, (void*)StudioStepHook, &originalStep, "simulation");
        if (simulation.ready && update)
            simulation.updateHook =
                InstallInternalHook(update, (void*)updateGame, (void**)&originalUpdate, "update");
    }
#endif
    if (GetModuleHandleW(L"cdmodkit.asi"))
        return;
    if (!GetModuleHandleW(L"FlyMode.asi"))
        cameraReady = installCamera();
    if (cameraReady)
        installLens();
    core::EnvironmentInstall();
    int count = 0;
    auto address = FindPattern("48 8B C4 4C 89 48 ?? 48 89 50 ?? 55 41 56", &count);
    clockReady = count == 1 && core::TimeControlAvailable() &&
                 InstallInternalHook((void*)address, (void*)pump, (void**)&originalPump, "env");
}
static void enableCamera(bool on) {
    std::lock_guard lock(poseLock);
    g_on = cameraReady && on;
    g_init = false;
    bank = 0;
    if (!on) {
        lens = {};
        core::ResetWeatherControl();
        core::ResetTimeControl();
    }
}
static bool pose(Pose& p, bool write) {
    std::lock_guard lock(poseLock);
    if (!g_init || !g_on)
        return false;
    if (write) {
        ++poseRevision;
        g_pos[0] = p.x;
        g_pos[1] = p.y;
        g_pos[2] = p.z;
        g_yaw = p.yaw;
        g_pitch = p.pitch;
        bank = p.roll;
    } else
        p = {g_pos[0], g_pos[1], g_pos[2], g_yaw, g_pitch, bank};
    return true;
}