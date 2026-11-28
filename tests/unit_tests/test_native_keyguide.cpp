#include "overlay/ui/cmm_ui_controller.h"
#include "overlay/ui/cmm_ui_native_motion.h"
#include "overlay/ui/cmm_ui_native_opacity.h"
#include "overlay/cmm_overlay_assets.h"
#include "overlay/cmm_font_loader.h"
#include "overlay/ui/cmm_ui_widgets.h"

#include <wrl/client.h>
#include <cstdio>
#include <cmath>
#include <filesystem>

namespace cmm::ui {
struct NativeInputTestAccess {
    static UiModel& Model(UiController& c) { return c.m_model; }
    static void Process(UiController& c, std::vector<OverlayAction>& a, MouseState& m, ULONGLONG t) { c.ProcessHoldInputs(a,m,t); }
};
}

// 验证长按动作的取消、单次提交、设备分离及原生图集的顺时针覆盖。
// Verify hold cancellation, exactly-once submission, device separation and clockwise coverage of native atlas sprites.
int TestNativeKeyguideAndTabs() {
    using namespace cmm;
    using namespace cmm::ui;
    using Microsoft::WRL::ComPtr;
    const auto check = [](bool ok, int line) { if (!ok) std::fprintf(stderr,"Native keyguide check failed at %d\n",line); return ok; };
#define NATIVE_CHECK(x) do { if (!check((x),__LINE__)) return 1; } while (false)
    HoldGesture hold;
    NATIVE_CHECK(!hold.Update(1,true,100,kSaveHoldMs));
    NATIVE_CHECK(!hold.Update(1,false,599,kSaveHoldMs));
    NATIVE_CHECK(hold.Update(1,false,600,kSaveHoldMs));
    NATIVE_CHECK(!hold.Update(1,true,900,kSaveHoldMs));
    NATIVE_CHECK(!hold.Update(0,false,901,kSaveHoldMs));
    NATIVE_CHECK(!hold.Update(2,true,1000,kResetHoldMs));
    NATIVE_CHECK(!hold.Update(1,false,2000,kResetHoldMs));
    NATIVE_CHECK(hold.progress == 0);
    NATIVE_CHECK(std::abs(NativeTabLift(300.0f/540)+5) < .001f);
    NATIVE_CHECK(std::abs(NativeTabLift(1)+3) < .001f);
    NATIVE_CHECK(std::abs(NativeTabLight(.42f)-.3f) < .001f);
    NATIVE_CHECK(std::abs(NativeTabLight(.16f)-.2f) < .001f);
    NATIVE_CHECK(std::abs(shader::NativeTextureOpacity(.1f,.5f)-.1745951f) < .00001f);
    NATIVE_CHECK(std::abs(shader::NativeTextureOpacity(.2f,.2f)-.0969058f) < .00001f);
    NATIVE_CHECK(shader::NativeTextureOpacity(0,.8f)==0);

    auto& input = OverlayInput::Instance();
    input.Reset();
    UiController controller;
    auto& model = NativeInputTestAccess::Model(controller);
    model.inDetail = true; model.activeModId = "hold-test"; model.holdScope = "hold-test:0";
    KeyguideButton guide;
    guide.action = OverlayAction::SaveSettings; guide.holdMs = kSaveHoldMs; guide.bounds = {10,10,100,50};
    model.keyguides.push_back(guide);
    MouseState mouse{};
    std::vector<OverlayAction> actions{OverlayAction::SaveSettings};
    input.HandleWin32Message(nullptr,WM_KEYDOWN,VK_SPACE,0);
    NATIVE_CHECK(input.HeldActionSources(OverlayAction::SaveSettings)==1);
    NativeInputTestAccess::Process(controller,actions,mouse,100);
    NATIVE_CHECK(actions.empty());
    NativeInputTestAccess::Process(controller,actions,mouse,600);
    NATIVE_CHECK(actions.size()==1 && actions[0]==OverlayAction::SaveSettings);
    actions.clear();
    NativeInputTestAccess::Process(controller,actions,mouse,1600);
    NATIVE_CHECK(actions.empty());
    input.HandleWin32Message(nullptr,WM_KEYUP,VK_SPACE,0);
    NativeInputTestAccess::Process(controller,actions,mouse,1601);
    NATIVE_CHECK(!model.saveHold.running);
    input.HandleWin32Message(nullptr,WM_KEYDOWN,VK_SPACE,0);
    actions={OverlayAction::SaveSettings};
    NativeInputTestAccess::Process(controller,actions,mouse,1700);
    actions={OverlayAction::NextTab};
    NativeInputTestAccess::Process(controller,actions,mouse,1800);
    actions.clear();
    NativeInputTestAccess::Process(controller,actions,mouse,2400);
    NATIVE_CHECK(actions.empty() && model.saveHold.progress==0);
    input.HandleWin32Message(nullptr,WM_KILLFOCUS,0,0);
    NATIVE_CHECK(input.HeldActionSources(OverlayAction::SaveSettings)==0);
    mouse.valid=true; mouse.x=30; mouse.y=30; mouse.leftDown=true; mouse.leftClicked=true;
    NativeInputTestAccess::Process(controller,actions,mouse,2500);
    NATIVE_CHECK(!mouse.leftClicked && actions.empty());
    mouse.x=200;
    NativeInputTestAccess::Process(controller,actions,mouse,2700);
    mouse.x=30;
    NativeInputTestAccess::Process(controller,actions,mouse,3200);
    NATIVE_CHECK(actions.empty() && !model.saveHold.running);
    input.Reset();

    CoInitializeEx(nullptr,COINIT_MULTITHREADED);
    ComPtr<IWICImagingFactory> wic;
    ComPtr<IWICBitmap> bitmap;
    ComPtr<ID2D1Factory> factory;
    ComPtr<ID2D1RenderTarget> target;
    NATIVE_CHECK(SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&wic))));
    NATIVE_CHECK(SUCCEEDED(wic->CreateBitmap(320,200,GUID_WICPixelFormat32bppPBGRA,WICBitmapCacheOnLoad,&bitmap)));
    NATIVE_CHECK(SUCCEEDED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED,factory.GetAddressOf())));
    const auto props=D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,D2D1_ALPHA_MODE_PREMULTIPLIED));
    NATIVE_CHECK(SUCCEEDED(factory->CreateWicBitmapRenderTarget(bitmap.Get(),props,&target)));
    auto& assets=OverlayAssets::Instance();
    NATIVE_CHECK(assets.LoadResources(target.Get(),GetModuleHandleW(nullptr)));
    std::vector<BYTE> empty(320*200*4), partial(empty.size()), full(empty.size());
    for (bool pad : {false,true}) {
        for (int frame=0; frame<3; ++frame) {
            target->BeginDraw(); target->Clear(D2D1::ColorF(0,0,0,0));
            assets.DrawKeyProgress(target.Get(),{40,40,120,120},pad,frame==0 ? 0.0f : frame==1 ? .25f : 1.0f);
            NATIVE_CHECK(SUCCEEDED(target->EndDraw()));
            auto& pixels=frame==0 ? empty : frame==1 ? partial : full;
            NATIVE_CHECK(SUCCEEDED(bitmap->CopyPixels(nullptr,320*4,UINT(pixels.size()),pixels.data())));
        }
        unsigned changed=0, outside=0, fullChanged=0;
        for (int y=0;y<160;++y) for (int x=0;x<160;++x) {
            const auto p=(y*320+x)*4;
            if (partial[p]!=empty[p] || partial[p+3]!=empty[p+3]) { ++changed; if (x<79 || y>80) ++outside; }
            if (full[p]!=empty[p] || full[p+3]!=empty[p+3]) ++fullChanged;
        }
        NATIVE_CHECK(changed>50 && outside<10 && fullChanged>changed*3);
    }
    target->BeginDraw(); target->Clear(D2D1::ColorF(0,0,0,0));
    assets.DrawNativeGlow(target.Get(),OverlayAssets::NativeGlow::Keyguide,{20,20,280,60},.8f);
    assets.DrawNativeGlow(target.Get(),OverlayAssets::NativeGlow::TabFocus,{30,80,230,130},.05f);
    assets.DrawNativeGlow(target.Get(),OverlayAssets::NativeGlow::TabLight,{30,40,270,190},.04f);
    NATIVE_CHECK(SUCCEEDED(target->EndDraw()));
    NATIVE_CHECK(SUCCEEDED(bitmap->CopyPixels(nullptr,320*4,UINT(partial.size()),partial.data())));
    unsigned bright=0;
    for (int y=20;y<60;++y) for(int x=20;x<280;++x) {
        const auto p=(y*320+x)*4;
        if(partial[p+3]>50) {++bright; NATIVE_CHECK(std::abs(int(partial[p])-partial[p+2])<3);}
    }
    NATIVE_CHECK(bright>20);
    {
        // [GameHTML] keyguide.thtml:40-46：验证真实按钮在空闲、悬停、松开时均不留计时底圈，按下零进度即显示。
        // [GameHTML] keyguide.thtml:40-46: verify the actual button has no idle, hover or released timer ring, and shows it immediately at zero progress on press.
        ComPtr<IDWriteFactory> dwrite;
        NATIVE_CHECK(SUCCEEDED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED,__uuidof(IDWriteFactory),reinterpret_cast<IUnknown**>(dwrite.GetAddressOf()))));
        UiTheme theme;
        theme.EnsureResources(target.Get(),dwrite.Get(),GetModuleHandleW(nullptr),"eng");
        RenderContext ctx;
        ctx.dc=target.Get();ctx.dwrite=dwrite.Get();ctx.theme=&theme;
        for (bool pad : {false,true}) {
            const auto icon=GetSpriteInfo(pad ? SpriteId::Pad_Y : SpriteId::Key_R);
            KeyguideButton button;
            button.iconAtlas=icon.atlas;button.iconSrc=icon.rect;button.bounds={40,40,200,80};
            const auto render=[&](std::vector<BYTE>& pixels) {
                target->BeginDraw();target->Clear(D2D1::ColorF(0,0,0,0));
                Widgets::RenderKeyguideButton(ctx,button);
                return SUCCEEDED(target->EndDraw()) && SUCCEEDED(bitmap->CopyPixels(nullptr,320*4,UINT(pixels.size()),pixels.data()));
            };
            ctx.mouseValid=false;
            NATIVE_CHECK(render(empty));
            button.holdMs=kResetHoldMs;
            NATIVE_CHECK(render(partial) && partial==empty);
            button.holding=true;
            NATIVE_CHECK(render(partial) && partial!=empty);
            button.holding=false;button.holdProgress=.8f;
            NATIVE_CHECK(render(partial) && partial==empty);
            ctx.mouseValid=true;ctx.mouseX=50;ctx.mouseY=50;
            NATIVE_CHECK(render(partial));
            button.holdMs=0;
            NATIVE_CHECK(render(full) && partial==full);
        }
        theme.Release();
    }
    if (std::getenv("CMM_DUMP_FRAMES")) {
        // 导出实际共用组件的离线预览；不将该图当作游戏实机截图。
        // Export an offline preview of the actual shared components, not a live game capture.
        target.Reset(); bitmap.Reset();
        NATIVE_CHECK(SUCCEEDED(wic->CreateBitmap(960,360,GUID_WICPixelFormat32bppPBGRA,WICBitmapCacheOnLoad,&bitmap)));
        NATIVE_CHECK(SUCCEEDED(factory->CreateWicBitmapRenderTarget(bitmap.Get(),props,&target)));
        ComPtr<IDWriteFactory> dwrite;
        NATIVE_CHECK(SUCCEEDED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED,__uuidof(IDWriteFactory),reinterpret_cast<IUnknown**>(dwrite.GetAddressOf()))));
        FontLoader::Instance().Initialize(nullptr,dwrite.Get(),L"C:/Program Files (x86)/Steam/steamapps/common/Crimson Desert");
        UiTheme theme;
        theme.EnsureResources(target.Get(),dwrite.Get(),GetModuleHandleW(nullptr),"zho-cn");
        RenderContext ctx;
        UiModel preview;
        preview.activeTabIndex=0;
        ctx.dc=target.Get();ctx.dwrite=dwrite.Get();ctx.theme=&theme;ctx.model=&preview;
        ctx.tabInProgress=1;ctx.tabLightPulse=.2f;ctx.tabHoverAlpha=1;
        target->BeginDraw(); target->Clear(D2D1::ColorF(.10f,.11f,.12f,1));
        TabItem tab;tab.display_title="常规";tab.bounds={85,97,245,118};
        Widgets::RenderTabHeader(ctx,tab,0);
        tab.display_title="画面";tab.bounds={245,97,405,118};
        ctx.mouseValid=true;ctx.mouseX=300;ctx.mouseY=105;
        Widgets::RenderTabHeader(ctx,tab,1);
        tab.display_title="控制";tab.bounds={405,97,565,118};
        Widgets::RenderTabHeader(ctx,tab,2);
        for (int device=0;device<2;++device) for (int frame=0;frame<4;++frame) {
            const float x=70.0f+frame*210, y=190.0f+device*85;
            const auto id=device ? SpriteId::Pad_Y : SpriteId::Key_R;
            const auto icon=GetSpriteInfo(id);
            KeyguideButton button;
            button.iconAtlas=icon.atlas;button.iconSrc=icon.rect;button.bounds={x,y,x+165,y+40};
            button.label=L"恢复默认";button.holdMs=kResetHoldMs;
            button.holding=frame!=0;button.holdProgress=frame/3.0f;
            ctx.mouseValid=false;
            Widgets::RenderKeyguideButton(ctx,button);
        }
        NATIVE_CHECK(SUCCEEDED(target->EndDraw()));
        const auto directory=std::filesystem::current_path()/L"build";
        std::filesystem::create_directories(directory);
        const auto filename=directory/L"native-keyguide-tabs-preview.png";
        ComPtr<IWICStream> stream;ComPtr<IWICBitmapEncoder> encoder;ComPtr<IWICBitmapFrameEncode> frame;
        NATIVE_CHECK(SUCCEEDED(wic->CreateStream(&stream)));
        NATIVE_CHECK(SUCCEEDED(stream->InitializeFromFilename(filename.c_str(),GENERIC_WRITE)));
        NATIVE_CHECK(SUCCEEDED(wic->CreateEncoder(GUID_ContainerFormatPng,nullptr,&encoder)));
        NATIVE_CHECK(SUCCEEDED(encoder->Initialize(stream.Get(),WICBitmapEncoderNoCache)));
        NATIVE_CHECK(SUCCEEDED(encoder->CreateNewFrame(&frame,nullptr)));
        NATIVE_CHECK(SUCCEEDED(frame->Initialize(nullptr)));
        NATIVE_CHECK(SUCCEEDED(frame->WriteSource(bitmap.Get(),nullptr)));
        NATIVE_CHECK(SUCCEEDED(frame->Commit()) && SUCCEEDED(encoder->Commit()));
        frame.Reset();encoder.Reset();stream.Reset();theme.Release();FontLoader::Instance().Shutdown();
    }
    assets.ReleaseResources(); target.Reset(); bitmap.Reset(); factory.Reset(); wic.Reset();
    CoUninitialize();
    std::printf("[PASS] TestNativeKeyguideAndTabs\n");
#undef NATIVE_CHECK
    return 0;
}
