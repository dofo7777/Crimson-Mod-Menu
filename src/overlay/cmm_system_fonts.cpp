#include "cmm_system_fonts.h"
#include <dwrite.h>
#include <wrl/client.h>
#include <algorithm>
#include <mutex>
#include <stdexcept>

namespace cmm {
namespace {
std::mutex g_catalogMutex;
BackgroundTask<SystemFontCatalog> g_catalog;

SystemFontCatalog EnumerateFonts() {
    using Microsoft::WRL::ComPtr;
    ComPtr<IDWriteFactory> factory;
    ComPtr<IDWriteFontCollection> collection;
    // 独立工厂避免后台字体服务操作占用游戏共享工厂的缓存锁。
    // Use an isolated factory so background font service operations do not hold the game's shared factory cache locks.
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_ISOLATED, __uuidof(IDWriteFactory),
        reinterpret_cast<IUnknown**>(factory.GetAddressOf()))) ||
        FAILED(factory->GetSystemFontCollection(&collection))) throw std::runtime_error("System font catalog unavailable");
    SystemFontCatalog families;
    const auto count = std::min<UINT32>(collection->GetFontFamilyCount(), 8192);
    for (UINT32 i = 0; i < count; ++i) {
        ComPtr<IDWriteFontFamily> family;
        ComPtr<IDWriteLocalizedStrings> names;
        if (FAILED(collection->GetFontFamily(i, &family)) || FAILED(family->GetFamilyNames(&names))) continue;
        UINT32 index = 0, length = 0;
        BOOL exists = FALSE;
        names->FindLocaleName(L"en-us", &index, &exists);
        if (!exists) index = 0;
        if (FAILED(names->GetStringLength(index, &length)) || length >= 256) continue;
        std::wstring name(length + 1, L'\0');
        if (SUCCEEDED(names->GetString(index, name.data(), length + 1))) {
            name.resize(length);
            families.push_back(std::move(name));
        }
    }
    std::sort(families.begin(), families.end());
    families.erase(std::unique(families.begin(), families.end()), families.end());
    return families;
}
}

void InitializeSystemFonts() {
    std::unique_lock lock(g_catalogMutex, std::try_to_lock);
    if (!lock.owns_lock() || g_catalog) return;
    g_catalog = SubmitBackgroundTask<SystemFontCatalog>(BackgroundLane::FontCatalog, BackgroundApartment::Mta, EnumerateFonts);
}

BackgroundTask<SystemFontCatalog> GetSystemFontCatalog() {
    std::unique_lock lock(g_catalogMutex, std::try_to_lock);
    return lock.owns_lock() ? g_catalog : BackgroundTask<SystemFontCatalog>{};
}
}
