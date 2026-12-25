#include "cmm_ui_controller.h"
#include "cmm_ui_toast_tracks.h"
#include "cmm_ui_native_opacity.h"
#include "overlay/cmm_font_loader.h"
#include "overlay/cmm_overlay_assets.h"
#include "core/cmm_config.h"

namespace cmm::ui {
void UiController::RenderToasts(gfx::Surface* dc, float width, float height,
                              const std::string& language, uint64_t now) {
    if (!dc || width<=0 || height<=0) return;
    (void)FontLoader::Instance().IsReady();
    m_theme.EnsureResources(dc,m_selfModule,language);
    if (!m_theme.FormatToastShort() || !m_theme.FormatToastPanel() || !m_theme.FormatToastTitle() ||
        !m_theme.FormatToastEventTitle() || !m_theme.FormatToastEventBody()) return;
    const auto frame=ModRegistry::Instance().GetToastFrame(now);
    if (!frame.request || frame.request->cancelled.load(std::memory_order_acquire)) return;
    const auto& request=*frame.request;
    // 模组提前关闭时冻结当前原生阶段，并按其配置时长淡出；这是扩展中断规则，不是游戏序列轨道。
    // Early mod dismissal freezes the native phase and fades for the configured duration; this is an extension interruption rule, not a game sequence track.
    const float dismissal=frame.dismissal_opacity;
    const bool panel=request.style==CRIMSON_TOAST_PANEL;
    const bool event=request.style==CRIMSON_TOAST_EVENT;
    const float time=toast::PhaseTime(frame.elapsed_ms,request.fade_in_ms,request.duration_ms,request.fade_out_ms,
                                     event ? toast::EventPhaseInEnd : panel ? 5460.0f : 3540.0f,
                                     event ? toast::EventPhaseHoldEnd : panel ? 15420.0f : 9600.0f,
                                     event ? toast::EventPhaseEnd : panel ? 17040.0f : 10860.0f);
    // [GameHTML] alertsystemoverview.html:26,29；[GameCSS] gamecommon.css:138,140,143：全视口缩放容器及左上、居中顶端原点。
    // [GameHTML] alertsystemoverview.html:26,29; [GameCSS] gamecommon.css:138,140,143: full-viewport scale containers and top-left and top-center origins.
    // 模组通知复用宿主现有视口比例；游戏 cpp-ui-hud-scale-layer 的用户缩放值未在此读取。
    // Mod notifications reuse the host viewport scale; the game's cpp-ui-hud-scale-layer user scale is not read here.
    const auto vp=ComputeViewportMetrics(width,height,0.0f,0.0f,GetUiContentScale());
    // 绘制目标返回当前变换的只读引用，拷贝一份供绘制结束后复原。
    // The drawing target returns its transform by const reference; copy it for restoring afterwards.
    const gfx::Matrix saved=dc->GetTransform();
    dc->SetTransform(gfx::Matrix::Scale(vp.scale,vp.scale)*gfx::Matrix::Translation(vp.originX,vp.originY));
    auto& assets=OverlayAssets::Instance();
    const auto message=Utf8ToWide(request.message);
    const auto title=Utf8ToWide(request.title);
    const auto text=[&](const std::wstring& value,gfx::TextFormat* format,const gfx::Rect& bounds,float alpha,
                        gfx::Brush* brush) {
        if (alpha<=0 || value.empty() || !brush) return;
        // [GameSeq] toastmessageview.paseq.json:184 与 cd_ui_hud_questmessage_knowledge_complete2.paseq.json:4561：opacity 同时作用于正文、阴影和描边。
        // [GameSeq] toastmessageview.paseq.json:184 and cd_ui_hud_questmessage_knowledge_complete2.paseq.json:4561: opacity affects fill, shadow and stroke together.
        // 仅独立 Toast 动画使用透明度层，设置列表逐行绘制不使用此路径。
        // Only standalone Toast animation uses opacity layers; settings-row rendering never takes this path.
        dc->PushAxisAlignedClip(bounds);
        // 图层只承载不透明度，裁剪已由上方裁剪矩形完成。
        // The layer carries the opacity alone; the clip rectangle above already limits the content.
        if (alpha<1) dc->PushLayer(alpha);
        // [GameCSS] cdcommon_font.css:6-45 的 font-text-* 类只有 text-shadow: 2px 2px 1px #181818，没有 text-stroke；
        // [GameCSS] cdcommon_font.css:6-45 font-text-* classes carry only text-shadow: 2px 2px 1px #181818, no text-stroke.
        // 原生描边只属于可选的 .font-stroke-common（#18181860）与 templatecommon.css:361 的 keyguide（#00000066），
        // Native strokes belong only to the opt-in .font-stroke-common (#18181860) and the templatecommon.css:361
        // toast 正文未使用这些类，此处必须传 0 不描边。
        // keyguide (#00000066), which toast bodies do not use, so this call must pass 0 (no stroke).
        // 旧代码传 1，d620203 让 strokeAlpha 生效后会给每个字形叠加 255 不透明纯黑膨胀描边，形成“死黑”粗边。
        // The old code passed 1, and once d620203 made strokeAlpha live that stacked a 255-alpha pure black
        // dilation stroke on every glyph, producing the dead-black outline.
        m_theme.DrawTextStroked(dc,value,format,bounds,brush,false,0.0f);
        if (alpha<1) dc->PopLayer();
        dc->PopAxisAlignedClip();
    };
    if (event) {
        // [GameCSS] alertsystemview.css:19 .main-chapter-message-complete-2：top:180、left:50、width:450。
        // [GameCSS] alertsystemview.css:19 .main-chapter-message-complete-2: top:180, left:50 and width:450.
        const float rootLeft=50,rootTop=180;
        // 底板按已解析的水墨扩散参数逐层展开；像素级 HLSL 未复刻，覆盖率只决定图层透明度。
        // The backdrop unfolds per layer from the parsed ink spread parameters; pixel level HLSL is not reproduced, coverage only sets layer opacity.
        const float progress=std::clamp(time/toast::EventPhaseInEnd,0.0f,1.0f);
        const auto ink=toast::EventInkParams(progress);
        const float cover=toast::InkCoverage(1.0f,1.0f,ink.spreadProgress,ink,0.5f);
        // [GameCSS] alertsystemview.css:41 .stage-alert-bg-gradation：circle_half 450x130、left:-50、top:-15、multiply #000000、opacity .4。
        // [GameCSS] alertsystemview.css:41 .stage-alert-bg-gradation: circle_half 450x130 at left:-50 and top:-15, multiply #000000 and opacity .4.
        // 水墨覆盖率作用在这层底板上，底板随扩散进度展开。
        // The ink coverage drives this backdrop layer, which unfolds with the spread progress.
        assets.DrawNativeGlow(dc,OverlayAssets::NativeGlow::EventGradation,
            gfx::MakeRect(rootLeft-50,rootTop-15,rootLeft+400,rootTop+115),toast::Sample(toast::EventGradation,time)*cover*dismissal);
        // 图标列取消：Toast 不提供图标支持，文字改用腾出的整行宽度，左右各留 12 的内边距。
        // The icon column is gone: Toasts offer no icon support, so the text takes the freed width with a 12 px inset on both sides.
        // [GameCSS] alertsystemview.css:47 .stage-alert-text-wrap 的原生 padding-left:102 为图标列预留，这里不再占用。
        // [GameCSS] alertsystemview.css:47 reserves padding-left:102 for the icon column; the freed space is no longer reserved.
        const float textLeft=rootLeft+12;
        const float textWidth=std::clamp(vp.viewW-rootLeft-24,150.0f,426.0f);
        const float textX=textLeft+toast::Sample(toast::EventTitleX,time);
        const float titleTop=rootTop+11;
        // [GameCSS] cdcommon_font.css:12 .font-text-main-yellow：标题 24px、#ffd292、阴影 #181818。
        // [GameCSS] cdcommon_font.css:12 .font-text-main-yellow: 24px title in #ffd292 with an #181818 shadow.
        // 标题可选：为空时不占 25px 行高，正文与副标题直接上移。
        // The title is optional: when empty it reserves no 25 px line, so the subtitle and body move up.
        float textTop=titleTop;
        if (!title.empty()) {
            const gfx::Color titleColor = gfx::MakeColor(0xff/255.0f,0xd2/255.0f,0x92/255.0f,1);
            text(title,m_theme.FormatToastEventTitle(),gfx::MakeRect(textX,titleTop,textX+textWidth,titleTop+25),
                 toast::Sample(toast::EventTitleOpacity,time)*dismissal,m_theme.BrushByColor(titleColor));
            textTop=titleTop+25;
        }
        // 副标题紧跟在主标题下方，正文再往下；游戏原生事件通知只有标题与正文，副标题属于扩展行。
        // The subtitle sits directly under the main title and the body follows it; the native event notification has only a title and a body, so the subtitle is an extension row.
        const auto subtitle=Utf8ToWide(request.subtitle);
        if (!subtitle.empty()) {
            text(subtitle,m_theme.FormatToastEventBody(),gfx::MakeRect(textX,textTop,textX+textWidth,textTop+21),
                 toast::Sample(toast::EventTitleOpacity,time)*dismissal*.85f,m_theme.White());
            textTop+=21;
        }
        // 正文 19px、行高 21，位于副标题下方。
        // The 19px body with 21px line boxes follows the subtitle.
        const float bodyTop=textTop+toast::Sample(toast::EventTextY,time);
        float bodyHeight=21.0f;
        Microsoft::WRL::ComPtr<gfx::TextLayoutView> bodyLayout;
        bodyLayout.Attach(m_theme.AcquireTextLayout(message,m_theme.FormatToastEventBody(),textWidth,vp.viewH));
        // 正文高度取绘制目标的排版度量；无排版时保留 21px 单行高度。
        // The body height comes from the drawing target's layout metrics, keeping the 21px line when unlaid out.
        if (bodyLayout) {
            const auto& bodyMetrics=bodyLayout->GetMetrics();
            if (bodyMetrics.height>0) bodyHeight=bodyMetrics.height;
        }
        const float textAlpha=toast::Sample(toast::EventTextOpacity,time)*dismissal;
        text(message,m_theme.FormatToastEventBody(),gfx::MakeRect(textX,bodyTop,textX+textWidth,bodyTop+bodyHeight),textAlpha,m_theme.White());
        // [GameCSS] alertsystemview.css:46 .stage-alert-text-line：2px 分隔线，原生最大宽度 200 对应文字区 300。
        // [GameCSS] alertsystemview.css:46 .stage-alert-text-line: 2px rule whose authored maximum of 200 matches a 300 wide text area.
        // 文字区加宽后按同一比例放大分隔线，占满腾出的空间。
        // The rule scales by the same ratio once the text area widens, filling the freed space.
        const float lineWidth=toast::Sample(toast::EventTextLineWidth,time)*(textWidth/300.0f);
        const float lineTop=bodyTop+bodyHeight+4.0f;
        assets.DrawNativeGlow(dc,OverlayAssets::NativeGlow::EventTextLine,
            gfx::MakeRect(textX,lineTop,textX+lineWidth,lineTop+2),toast::Sample(toast::EventTextLineOpacity,time)*dismissal);
    } else if (!panel) {
        // [GameCSS] alertsystemoverview_alertsystemview_shared.css:3-11：居中、top:200，正文 top:19、左右 50。
        // [GameCSS] alertsystemoverview_alertsystemview_shared.css:3-11: centered, top:200, text top:19 and horizontal padding:50.
        // [GameHTML] alertsystemoverview.html:14-16：背景额外左右 150；窄屏裁剪是扩展保护。
        // [GameHTML] alertsystemoverview.html:14-16: background adds 150 per side; narrow-screen clipping is extension protection.
        const float textWidth=std::min(vp.viewW-400,m_theme.MeasureTextWidth(message,m_theme.FormatToastShort()));
        const float bgWidth=textWidth+400, center=vp.viewW*.5f;
        const float root=toast::Sample(toast::ShortRoot,time), weight=toast::Sample(toast::ShortWeight,time);
        assets.DrawNativeGlow(dc,OverlayAssets::NativeGlow::ToastShort0,
            gfx::MakeRect(center-bgWidth*.4f,214,center+bgWidth*.4f,250),
            shader::NativeTextureOpacity(root*toast::Sample(toast::ShortBg0,time),weight)*dismissal);
        assets.DrawNativeGlow(dc,OverlayAssets::NativeGlow::ToastShort1,
            gfx::MakeRect(center-bgWidth*.5f,216,center+bgWidth*.5f,248),
            shader::NativeTextureOpacity(root*toast::Sample(toast::ShortBg1,time),weight)*dismissal);
        text(message,m_theme.FormatToastShort(),gfx::MakeRect(center-textWidth*.5f-1,219,center+textWidth*.5f+1,260),
             root*weight*toast::Sample(toast::ShortText,time)*dismissal,m_theme.White());
    } else {
        // [GameHTML] alertsystemview.html:766-776：只复用正文标签与下方标题，省去知识图标和任务专属装饰。
        // [GameHTML] alertsystemview.html:766-776: reuse the body label and title below it, omitting knowledge icons and quest-specific decoration.
        // [GameCSS] alertsystemview.css:772,889-898：top:180+8，left:60，宽 150..800，正文左右 22/15、上下 8、23px 行高。
        // [GameCSS] alertsystemview.css:772,889-898: top:180+8, left:60, width:150..800, body insets 22/15 and 8, line height:23px.
        // 去掉图标后将文字组左移 71px 是授权扩展布局；未将省略的材质效果宣称为完整原生动画。
        // Moving the text group left by 71px after removing the icon is authorized extension layout; omitted material effects are not claimed as complete native animation.
        const float maxWidth=std::min(800.0f,vp.viewW-120);
        const float bodyWidth=std::clamp(m_theme.MeasureTextWidth(message,m_theme.FormatToastPanel())+37,150.0f,maxWidth);
        Microsoft::WRL::ComPtr<gfx::TextLayoutView> layout;
        layout.Attach(m_theme.AcquireTextLayout(message,m_theme.FormatToastPanel(),bodyWidth-37,vp.viewH-240));
        const float bodyMetricsHeight=layout ? layout->GetMetrics().height : 0.0f;
        const float bodyHeight=std::clamp(bodyMetricsHeight+16,39.0f,std::max(39.0f,vp.viewH-240));
        assets.DrawNativeGlow(dc,OverlayAssets::NativeGlow::ToastPanel,gfx::MakeRect(60,188,60+bodyWidth,188+bodyHeight),
            shader::NativeTextureOpacity(toast::Sample(toast::PanelBg,time),.85f)*dismissal);
        const float x=toast::Sample(toast::PanelTextX,time);
        text(message,m_theme.FormatToastPanel(),gfx::MakeRect(82+x,196,60+bodyWidth-15+x,188+bodyHeight),
             toast::Sample(toast::PanelText,time)*dismissal,m_theme.White());
        const auto subtitle=Utf8ToWide(request.subtitle);
        // 标题可选：为空时副标题直接接在正文标签下方，不留 23px 空行。
        // The title is optional: when empty the subtitle follows the body label without a 23 px gap.
        float subtitleY=188+bodyHeight+toast::Sample(toast::PanelTitleY,time);
        if (!title.empty()) {
            text(title,m_theme.FormatToastTitle(),gfx::MakeRect(80,subtitleY,60+maxWidth-20,subtitleY+23),
                 toast::Sample(toast::PanelTitle,time)*dismissal,m_theme.Beige());
            subtitleY+=23;
        }
        // 副标题排在标题下方，与事件通知保持同一层级顺序。
        // The subtitle follows the title, matching the event notification's stacking order.
        if (!subtitle.empty())
            text(subtitle,m_theme.FormatToastPanel(),gfx::MakeRect(80,subtitleY,60+maxWidth-20,subtitleY+23),
                 toast::Sample(toast::PanelTitle,time)*dismissal*.85f,m_theme.White());
    }
    dc->SetTransform(saved);
}
}
