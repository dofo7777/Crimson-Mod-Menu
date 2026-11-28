#pragma once
#include "../core/cmm_background_task.h"
#include <string>
#include <vector>

namespace cmm {
using SystemFontCatalog = std::vector<std::wstring>;
// 启动异步枚举；读者只读取已完整发布的不可变结果。
// Start asynchronous enumeration; readers only access a fully published immutable result.
void InitializeSystemFonts();
BackgroundTask<SystemFontCatalog> GetSystemFontCatalog();
}
