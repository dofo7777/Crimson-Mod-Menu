#pragma once

#include "ui/cmm_ui_controller.h"

#include <d2d1_1.h>
#include <dwrite.h>
#include <windows.h>

#include <cstddef>
#include <string>

// 本文件：OverlayRenderer 对外门面声明 —— 将渲染/状态查询调用委托给内部 ui::UiController
// This file: declares the OverlayRenderer facade — forwards render/state calls to the internal ui::UiController.

namespace cmm {

// 叠加层 UI 渲染器对外门面（内部委托给组件化 ui::UiController）
// Facade of the overlay UI renderer (internally delegates to the componentized ui::UiController)
class OverlayRenderer {
public:
    // 单例访问器
    // Singleton accessor
    static OverlayRenderer& Instance();

    // 初始化渲染器（渲染目标、DWrite 工厂、自身模块句柄）
    // Initialize the renderer (render target, DWrite factory, own module handle)
    bool Initialize(ID2D1RenderTarget* dc, IDWriteFactory* dwriteFactory, HMODULE selfModule);
    // 释放渲染资源
    // Release render resources
    void Release();

    // 渲染一帧菜单到指定渲染目标
    // Render one menu frame to the given render target
    bool RenderFrame(ID2D1RenderTarget* dc, float screenWidth, float screenHeight,
                     const std::string& currentLanguage);

    // 是否处于模组详情页
    // Whether the mod detail page is active
    bool IsInDetail() const noexcept { return m_controller.IsInDetail(); }
    // 当前页签索引
    // Current tab index
    std::size_t GetCurrentTabIndex() const noexcept { return m_controller.GetCurrentTabIndex(); }
    // 当前选中行索引
    // Current selected row index
    std::size_t GetSelectedRowIndex() const noexcept { return m_controller.GetSelectedRowIndex(); }
    // 返回模组列表页
    // Return to the mod list page
    void ReturnToModList() { m_controller.ReturnToModList(); }
    // 菜单打开通知（用于播放打开动画等）
    // Menu-opened notification (used to trigger the open animation)
    void NotifyOpened() { m_controller.NotifyOpened(); }
    // 菜单关闭通知（用于播放关闭淡出动画）
    // Menu-closing notification (used to trigger the close fade-out animation)
    void NotifyClosing() { m_controller.NotifyClosing(); }
    // 查询是否正在播放关闭淡出动画
    // Query whether the close fade-out animation is active
    bool IsClosing() const noexcept { return m_controller.IsClosing(); }

    // 获取 DWrite 工厂实例
    // Get DWrite factory instance
    IDWriteFactory* GetDWriteFactory() const noexcept { return m_controller.GetTheme().DWriteFactory(); }

    ui::UiController& Controller() noexcept { return m_controller; }

private:
    OverlayRenderer() = default;
    ~OverlayRenderer() { Release(); }

    // 内部 UI 控制器实例
    // Internal UI controller instance
    ui::UiController m_controller;
};

} // namespace cmm
