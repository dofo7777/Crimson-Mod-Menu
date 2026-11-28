#pragma once

// COM 指针共用的安全释放工具
// Shared safe-release helper for COM pointers

namespace cmm {

// 安全释放 COM 指针并置空，防止重复释放
// Safely release a COM pointer and null it out to prevent double release
template <typename T>
void SafeRelease(T** pp) {
    if (pp && *pp) {
        (*pp)->Release();
        *pp = nullptr;
    }
}

} // namespace cmm
