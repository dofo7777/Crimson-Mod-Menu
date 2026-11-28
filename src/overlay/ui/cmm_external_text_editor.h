#pragma once

#include "cmm_text_editor.h"
#include "cmm_text_scroll.h"
#include "crimson_mod_menu_api.h"
#include <dwrite.h>
#include <memory>
#include <wrl/client.h>

namespace cmm::ui {

// 自绘控件与内置控件共享同一个编辑核心；句柄持有状态，焦点由宿主控制器独占管理。
// Custom and built-in fields share the same core; handles own state while the host controller owns focus.
struct ExternalTextEditor {
    TextEditor editor;
    TextScroll scroll;
    std::string original;
    std::string reportedText;
    std::size_t maxBytes = 4096;
    bool multiline = false;
    bool alive = true;
    bool requestFocus = false;
    std::uint32_t result = 0;
    D2D1_RECT_F bounds{}, textBounds{};
    CrimsonTextEditorStyle style{};
    std::wstring fontFamily;
    std::wstring resolvedFamily;
    float resolvedFontSize = 0;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> format;
    std::uint64_t lastDrawFrame = 0;
};

std::shared_ptr<ExternalTextEditor> FindTextEditor(std::uint64_t handle);

// 外部文本编辑器模块命名空间结束。
// End of the external text editor namespace.
}
