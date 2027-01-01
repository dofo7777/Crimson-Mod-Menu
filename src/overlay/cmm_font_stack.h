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

    // 返回当前语言可用的字体栈。返回值持有引用：缓存失效或语言切换只会让缓存放弃自己那份，
    // 仍持有它的格式与已排好的视图照旧安全绘制。
    // Returns the stack for the language. The result owns a reference: an invalidation or language switch only
    // drops the cache's share, so formats and laid-out views that still hold one keep drawing safely.
    std::shared_ptr<rendering::FontStack> Get(const std::string& language);
    // 字体或语言变化后丢弃缓存，下一次取用时重建。
    // Drop the cache after a font or language change so the next read rebuilds it.
    void Invalidate();
    // 当前栈的已打开字体数量，供诊断使用。
    // Number of opened faces in the active stack, for diagnostics.
    std::size_t ActiveFaceCount() const;

    FontStackCache() = default;

private:
    struct Entry {
        std::uint64_t revision = 0;
        std::string language;
        // 归档字节由 FontLoader 持有共享指针，这里保留一份以维持字体数据有效。
        // FontLoader owns the archive bytes; keep a reference so the font data stays valid.
        std::vector<std::shared_ptr<const std::vector<std::uint8_t>>> sources;
        std::vector<std::shared_ptr<rendering::NativeFont>> faces;
        // 字体栈本身也按引用共享：缓存淘汰只释放这一份，调用方持有的仍有效。
        // The stack itself is shared by reference: eviction only releases this share and holders stay valid.
        std::shared_ptr<rendering::FontStack> stack;
    };

    mutable std::mutex mutex_;
    std::unique_ptr<Entry> entry_;
};

} // namespace cmm
