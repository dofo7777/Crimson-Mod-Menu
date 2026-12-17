// 验证归档异步加载、旧会话隔离和真实字形回退。
// Verify asynchronous archive loading, stale-session isolation and real glyph fallback.
#include "overlay/cmm_font_loader.h"
#include "overlay/cmm_font_stack.h"
#include "core/cmm_background_task.h"
#include "bridge/cmm_i18n.h"
#include <cstdio>
#include <thread>

#define FONT_EXPECT(x) do { if (!(x)) { std::printf("[FAIL] Fonts line %d: %s\n", __LINE__, #x); return 1; } } while (false)

namespace {
bool AwaitFonts() {
    const auto started = GetTickCount64();
    while (!cmm::FontLoader::Instance().IsReady()) {
        if (GetTickCount64() - started > 15000) return false;
        Sleep(1);
    }
    return true;
}
}

int TestGameFontFallbacks() {
    auto& fonts = cmm::FontLoader::Instance();
    fonts.Shutdown();
    const std::filesystem::path root(L"C:\\Program Files (x86)\\Steam\\steamapps\\common\\Crimson Desert");
    std::error_code error;
    const bool hasGame = std::filesystem::exists(root / L"0012" / L"0.pamt", error);
    const auto start = GetTickCount64();
    fonts.Initialize(nullptr, hasGame ? root : std::filesystem::path{});
    FONT_EXPECT(GetTickCount64() - start < 250);
    const auto pendingFamily = fonts.ResolveFontFamilyForLanguage("eng");
    FONT_EXPECT(pendingFamily.empty() || fonts.IsReady());
    FONT_EXPECT(AwaitFonts());
    if (hasGame) {
        fonts.ResolveFontFamilyForLanguage("eng");
        FONT_EXPECT(fonts.GetLoadedGameFontCount() >= cmm::I18nManager::GetSupportedLanguages().size() - 1);
        for (const auto& language : cmm::I18nManager::GetSupportedLanguages()) {
            if (std::string_view(language.code) == "Auto") continue;
            const auto family = fonts.ResolveFontFamilyForLanguage(language.code);
            FONT_EXPECT(!family.empty());
            // 绘制栈先放游戏字体，再以语言兜底族与 Segoe UI 收尾；每种主语言都要能显示其他语言的代表字符。
            // The drawing stack holds the game fonts first, then the language fallback family and Segoe UI; every primary
            // language must render representative characters of the other languages.
            auto stack = cmm::FontStackCache::Instance().Get(language.code);
            FONT_EXPECT(stack && stack->Size() > 0);
            for (const std::uint32_t sample : {0x4E2Du, 0x7E41u, 0x41u, 0xD55Cu, 0x3042u, 0xC4u, 0x153u, 0xF1u,
                                               0xE3u, 0x416u, 0xE8u, 0x142u, 0x11Fu, 0x639u}) {
                unsigned fontIndex = 0;
                std::uint32_t glyphIndex = 0;
                FONT_EXPECT(stack->Resolve(sample, fontIndex, glyphIndex));
                if (std::string_view(language.code) == "eng")
                    std::printf("[FONT] U+%04X -> face %u\n", static_cast<unsigned>(sample), fontIndex);
            }
        }
        fonts.ResolveFontFamilyForLanguage("eng");
        // 关闭后调用方持有的字体字节快照仍能创建字体面。
        // Byte snapshots held by callers can still create faces after shutdown.
        const auto heldSources = fonts.GetGameFontSources("eng");
        FONT_EXPECT(!heldSources.empty() && heldSources.front() && !heldSources.front()->empty());
        fonts.Shutdown();
        FONT_EXPECT(cmm::rendering::NativeFont::Open(*heldSources.front()) != nullptr);
    }
    fonts.Shutdown();
    fonts.Initialize(nullptr, root / L"cmm-nonexistent-test-root");
    fonts.Shutdown();
    fonts.Initialize(nullptr);
    FONT_EXPECT(AwaitFonts());
    FONT_EXPECT(fonts.GetLoadedGameFontCount() == 0);
    FONT_EXPECT(fonts.GetGameFontSources("eng").empty());
    FONT_EXPECT(fonts.ResolveFontFamilyForLanguage("eng") == L"Segoe UI");
    std::printf("[PASS] TestGameFontFallbacks%s\n", hasGame ? " (real game archives)" : " (archives unavailable)");
    return 0;
}
