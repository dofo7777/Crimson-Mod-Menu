#include "cmm_ui_hook.h"
#include "cmm_ui_hook_scan.h"
#include <algorithm>
#include "core/cmm_log.h"
#include "overlay/hook/cmm_method_hook_pool.h"
#include "overlay/hook/cmm_frame_capture.h"
#include "overlay/hook/cmm_dxgi_hook.h"

#include <array>
#include <bit>
#include <atomic>
#include <cstring>
#include <mutex>
#include <wrl/client.h>

namespace cmm::hook::native_ui {
namespace {

using List = ID3D12GraphicsCommandList;
using Queue = ID3D12CommandQueue;
using Device = ID3D12Device;
using Resource = ID3D12Resource;
using Renderer = void (*)(void*, void*, int, int);
using Replay = void (*)(void*, void*, void*, const void*);
UiBindings bindings{};

template<class T>
void* Method(T* object, unsigned slot) noexcept {
    return (*reinterpret_cast<void***>(object))[slot];
}

using CloseFn = HRESULT (STDMETHODCALLTYPE*)(List*);
using ResetFn = HRESULT (STDMETHODCALLTYPE*)(List*, ID3D12CommandAllocator*, ID3D12PipelineState*);
using BarrierFn = void (STDMETHODCALLTYPE*)(List*, UINT, const D3D12_RESOURCE_BARRIER*);
using ExecuteFn = void (STDMETHODCALLTYPE*)(Queue*, UINT, ID3D12CommandList* const*);

constexpr unsigned capacity = 16;
struct Recording {
    ID3D12CommandList* list = nullptr;
    Pass pass{};
    Handoff trail{};
    std::uint64_t sequences[capacity]{};
};
struct Color {
    Resource* key = nullptr;
    std::uint64_t sequence = 0;
};
std::array<Color, capacity> colors{};
std::array<Resource*, 8> hudless{};
unsigned cleanCursor = 0;
std::array<Recording, 1024> recordings{};
std::mutex metadata;
std::atomic<bool> installed{}, attempted{};
FunctionHook rendererHook{}, playbackHook{};
Renderer render = nullptr;
Replay replay = nullptr;
void* playbackEntry = nullptr;
void* entry = nullptr;
Submit submitBatch = nullptr;
BeforeExecute beforeExecuteBatch = nullptr;
Finish finishBatch = nullptr;
std::atomic<unsigned> closedUi{}, stillTarget{}, transitioned{}, badResource{}, multiple{}, noEligible{};
thread_local bool hostSubmission = false;
std::atomic<std::uint64_t> scopes{};
std::atomic<std::uint64_t> outputSequence{};
std::atomic<unsigned> deferredScopes{}, marked{}, noPacket{}, replayCalls{}, replayHits{}, replayExpired{};
std::atomic<unsigned> barriers{}, transitions{}, executes{}, matches{}, rejected{};
std::atomic<unsigned> views{}, misses{}, tagged{}, taggedFinal{}, taggedUi{}, trackedLists{}, incomplete{};
std::atomic<unsigned> unexpectedTable{}, emptyBindings{}, unreadable{}, lastTableRva{};
ULONGLONG nextReport = 0;

Recording& Record(ID3D12CommandList* list) noexcept {
    const auto key = reinterpret_cast<std::uintptr_t>(list);
    return recordings[((key >> 5) ^ (key >> 13)) % recordings.size()];
}

// UI 已经在当前列表上绘制。屏障只用来跟踪后续状态，之前的转换可以由其他列表完成。
// UI has drawn on this list. Track only later state changes since another list can perform the initial transition.
void NoteColor(ID3D12CommandList* list, Resource* color, std::uint64_t sequence) noexcept {
    if (!list || !color) { ++misses; return; }
    ++views;
    std::lock_guard lock(metadata);
    unsigned index = 0, oldest = 0;
    for (; index < capacity; ++index) {
        if (!colors[index].key || colors[index].key == color) break;
        if (colors[index].sequence < colors[oldest].sequence) oldest = index;
    }
    if (index == capacity) index = oldest;
    const auto bit = 1u << index;
    if (colors[index].key != color) {
        if (colors[index].key) {
            for (auto& row : recordings) {
                if ((row.pass.touched | row.pass.written) & bit) row = {};
            }
        }
    }
    colors[index] = {color, sequence};
    auto& row = Record(list);
    if (row.list != list) row = {list, {}};
    row.sequences[index] = sequence;
    // 只有最近一次 UI 绘制之后释放的输出才符合交接条件
    // Only output releases after the latest UI draw can qualify.
    row.trail = {};
    row.trail.source = color;
    row.pass.written |= bit;
    row.pass.touched |= bit;
    row.pass.finished &= ~bit;
    row.pass.invalid &= ~bit;
}

struct Attachment {
    ID3D12CommandList* list;
    Resource* color;
};

// 用运行时方法地址识别绘制上下文，命令列表字段偏移来自游戏的绘制指令。
// Identify the drawing context by its live method and derive the command list offset from the game draw code.
Attachment ReadAttachment(void* context) noexcept {
    if (!context) return {};
    __try {
        const auto gpu = *static_cast<std::uintptr_t*>(context);
        if (!gpu) return {};
        const auto table = *reinterpret_cast<const std::uintptr_t*>(gpu);
        if (!table || *reinterpret_cast<const std::uintptr_t*>(table + 0xB8) != bindings.gpuDraw) {
            ++unexpectedTable;
            if (table - bindings.base < bindings.size) lastTableRva = unsigned(table - bindings.base);
            return {};
        }
        const auto count = *reinterpret_cast<const unsigned*>(gpu + 0x58);
        if (!count || count > D3D12_SIMULTANEOUS_RENDER_TARGET_COUNT) { ++emptyBindings; return {}; }
        const auto targets = *reinterpret_cast<const std::uintptr_t*>(gpu + 0x50);
        const auto commands = *reinterpret_cast<const std::uintptr_t*>(gpu + bindings.commands);
        if (!targets || !commands) return {};
        const auto first = *reinterpret_cast<const std::uintptr_t*>(targets);
        if (!first) return {};
        const auto texture = *reinterpret_cast<const std::uintptr_t*>(first + 0x30);
        if (!texture) return {};
        return {*reinterpret_cast<ID3D12CommandList* const*>(commands + 8),
                *reinterpret_cast<Resource* const*>(texture + 0x100)};
    } __except (EXCEPTION_EXECUTE_HANDLER) { ++unreadable; return {}; }
}

// 参数区和指令数组都可能扩容。只保存偏移和序号，绝不跨回调保留数组指针。
// Both arrays can move. Persist offsets and indices only, never a pointer into either array.
struct RecorderCursor {
    std::uintptr_t recorder;
    unsigned count;
};
struct Packet {
    std::uintptr_t recorder;
    unsigned offset, index, instances;
    unsigned endCount;
    std::uint64_t generation{};
};
std::array<Packet, 4096> packets{};
struct RecorderState {
    RecorderCursor cursor{};
    std::uint64_t generation{};
};
std::array<RecorderState, 128> recorders{};
std::uint64_t recorderGeneration{};
RecorderState& RecorderFor(std::uintptr_t owner) noexcept {
    const auto first = ((owner >> 5) ^ (owner >> 16)) % recorders.size();
    for (size_t i = 0; i < recorders.size(); ++i) {
        auto& state = recorders[(first + i) % recorders.size()];
        if (!state.cursor.recorder || state.cursor.recorder == owner) return state;
    }
    return recorders[first];
}
std::mutex packetMutex;

template<class T> T Field(std::uintptr_t address, unsigned offset) noexcept {
    T value;
    std::memcpy(&value, reinterpret_cast<const void*>(address + offset), sizeof(value));
    return value;
}

bool IsRecorder(std::uintptr_t object) noexcept {
    const auto table = Field<std::uintptr_t>(object, 0);
    return table && Field<std::uintptr_t>(table, 0x328) == bindings.record;
}

RecorderCursor Cursor(void* context) noexcept {
    if (!context) return {};
    __try {
        const auto recorder = Field<std::uintptr_t>(reinterpret_cast<std::uintptr_t>(context), 0);
        if (recorder && IsRecorder(recorder))
            return {recorder, Field<unsigned>(recorder, 0xB14)};
    } __except (EXCEPTION_EXECUTE_HANDLER) { ++unreadable; }
    return {};
}

bool UiArgs(std::uintptr_t args, unsigned instances) noexcept {
    return Field<unsigned>(args, 0) == 6 && Field<unsigned>(args, 4) == instances &&
           !Field<unsigned>(args, 8) && !Field<unsigned>(args, 12) && !Field<unsigned>(args, 16);
}

// 3BAED54 写入八字节表项，3BCCF00 依次写入五个整数。只接受本次 UI 调用追加的唯一匹配项。
// 3BAED54 stores an eight-byte header and 3BCCF00 appends five integers. Require a unique new match.
Packet LocatePacket(RecorderCursor begin, RecorderCursor end, unsigned instances) noexcept {
    const auto owner = begin.recorder;
    if (!owner || owner != end.recorder || !instances || end.count <= begin.count ||
        end.count - begin.count > 4096) return {};
    __try {
        const auto headers = Field<std::uintptr_t>(owner, 0xB48);
        const auto bytes = Field<std::uintptr_t>(owner, 0xB18);
        const auto used = Field<unsigned>(owner, 0xB28);
        if (!headers || !bytes || used < 20 || used > Field<unsigned>(owner, 0xB20) ||
            end.count > Field<unsigned>(owner, 0xB50)) return {};
        Packet packet{};
        for (unsigned i = begin.count; i < end.count; ++i) {
            const auto header = headers + std::uintptr_t(i) * 8;
            if (Field<unsigned short>(header, 0) != 0x77) continue;
            const auto offset = Field<unsigned>(header, 4);
            if (offset > used - 20 || !UiArgs(bytes + offset, instances)) continue;
            if (packet.recorder) return {};
            packet = {owner, offset, i, instances, end.count};
        }
        return packet;
    } __except (EXCEPTION_EXECUTE_HANDLER) { ++unreadable; return {}; }
}

Packet& PacketSlot(std::uintptr_t recorder, unsigned offset) noexcept {
    const auto key = (recorder >> 5) ^ (recorder >> 17) ^ (offset * 2654435761u >> 20);
    return packets[key % packets.size()];
}

// 录制器回卷时清除上一批尚未回放的标记。缓慢的回放不使有效指令失效。
// A recorder rewind invalidates unplayed marks from the prior batch. Slow replay alone never invalidates a draw.
void TrackPacket(RecorderCursor before, RecorderCursor after, Packet packet) noexcept {
    std::lock_guard lock(packetMutex);
    const auto owner = before.recorder;
    auto& state = RecorderFor(owner);
    if (state.cursor.recorder != owner || before.count < state.cursor.count ||
        after.recorder != owner || after.count < before.count)
        state.generation = ++recorderGeneration;
    state.cursor = {owner, after.recorder == owner ? after.count : 0};
    if (packet.recorder) {
        packet.generation = state.generation;
        PacketSlot(owner, packet.offset) = packet;
    }
}

// 3BA8179 和 3BA872B 都传入录制器、执行上下文以及当前参数地址。回放线程重新核对表项。
// Both 3BA8179 and 3BA872B pass the recorder, execution context and current arguments. Recheck on replay.
bool CheckPacket(const Packet& packet, std::uintptr_t args) noexcept {
    __try {
        const auto owner = packet.recorder;
        const auto headers = Field<std::uintptr_t>(owner, 0xB48);
        const auto count = Field<unsigned>(owner, 0xB14);
        if (!headers || packet.index >= count || packet.endCount > count || count > Field<unsigned>(owner, 0xB50)) return false;
        const auto header = headers + std::uintptr_t(packet.index) * 8;
        return Field<unsigned short>(header, 0) == 0x77 && Field<unsigned>(header, 4) == packet.offset &&
               UiArgs(args, packet.instances);
    } __except (EXCEPTION_EXECUTE_HANDLER) { ++unreadable; return false; }
}

bool ReplayOffset(std::uintptr_t owner, std::uintptr_t args, unsigned& offset) noexcept {
    if (!owner || !args) return false;
    __try {
        if (Field<unsigned>(args, 0) != 6 || !IsRecorder(owner)) return false;
        const auto bytes = Field<std::uintptr_t>(owner, 0xB18);
        const auto used = Field<unsigned>(owner, 0xB28);
        if (!bytes || used < 20 || used > Field<unsigned>(owner, 0xB20) || args - bytes > used - 20) return false;
        offset = unsigned(args - bytes);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { ++unreadable; return false; }
}

bool ConsumePacket(void* recorder, const void* data) noexcept {
    const auto owner = reinterpret_cast<std::uintptr_t>(recorder);
    const auto args = reinterpret_cast<std::uintptr_t>(data);
    unsigned offset = 0;
    if (!ReplayOffset(owner, args, offset)) return false;
    Packet packet{};
    {
        std::lock_guard lock(packetMutex);
        auto& slot = PacketSlot(owner, offset);
        if (slot.recorder != owner || slot.offset != offset) return false;
        packet = slot;
        slot = {};
        const auto& state = RecorderFor(owner);
        if (state.cursor.recorder != owner || state.generation != packet.generation) return false;
    }
    if (!CheckPacket(packet, args)) {
        ++replayExpired;
        return false;
    }
    return true;
}

void NoteAttachment(void* context) noexcept {
    const auto attachment = ReadAttachment(context);
    NoteColor(attachment.list, attachment.color, outputSequence.fetch_add(1, std::memory_order_relaxed) + 1);
}

// 在本命令列表首次绘制游戏 UI 之前，按需录制无 UI（HUDless）捕获拷贝
// Record a UI-less (HUDless) capture copy on demand right before the first game UI draw on this list
void CaptureHudlessBeforeUiDraw(void* context) noexcept {
    auto& capture = FrameCaptureService::Instance();
    if (!capture.HasPendingDemand(CRIMSON_CAPTURE_SOURCE_NO_UI))
        return;
    const auto attachment = ReadAttachment(context);
    if (!attachment.list || !attachment.color)
        return;
    {
        std::lock_guard lock(metadata);
        const auto& row = Record(attachment.list);
        if (row.list == attachment.list && row.pass.written != 0)
            return;
    }
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> gfxList;
    if (FAILED(attachment.list->QueryInterface(IID_PPV_ARGS(&gfxList))) || !gfxList)
        return;
    Microsoft::WRL::ComPtr<Device> device;
    if (FAILED(gfxList->GetDevice(IID_PPV_ARGS(&device))) || !device)
        return;
    LARGE_INTEGER qpc{};
    QueryPerformanceCounter(&qpc);
    const auto& engine = DxgiPresentHookEngine::Instance();
    capture.RecordCapture(device.Get(), gfxList.Get(), attachment.color, D3D12_RESOURCE_STATE_RENDER_TARGET,
                          CRIMSON_CAPTURE_SOURCE_NO_UI,
                          static_cast<std::uint32_t>(std::max(0, engine.GetColorMode())),
                          engine.GetPaperWhiteNits(), outputSequence.load(std::memory_order_relaxed) + 1,
                          static_cast<std::uint64_t>(qpc.QuadPart));
}

void Playback(void* recorder, void* context, void* state, const void* data) {
    ScopedRuntimeHookCall call;
    const bool observe = Active() && !hostSubmission;
    if (observe) replayCalls.fetch_add(1, std::memory_order_relaxed);
    const bool ui = observe && ConsumePacket(recorder, data);
    if (ui) CaptureHudlessBeforeUiDraw(context);
    replay(recorder, context, state, data);
    if (!ui || !Active()) return;
    ++replayHits;
    NoteAttachment(context);
}

void Render(void* self, void* context, int first, int last) {
    ScopedRuntimeHookCall call;
    const bool observe = first < last && Active() && !hostSubmission;
    const auto before = observe ? Cursor(context) : RecorderCursor{};
    if (observe && !before.recorder) CaptureHudlessBeforeUiDraw(context);
    render(self, context, first, last);
    if (!observe || !Active()) return;
    scopes.fetch_add(1, std::memory_order_relaxed);
    if (!before.recorder) return NoteAttachment(context);
    ++deferredScopes;
    const auto after = Cursor(context);
    const auto packet = LocatePacket(before, after, unsigned(last) - unsigned(first));
    TrackPacket(before, after, packet);
    if (!packet.recorder) { ++noPacket; return; }
    ++marked;
}

const void* NextRelay(const std::uint8_t* address) noexcept {
    __try {
        FunctionEntryDetour relay{};
        return DecodeFunctionEntryDetour(address, &relay) ? relay.destination : nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

// 允许兼容的 D3D12 方法复用现有 MinHook 链式接管路径；将先前的 5 字节相对跳转保留为 original 调用，绝不安装到本模块或未知中继上
// Allow compatible D3D12 methods to use the existing MinHook chaining path.
// Preserve a valid 5-byte rel32_jump to another module as the original call, and never install onto self or an unknown relay.
bool CanChainMethod(void* target, const FunctionEntryDetour& redirect) noexcept {
    if (redirect.overwrittenBytes != 5 || !redirect.encoding ||
        std::strcmp(redirect.encoding, "rel32_jump") != 0) return false;
    const auto moduleOf = [](const void* address) {
        HMODULE module{};
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
            GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(address), &module);
        return module;
    };
    const auto original = moduleOf(target);
    const auto self = moduleOf(&installed);
    if (!original || !self || original == self) return false;
    const auto* cursor = redirect.destination;
    for (unsigned hop = 0; hop != 4 && cursor; ++hop) {
        if (cursor == target) return false;
        if (const auto owner = moduleOf(cursor)) {
            return owner != original && owner != self;
        }
        cursor = static_cast<const std::uint8_t*>(NextRelay(cursor));
    }
    return false;
}

std::atomic<bool> awaitingExecute{};
// 驱动可以在 Reset 后切换方法表。回调只收集地址，后台维护线程安装各自的跳板。
// Drivers can switch method tables on Reset. Collect addresses here and install separate trampolines on the worker.
struct Methods {
    std::array<std::atomic<void*>, 8> targets{};
    unsigned processed = 0;
    bool available = false;
    void Notice(void* target) noexcept {
        if (!target) return;
        for (auto& item : targets) {
            auto observed = item.load(std::memory_order_acquire);
            if (observed == target) return;
            if (!observed && (item.compare_exchange_strong(observed, target) || observed == target)) return;
        }
    }
    template<class Pool> bool Install(const char* name) {
        while (processed < targets.size()) {
            auto* target = targets[processed].load(std::memory_order_acquire);
            if (!target) break;
            ++processed;
            FunctionEntryDetour redirect{};
            HookInstallDiagnostic detail{};
            bool ready = false;
            if (!IsCommittedExecutableDetourTarget(target)) detail.reason = "invalid_executable_target";
            else if (DecodeFunctionEntryDetour(static_cast<const std::uint8_t*>(target), &redirect)) {
                if (CanChainMethod(target, redirect)) {
                    ready = Pool::Install(target, &detail);
                    if (ready) detail.reason = "installed_chained";
                } else detail.reason = "preexisting_redirect";
            } else ready = Pool::Install(target, &detail);
            available |= ready;
            char module[96]{};
            LogInfo("native_ui_method=%s variant=%u ready=%d module=%s reason=%s status=%s",
                    name, processed, ready, HookModuleNameForAddress(target, module, sizeof(module)),
                    detail.reason, detail.status);
        }
        return available;
    }
    void Clear() noexcept {
        available = false;
        processed = 0;
        for (auto& item : targets) item.store(nullptr);
    }
};
Methods closeMethods, resetMethods, barrierMethods, executeMethods;
Methods enhancedMethods, copyMethods, regionMethods, resolveMethods;
using EnhancedFn = void (STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList7*, UINT, const D3D12_BARRIER_GROUP*);
using CopyFn = void (STDMETHODCALLTYPE*)(List*, Resource*, Resource*);
using RegionFn = void (STDMETHODCALLTYPE*)(List*, const D3D12_TEXTURE_COPY_LOCATION*, UINT, UINT, UINT,
                                          const D3D12_TEXTURE_COPY_LOCATION*, const D3D12_BOX*);
using ResolveFn = void (STDMETHODCALLTYPE*)(List*, Resource*, UINT, Resource*, UINT, DXGI_FORMAT);
void ObserveMethods(List* list) {
    copyMethods.Notice(Method(list, 17));
    regionMethods.Notice(Method(list, 16));
    resolveMethods.Notice(Method(list, 19));
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList7> modern;
    if (SUCCEEDED(list->QueryInterface(IID_PPV_ARGS(&modern))) && modern.Get() == list)
        enhancedMethods.Notice(Method(modern.Get(), 80));
}

HRESULT STDMETHODCALLTYPE Reset(ResetFn original, List* list, ID3D12CommandAllocator* allocator,
                                ID3D12PipelineState* state) {
    const auto hr = original(list, allocator, state);
    if (Active() && !hostSubmission) {
        if (FAILED(hr)) return hr;
        if (finishBatch) finishBatch(list, nullptr);
        if (list->GetType() == D3D12_COMMAND_LIST_TYPE_DIRECT) {
            closeMethods.Notice(Method(list, 9));
            barrierMethods.Notice(Method(list, 26));
            static thread_local void** observed{};
            auto** current = *reinterpret_cast<void***>(list);
            if (observed != current) { observed = current; ObserveMethods(list); }
        }
        std::lock_guard lock(metadata);
        auto& row = Record(list);
        if (row.list == list) row = {};
    }
    FrameCaptureService::Instance().OnListReset(list);
    return hr;
}

// 拷贝目标会让先前的释放记录失效；从 UI 目标发起的传输也会让此前释放的任何输出失效
// Copy destinations invalidate prior releases. A transfer from the UI
// also invalidates any output that was released before that transfer.
void Transfer(List* list, Resource* dst, Resource* src) {
    if (!Active() || hostSubmission || !dst || !src) return;
    std::lock_guard lock(metadata);
    auto& row = Record(list);
    if (row.list != list || !row.trail.cursor) return;
    row.trail.Forget(src == row.trail.source ? nullptr : dst);
}
void STDMETHODCALLTYPE Copy(CopyFn original, List* list, Resource* dst, Resource* src) {
    original(list, dst, src);
    Transfer(list, dst, src);
}
void STDMETHODCALLTYPE Region(RegionFn original, List* list, const D3D12_TEXTURE_COPY_LOCATION* dst,
                              UINT x, UINT y, UINT z, const D3D12_TEXTURE_COPY_LOCATION* src, const D3D12_BOX* box) {
    original(list, dst, x, y, z, src, box);
    if (src && dst) Transfer(list, dst->pResource, src->pResource);
}
void STDMETHODCALLTYPE Resolve(ResolveFn original, List* list, Resource* dst, UINT d, Resource* src,
                               UINT s, DXGI_FORMAT format) {
    original(list, dst, d, src, s, format);
    Transfer(list, dst, src);
}
void Track(Recording& row, const D3D12_RESOURCE_BARRIER& b) {
    auto& t = row.trail;
    if (b.Type == D3D12_RESOURCE_BARRIER_TYPE_TRANSITION) {
        const auto& tr = b.Transition;
        const bool whole = b.Flags == D3D12_RESOURCE_BARRIER_FLAG_NONE &&
            (tr.Subresource == 0 || tr.Subresource == D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES);
        constexpr unsigned writes = D3D12_RESOURCE_STATE_RENDER_TARGET | D3D12_RESOURCE_STATE_COPY_DEST |
                                    D3D12_RESOURCE_STATE_RESOLVE_DEST | D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        const bool ready = whole && (unsigned(tr.StateBefore) & writes) &&
                           tr.StateAfter == D3D12_RESOURCE_STATE_PRESENT;
        t.Transition(tr.pResource, ready);
    } else if (b.Type == D3D12_RESOURCE_BARRIER_TYPE_ALIASING) t.Forget(nullptr);
    else return;
    for (auto bits = row.pass.written; bits; bits &= bits - 1) {
        const auto index = std::countr_zero(bits);
        auto* color = colors[index].key;
        if (b.Type == D3D12_RESOURCE_BARRIER_TYPE_TRANSITION) {
            if (b.Transition.pResource != color) continue;
        } else if ((b.Aliasing.pResourceBefore || b.Aliasing.pResourceAfter) &&
                   b.Aliasing.pResourceBefore != color && b.Aliasing.pResourceAfter != color) continue;
        ++transitions;
        row.pass.Barrier(1u << index, b);
    }
}
void STDMETHODCALLTYPE Barriers(BarrierFn original, List* list, UINT count, const D3D12_RESOURCE_BARRIER* data) {
    original(list, count, data);
    if (!Active() || hostSubmission || !data || !count) return;
    barriers.fetch_add(1, std::memory_order_relaxed);
    std::lock_guard lock(metadata);
    auto& row = Record(list);
    if (row.list != list) return;
    for (UINT i = 0; i < count; ++i) Track(row, data[i]);
}
D3D12_RESOURCE_STATES Legacy(D3D12_BARRIER_LAYOUT layout) noexcept {
    switch (layout) {
    case D3D12_BARRIER_LAYOUT_RENDER_TARGET: return D3D12_RESOURCE_STATE_RENDER_TARGET;
    case D3D12_BARRIER_LAYOUT_COPY_DEST: return D3D12_RESOURCE_STATE_COPY_DEST;
    case D3D12_BARRIER_LAYOUT_RESOLVE_DEST: return D3D12_RESOURCE_STATE_RESOLVE_DEST;
    case D3D12_BARRIER_LAYOUT_UNORDERED_ACCESS: return D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    case D3D12_BARRIER_LAYOUT_COMMON: return D3D12_RESOURCE_STATE_COMMON;
    case D3D12_BARRIER_LAYOUT_SHADER_RESOURCE: return D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE;
    case D3D12_BARRIER_LAYOUT_COPY_SOURCE: return D3D12_RESOURCE_STATE_COPY_SOURCE;
    // 拒绝不支持的屏障布局
    // Reject unsupported layouts.
    default: return D3D12_RESOURCE_STATE_DEPTH_WRITE;
    }
}
void STDMETHODCALLTYPE Enhanced(EnhancedFn original, ID3D12GraphicsCommandList7* list, UINT count,
                                const D3D12_BARRIER_GROUP* groups) {
    original(list, count, groups);
    if (!Active() || hostSubmission || !groups || !count) return;
    std::lock_guard lock(metadata);
    auto& row = Record(list);
    if (row.list != list) return;
    for (UINT g = 0; g < count; ++g) {
        if (groups[g].Type != D3D12_BARRIER_TYPE_TEXTURE) continue;
        for (UINT i = 0; i < groups[g].NumBarriers; ++i) {
            const auto& x = groups[g].pTextureBarriers[i];
            D3D12_RESOURCE_BARRIER b{};
            b.Transition = {x.pResource, x.Subresources.IndexOrFirstMipLevel,
                            Legacy(x.LayoutBefore), Legacy(x.LayoutAfter)};
            if (x.SyncBefore == D3D12_BARRIER_SYNC_SPLIT || x.SyncAfter == D3D12_BARRIER_SYNC_SPLIT ||
                x.Flags != D3D12_TEXTURE_BARRIER_FLAG_NONE ||
                (x.Subresources.NumMipLevels && (x.Subresources.FirstArraySlice || x.Subresources.FirstPlane)))
                b.Flags = D3D12_RESOURCE_BARRIER_FLAG_BEGIN_ONLY;
            Track(row, b);
        }
    }
}

Resource* AcquireColor(Resource* color) noexcept {
    Resource* resource = nullptr;
    __try {
        if (color && SUCCEEDED(color->QueryInterface(IID_PPV_ARGS(&resource)))) return resource;
    } __except (EXCEPTION_EXECUTE_HANDLER) { ++unreadable; }
    return nullptr;
}

// 同一列表可先画菜单中间层再画主界面。只收集本列表实际写过且状态有效的目标。
// A menu can draw intermediates before the main UI. Collect only valid writes on this list.
unsigned ClosingFrame(List* list, Candidate (&outputs)[capacity], Handoff& trail) noexcept {
    std::lock_guard lock(metadata);
    auto& row = Record(list);
    if (row.list != list) return 0;
    const auto& pass = row.pass;
    if (!pass.written) { row = {}; return 0; }
    ++trackedLists;
    ++closedUi;
    trail = row.trail;
    unsigned count = 0;
    for (auto bits = pass.written & ~pass.invalid; bits; bits &= bits - 1) {
        const auto index = std::countr_zero(bits);
        auto* color = colors[index].key;
        if (std::find(hudless.begin(), hudless.end(), color) != hudless.end()) {
            ++rejected;
            continue;
        }
        const auto state = (pass.finished & (1u << index)) ? pass.states[index] : D3D12_RESOURCE_STATE_RENDER_TARGET;
        outputs[count++] = {color, row.sequences[index], state, color == trail.source ? &trail : nullptr};
        if (state == D3D12_RESOURCE_STATE_RENDER_TARGET) ++stillTarget;
        else ++transitioned;
    }
    row = {};
    if (!count) { ++noEligible; ++incomplete; }
    if (count > 1) ++multiple;
    return count;
}

HRESULT STDMETHODCALLTYPE Close(CloseFn original, List* list) {
    if (hostSubmission || !Active() || !submitBatch) return original(list);
    Candidate outputs[capacity];
    Handoff trail;
    const auto count = ClosingFrame(list, outputs, trail);
    if (!count) return original(list);
    if (count > 1) std::sort(outputs, outputs + count);
    ++matches;
    hostSubmission = true;
    submitBatch(list, {outputs, count});
    hostSubmission = false;
    const auto hr = original(list);
    if (FAILED(hr) && finishBatch) finishBatch(list, nullptr);
    return hr;
}

void STDMETHODCALLTYPE Execute(ExecuteFn original, Queue* queue, UINT count, ID3D12CommandList* const* lists) {
    if (!Active() || hostSubmission || !count || !lists) return original(queue, count, lists);
    executes.fetch_add(1, std::memory_order_relaxed);
    // 基础命令列表接口没有 Reset 槽。只在遇到新表时查询图形接口。
    // The base command list lacks Reset. Query its graphics interface when a new table appears.
    static thread_local void** lastTable = nullptr;
    for (UINT i = 0; i < count; ++i) {
        if (!lists[i]) continue;
        if (beforeExecuteBatch) beforeExecuteBatch(lists[i], queue);
        auto** table = *reinterpret_cast<void***>(lists[i]);
        if (table == lastTable) continue;
        lastTable = table;
        Microsoft::WRL::ComPtr<List> graphics;
        if (lists[i]->GetType() == D3D12_COMMAND_LIST_TYPE_DIRECT &&
            SUCCEEDED(lists[i]->QueryInterface(IID_PPV_ARGS(&graphics))) && graphics)
            resetMethods.Notice(Method(graphics.Get(), 10));
    }
    original(queue, count, lists);
    for (UINT i = 0; i < count; ++i) {
        if (lists[i]) FrameCaptureService::Instance().OnListExecuted(lists[i], queue);
    }
    if (finishBatch) {
        for (UINT i = 0; i < count; ++i)
            if (lists[i]) finishBatch(lists[i], queue);
    }
}

using ClosePool = MethodHookPool<CloseFn, &Close>;
using ResetPool = MethodHookPool<ResetFn, &Reset>;
using BarrierPool = MethodHookPool<BarrierFn, &Barriers>;
using ExecutePool = MethodHookPool<ExecuteFn, &Execute>;

using CopyPool = MethodHookPool<CopyFn, &Copy>;
using RegionPool = MethodHookPool<RegionFn, &Region>;
using ResolvePool = MethodHookPool<ResolveFn, &Resolve>;
using EnhancedPool = MethodHookPool<EnhancedFn, &Enhanced>;
bool InstallMethods() {
    enhancedMethods.Install<EnhancedPool>("enhanced");
    resolveMethods.Install<ResolvePool>("resolve");
    regionMethods.Install<RegionPool>("region");
    copyMethods.Install<CopyPool>("copy");
    const bool closeOk = closeMethods.Install<ClosePool>("close");
    const bool resetOk = resetMethods.Install<ResetPool>("reset");
    const bool barrierOk = barrierMethods.Install<BarrierPool>("barrier");
    const bool executeOk = executeMethods.Install<ExecutePool>("execute");
    return closeOk && resetOk && barrierOk && executeOk;
}

bool AttachRenderer() {
    FunctionEntryDetour redirect{};
    return IsCommittedExecutableDetourTarget(entry) && IsCommittedExecutableDetourTarget(playbackEntry) &&
        !DecodeFunctionEntryDetour(static_cast<const std::uint8_t*>(playbackEntry), &redirect) &&
        !DecodeFunctionEntryDetour(static_cast<const std::uint8_t*>(entry), &redirect) &&
        InstallFunctionHooks({{&playbackHook, playbackEntry, reinterpret_cast<void*>(&Playback),
                               reinterpret_cast<void**>(&replay)},
                              {&rendererHook, entry, reinterpret_cast<void*>(&Render),
                               reinterpret_cast<void**>(&render)}});
}

bool Attach(Queue* queue) {
    Microsoft::WRL::ComPtr<Device> device;
    Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocator;
    Microsoft::WRL::ComPtr<List> list;
    if (FAILED(queue->GetDevice(IID_PPV_ARGS(&device))) || !device ||
        FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator))) ||
        FAILED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr,
                                         IID_PPV_ARGS(&list)))) return false;
    ObserveMethods(list.Get());
    closeMethods.Notice(Method(list.Get(), 9));
    barrierMethods.Notice(Method(list.Get(), 26));
    if (FAILED(list->Close())) return false;
    resetMethods.Notice(Method(list.Get(), 10));
    executeMethods.Notice(Method(queue, 10));
    if (FAILED(list->Reset(allocator.Get(), nullptr))) return false;
    closeMethods.Notice(Method(list.Get(), 9));
    barrierMethods.Notice(Method(list.Get(), 26));
    if (FAILED(list->Close()) || !InstallMethods()) return false;
    return AttachRenderer();
}
}

ID3D12Resource* Candidate::Acquire() const noexcept {
    auto* result = AcquireColor(color);
    if (!result) ++badResource;
    return result;
}

bool Active() noexcept { return installed.load(std::memory_order_acquire) && IsRuntimeHooksActive(); }

void PollDiagnostics() noexcept {
    // 首个队列被拒绝时不得放弃后续独立的队列实现；不要重试已知不安全的目标，也不要在调整大小后保留队列引用
    // A rejected first queue must not discard a later independent implementation.
    // Do not retry a known-unsafe target or keep a queue reference after resize.
    if (awaitingExecute.load(std::memory_order_acquire) && IsRuntimeHooksActive() &&
        executeMethods.processed < executeMethods.targets.size() &&
        executeMethods.targets[executeMethods.processed].load(std::memory_order_acquire)) {
        try {
            if (executeMethods.Install<ExecutePool>("execute")) {
                awaitingExecute.store(false, std::memory_order_release);
                const bool ok = AttachRenderer();
                installed.store(ok, std::memory_order_release);
                LogInfo("native_ui_stage=alternate_queue native_ui_hooks=%d", int(ok));
            }
        } catch (...) { LogWarn("native_ui_stage=alternate_queue reason=exception"); }
    }
    if (!Active()) return;
    try { InstallMethods(); } catch (...) {}
    if (GetTickCount64() < nextReport) return;
    nextReport = GetTickCount64() + kReportIntervalMs;
    LogInfo("native_ui_close ui=%u still_rt=%u transitioned=%u bad_resource=%u multi=%u no_eligible=%u",
            closedUi.load(), stillTarget.load(), transitioned.load(), badResource.load(), multiple.load(), noEligible.load());
    LogInfo("native_ui_playback deferred=%u marked=%u missing=%u calls=%u hits=%u expired_or_changed=%u",
            deferredScopes.load(), marked.load(), noPacket.load(), replayCalls.load(), replayHits.load(), replayExpired.load());
    if (misses.load())
        LogInfo("native_ui_context unsupported=%u table_rva=0x%x invalid_count=%u unreadable=%u",
                unexpectedTable.load(), lastTableRva.load(), emptyBindings.load(), unreadable.load());
    LogInfo("native_ui_targets views=%u unknown=%u lists=%u incomplete=%u hudless_tags=%u ui_tags=%u final_tags=%u",
            views.load(), misses.load(), trackedLists.load(), incomplete.load(), tagged.load(), taggedUi.load(), taggedFinal.load());
    LogInfo("native_ui_sample scopes=%llu barriers=%u color_transitions=%u executes=%u matches=%u rejected=%u",
            scopes.load(), barriers.load(), transitions.load(), executes.load(), matches.load(), rejected.load());
}

void ResetTargets() noexcept {
    {
        std::lock_guard lock(packetMutex);
        packets.fill({});
        recorders.fill({});
    }
    std::lock_guard lock(metadata);
    colors.fill({});
    recordings.fill({});
    hudless.fill(nullptr);
    cleanCursor = 0;
}

void Tag(unsigned type, Resource* resource) noexcept {
    if (!Active() || !resource || (type != 0 && type != 3 && type != 4)) return;
    std::lock_guard lock(metadata);
    if (type == 0) {
        hudless[cleanCursor++ % hudless.size()] = resource;
        ++tagged;
        return;
    }
    // Intel 的类型 4 只表示区域，实际输出以游戏 UI 回放为准。
    // Intel type 4 describes a region only. Use the game UI replay for the actual output.
    for (const auto& color : colors) {
        if (color.key != resource) continue;
        if (type == 3) ++taggedUi;
        else ++taggedFinal;
        break;
    }
}

unsigned ObserveTag(ID3D12CommandList* list, ID3D12Resource* resource) noexcept {
    if (!list || !resource || !Active()) return 0;
    std::lock_guard lock(metadata);
    const auto& row = Record(list);
    if (row.list != list || !row.pass.touched) return 0;
    for (UINT j = 0; j < colors.size() && colors[j].key; ++j)
        if (colors[j].key == resource && (row.pass.touched & (1u << j))) return 1;
    return 2;
}

void Start(bool enabled, Submit submit, Finish finish, BeforeExecute beforeExecute) noexcept {
    bindings = enabled ? DiscoverUi(scanner::OpenModuleImage(nullptr)) : UiBindings{};
    entry = bindings ? reinterpret_cast<void*>(bindings.renderer) : nullptr;
    playbackEntry = bindings ? reinterpret_cast<void*>(bindings.playback) : nullptr;
    if (enabled)
        LogInfo("native_ui_scan ready=%d renderer=%d playback=%d recorder=%d gpu=%d",
                int(bool(bindings)), !!bindings.renderer, !!bindings.playback, !!bindings.record, !!bindings.gpuDraw);
    submitBatch = submit;
    beforeExecuteBatch = beforeExecute;
    finishBatch = finish;
    closedUi = stillTarget = transitioned = badResource = multiple = noEligible = 0;
    awaitingExecute.store(false, std::memory_order_release);
    attempted.store(false, std::memory_order_release);
    scopes = 0;
    outputSequence = 0;
    deferredScopes = marked = noPacket = replayCalls = replayHits = replayExpired = 0;
    unexpectedTable = emptyBindings = unreadable = lastTableRva = 0;
    views = misses = tagged = taggedFinal = taggedUi = trackedLists = incomplete = 0;
    barriers = transitions = executes = matches = rejected = 0;
    nextReport = 0;
    if (enabled && !entry) LogWarn("native_ui_unavailable=ui_signature_mismatch");
}
#ifdef CMM_UNIT_TESTS
bool TestRecorderRewind() noexcept {
    constexpr std::uintptr_t owner = 0x4000;
    TrackPacket({owner, 1}, {owner, 4}, {owner, 24, 2, 1, 4});
    TrackPacket({owner, 4}, {owner, 6}, {owner, 48, 5, 2, 6});
    const auto generation = RecorderFor(owner).generation;
    const bool held = PacketSlot(owner, 24).generation == generation && PacketSlot(owner, 48).generation == generation;
    TrackPacket({owner, 0}, {owner, 2}, {});
    const bool invalidated = RecorderFor(owner).generation != generation;
    ResetTargets();
    return held && invalidated;
}
void StartFixture(void* renderer, void* playback, Submit submit, Finish finish) noexcept {
    Start(false, submit, finish);
    entry = renderer;
    playbackEntry = playback;
    bindings.record = reinterpret_cast<std::uintptr_t>(renderer);
    bindings.gpuDraw = reinterpret_cast<std::uintptr_t>(playback);
    bindings.commands = 0xAA8;
}
#endif

void Install(Queue* queue) noexcept {
    if (!entry || !queue) return;
    if (attempted.exchange(true, std::memory_order_acq_rel)) {
        executeMethods.Notice(Method(queue, 10));
        return;
    }
    bool ok = false;
    try { ok = Attach(queue); }
    catch (...) { LogWarn("native_ui_stage=attach reason=exception"); }
    installed.store(ok, std::memory_order_release);
    LogInfo("native_ui_hooks=%d", ok);
    if (!ok) {
        const bool wait = executeMethods.processed && !executeMethods.available &&
                          closeMethods.available && barrierMethods.available && resetMethods.available;
        LogWarn("native_ui_stage=attach result=failed execute_variants=%u retry=%s",
                executeMethods.processed, wait ? "alternate_queue" : "unavailable");
        awaitingExecute.store(wait, std::memory_order_release);
    }
}

void AppendHooks(std::vector<FunctionHook*>& out) {
    awaitingExecute.store(false, std::memory_order_release);
    installed.store(false, std::memory_order_release);
    out.push_back(&rendererHook);
    out.push_back(&playbackHook);
    ClosePool::AppendHooks(out);
    ResetPool::AppendHooks(out);
    CopyPool::AppendHooks(out);
    RegionPool::AppendHooks(out);
    ResolvePool::AppendHooks(out);
    EnhancedPool::AppendHooks(out);
    BarrierPool::AppendHooks(out);
    ExecutePool::AppendHooks(out);
}

void Stop() noexcept {
    installed.store(false, std::memory_order_release);
    if (attempted.load(std::memory_order_acquire))
        LogInfo("native_ui_summary scopes=%llu transitions=%u matches=%u", scopes.load(), transitions.load(), matches.load());
    entry = nullptr;
    playbackEntry = nullptr;
    submitBatch = nullptr;
    beforeExecuteBatch = nullptr;
    finishBatch = nullptr;
    closeMethods.Clear();
    resetMethods.Clear();
    copyMethods.Clear();
    regionMethods.Clear();
    resolveMethods.Clear();
    enhancedMethods.Clear();
    barrierMethods.Clear();
    executeMethods.Clear();
    ResetTargets();
}
}
