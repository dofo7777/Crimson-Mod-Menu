#pragma once
#include "../core/cmm_background_task.h"
#include "rendering/cmm_native_text.h"
#include <string_view>
#include <string>
#include <vector>

namespace cmm {
using SystemFontCatalog = std::vector<std::wstring>;
// 启动异步枚举；读者只读取已完整发布的不可变结果。
// Start asynchronous enumeration; readers only access a fully published immutable result.
void InitializeSystemFonts();
BackgroundTask<SystemFontCatalog> GetSystemFontCatalog();
// 从字体文件打开所选字体。只在后台任务或测试调用。
// Open the selected font file. Call only from a background job or test.
std::unique_ptr<rendering::NativeFont> OpenInstalledFont(std::wstring_view family);
// 字体目录是否已发布就绪；非阻塞，渲染线程可以安全调用。
// Whether the font catalog has been published; non-blocking and safe to call from the render thread.
bool SystemFontCatalogReady();
// 非阻塞版 OpenInstalledFont：目录未就绪或正被后台扫描占用时立即返回空，绝不等待。
// Non-blocking variant of OpenInstalledFont: returns null immediately while the catalog is not ready or a
// background scan holds it, and never waits.
std::unique_ptr<rendering::NativeFont> TryOpenInstalledFont(std::wstring_view family);
}
