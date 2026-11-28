// 兼容原有 C++ 入口；构造辅助函数与 v1 宿主调用接口分别维护。
// Preserve the original C++ entry point; builders and v1 host calls are maintained separately.
#pragma once
#include "crimson_mod_menu_helpers.hpp"
#include "crimson_mod_menu_client_v1.hpp"

namespace crimson {
// 无版本名称永久转发 v1；未来 v2 使用独立命名空间，不改变既有调用含义。
// Unversioned names always forward to v1; future v2 APIs use a separate namespace without changing existing calls.
using v1::Register;
using v1::Unregister;
using v1::RefreshTab;
using v1::RefreshModList;
using v1::RegisterButton;
using v1::RegisterItemActivated;
using v1::UpdateTabs;
using v1::UpdateTabContent;
using v1::SetSectionVisible;
using v1::OpenCustomPage;
using v1::CloseCustomPage;
using v1::GetVisibleItems;
using v1::IsMenuOpen;
using v1::RegisterOverlayLayer;
using v1::UnregisterOverlayLayer;
using v1::SetOverlayLayerOrder;
using v1::SetOverlayLayerEnabled;
using v1::SetBindingFilter;
using v1::UpdateItem;
using v1::DrawText;
using v1::TextEditor;
}
