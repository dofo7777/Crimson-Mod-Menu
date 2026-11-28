#pragma once
#include <dwrite.h>
#include <algorithm>
#include <atomic>
#include <string>
#include <vector>

namespace cmm {
// 系统字体枚举只在菜单工作线程初始化，选择器只读取发布后的不可变清单。
// Enumerate system fonts on the menu worker; the picker reads the published immutable catalog.
inline std::vector<std::wstring> g_systemFontFamilies;
inline std::atomic_bool g_systemFontsReady{false};
inline void InitializeSystemFonts() {
    IDWriteFactory* factory = nullptr;
    IDWriteFontCollection* collection = nullptr;
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
        reinterpret_cast<IUnknown**>(&factory)))) return;
    if (SUCCEEDED(factory->GetSystemFontCollection(&collection))) {
        const auto count = std::min<UINT32>(collection->GetFontFamilyCount(), 8192);
        for (UINT32 i = 0; i < count; ++i) {
            IDWriteFontFamily* family = nullptr;
            IDWriteLocalizedStrings* names = nullptr;
            if (SUCCEEDED(collection->GetFontFamily(i, &family))) {
                if (SUCCEEDED(family->GetFamilyNames(&names))) {
                    UINT32 index = 0, length = 0; BOOL exists = FALSE;
                    names->FindLocaleName(L"en-us", &index, &exists);
                    if (!exists) index = 0;
                    if (SUCCEEDED(names->GetStringLength(index, &length)) && length < 256) {
                        std::wstring name(length + 1, L'\0');
                        if (SUCCEEDED(names->GetString(index, name.data(), length + 1))) {
                            name.resize(length); g_systemFontFamilies.push_back(std::move(name));
                        }
                    }
                    names->Release();
                }
                family->Release();
            }
        }
        collection->Release();
    }
    factory->Release();
    std::sort(g_systemFontFamilies.begin(), g_systemFontFamilies.end());
    g_systemFontFamilies.erase(std::unique(g_systemFontFamilies.begin(), g_systemFontFamilies.end()), g_systemFontFamilies.end());
    g_systemFontsReady.store(true, std::memory_order_release);
}
}
