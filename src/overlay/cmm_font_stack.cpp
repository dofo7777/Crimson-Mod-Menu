#include "cmm_font_stack.h"

#include "cmm_font_loader.h"
#include "cmm_system_fonts.h"

#include <utility>

// 本文件：语言字体栈实现 —— 归档字体逐份打开常规字重，最后以系统字体收尾
// This file: the language font stack — each archive font opens its regular face, with system fonts last.

namespace cmm {
namespace {

// 字面可能包含多个字重；优先常规字面，缺失时退回首个字面。
// A file can hold several weights; prefer the regular face and fall back to the first one.
unsigned RegularFaceIndex(const std::vector<rendering::NativeFaceInfo>& faces) {
    for (const auto& face : faces) {
        if (face.regular) return face.faceIndex;
    }
    return faces.empty() ? 0u : faces.front().faceIndex;
}

} // namespace

FontStackCache& FontStackCache::Instance() {
    static auto* s_instance = new FontStackCache;
    return *s_instance;
}

std::shared_ptr<rendering::FontStack> FontStackCache::Get(const std::string& language) {
    auto& loader = FontLoader::Instance();
    const auto revision = loader.GameFontRevision();
    std::lock_guard<std::mutex> lock(mutex_);
    if (entry_ && entry_->revision == revision && entry_->language == language) return {entry_, &entry_->stack};

    auto entry = std::make_shared<Entry>();
    entry->revision = revision;
    entry->language = language;
    // 归档字节由加载器共享持有，缓存保留一份以维持字形数据有效。
    // The loader shares the archive bytes; the cache keeps a reference so glyph data stays valid.
    entry->sources = loader.GetGameFontSources(language);
    for (const auto& source : entry->sources) {
        if (!source || source->empty()) continue;
        const auto faces = rendering::NativeFont::Describe(*source);
        if (faces.empty()) continue;
        auto font = rendering::NativeFont::Open(*source, RegularFaceIndex(faces));
        if (!font) continue;
        entry->faces.push_back(std::shared_ptr<rendering::NativeFont>(std::move(font)));
    }

    // 游戏字体之后按语言兜底族收尾，最后使用 Windows 默认界面字体。
    // After the game fonts, close with the language fallback family and finally the Windows default UI family.
    // 系统字体只在游戏字体缺字时使用，因此排在栈尾。
    // System faces sit at the end because they only serve glyphs the game fonts lack.
    const auto fallbackFamily = loader.GetFallbackFontFamily(language);
    if (!fallbackFamily.empty()) {
        if (auto font = OpenInstalledFont(fallbackFamily))
            entry->faces.push_back(std::shared_ptr<rendering::NativeFont>(std::move(font)));
    }
    if (fallbackFamily != L"Segoe UI") {
        if (auto font = OpenInstalledFont(L"Segoe UI"))
            entry->faces.push_back(std::shared_ptr<rendering::NativeFont>(std::move(font)));
    }

    for (const auto& face : entry->faces) entry->stack.Add(face);
    entry_ = std::move(entry);
    return {entry_, &entry_->stack};
}

void FontStackCache::Invalidate() {
    std::lock_guard<std::mutex> lock(mutex_);
    entry_.reset();
}

std::size_t FontStackCache::ActiveFaceCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return entry_ ? entry_->faces.size() : 0;
}

} // namespace cmm
