#include "cmm_external_text_editor.h"
#include "../cmm_overlay_renderer.h"
#include <cstring>
#include <unordered_map>

namespace {
// API 与绘制回调同线程；句柄单调递增，销毁后由当前焦点持有最后一个共享引用。
// APIs run on the render callback thread; handles increase monotonically and focus retains the last shared reference after destruction.
std::unordered_map<std::uint64_t, std::shared_ptr<cmm::ui::ExternalTextEditor>> editors;
std::uint64_t nextEditor = 1;
}

namespace cmm::ui {
std::shared_ptr<ExternalTextEditor> FindTextEditor(std::uint64_t handle) {
    const auto it = editors.find(handle);
    return it == editors.end() ? nullptr : it->second;
}
}

CRIMSON_HOST_API void CrimsonModMenu_DefaultTextEditorStyle(CrimsonTextEditorStyle* style) {
    if (!style) return;
    // [GameCSS] cdcommon.css:86-92 .builtin_editbox；cdcommon_font.css:9 .font-text-main：默认颜色与字号，外部可按需覆盖。
    // [GameCSS] cdcommon.css:86-92 .builtin_editbox; cdcommon_font.css:9 .font-text-main: default colors and size, overridable by callers.
    *style = {nullptr, 24.0f, 12.0f, 1.0f, {200,200,200,255}, {53,53,53,255},
              {83,83,83,255}, {241,148,8,89}, {241,148,8,255}};
}

CRIMSON_HOST_API CrimsonTextEditorHandle CrimsonModMenu_CreateTextEditor(const char* initial, uint32_t maxBytes, int multiline) {
    if (!maxBytes) return 0;
    auto field = std::make_shared<cmm::ui::ExternalTextEditor>();
    field->maxBytes = maxBytes;
    field->multiline = multiline != 0;
    if (initial) field->editor.Insert(initial, maxBytes, field->multiline);
    field->editor.ResetHistory();
    field->reportedText = field->editor.text;
    CrimsonModMenu_DefaultTextEditorStyle(&field->style);
    const auto handle = nextEditor++;
    editors.emplace(handle, std::move(field));
    return handle;
}

CRIMSON_HOST_API void CrimsonModMenu_DestroyTextEditor(CrimsonTextEditorHandle handle) {
    if (auto editor = cmm::ui::FindTextEditor(handle)) editor->alive = false;
    editors.erase(handle);
}

CRIMSON_HOST_API uint32_t CrimsonModMenu_DrawTextEditor(CrimsonTextEditorHandle handle, void* target,
    float x, float y, float width, float height, const CrimsonTextEditorStyle* style) {
    auto field = cmm::ui::FindTextEditor(handle);
    if (!field || !target || width <= 0 || height <= 0) return 0;
    return cmm::OverlayRenderer::Instance().Controller().DrawExternalTextEditor(
        field, static_cast<ID2D1RenderTarget*>(target), {x, y, x + width, y + height}, style);
}

CRIMSON_HOST_API uint32_t CrimsonModMenu_GetTextEditorText(CrimsonTextEditorHandle handle, char* buffer, uint32_t capacity) {
    const auto field = cmm::ui::FindTextEditor(handle);
    if (!field) return 0;
    const auto required = static_cast<uint32_t>(field->editor.text.size() + 1);
    if (buffer && capacity >= required) std::memcpy(buffer, field->editor.text.c_str(), required);
    return required;
}

CRIMSON_HOST_API int CrimsonModMenu_SetTextEditorText(CrimsonTextEditorHandle handle, const char* text) {
    const auto field = cmm::ui::FindTextEditor(handle);
    if (!field || !text) return 0;
    field->editor = {};
    field->editor.Insert(text, field->maxBytes, field->multiline);
    field->editor.ResetHistory();
    field->reportedText = field->editor.text;
    field->original = field->editor.text;
    field->scroll = {};
    return 1;
}

CRIMSON_HOST_API int CrimsonModMenu_FocusTextEditor(CrimsonTextEditorHandle handle) {
    const auto field = cmm::ui::FindTextEditor(handle);
    if (!field) return 0;
    field->requestFocus = true;
    return 1;
}
