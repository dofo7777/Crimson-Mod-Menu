#pragma once
// 从当前映像的异常表取得包含特征的函数范围。只使用运行时地址，跨版本重新推导。
// Locate the enclosing function in the current image's unwind table. Recompute addresses on each launch.
struct FunctionRange {
    uintptr_t begin = 0, end = 0;
    static FunctionRange enclosing(uintptr_t address) {
        auto nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(
            g_base + reinterpret_cast<const IMAGE_DOS_HEADER*>(g_base)->e_lfanew);
        auto dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
        auto first = reinterpret_cast<const RUNTIME_FUNCTION*>(g_base + dir.VirtualAddress);
        auto end = first + dir.Size / sizeof(RUNTIME_FUNCTION);
        auto item = std::lower_bound(first, end, address - g_base,
                                     [](auto& f, uintptr_t rva) { return f.EndAddress <= rva; });
        if (item == end || item->BeginAddress > address - g_base)
            return {};
        return {g_base + item->BeginAddress, g_base + item->EndAddress};
    }
    uintptr_t unique(const char* pattern) const {
        auto bytes = ParsePattern(pattern);
        uintptr_t match = 0;
        for (auto p = begin; p + bytes.size() <= end; ++p) {
            size_t i = 0;
            while (i < bytes.size() && (bytes[i] < 0 || *reinterpret_cast<const uint8_t*>(p + i) == bytes[i]))
                ++i;
            if (i == bytes.size()) {
                if (match)
                    return 0;
                match = p;
            }
        }
        return match;
    }
};
static uintptr_t namedSite(const char* pattern) {
    int count = 0;
    auto p = FindPattern(pattern, &count);
    return count == 1 ? p : 0;
}
static int32_t field32(uintptr_t p) {
    int32_t field = 0;
    ReadBytes(p, &field, sizeof field);
    return field;
}
static uintptr_t child(uintptr_t owner, int offset) {
    uintptr_t result = 0;
    return owner && ReadPtr(owner + offset, &result) ? result : 0;
}
// 只在游戏更新线程使用本帧的渲染对象。切换显示设备时不再对旧对象解引用。
// Resolve live renderer objects on the engine thread. Never dereference an old object after a display change.
struct RenderOptions {
    using Apply = void (*)(uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t);
    using Display = uintptr_t (*)(uintptr_t);
    Apply apply = nullptr;
    Display display = nullptr;
    int root = 0, renderer = 0, settings = 0, dofOffset = 0;
    int config = 0, group = 0, option = 0, adjustment = 0, device = 0, video = 0, screen = 0, hdrOffset = 0;
    std::atomic<bool> dof{false}, hdr{false};
    std::atomic<bool> dofReady{false}, hdrReady{false};
    uintptr_t changedDof = 0, changedHdr = 0;
    bool attempted = false;
    void clear() {
        dof = false;
        hdr = false;
    }
    bool resolveDof() {
        auto link = namedSite("80 A7 ?? ?? ?? ?? FB 0F B6 87 ?? ?? ?? ?? 88 85 ?? ?? ?? ?? 80 A7 ?? ?? ?? ?? FB "
                              "0F B6 87 ?? ?? ?? ?? 88 85 ?? ?? ?? ?? 80 A7 ?? ?? ?? ?? FB 0F B6 87");
        if (!link)
            return false;
        auto range = FunctionRange::enclosing(link);
        auto load = range.unique("49 8B F1 4D 8B F0 4C 8B EA 48 8B F9 49 8B A9 ?? ?? ?? ??");
        if (!load || field32(link + 30) - field32(link + 10) != 0x58)
            return false;
        settings = field32(load + 15);
        dofOffset = field32(link + 16);
        return settings > 0 && dofOffset > 0;
    }
    bool resolveHdr() {
        auto branch = namedSite("38 81 ?? ?? ?? ?? 0F 94 C0 88 81 ?? ?? ?? ?? 48 8B 53 ?? 48 8B 82 ?? ?? ?? ?? 4C "
                                "8B 4A ?? 4C 8B 42 ?? 48 89 44 24 20 E8");
        if (!branch)
            return false;
        auto frame = FunctionRange::enclosing(branch);
        auto chain = frame.unique(
            "48 8B 82 ?? ?? ?? ?? 48 8B 78 ?? 48 85 FF 48 8D 47 ?? 48 0F 44 C1 48 8B 8A ?? ?? ?? ?? 83 79 08 00");
        auto leaf =
            frame.unique("48 8D 47 ?? B9 ?? ?? ?? ?? 48 0F 44 C1 48 8B 10 33 C0 48 85 D2 48 8D 4A ?? 48 0F 44 C8");
        if (!chain || !leaf || leaf + 29 != branch || field32(branch + 2) != field32(branch + 11))
            return false;
        auto target = branch + 44 + field32(branch + 40);
        auto check = frame.unique("E8 ?? ?? ?? ?? 48 85 F6 48 8D 8E ?? ?? ?? ?? 4C 8B D8");
        if (!check || !isFunctionStart(target) || !isFunctionStart(check + 5 + field32(check + 1)))
            return false;
        auto confirm = FunctionRange::enclosing(target).unique("0F B6 97 ?? ?? ?? ?? 41 0F B6 46 ?? 48 8B 9C 24");
        if (!confirm || field32(confirm + 3) != field32(branch + 2))
            return false;
        renderer = *reinterpret_cast<uint8_t*>(branch + 29);
        screen = *reinterpret_cast<uint8_t*>(branch + 33);
        video = field32(branch + 22);
        config = field32(chain + 3);
        group = *reinterpret_cast<uint8_t*>(chain + 10);
        device = field32(chain + 25);
        option = *reinterpret_cast<uint8_t*>(leaf + 3);
        adjustment = *reinterpret_cast<int8_t*>(leaf + 24);
        hdrOffset = field32(branch + 2);
        apply = reinterpret_cast<Apply>(target);
        display = reinterpret_cast<Display>(check + 5 + field32(check + 1));
        return true;
    }
    void depth(uintptr_t target) {
        if (!target)
            return;
        auto value = reinterpret_cast<unsigned char*>(target + dofOffset);
        unsigned char was = 0;
        if (!ReadBytes(uintptr_t(value), &was, 1) || was > 1)
            return;
        if (!dof) {
            if (changedDof == target && was == 1)
                *value = 0;
            changedDof = 0;
        } else if (!was) {
            *value = 1;
            changedDof = target;
        }
    }
    // 沿用游戏自己的显示能力检查和应用函数。只临时提供所需选项，不写磁盘配置。
    // Use the game's display capability check and apply routine. Supply the option temporarily without saving settings.
    void dynamicRange(uintptr_t engine, uintptr_t render) {
        bool enable = hdr.load();
        if (!enable)
            attempted = false;
        if (enable ? attempted : !changedHdr)
            return;
        auto devices = child(engine, device);
        auto window = child(engine, screen);
        auto state = child(engine, video);
        auto node = child(child(child(engine, config), group), option);
        if (!node || !devices || !window || !state || !render)
            return;
        auto options = node + adjustment;
        unsigned char old = 0;
        int count = 0;
        if (!ReadBytes(options + hdrOffset, &old, 1) || old > 1 || !ReadBytes(devices + 8, &count, 4) ||
            count <= 0)
            return;
        if (enable) {
            attempted = true;
            if (old)
                return;
            auto panel = display(devices);
            if (!panel || !ReadBytes(panel + 0x30, &count, 4) || count <= 0)
                return;
        } else if (changedHdr != options || old) {
            changedHdr = 0;
            return;
        }
        auto flag = reinterpret_cast<unsigned char*>(options + hdrOffset);
        *flag = enable;
        apply(options, engine, window, render, state);
        changedHdr = enable && *flag ? options : 0;
        *flag = old;
    }
    void update(uintptr_t owner) {
        if (!dof && !hdr && !changedDof && !changedHdr && !attempted)
            return;
        auto engine = child(owner, root);
        auto render = child(engine, renderer);
        if (!render)
            return;
        if (hdrReady)
            dynamicRange(engine, render);
        if (dofReady)
            depth(child(render, settings));
    }
};
static RenderOptions optics;
using UpdateClock = uintptr_t (*)(uintptr_t);
static UpdateClock originalClock = nullptr;
static uintptr_t clockWithOptions(uintptr_t owner) {
    optics.update(owner);
    return originalClock(owner);
}
static uintptr_t resolveOptions() {
    auto parent =
        namedSite("48 8B 47 ?? 4C 8B 68 ?? 48 8B 47 ?? C4 C1 7A 10 85 ?? ?? ?? ?? C5 FA 59 48 ?? C5 FA 11 48 ??");
    if (!parent)
        return 0;
    optics.root = *reinterpret_cast<uint8_t*>(parent + 3);
    auto selector = namedSite("B2 60 48 8B 48 ?? 48 8B 01 FF A0 ?? ?? ?? ??");
    if (selector)
        optics.renderer = *reinterpret_cast<uint8_t*>(selector + 5);
    optics.hdrReady = optics.resolveHdr();
    optics.dofReady = optics.renderer && optics.resolveDof();
    return FunctionRange::enclosing(parent).begin;
}
