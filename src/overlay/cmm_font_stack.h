#pragma once

#include "rendering/cmm_text_layout.h"

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

// 本文件：语言字体栈声明 —— 按游戏字体优先、系统字体兜底构建绘制用的回退栈
// This file: declares the language font stack — the drawing fallback stack built from game fonts first
// and system fonts last.

namespace cmm {

// 每种语言一份字体栈：先按归档顺序放入游戏字体，再用当前语言兜底族与 Segoe UI 收尾。
// One stack per language: the game fonts in archive order first, then the language fallback family and
// Segoe UI last.
class FontStackCache {
public:
    static FontStackCache& Instance();

    // 返回当前语言可用的字体栈；语言或字体修订变化前指针保持有效。
    // Returns the stack for the language; the pointer stays valid until the language or font revision changes.
    std::shared_ptr<rendering::FontStack> Get(const std::string& language);
    // 字体或语言变化后丢弃缓存，下一次取用时重建。
    // Drop the cache after a font or language change so the next read rebuilds it.
    void Invalidate();
    // 当前栈的已打开字体数量，供诊断使用。
    // Number of opened faces in the active stack, for diagnostics.
    std::size_t ActiveFaceCount() const;

private:
    FontStackCache() = default;
    struct Entry {
        std::uint64_t revision = 0;
        std::string language;
        // 归档字节由 FontLoader 持有共享指针，这里保留一份以维持字体数据有效。
        // FontLoader owns the archive bytes; keep a reference so the font data stays valid.
        std::vector<std::shared_ptr<const std::vector<std::uint8_t>>> sources;
        std::vector<std::shared_ptr<rendering::NativeFont>> faces;
        rendering::FontStack stack;
    };

    mutable std::mutex mutex_;
    std::shared_ptr<Entry> entry_;
};

} // namespace cmm
