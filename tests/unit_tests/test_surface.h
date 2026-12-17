#pragma once

#include "bridge/cmm_i18n.h"
#include "overlay/cmm_font_stack.h"
#include "rendering/cmm_gfx.h"

#include <wincodec.h>
#include <wrl/client.h>
#include <cstring>

namespace cmm::test {

// Run the production batch and shaders offscreen. WARP keeps pixel tests independent
// of the desktop and the installed graphics driver.
class TestSurface final : public gfx::Surface {
    template<class T> using Ptr = Microsoft::WRL::ComPtr<T>;
    Ptr<ID3D11Device> device;
    Ptr<ID3D11DeviceContext> context;
    Ptr<ID3D11Texture2D> color, staging;
    Ptr<ID3D11RenderTargetView> view;
    Ptr<IWICBitmap> bitmap;
    rendering::GpuDraw11 renderer;
    std::shared_ptr<rendering::FontStack> fonts;
    rendering::GpuDrawBatch batch;
    std::vector<std::uint8_t> pixels;

public:
    bool Bind(unsigned width, unsigned height, ID3D11Device* hardware = nullptr) {
        bitmap.Reset();
        staging.Reset();
        color.Reset();
        view.Reset();
        if (!device) {
            if (hardware) {
                device = hardware;
                device->GetImmediateContext(&context);
            } else if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                               D3D11_SDK_VERSION, &device, nullptr, &context))) return false;
            if (!renderer.Initialize(device.Get())) return false;
        }
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = width;
        desc.Height = height;
        desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET;
        if (FAILED(device->CreateTexture2D(&desc, nullptr, &color)) ||
            FAILED(device->CreateRenderTargetView(color.Get(), nullptr, &view))) return false;
        BeginDraw(width, height);
        return true;
    }

    bool Bind(IWICBitmap* output) {
        UINT width = 0, height = 0;
        if (!output || FAILED(output->GetSize(&width, &height)) || !Bind(width, height)) return false;
        bitmap = output;
        return true;
    }

    void BeginDraw() {
        const auto transform = GetTransform();
        BeginDraw(Width(), Height());
        SetTransform(transform);
    }

    HRESULT EndDraw() {
        constexpr float transparent[4]{};
        context->ClearRenderTargetView(view.Get(), transparent);
        if (!renderer.Record(context.Get(), view.Get(), Width(), Height(), batch)) return E_FAIL;
        if (!bitmap) return S_OK;
        Ptr<IWICBitmapLock> lock;
        UINT pitch = 0, size = 0;
        BYTE* data = nullptr;
        if (FAILED(bitmap->Lock(nullptr, WICBitmapLockWrite, &lock)) ||
            FAILED(lock->GetStride(&pitch)) || FAILED(lock->GetDataPointer(&size, &data))) return E_FAIL;
        return Read(data, pitch) ? S_OK : E_FAIL;
    }

    const std::uint8_t* Pixels() {
        pixels.resize(size_t(Width()) * Height() * 4);
        return Read(pixels.data(), Width() * 4) ? pixels.data() : nullptr;
    }

    bool ReadPixels(void* output, UINT pitch) { return Read(static_cast<BYTE*>(output), pitch); }

    void Reset() {
        Detach();
        bitmap.Reset();
    }

private:
    void BeginDraw(unsigned width, unsigned height) {
        fonts = FontStackCache::Instance().Get(I18nManager::Instance().GetActiveLanguage());
        batch.Begin(fonts->Font(0));
        Attach(&batch, fonts.get(), width, height);
    }

    bool Read(BYTE* output, UINT pitch) {
        if (!staging) {
            D3D11_TEXTURE2D_DESC desc{};
            color->GetDesc(&desc);
            desc.BindFlags = 0;
            desc.Usage = D3D11_USAGE_STAGING;
            desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            if (FAILED(device->CreateTexture2D(&desc, nullptr, &staging))) return false;
        }
        context->CopyResource(staging.Get(), color.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) return false;
        for (unsigned y = 0; y < Height(); ++y)
            std::memcpy(output + size_t(y) * pitch, static_cast<const BYTE*>(mapped.pData) + size_t(y) * mapped.RowPitch, Width() * 4);
        context->Unmap(staging.Get(), 0);
        return true;
    }
};

} // namespace cmm::test
