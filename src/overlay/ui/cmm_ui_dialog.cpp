// 独立弹窗层复用原生消息组件，与菜单模型分开保存状态。
// Standalone dialogs reuse native message components and keep state separate from the menu model.
#include "cmm_ui_controller.h"
#include "cmm_ui_widgets.h"
#include "bridge/cmm_i18n.h"
#include "core/cmm_config.h"
#include "overlay/cmm_overlay.h"
#include "audio/cmm_ui_audio.h"
#include "overlay/cmm_font_loader.h"

namespace cmm::ui {
void UiController::SetDialogBlocking(bool blocking) {
    if (m_dialogBlocking == blocking) return;
    m_dialogBlocking = blocking;
    auto& input = OverlayInput::Instance();
    input.Reset();
    if (blocking) {
        input.SetTextEditing(false);
        input.CancelKeybindCapture();
        m_model.capturingRowIndex = SIZE_MAX;
        EndSliderDrag();
        m_model.isDraggingScrollbar = m_model.isDraggingTextSel = false;
        m_model.saveHold.Cancel();
        m_model.resetHold.Cancel();
        for (auto* bar : {static_cast<ModalActionBar*>(&m_model.confirmModal), static_cast<ModalActionBar*>(&m_model.savePrompt)})
            for (auto& hold : bar->holds) hold.Cancel();
    } else {
        input.SetTextEditing(Overlay::Instance().IsOpen() && m_model.isEditingText, m_model.editingMultiline);
        m_dialogHandle = 0;
        m_dialogModel = {};
        m_dialogExitStarted = 0;
    }
}

void UiController::RenderDialog(gfx::Surface* dc, float width, float height, const std::string& language) {
    auto request = ModRegistry::Instance().GetActiveDialog();
    if ((!request && !HasDialogVisual()) || !dc || width <= 0 || height <= 0) return;
    (void)FontLoader::Instance().IsReady();
    SetDialogBlocking(true);
    m_theme.EnsureResources(dc, m_selfModule, language);
    if (m_dialogModel.multilineModal.active || (!HasDialogVisual() && request &&
        (request->style == DialogStyle::Input || request->style == DialogStyle::MultilineInput))) {
        RenderInputDialog(dc, width, height, language, request);
        return;
    }
    auto& input = OverlayInput::Instance();
    auto& modal = m_dialogModel.confirmModal;
    const auto now = GetTickCount64();
    if (modal.active && !m_dialogExitStarted && (!request || request->handle!=m_dialogHandle)) {
        m_dialogExitStarted=now;
        m_dialogExitAlpha=ModalOpacity(now,m_dialogStarted,false);
    }
    if (m_dialogExitStarted && ModalOpacity(now,m_dialogExitStarted,true)==0) {
        modal={}; m_dialogHandle=0; m_dialogExitStarted=0;
        // 退场结束后释放模组图片，弹窗关闭后不再保留纹理。
        // Release the mod image after the exit so no texture survives the popup.
        if (m_dialogImage) { m_dialogImage->Release(); m_dialogImage=nullptr; }
        m_knowledgePanel={}; m_dialogCategory.clear();
        return;
    }
    const bool newDialog = request && !m_dialogExitStarted && m_dialogHandle != request->handle;
    if (newDialog) {
        m_dialogHandle = request->handle;
        m_dialogStarted = now;
        m_dialogModel.animLastModalBtn=-1;
        m_dialogModel.modalBtnAnimTick=now;
        modal = {};
        modal.active = true;
        modal.title_utf8 = request->title;
        modal.message_utf8 = request->message;
        // [GameHTML] knowledgepanel2.html:386-424：知识弹窗只有一个关闭按键组，标签可由模组指定。
        // [GameHTML] knowledgepanel2.html:386-424: knowledge popups carry one dismissal keyguide with a mod-supplied label.
        const bool knowledgeStyleRequest = request->style==cmm::DialogStyle::Knowledge;
        modal.yes_text_utf8 = request->yes_text.empty() ?
            I18nManager::Instance().GetText(knowledgeStyleRequest ? "cmm_key_close" : "cmm_key_confirm",
                knowledgeStyleRequest ? "Close" : "Confirm") : request->yes_text;
        modal.no_text_utf8 = request->no_text.empty() ? I18nManager::Instance().GetText("cmm_key_cancel", "Cancel") : request->no_text;
        m_dialogCategory = request->category;
        if (m_dialogImage) { m_dialogImage->Release(); m_dialogImage=nullptr; }
        // 模组图片在提交时已转换为预乘 BGRA，这里只在弹窗开始时上传一次。
        // The mod image arrives as premultiplied BGRA and is uploaded once when the popup starts.
        if (knowledgeStyleRequest && request->image_pixels && request->image_width && request->image_height) {
            if (!dc->CreateBitmap(request->image_width, request->image_height, request->image_pixels->data(),
                request->image_width * 4u, &m_dialogImage)) m_dialogImage = nullptr;
        }
    }
    auto actions = input.ConsumePendingActions();
    auto mouse = input.GetMouseStateAndClearEvents();
    input.ConsumeTextEditEvents();
    if (newDialog) { actions.clear(); mouse.leftClicked = mouse.rightClicked = false; }

    // [GameHTML] modalmessageview.html:49 .ui-scale-center-mid：沿用菜单的全屏缩放与窗口鼠标坐标转换。
    // [GameHTML] modalmessageview.html:49 .ui-scale-center-mid: reuse full-screen menu scaling and window mouse-coordinate conversion.
    float clientW = width, clientH = height;
    RECT client{};
    if (const auto window = input.GetAttachedWindow(); window && GetClientRect(window, &client) && client.right > 0 && client.bottom > 0) {
        clientW = static_cast<float>(client.right); clientH = static_cast<float>(client.bottom);
    }
    const auto vp = ComputeViewportMetrics(width, height, clientW, clientH, GetUiContentScale());
    mouse.x = vp.ScreenToVirtualX(mouse.x); mouse.y = vp.ScreenToVirtualY(mouse.y);
    const auto config = HostConfigStore::Instance().GetSnapshot();
    const auto device = config.force_gamepad_ui ? InputDevice::Gamepad : input.GetActiveDevice();
    const bool knowledgeStyle = request && request->style==cmm::DialogStyle::Knowledge;
    if (knowledgeStyle) {
        // [GameHTML] knowledgepanel2.html:386-424：知识弹窗复用原生信息栏分区，并保留一个关闭按键组。
        // [GameHTML] knowledgepanel2.html:386-424: knowledge popups reuse the native information column and keep one dismissal keyguide.
        if (!m_dialogExitStarted) Widgets::LayoutKnowledgePanel(m_theme, vp, device, modal, m_knowledgePanel,
            modal.title_utf8, modal.message_utf8, modal.yes_text_utf8, request->image_width, request->image_height);
    } else if (!m_dialogExitStarted) {
        // [GameHTML] modalmessage.thtml:34,57-60 #ModalMessageCancelKeyguideSet：通知只显示一个关闭按键组，沿用原生布局。
        // [GameHTML] modalmessage.thtml:34,57-60 #ModalMessageCancelKeyguideSet: notices show one dismissal keyguide using the native layout.
        Widgets::LayoutMessageModal(m_theme, vp, device, modal, modal.panelBounds, modal.message_utf8,
            request && request->restart_notice ? std::vector<std::string>{modal.yes_text_utf8} :
                std::vector<std::string>{modal.yes_text_utf8, modal.no_text_utf8}, false, request && request->restart_notice);
    }
    const int buttonCount = static_cast<int>(modal.keyguides.size());
    // [GameHTML] modalmessage.thtml:126 progress-time：按调用方指定的毫秒数驱动原生进度组件。
    // [GameHTML] modalmessage.thtml:126 progress-time: drive the native progress component with caller-supplied milliseconds.
    if (request && !m_dialogExitStarted && !knowledgeStyle) {
        modal.keyguides[0].holdMs = request->yes_hold_ms;
        if (buttonCount > 1) modal.keyguides[1].holdMs = request->no_hold_ms;
    }
    if (m_dialogExitStarted) { actions.clear();mouse={}; }
    Widgets::UpdateModalKeyguideFocus(modal,actions,mouse);
    const auto previous = modal.selectedButton;
    for (auto& action : actions) {
        if (action == OverlayAction::ToggleOpen) action = OverlayAction::None;
        if (action == OverlayAction::NavLeft || action == OverlayAction::NavRight)
            modal.selectedButton = (modal.selectedButton + 1) % buttonCount;
        if (action == OverlayAction::BackOrClose) modal.selectedButton = buttonCount - 1;
    }
    if (mouse.valid && (mouse.moved || mouse.leftClicked)) for (int i = 0; i < buttonCount; ++i)
        if (PointInRect(mouse.x, mouse.y, modal.buttonBounds[i])) modal.selectedButton = i;
    int choice = -1;
    for (int i = 0; !m_dialogExitStarted && i < buttonCount; ++i) {
        // [GameHTML] modalmessage.thtml:126 .cpp-modal-confirm：独立弹窗继续接受 A 的应用动作来确认当前按钮。
        // [GameHTML] modalmessage.thtml:126 .cpp-modal-confirm: standalone dialogs accept the A apply action to confirm the selected button.
        auto state = Widgets::ReadKeyguideInput(m_dialogModel, modal.keyguides[i], actions, mouse, i == modal.selectedButton, true);
        if (newDialog || m_dialogExitStarted) state={};
        if (Widgets::UpdateKeyguideHold(modal.keyguides[i], modal.holds[i], state,
            previous != modal.selectedButton || mouse.wheelDelta != 0 || (mouse.leftClicked && !state.hovered), now)) choice = i;
    }
    RenderContext ctx{};
    ctx.dc = dc; ctx.theme = &m_theme; ctx.model = &m_dialogModel;
    ctx.viewport = vp; ctx.device = device; ctx.langCode = language; ctx.frameTick = now;
    if (!m_dialogExitStarted) m_dialogMouse=mouse;
    ctx.mouseX = m_dialogMouse.x; ctx.mouseY = m_dialogMouse.y; ctx.mouseValid = m_dialogMouse.valid; ctx.forceShowCursor = config.force_gamepad_ui;
    ctx.frozen=m_dialogExitStarted!=0;
    // [GameCSS] keyguide.css:317,327-329：独立弹窗沿用菜单的悬停计时，退出期间冻结当前展开进度。
    // [GameCSS] keyguide.css:317,327-329: standalone dialogs reuse menu hover timing and freeze the current reveal during exit.
    ctx.modalBtnAlpha=Widgets::UpdateKeyguideHighlight(Widgets::ModalKeyguideHighlightIndex(modal,m_dialogMouse),
        m_dialogExitStarted ? m_dialogExitStarted : now,m_dialogModel.animLastModalBtn,m_dialogModel.modalBtnAnimTick);
    const gfx::Matrix previousTransform = dc->GetTransform();
    dc->SetTransform(gfx::Matrix::Scale(vp.scale, vp.scale) * gfx::Matrix::Translation(vp.originX, vp.originY));
    // [GameCSS] cdcommon.css:28 .npc-menu-modal-dimmed；[GameHTML] modalmessage.thtml:18-60：复用原生遮罩、材质、标题和按键组。
    // [GameCSS] cdcommon.css:28 .npc-menu-modal-dimmed; [GameHTML] modalmessage.thtml:18-60: reuse native backdrop, materials, title and buttons.
    const float alpha=m_dialogExitStarted ? ModalOpacity(now,m_dialogExitStarted,true,m_dialogExitAlpha) : ModalOpacity(now,m_dialogStarted,false);
    Widgets::RenderModalBackdrop(ctx, alpha);
    // [GameSeq] cd_seq_ui_modalmessage_disappear.paseq:28-34 ModalMessageWrap _opacity：只在进出动画期间使用一个透明度层。
    // [GameSeq] cd_seq_ui_modalmessage_disappear.paseq:28-34 ModalMessageWrap _opacity: use one opacity layer only during entrance and exit.
    const gfx::Rect contentBounds = knowledgeStyle ? m_knowledgePanel.panel : modal.panelBounds;
    // 绘制目标的图层整屏生效，只取不透明度；弹窗内容本身已限定在 contentBounds 内。
    // The drawing target's layer spans the frame and takes the opacity alone; the dialog content is already inside contentBounds.
    if (alpha<1) dc->PushLayer(alpha);
    if (knowledgeStyle)
        Widgets::RenderKnowledgePanel(ctx, modal, m_knowledgePanel, m_dialogImage, Utf8ToWide(m_dialogCategory),
            Utf8ToWide(modal.title_utf8), Utf8ToWide(modal.message_utf8));
    else
        Widgets::RenderMessageModal(ctx, modal, modal.panelBounds, Utf8ToWide(modal.title_utf8), Utf8ToWide(modal.message_utf8));
    if (alpha<1) dc->PopLayer();
    Widgets::RenderCursor(ctx);
    dc->SetTransform(previousTransform);
    if (choice >= 0 && !m_dialogExitStarted && request) {
        // [GameHTML] modalmessage.thtml:51,57,95：确认和取消有声，显示与隐藏使用静音源。
        // [GameHTML] modalmessage.thtml:51,57,95: confirmation and cancellation sound; show and hide use silence.
        // [GameHTML] modalmessage.thtml:126：长按确认完成使用 tick。
        // [GameHTML] modalmessage.thtml:126: completed hold confirmation uses tick.
        // [GameHTML] keyguide.thtml:49：知识弹窗只有关闭动作，因此关闭键组与点击都使用取消音。
        // [GameHTML] keyguide.thtml:49: knowledge popups only dismiss, so both the keyguide and a click use the cancel sound.
        audio::Play(modal.keyguides[choice].holdMs ? CRIMSON_SOUND_TICK :
            request->restart_notice || choice != 0 || knowledgeStyle ? CRIMSON_SOUND_CANCEL : CRIMSON_SOUND_CONFIRM);
        m_dialogExitStarted=now;m_dialogExitAlpha=alpha;
        // 知识弹窗没有肯定动作，用户关闭报告 CRIMSON_DIALOG_NO。
        // Knowledge popups have no affirmative action, so user dismissal reports CRIMSON_DIALOG_NO.
        ModRegistry::Instance().CompleteDialog(request->handle,
            choice == 0 && !knowledgeStyle ? CRIMSON_DIALOG_YES : CRIMSON_DIALOG_NO);
    }
}

void UiController::RenderInputDialog(gfx::Surface* dc, float width, float height, const std::string& language,
                                   const std::shared_ptr<const DialogRequest>& request) {
    // 暂借同一编辑器控制器，作用域结束必定归还菜单模型，后台请求始终只访问队列。
    // Borrow the shared editor controller and always restore the menu model at scope exit; worker requests only access the queue.
    struct ModelScope {
        UiModel& menu;
        UiModel& dialog;
        ModelScope(UiModel& a, UiModel& b) : menu(a), dialog(b) { std::swap(menu, dialog); }
        ~ModelScope() { std::swap(menu, dialog); }
    } scope(m_model, m_dialogModel);
    auto& input = OverlayInput::Instance();
    const auto now = GetTickCount64();
    if (m_model.multilineModal.active && !m_dialogExitStarted &&
        (!request || request->handle != m_dialogHandle || !m_model.isEditingText)) {
        m_dialogExitStarted = now;
        m_dialogExitAlpha = ModalOpacity(now, m_dialogStarted, false);
        m_model.isEditingText = false;
        m_model.virtualKeyboard.active = false;
        input.SetTextEditing(false);
    }
    if (m_dialogExitStarted && ModalOpacity(now, m_dialogExitStarted, true) == 0) {
        m_model = {};
        m_dialogHandle = 0;
        m_dialogExitStarted = 0;
        return;
    }
    const bool opening = !m_model.multilineModal.active;
    if (opening) {
        if (!request) return;
        m_model = {};
        m_dialogHandle = request->handle;
        m_dialogStarted = now;
        BeginTextEdit(request->initial_text, SIZE_MAX, request->style == DialogStyle::MultilineInput, false, false, true);
        m_model.inputDialog = request->handle;
        m_model.inputDialogMaxBytes = request->max_bytes;
        m_model.multilineModal.active = true;
        m_model.multilineModal.title_utf8 = request->title;
    }
    float clientW = width, clientH = height;
    RECT client{};
    if (const auto window = input.GetAttachedWindow(); window && GetClientRect(window, &client) && client.right > 0 && client.bottom > 0) {
        clientW = float(client.right); clientH = float(client.bottom);
    }
    // [GameHTML] modalmessageview.html:49 .ui-scale-center-mid：输入弹窗共享菜单缩放和窗口坐标转换。
    // [GameHTML] modalmessageview.html:49 .ui-scale-center-mid: input dialogs share menu scaling and client coordinate conversion.
    auto vp = ComputeViewportMetrics(width, height, clientW, clientH, GetUiContentScale());
    const auto config = HostConfigStore::Instance().GetSnapshot();
    const auto device = config.force_gamepad_ui ? InputDevice::Gamepad : input.GetActiveDevice();
    auto actions = input.ConsumePendingActions();
    auto mouse = input.GetMouseStateAndClearEvents();
    mouse.x = vp.ScreenToVirtualX(mouse.x); mouse.y = vp.ScreenToVirtualY(mouse.y);
    if (opening || m_dialogExitStarted) {
        actions.clear(); mouse.leftClicked = mouse.rightClicked = false;
        input.ConsumeTextEditEvents();
    }
    if (!m_dialogExitStarted) {
        BuildVirtualKeyboardLayout(vp);
        vp.keyboardInset = m_model.virtualKeyboard.active ? vp.viewH - m_model.virtualKeyboard.panelBounds.top : 0;
        ComputeLayout(vp, device, language);
        auto& modal = m_model.multilineModal;
        if (!m_model.editingMultiline) {
            // [GameCSS] templatecommon.css:2984,2994：600×45 单行槽嵌入现有消息横带，保留标题和底栏间距。
            // [GameCSS] templatecommon.css:2984,2994: embed the 600x45 single-line well in the existing message ribbon with its title and footer spacing.
            const float cx = vp.viewW * .5f;
            const float top = (vp.ContentHeight() - 185) * .48f;
            modal.panelBounds = {cx - 550, top, cx + 550, top + 185};
            modal.editorBounds = {cx - 300, top + 66, cx + 300, top + 111};
        }
        // [GameHTML] modalmessage.thtml:51,57；[GameCSS] templatecommon.css:2972,2975：确认与取消复用 60px 操作栏。
        // [GameHTML] modalmessage.thtml:51,57; [GameCSS] templatecommon.css:2972,2975: confirmation and cancellation reuse the 60px action strip.
        modal.confirmation.button.label = Utf8ToWide(I18nManager::Instance().GetText("cmm_key_confirm", "Confirm"));
        modal.confirmation.button.holdMs = 0;
        modal.confirmation.approved = true;
        const auto& panel = modal.panelBounds;
        Widgets::LayoutKeyguidePair(m_theme, modal.confirmation.button, modal.cancelButton,
            {panel.left, panel.bottom - 60, panel.right, panel.bottom});
        modal.confirmBtnBounds = Widgets::KeyguideContentBounds(modal.confirmation.button);
        modal.cancelBtnBounds = Widgets::KeyguideContentBounds(modal.cancelButton);
        if (!opening) ProcessTextEditInput(vp, actions, mouse);
    }
    RenderContext ctx{};
    ctx.dc = dc; ctx.theme = &m_theme; ctx.model = &m_model;
    ctx.viewport = vp; ctx.device = device; ctx.langCode = language; ctx.frameTick = now;
    ctx.frozen = m_dialogExitStarted != 0 || !m_model.isEditingText;
    if (!m_dialogExitStarted) m_dialogMouse = mouse;
    ctx.mouseX = m_dialogMouse.x; ctx.mouseY = m_dialogMouse.y; ctx.mouseValid = m_dialogMouse.valid;
    // [GameCSS] keyguide.css:317,327-329：输入弹窗也沿用 150ms 悬停展开，退出期间冻结当前进度。
    // [GameCSS] keyguide.css:317,327-329: input dialogs also use the 150ms hover reveal and freeze progress during exit.
    const auto& modal = m_model.multilineModal;
    const int highlighted = !m_dialogMouse.valid ? -1 :
        Widgets::HitTestKeyguide(modal.confirmation.button, m_dialogMouse.x, m_dialogMouse.y) ? 0 :
        Widgets::HitTestKeyguide(modal.cancelButton, m_dialogMouse.x, m_dialogMouse.y) ? 1 : -1;
    ctx.modalBtnAlpha = Widgets::UpdateKeyguideHighlight(highlighted,
        m_dialogExitStarted ? m_dialogExitStarted : now, m_model.animLastModalBtn, m_model.modalBtnAnimTick);
    ctx.forceShowCursor = config.force_gamepad_ui;
    const gfx::Matrix previous = dc->GetTransform();
    dc->SetTransform(gfx::Matrix::Scale(vp.scale, vp.scale) * gfx::Matrix::Translation(vp.originX, vp.originY));
    // [GameSeq] cd_seq_ui_modalmessage_appear.paseq：沿用消息弹窗淡入淡出，只在过渡时创建一个合成层。
    // [GameSeq] cd_seq_ui_modalmessage_appear.paseq: reuse message fades with one composition layer only during transitions.
    const float alpha = m_dialogExitStarted ? ModalOpacity(now, m_dialogExitStarted, true, m_dialogExitAlpha) : ModalOpacity(now, m_dialogStarted, false);
    Widgets::RenderModalBackdrop(ctx, alpha);
    // 图层整屏生效，只取不透明度。
    // The layer spans the frame and takes the opacity alone.
    if (alpha < 1) dc->PushLayer(alpha);
    Widgets::RenderMultilineEditModal(ctx);
    if (m_model.isEditingText) {
        if (m_model.virtualKeyboard.active) Widgets::RenderVirtualKeyboard(ctx);
        Widgets::RenderImeCandidatePopup(ctx);
    }
    if (alpha < 1) dc->PopLayer();
    Widgets::RenderCursor(ctx);
    dc->SetTransform(previous);
}
}
