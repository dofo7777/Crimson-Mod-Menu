#include "cmm_ui_audio.h"
#include "core/cmm_log.h"
#include <stb_vorbis.h>
#include <xaudio2.h>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <mutex>
#include <thread>

namespace cmm::audio {
namespace {
struct Layer { unsigned media; float decibels; float cents; };
struct Cue { const char* name; std::array<Layer, 2> layers; unsigned count; bool random; };
// [GameHTML] settingsview.html:202,205,222,227,286；selection.thtml:226；modalmessage.thtml:51,57,66,95 的输入音效绑定。
// [GameHTML] settingsview.html:202,205,222,227,286; selection.thtml:226; modalmessage.thtml:51,57,66,95 define input sound bindings.
// CDKit 解码 soundcommon 的事件音库；保留 MakeUpGain、Pitch、子页签双层和 tick 的不重复变体。
// CDKit decodes soundcommon event banks; preserve MakeUpGain, Pitch, both sub-tab layers and non-repeating tick variants.
constexpr std::array<Cue, CRIMSON_SOUND_COUNT> kCues{{
    {"ui__button__default", {{{234263984, 1, 0}, {}}}, 1, false},
    {"ui__quantity__control", {{{234263984, -1, 300}, {}}}, 1, false},
    {"ui_menu_tab_sub", {{{714452233, -8, 400}, {234263984, -5, -500}}}, 2, false},
    {"ui__button__click__a", {{{234263984, 1, 0}, {}}}, 1, false},
    {"ui__button__click__x", {{{880489046, 1, 0}, {}}}, 1, false},
    {"ui__button__click__b", {{{880489046, 1, 0}, {}}}, 1, false},
    {"ui__button__click__tick", {{{651491075, 3, 0}, {397219249, 3, 0}}}, 2, true},
    {"ui_button_click_control", {{{484671832, -10, 0}, {}}}, 1, false},
    // [GameCSS] cdcommon.css:7-8 #MainMenuDimmedView 的显示与隐藏音效。
    // [GameCSS] cdcommon.css:7-8 #MainMenuDimmedView show and hide sounds.
    {"ui__menu__open", {{{655850893, 2, 0}, {}}}, 1, false},
    {"ui__menu__close", {{{163749874, 3, 0}, {}}}, 1, false},
    // [GameCSS] templatecommon.css:4431 页签选中；3136-3137 弹窗规则已注释，仅供显式 API 播放。
    // [GameCSS] templatecommon.css:4431 selected tab; 3136-3137 modal rules are commented out, exposed only for explicit API playback.
    {"ui__menu__tep", {{{929607284, 0, 0}, {}}}, 1, false},
    {"ui__modal_message__open", {{{106196333, -1, 700}, {}}}, 1, false},
    {"ui__modal_message__close", {{{26469462, -1, 700}, {}}}, 1, false},
    // [GameHTML] modalmessage.thtml:95 的静音源插件 0x00650002 没有音频媒体。
    // [GameHTML] modalmessage.thtml:95 uses silence source plugin 0x00650002 with no audio media.
    {"ui__button__qte__mute", {}, 0, false},
}};
constexpr std::array<unsigned, 11> kMedia{{106196333,163749874,234263984,26469462,397219249,
    484671832,651491075,655850893,714452233,880489046,929607284}};
struct Request { unsigned sound; float volume; ULONGLONG created; };
struct Voice { IXAudio2SourceVoice* ptr = nullptr; const std::uint8_t* data = nullptr; std::uint32_t bytes = 0; float gain = 1; };
struct EngineStatus : IXAudio2EngineCallback {
    std::atomic<bool> failed{false};
    void STDMETHODCALLTYPE OnProcessingPassStart() override {}
    void STDMETHODCALLTYPE OnProcessingPassEnd() override {}
    void STDMETHODCALLTYPE OnCriticalError(HRESULT) override { failed.store(true, std::memory_order_release); }
};
struct State {
    std::mutex lifecycle;
    std::mutex queueMutex;
    std::array<Request, 64> queue{};
    unsigned head = 0, count = 0;
    std::atomic<bool> ready{false}, stop{false};
    // worker 是否已经结束（如 CoInitializeEx 失败）；初始化时据此回收旧线程并允许重试。
    // Whether the worker has exited (e.g. CoInitializeEx failure); Initialize reclaims the old thread and allows a retry based on this.
    std::atomic<bool> workerExited{false};
    std::atomic<float> volume{1};
    HANDLE wake = nullptr;
    std::thread worker;
    ~State();
};
State& Data() { static auto* state = new State; return *state; }
#ifdef CMM_UNIT_TESTS
std::atomic<void (*)(std::uint32_t, float)> g_testSink{nullptr};
std::atomic<unsigned> g_submitted{0};
#endif

void RunDevice(HMODULE module, State& state) noexcept {
    IXAudio2* engine = nullptr;
    IXAudio2MasteringVoice* master = nullptr;
    EngineStatus status;
    bool registered = false;
    std::array<std::array<Voice, 2>, CRIMSON_SOUND_COUNT> voices{};
    auto cleanup = [&] {
        state.ready.store(false, std::memory_order_release);
        for (auto& cue : voices) for (auto& voice : cue) if (voice.ptr) voice.ptr->DestroyVoice();
        if (master) master->DestroyVoice();
        if (registered) engine->UnregisterForCallbacks(&status);
        if (engine) engine->Release();
    };
    if (FAILED(XAudio2Create(&engine, 0, XAUDIO2_DEFAULT_PROCESSOR)) ||
        FAILED(engine->CreateMasteringVoice(&master))) {
        cleanup(); return;
    }
    if (FAILED(engine->RegisterForCallbacks(&status))) { cleanup(); return; }
    registered = true;
    std::array<DecodedPcm, kMedia.size()> pcm{};
    for (unsigned i = 0; i < kMedia.size(); ++i) {
        const auto resource = FindResourceW(module, MAKEINTRESOURCEW(300 + i), RT_RCDATA);
        const auto loaded = resource ? LoadResource(module, resource) : nullptr;
        const auto bytes = loaded ? static_cast<const std::uint8_t*>(LockResource(loaded)) : nullptr;
        if (!bytes || !DecodeVorbisAudio({bytes, SizeofResource(module, resource)}, pcm[i])) {
            LogWarn("UI audio unavailable: invalid embedded Vorbis audio");
            cleanup(); return;
        }
    }
    for (unsigned i = 0; i < kCues.size(); ++i) for (unsigned j = 0; j < kCues[i].count; ++j) {
        auto& voice = voices[i][j];
        const auto& layer = kCues[i].layers[j];
        const DecodedPcm* media = nullptr;
        for (unsigned k = 0; k < kMedia.size(); ++k) if (kMedia[k] == layer.media) media = &pcm[k];
        if (!media || media->samples.empty()) {
            LogWarn("UI audio unavailable: missing decoded media");
            cleanup(); return;
        }
        voice.data = reinterpret_cast<const std::uint8_t*>(media->samples.data());
        voice.bytes = static_cast<std::uint32_t>(media->samples.size() * sizeof(std::int16_t));
        WAVEFORMATEX format{WAVE_FORMAT_PCM, media->channels, media->rate,
            media->rate * media->channels * 2u, static_cast<WORD>(media->channels * 2), 16, 0};
        if (FAILED(engine->CreateSourceVoice(&voice.ptr, &format, 0, 2))) {
            LogWarn("UI audio unavailable: source voice initialization failed");
            cleanup(); return;
        }
        voice.gain = std::pow(10.0f, layer.decibels / 20.0f);
        voice.ptr->SetFrequencyRatio(std::pow(2.0f, layer.cents / 1200.0f));
    }
    {
        std::lock_guard queue(state.queueMutex);
        if (!state.stop.load(std::memory_order_acquire)) state.ready.store(true, std::memory_order_release);
    }
    unsigned variant = static_cast<unsigned>(GetTickCount64() & 1);
    while (!state.stop.load(std::memory_order_acquire)) {
        WaitForSingleObject(state.wake, 50);
        if (status.failed.load(std::memory_order_acquire)) break;
        // 宿主音量作用于主声部，使正在播放的尾音也立即响应静音。
        // Apply host volume to the master voice so active tails also respond to muting.
        if (FAILED(master->SetVolume(state.volume.load(std::memory_order_relaxed)))) break;
        std::array<Request, 64> pending{};
        unsigned count = 0;
        {
            std::lock_guard lock(state.queueMutex);
            count = state.count;
            for (unsigned i = 0; i < count; ++i) pending[i] = state.queue[(state.head + i) % state.queue.size()];
            state.head = state.count = 0;
        }
        for (unsigned i = 0; i < count && !state.stop.load(std::memory_order_acquire); ++i) {
            const auto& request = pending[i];
            // 队列过载后丢弃旧输入，避免恢复设备时补播积压音效；这不是游戏动画延迟。
            // Drop stale input after queue overload to avoid delayed playback; this is not a game animation delay.
            if (GetTickCount64() - request.created > 150) continue;
            const auto& cue = kCues[request.sound];
            const unsigned selected = cue.random ? (variant ^= 1) : 0;
            // 每个原生随机容器最多一个实例；子页签的两层在同一操作集启动。
            // Native random containers allow one instance each; both sub-tab layers start in one operation set.
            for (auto& voice : voices[request.sound]) if (voice.ptr) {
                voice.ptr->Stop(); voice.ptr->FlushSourceBuffers();
            }
            bool failed = false;
            for (unsigned j = 0; j < cue.count; ++j) {
                if (cue.random && j != selected) continue;
                auto& voice = voices[request.sound][j];
                XAUDIO2_BUFFER buffer{};
                buffer.Flags = XAUDIO2_END_OF_STREAM;
                buffer.AudioBytes = voice.bytes;
                buffer.pAudioData = voice.data;
                failed |= FAILED(voice.ptr->SetVolume(voice.gain * request.volume));
                failed |= FAILED(voice.ptr->SubmitSourceBuffer(&buffer));
                failed |= FAILED(voice.ptr->Start(0, 1));
            }
            failed |= FAILED(engine->CommitChanges(1));
#ifdef CMM_UNIT_TESTS
            if (!failed) g_submitted.fetch_add(1, std::memory_order_relaxed);
#endif
            if (failed) { status.failed.store(true, std::memory_order_release); break; }
        }
    }
    cleanup();
}
void Worker(HMODULE module, State& state) noexcept {
    // 无论以何种原因退出都记录状态，使初始化可以回收已结束的线程并重试。
    // Record the exited state on every exit path so initialization can reclaim a finished thread and retry.
    struct ExitFlag {
        std::atomic<bool>& flag;
        ~ExitFlag() { flag.store(true, std::memory_order_release); }
    } exitFlag{state.workerExited};
    const auto com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(com)) return;
    while (!state.stop.load(std::memory_order_acquire)) {
        RunDevice(module, state);
        if (state.stop.load(std::memory_order_acquire)) break;
        // 设备丢失后在后台重建；重试间隔不占用输入或渲染线程。
        // Rebuild after device loss in the background; retry delays never occupy input or rendering threads.
        const auto retryAt = GetTickCount64() + 2000;
        while (!state.stop.load(std::memory_order_acquire) && GetTickCount64() < retryAt)
            WaitForSingleObject(state.wake, 50);
    }
    CoUninitialize();
}
State::~State() {
    stop.store(true, std::memory_order_release);
    if (wake) SetEvent(wake);
    if (worker.joinable()) worker.join();
    if (wake) CloseHandle(wake);
}
}

bool DecodeVorbisAudio(std::span<const std::uint8_t> vorbis, DecodedPcm& output) noexcept {
    output = {};
    if (vorbis.empty() || vorbis.size() > static_cast<std::size_t>((std::numeric_limits<int>::max)())) {
        return false;
    }
    int channels = 0;
    int rate = 0;
    short* raw = nullptr;
    const int frames = stb_vorbis_decode_memory(
        vorbis.data(), static_cast<int>(vorbis.size()), &channels, &rate, &raw);
    if (frames <= 0 || !raw || (channels != 1 && channels != 2) || rate < 8000 || rate > 192000) {
        std::free(raw);
        return false;
    }
    try {
        const std::size_t sampleCount = static_cast<std::size_t>(frames) * static_cast<std::size_t>(channels);
        output.samples.assign(raw, raw + sampleCount);
        output.rate = static_cast<std::uint32_t>(rate);
        output.channels = static_cast<std::uint16_t>(channels);
        std::free(raw);
        return true;
    } catch (...) {
        std::free(raw);
        output = {};
        return false;
    }
}

const char* EventName(std::uint32_t sound) noexcept { return sound < kCues.size() ? kCues[sound].name : nullptr; }
bool Available() noexcept { return Data().ready.load(std::memory_order_acquire); }
void SetVolume(float value) noexcept { if (std::isfinite(value) && value >= 0 && value <= 1) Data().volume.store(value); }
bool Initialize(HMODULE module) {
    auto& state = Data();
    std::lock_guard lifecycle(state.lifecycle);
    if (state.worker.joinable()) {
        // worker 仍在运行则直接复用；已经结束（如 COM 初始化失败）则回收旧线程并允许重试。
        // Reuse a still-running worker; reclaim a finished one (e.g. COM initialization failure) and allow a retry.
        if (!state.workerExited.load(std::memory_order_acquire)) return true;
        state.worker.join();
    }
    state.workerExited.store(false, std::memory_order_release);
    state.wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!state.wake) return false;
    state.stop.store(false, std::memory_order_release);
    try { state.worker = std::thread(Worker, module, std::ref(state)); }
    catch (...) { CloseHandle(state.wake); state.wake = nullptr; return false; }
    return true;
}
void Shutdown() {
    auto& state = Data();
    std::lock_guard lifecycle(state.lifecycle);
    {
        std::lock_guard queue(state.queueMutex);
        state.ready.store(false, std::memory_order_release);
        state.stop.store(true, std::memory_order_release);
        state.count = state.head = 0;
        if (state.wake) SetEvent(state.wake);
    }
    if (state.worker.joinable()) state.worker.join();
    std::lock_guard queue(state.queueMutex);
    if (state.wake) CloseHandle(state.wake);
    state.wake = nullptr;
}
bool Play(std::uint32_t sound, float volume) noexcept {
    if (sound >= kCues.size() || !std::isfinite(volume) || volume < 0 || volume > 1) return false;
    if (!kCues[sound].count || volume == 0) return true;
#ifdef CMM_UNIT_TESTS
    if (auto sink = g_testSink.load()) { sink(sound, volume); return true; }
#endif
    auto& state = Data();
    if (!state.ready.load(std::memory_order_acquire)) return false;
    std::unique_lock queue(state.queueMutex, std::try_to_lock);
    if (!queue || !state.ready.load(std::memory_order_acquire) || state.stop.load(std::memory_order_acquire) ||
        state.count == state.queue.size()) return false;
    state.queue[(state.head + state.count++) % state.queue.size()] = {sound, volume, GetTickCount64()};
    SetEvent(state.wake);
    return true;
}
bool PlayEvent(const char* name, float volume) noexcept {
    if (!name) return false;
    if (std::strcmp(name, "none") == 0) return Play(CRIMSON_SOUND_SILENT, volume);
    for (unsigned i = 0; i < kCues.size(); ++i) if (std::strcmp(name, kCues[i].name) == 0) return Play(i, volume);
    return false;
}
#ifdef CMM_UNIT_TESTS
void SetTestSink(void (*sink)(std::uint32_t, float)) noexcept { g_testSink.store(sink); }
unsigned SubmittedForTests() noexcept { return g_submitted.load(std::memory_order_relaxed); }
#endif
}
