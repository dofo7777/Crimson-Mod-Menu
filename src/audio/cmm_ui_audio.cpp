#include "cmm_ui_audio.h"
#include "core/cmm_log.h"
#include <xaudio2.h>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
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
struct Voice { IXAudio2SourceVoice* ptr = nullptr; PcmView pcm; float gain = 1; };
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
    std::atomic<float> volume{1};
    HANDLE wake = nullptr;
    std::thread worker;
    ~State();
};
State& Data() { static State state; return state; }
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
    std::array<PcmView, kMedia.size()> pcm{};
    for (unsigned i = 0; i < kMedia.size(); ++i) {
        const auto resource = FindResourceW(module, MAKEINTRESOURCEW(300 + i), RT_RCDATA);
        const auto loaded = resource ? LoadResource(module, resource) : nullptr;
        const auto bytes = loaded ? static_cast<const std::uint8_t*>(LockResource(loaded)) : nullptr;
        if (!bytes || !ReadPcmWave({bytes, SizeofResource(module, resource)}, pcm[i])) {
            LogWarn("UI audio unavailable: invalid embedded PCM");
            cleanup(); return;
        }
    }
    for (unsigned i = 0; i < kCues.size(); ++i) for (unsigned j = 0; j < kCues[i].count; ++j) {
        auto& voice = voices[i][j];
        const auto& layer = kCues[i].layers[j];
        for (unsigned k = 0; k < kMedia.size(); ++k) if (kMedia[k] == layer.media) voice.pcm = pcm[k];
        WAVEFORMATEX format{WAVE_FORMAT_PCM, voice.pcm.channels, voice.pcm.rate,
            voice.pcm.rate * voice.pcm.channels * 2u, static_cast<WORD>(voice.pcm.channels * 2), 16, 0};
        if (!voice.pcm.data || FAILED(engine->CreateSourceVoice(&voice.ptr, &format, 0, 2))) {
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
                buffer.AudioBytes = voice.pcm.bytes;
                buffer.pAudioData = voice.pcm.data;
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

bool ReadPcmWave(std::span<const std::uint8_t> wave, PcmView& output) noexcept {
    output = {};
    auto u16 = [&](std::size_t offset) { std::uint16_t v; std::memcpy(&v, wave.data() + offset, 2); return v; };
    auto u32 = [&](std::size_t offset) { std::uint32_t v; std::memcpy(&v, wave.data() + offset, 4); return v; };
    if (wave.size() < 12 || std::memcmp(wave.data(), "RIFF", 4) || std::memcmp(wave.data()+8, "WAVE", 4) ||
        u32(4) != wave.size() - 8) return false;
    PcmView parsed;
    bool format = false;
    for (std::size_t offset = 12; offset < wave.size();) {
        if (wave.size() - offset < 8) return false;
        const auto size = u32(offset + 4);
        const auto start = offset + 8;
        if (size > wave.size() - start) return false;
        if (!std::memcmp(wave.data()+offset, "fmt ", 4)) {
            if (format || size < 16 || u16(start) != 1 || u16(start+14) != 16) return false;
            parsed.channels = u16(start+2); parsed.rate = u32(start+4);
            if ((parsed.channels != 1 && parsed.channels != 2) || parsed.rate < 8000 || parsed.rate > 192000 ||
                u16(start+12) != parsed.channels*2 || u32(start+8) != parsed.rate*parsed.channels*2) return false;
            format = true;
        } else if (!std::memcmp(wave.data()+offset, "data", 4)) {
            if (parsed.data || !size) return false;
            parsed.data = wave.data()+start; parsed.bytes = size;
        }
        offset = start + size + (size & 1);
        if (offset > wave.size()) return false;
    }
    if (!format || !parsed.data || parsed.bytes % (parsed.channels*2)) return false;
    output = parsed;
    return true;
}

const char* EventName(std::uint32_t sound) noexcept { return sound < kCues.size() ? kCues[sound].name : nullptr; }
bool Available() noexcept { return Data().ready.load(std::memory_order_acquire); }
void SetVolume(float value) noexcept { if (std::isfinite(value) && value >= 0 && value <= 1) Data().volume.store(value); }
bool Initialize(HMODULE module) {
    auto& state = Data();
    std::lock_guard lifecycle(state.lifecycle);
    if (state.worker.joinable()) return true;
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

extern "C" CRIMSON_HOST_API int CrimsonModMenu_GetAudioApi(uint32_t version, void* output, uint32_t size) {
    if (version != CRIMSON_AUDIO_API_VERSION_1 || !output || size < sizeof(CrimsonAudioApiV1)) return 0;
    const CrimsonAudioApiV1 api{1, sizeof(api), [] { return int(cmm::audio::Available()); },
        [](uint32_t cue, float volume) { return int(cmm::audio::Play(cue, volume)); },
        [](const char* name, float volume) { return int(cmm::audio::PlayEvent(name, volume)); }, cmm::audio::EventName};
    std::memcpy(output, &api, sizeof(api));
    return 1;
}
