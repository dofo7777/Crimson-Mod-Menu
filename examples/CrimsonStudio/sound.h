#pragma once
#include <deque>
// 对应游戏公开的 Wwise 主输出回调。平面通道按容量跨步，最后一部分可能无效。
// Match the game's exported Wwise main output callback. Each channel plane spans the capacity, not just valid frames.
struct AudioBlock {
    const float* data;
    uint32_t config, state;
    uint16_t capacity, frames;
};
static_assert(offsetof(AudioBlock, frames) == 18);
struct Stereo {
    float l = 0, r = 0;
};
struct MainMix {
    using Callback = void (*)(AudioBlock&, uint64_t, void*);
    using Subscribe = int (*)(Callback, uint64_t, void*);
    struct Format {
        unsigned samples, rate;
    };
    using Settings = int (*)(Format&);
    Subscribe attach = nullptr, detach = nullptr;
    Settings settings = nullptr;
    unsigned rate = 48000;
    bool enabled = false;
    std::mutex mutex;
    std::vector<Stereo> samples;
    std::atomic<int64_t> head{0}, waitingFor{0};
    static StudioWake& tailReady() {
        static StudioWake ready;
        return ready;
    }
    // 仅在收尾时登记需要的采样下标。登记后重读游标，避免回调恰好先完成而漏掉通知。
    // Arm only during finalization. Recheck the cursor after arming to cover a callback that just finished.
    void waitForTail(int64_t target, int64_t deadline) {
        if (!tailReady().handle || head.load() >= target)
            return;
        waitingFor.store(target);
        while (head.load() < target) {
            auto remaining = deadline - clock100();
            if (remaining <= 0)
                break;
            tailReady().wait(DWORD((remaining + 9999) / 10000));
        }
        waitingFor.store(0);
    }
    static_assert(std::atomic_ref<Stereo>::is_always_lock_free);
    uintptr_t generation = 0;
    static FARPROC exported(HMODULE module, const char* name) {
#ifdef STUDIO_OFFLINE
        // 只读映像没有注册到系统加载器，按名字验证导出表，不调用游戏代码。
        // The read-only test image is absent from the loader. Inspect named exports without calling them.
        auto base = reinterpret_cast<const BYTE*>(module);
        auto nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(
            base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
        auto dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
        if (!dir.Size)
            return nullptr;
        auto table = reinterpret_cast<const IMAGE_EXPORT_DIRECTORY*>(base + dir.VirtualAddress);
        auto names = reinterpret_cast<const DWORD*>(base + table->AddressOfNames);
        auto ordinals = reinterpret_cast<const WORD*>(base + table->AddressOfNameOrdinals);
        auto addresses = reinterpret_cast<const DWORD*>(base + table->AddressOfFunctions);
        for (DWORD i = 0; i < table->NumberOfNames; ++i)
            if (!strcmp(reinterpret_cast<const char*>(base + names[i]), name))
                return reinterpret_cast<FARPROC>(uintptr_t(base) + addresses[ordinals[i]]);
        return nullptr;
#else
        return GetProcAddress(module, name);
#endif
    }
    bool resolve(HMODULE module) {
        attach = reinterpret_cast<Subscribe>(exported(
            module,
            "?RegisterCaptureCallback@SoundEngine@AK@@YA?AW4AKRESULT@@P6AXAEAVAkAudioBuffer@@_KPEAX@Z12@Z"));
        detach = reinterpret_cast<Subscribe>(exported(
            module,
            "?UnregisterCaptureCallback@SoundEngine@AK@@YA?AW4AKRESULT@@P6AXAEAVAkAudioBuffer@@_KPEAX@Z12@Z"));
        settings = reinterpret_cast<Settings>(
            exported(module, "?GetAudioSettings@SoundEngine@AK@@YA?AW4AKRESULT@@AEAUAkAudioSettings@@@Z"));
        return attach && detach && settings;
    }
    int64_t sampleAt(int64_t time) const {
        return time / 10000000 * rate + time % 10000000 * rate / 10000000;
    }
    // 以首次回调建立时间锚点，后续按有效采样数顺序写入，调度抖动不会人为插入静音。
    // Anchor the first callback to the clock and count valid samples thereafter, independent of callback jitter.
    void append(const AudioBlock& b, int64_t begin) {
        const unsigned channels = b.config & 255;
        if (!channels || channels > 16 || !b.frames || b.frames > b.capacity || !b.data || samples.empty())
            return;
        auto cursor = head.load(std::memory_order_relaxed);
        if (!cursor)
            cursor = begin;
        for (unsigned i = 0; i < b.frames; ++i) {
            auto plane = [&](unsigned n) { return b.data[b.capacity * n + i]; };
            Stereo v{plane(0), channels == 1 ? plane(0) : plane(1)};
            if (channels >= 3 && (b.config >> 12 & 4)) {
                float center = plane(2) * .7071f;
                v.l += center;
                v.r += center;
            }
            if (channels >= 6) {
                v.l += .5f * plane(3);
                v.r += .5f * plane(4);
                if (channels >= 8) {
                    v.l += .5f * plane(5);
                    v.r += .5f * plane(6);
                }
            }
            std::atomic_ref<Stereo>(samples[cursor++ % samples.size()]).store(v, std::memory_order_relaxed);
        }
        head.store(cursor);
        const auto target = waitingFor.load();
        if (target && cursor >= target)
            tailReady().notify();
    }
    static void receive(AudioBlock&, uint64_t, void*) noexcept;
    bool start() {
        Format f{};
        if (!resolve(GetModuleHandleW(nullptr)) || settings(f) != 1 || f.rate < 8000 || f.rate > 192000)
            return false;
        {
            std::lock_guard guard(mutex);
            rate = f.rate;
            samples.assign(rate * 4, Stereo{});
            head = 0;
            enabled = true;
            ++generation;
        }
        if (attach(receive, 0, reinterpret_cast<void*>(generation)) == 1)
            return true;
        std::lock_guard guard(mutex);
        enabled = false;
        return false;
    }
    void stop() {
        {
            std::lock_guard guard(mutex);
            if (!enabled)
                return;
            enabled = false;
        }
        detach(receive, 0, reinterpret_cast<void*>(generation));
    }
    // 读取端无需占用混音回调的锁，覆盖旧记录时也不会撕裂左右声道。
    // The reader never takes the callback lock. Atomic pairs keep both channels together even on wrap.
    Stereo get(int64_t i) {
        auto end = head.load(std::memory_order_acquire);
        if (i < 0 || i >= end || i < end - int64_t(samples.size()))
            return {};
        return std::atomic_ref<Stereo>(samples[i % samples.size()]).load(std::memory_order_relaxed);
    }
};
static MainMix mixBus;
inline void MainMix::receive(AudioBlock& block, uint64_t, void* cookie) noexcept {
    std::unique_lock guard(mixBus.mutex, std::try_to_lock);
    if (!guard || !mixBus.enabled || uintptr_t(cookie) != mixBus.generation)
        return;
    mixBus.append(block, mixBus.sampleAt(clock100()));
}
// 用输出帧编号计算每段的绝对终点，避免逐段取整造成长片漂移。
// Derive absolute ends from output frame counts to avoid accumulating rounding error in long takes.
struct SoundTrack {
    struct Slice {
        int64_t start, span, until;
    };
    std::deque<Slice> pending;
    int64_t written = 0;
    bool active = false;
    ~SoundTrack() {
        if (active)
            mixBus.stop();
    }
    void queue(int64_t source, int64_t span, int64_t end) {
        if (active && span > 0)
            pending.push_back({source, span, end});
    }
    // 整数采样直接读取。变速时使用加窗 sinc，在降采样前限制带宽。
    // Read integral samples directly. Use windowed sinc for speed changes with a low pass before decimation.
    static Stereo sample(double position, double rate) {
        auto center = int64_t(std::floor(position));
        if (rate <= 1.000001 && std::abs(position - std::round(position)) < .00001)
            return mixBus.get(int64_t(std::round(position)));
        // 对常用变速比复用滤波系数，按需生成分数相位，避免每个采样都求三角函数。
        // Cache fractional phases on demand so common playback speeds avoid per-sample trigonometry.
        constexpr int radius = 12, phases = 512;
        struct Kernel {
            double cutoff = 0;
            float weights[2 * radius]{};
        };
        static thread_local Kernel table[phases];
        const int phase = int((position - center) * phases + .5);
        if (phase == phases)
            ++center;
        auto& kernel = table[phase % phases];
        const double cutoff = std::min(1., 1. / rate);
        if (std::abs(kernel.cutoff - cutoff) > .000001) {
            kernel.cutoff = cutoff;
            double sum = 0;
            for (int k = 1 - radius; k <= radius; ++k) {
                const double x = (k - double(phase % phases) / phases) * 3.141592653589793;
                const double u = x * cutoff;
                const double w = (std::abs(u) < 1e-10 ? 1. : std::sin(u) / u) * (.5 + .5 * std::cos(x / radius));
                kernel.weights[k + radius - 1] = float(w);
                sum += w;
            }
            for (auto& weight : kernel.weights)
                weight = float(weight / sum);
        }
        Stereo total{};
        for (int k = 1 - radius; k <= radius; ++k) {
            auto a = mixBus.get(center + k);
            const auto weight = kernel.weights[k + radius - 1];
            total.l += a.l * weight;
            total.r += a.r * weight;
        }
        return total;
    }
    // 仅跨过渲染等待时重新找接缝。用前一段的延续波形寻找相近相位，再做短交叠。
    // Realign only across render waits. Match the continuing waveform and overlap at a nearby phase.
    double continuation = 0;
    static double align(double oldPos, double target, int span) {
        double best = 1e30;
        int offset = 0;
        for (int k = -96; k <= 96; ++k) {
            double score = k * k * 1.e-11;
            for (int j = 0; j < span; j += 3) {
                auto a = mixBus.get(int64_t(oldPos) + j), b = mixBus.get(int64_t(target) + j + k);
                double l = a.l - b.l, r = a.r - b.r;
                score += l * l + r * r;
                if (score >= best)
                    break;
            }
            if (score < best) {
                best = score;
                offset = k;
            }
        }
        return target + offset;
    }
    std::vector<int16_t> render(Slice piece) {
        int64_t length = piece.until - written;
        if (length <= 0)
            return {};
        std::vector<int16_t> pcm(size_t(length) * 2);
        const double requested = double(piece.start) * mixBus.rate / 1e7;
        double increment = double(piece.span) * mixBus.rate / 1e7 / length;
        const double exact = std::round(increment * 16.) / 16.;
        if (exact > 0 && std::abs(increment - exact) < .0001)
            increment = exact;
        // 相对实际读头检查累计漂移，避免小于接缝宽度的偏差逐段累积。
        // Measure drift against the actual read position so sub-window errors cannot accumulate across a take.
        const bool gap = written && std::abs(requested - continuation) > mixBus.rate * .002;
        const int overlap = gap ? int(std::min<int64_t>(length / 3, 192)) : 0;
        double begin = written && !gap ? continuation : std::round(requested);
        if (gap)
            begin = align(continuation, begin, std::clamp(int(overlap * increment), 16, 192));
        auto encode = [](float x) { return int16_t(std::clamp(x, -1.f, 1.f) * 32767); };
        for (int64_t i = 0; i < length; ++i) {
            auto v = sample(begin + i * increment, increment);
            if (i < overlap) {
                const auto old = sample(continuation + i * increment, increment);
                float u = .5f - .5f * std::cos(float(i + 1) * 3.14159265f / overlap);
                v = {mix(old.l, v.l, u), mix(old.r, v.r, u)};
            }
            pcm[i * 2] = encode(v.l);
            pcm[i * 2 + 1] = encode(v.r);
        }
        continuation = begin + length * increment;
        written = piece.until;
        return pcm;
    }
};
