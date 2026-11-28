// 内嵌原生 PCM、音库参数和有界异步播放；渲染线程不访问磁盘或创建设备。
// Embedded native PCM, bank parameters and bounded asynchronous playback; rendering never accesses disk or creates devices.
#pragma once
#include "crimson_mod_menu_audio_api.h"
#include <windows.h>
#include <cstdint>
#include <span>

namespace cmm::audio {
struct PcmView {
    const std::uint8_t* data = nullptr;
    std::uint32_t bytes = 0;
    std::uint32_t rate = 0;
    std::uint16_t channels = 0;
};
bool ReadPcmWave(std::span<const std::uint8_t> wave, PcmView& output) noexcept;
const char* EventName(std::uint32_t sound) noexcept;
bool Initialize(HMODULE module);
void Shutdown();
bool Available() noexcept;
bool Play(std::uint32_t sound, float volume = 1.0f) noexcept;
bool PlayEvent(const char* name, float volume = 1.0f) noexcept;
void SetVolume(float volume) noexcept;
#ifdef CMM_UNIT_TESTS
// 测试接收数值事件，不创建设备；调用者负责在单线程测试结束时恢复空指针。
// Tests receive numeric events without creating a device; restore null after single-threaded tests.
void SetTestSink(void (*sink)(std::uint32_t, float)) noexcept;
unsigned SubmittedForTests() noexcept;
#endif
}
