// 默认 SDK 入口；无版本名称绑定 v1，未来 v2 使用独立命名空间。
// Default SDK entry; unversioned names bind to v1 and future v2 uses a separate namespace.
#pragma once
#include "crimson_mod_menu_helpers.hpp"
#include "crimson_mod_menu_client_v1.hpp"
namespace crimson {
using v1::Client;
using v1::Mod;
using v1::TextEditor;
using v1::LoadApi;
using v1::LoadHotkeyApi;
using v1::LoadAudioApi;
using v1::EnableHostPersistence;
using v1::GetStoredValue;
}
